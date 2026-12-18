/*
 * OctiNetworkClient.cxx
 *
 * Copyright (C) 2026, Charles Chiou
 */

#ifdef _WIN32
#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0A00
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <winhttp.h>

/*
 * Standard WinHTTP SDK constants (Windows 8.1+) that older MinGW-w64
 * <winhttp.h> revisions omit.
 */
#ifndef WINHTTP_OPTION_DECOMPRESSION
#define WINHTTP_OPTION_DECOMPRESSION 118
#endif
#ifndef WINHTTP_DECOMPRESSION_FLAG_GZIP
#define WINHTTP_DECOMPRESSION_FLAG_GZIP 0x00000001
#endif
#ifndef WINHTTP_DECOMPRESSION_FLAG_DEFLATE
#define WINHTTP_DECOMPRESSION_FLAG_DEFLATE 0x00000002
#endif
#endif

#include "OctiNetworkClient.hxx"

#include <httplib.h>
#include <nlohmann/json.hpp>

#ifndef _WIN32
#include <csignal>
#endif

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <list>
#include <mutex>
#include <sstream>
#include <thread>
#include <unordered_map>

namespace octi {

namespace {

#ifdef _WIN32
std::wstring toWide(const std::string &str)
{
    if (str.empty()) {
        return std::wstring();
    }
    int len = MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, nullptr, 0);
    if (len <= 0) {
        return std::wstring();
    }
    std::vector<wchar_t> buf(len);
    MultiByteToWideChar(CP_UTF8, 0, str.c_str(), -1, buf.data(), len);
    return std::wstring(buf.data());
}
#endif

typedef nlohmann::json Json;

std::string toLowerAscii(const std::string &s)
{
    std::string out = s;
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] = static_cast<char>(
            std::tolower(static_cast<unsigned char>(out[i])));
    }
    return out;
}

std::string toUpperAscii(const std::string &s)
{
    std::string out = s;
    for (std::size_t i = 0; i < out.size(); ++i) {
        out[i] = static_cast<char>(
            std::toupper(static_cast<unsigned char>(out[i])));
    }
    return out;
}

std::string jsonStringField(const Json &j,
                            const char *key,
                            const std::string &def = "")
{
    if (j.is_object() && j.contains(key) && j[key].is_string()) {
        return j[key].get<std::string>();
    }
    return def;
}

bool jsonBoolField(const Json &j, const char *key, bool def = false)
{
    if (j.is_object() && j.contains(key) && j[key].is_boolean()) {
        return j[key].get<bool>();
    }
    return def;
}

int jsonIntField(const Json &j, const char *key, int def = 0)
{
    if (j.is_object() && j.contains(key) &&
        !j[key].is_boolean() && j[key].is_number_integer()) {
        return j[key].get<int>();
    }
    return def;
}

std::int64_t jsonInt64Field(const Json &j,
                            const char *key,
                            std::int64_t def = 0)
{
    if (j.is_object() && j.contains(key) &&
        !j[key].is_boolean() && j[key].is_number_integer()) {
        return j[key].get<std::int64_t>();
    }
    return def;
}

double jsonDoubleField(const Json &j, const char *key, double def = 0.0)
{
    if (j.is_object() && j.contains(key) &&
        !j[key].is_boolean() && j[key].is_number()) {
        return j[key].get<double>();
    }
    return def;
}

std::vector<std::string> parseSupportedVariantsField(
    const Json &j,
    const char *key = "supported_variants")
{
    std::vector<std::string> out;
    if (!j.is_object() || !j.contains(key) || !j[key].is_array()) {
        return out;
    }
    std::vector<std::string> raw;
    raw.reserve(j[key].size());
    for (std::size_t i = 0; i < j[key].size(); ++i) {
        if (j[key][i].is_string()) {
            raw.push_back(j[key][i].get<std::string>());
        }
    }
    std::string normErr;
    if (normalizeSupportedVariants(raw, out, normErr)) {
        return out;
    }
    const std::vector<std::string> all = allOctiVariantCodes();
    std::vector<bool> seen(all.size(), false);
    for (std::size_t i = 0; i < raw.size(); ++i) {
        std::vector<std::string> single(1, raw[i]);
        std::vector<std::string> singleOut;
        if (normalizeSupportedVariants(single, singleOut, normErr) &&
            !singleOut.empty()) {
            for (std::size_t ci = 0; ci < all.size(); ++ci) {
                if (all[ci] == singleOut[0]) {
                    seen[ci] = true;
                    break;
                }
            }
        }
    }
    out.clear();
    for (std::size_t ci = 0; ci < all.size(); ++ci) {
        if (seen[ci]) {
            out.push_back(all[ci]);
        }
    }
    return out;
}

bool parseTwoPrincipalsFromJson(const Json &j,
                                const Json *cfg,
                                const std::string &modeStr,
                                const std::string &variantStr)
{
    const std::string um = toUpperAscii(modeStr);
    const std::string uv = toUpperAscii(variantStr);
    if (um == "4P2" || uv == "4P2" || uv.rfind("4P2_", 0) == 0) {
        return true;
    }
    if (j.contains("two_principals") && j["two_principals"].is_boolean() &&
        j["two_principals"].get<bool>()) {
        return (um == "4P" || um == "4" || um == "4P2" || uv.rfind("4P", 0) == 0);
    }
    if (cfg != nullptr && cfg->contains("two_principals") &&
        (*cfg)["two_principals"].is_boolean() &&
        (*cfg)["two_principals"].get<bool>()) {
        return true;
    }
    const bool isFourMode =
        (um == "4P" || um == "4" || um == "4P2" || uv.rfind("4P", 0) == 0 ||
         (cfg != nullptr && cfg->contains("mode") && (*cfg)["mode"].is_string() &&
          (toUpperAscii((*cfg)["mode"].get<std::string>()) == "4P" ||
           toUpperAscii((*cfg)["mode"].get<std::string>()) == "4P2" ||
           toUpperAscii((*cfg)["mode"].get<std::string>()) == "4")));
    if (isFourMode) {
        if (j.contains("principals") && !j["principals"].is_boolean() &&
            j["principals"].is_number_integer() &&
            j["principals"].get<int>() == 2) {
            return true;
        }
        if (cfg != nullptr && cfg->contains("principals") &&
            !(*cfg)["principals"].is_boolean() &&
            (*cfg)["principals"].is_number_integer() &&
            (*cfg)["principals"].get<int>() == 2) {
            return true;
        }
    }
    return false;
}

int playerLetterToSeat(const std::string &s)
{
    if (s == "A" || s == "a") return 1;
    if (s == "B" || s == "b") return 2;
    if (s == "C" || s == "c") return 3;
    if (s == "D" || s == "d") return 4;
    return 0;
}

std::string seatToPlayerLetter(int seat)
{
    switch (seat) {
    case 1: return "A";
    case 2: return "B";
    case 3: return "C";
    case 4: return "D";
    default: return "";
    }
}

void deriveBoardTurnFields(const Json &j,
                           const std::string &fen,
                           bool twoPrincipals,
                           int turnSeat,
                           std::string &outBoardTurn,
                           int &outBoardTurnSeat)
{
    outBoardTurn.clear();
    outBoardTurnSeat = 0;

    if (j.contains("board_turn") && j["board_turn"].is_string()) {
        std::string bt = toUpperAscii(j["board_turn"].get<std::string>());
        if (playerLetterToSeat(bt) > 0) {
            outBoardTurn = bt;
        }
    } else if (j.contains("boardTurn") && j["boardTurn"].is_string()) {
        std::string bt = toUpperAscii(j["boardTurn"].get<std::string>());
        if (playerLetterToSeat(bt) > 0) {
            outBoardTurn = bt;
        }
    }

    if (j.contains("board_turn_seat") && !j["board_turn_seat"].is_boolean() &&
        j["board_turn_seat"].is_number_integer()) {
        int bts = j["board_turn_seat"].get<int>();
        if (bts >= 1 && bts <= 4) {
            outBoardTurnSeat = bts;
        }
    } else if (j.contains("boardTurnSeat") && !j["boardTurnSeat"].is_boolean() &&
               j["boardTurnSeat"].is_number_integer()) {
        int bts = j["boardTurnSeat"].get<int>();
        if (bts >= 1 && bts <= 4) {
            outBoardTurnSeat = bts;
        }
    }

    if (!outBoardTurn.empty() && outBoardTurnSeat == 0) {
        outBoardTurnSeat = playerLetterToSeat(outBoardTurn);
    } else if (outBoardTurnSeat >= 1 && outBoardTurnSeat <= 4 && outBoardTurn.empty()) {
        outBoardTurn = seatToPlayerLetter(outBoardTurnSeat);
    }

    if (outBoardTurn.empty() && outBoardTurnSeat == 0 && !fen.empty()) {
        // OCTI-FEN token 5 is active turn (mode:bases:super:edgeless:status:turn:...)
        std::size_t colons = 0;
        std::size_t start = 0;
        for (std::size_t i = 0; i < fen.size(); ++i) {
            if (fen[i] == ':') {
                ++colons;
                if (colons == 5) {
                    start = i + 1;
                } else if (colons == 6) {
                    std::string tok = toUpperAscii(fen.substr(start, i - start));
                    int s = playerLetterToSeat(tok);
                    if (s > 0) {
                        outBoardTurn = tok;
                        outBoardTurnSeat = s;
                    }
                    break;
                }
            }
        }
    }

    if (outBoardTurn.empty() && outBoardTurnSeat == 0 &&
        !twoPrincipals && turnSeat >= 1 && turnSeat <= 4) {
        outBoardTurnSeat = turnSeat;
        outBoardTurn = seatToPlayerLetter(turnSeat);
    }
}

std::string defaultActivityForStatus(const std::string &status)
{
    if (status == "PLAYING" || status == "PLAYING_ONLINE") {
        return "PLAYING_ONLINE";
    }
    if (status == "AT_TABLE") {
        return "AT_TABLE";
    }
    if (status == "OBSERVING") {
        return "OBSERVING";
    }
    if (status == "OFFLINE") {
        return "OFFLINE";
    }
    return "IN_LOBBY";
}

LobbyPlayerInfo parseLobbyPlayerInfoJson(const Json &j)
{
    LobbyPlayerInfo p;
    if (!j.is_object()) {
        return p;
    }
    p.playerUuid = j.value("player_uuid", "");
    p.handle = j.value("handle", "");
    p.avatarUrl = j.value("avatar_url", "");
    p.status = j.value("status", "IN_LOBBY");
    p.roomId = j.value("room_id", "");
    std::string rawAct = j.value("activity", "");
    p.activity = rawAct.empty() ? defaultActivityForStatus(p.status) : rawAct;
    p.activityDetail = j.value("activity_detail", "");
    if (p.activityDetail.empty() && !p.roomId.empty() &&
        (p.activity == "PLAYING_ONLINE" ||
         p.activity == "AT_TABLE" ||
         p.activity == "OBSERVING")) {
        p.activityDetail = p.roomId;
    }
    p.localMode = j.value("local_mode", "");
    p.localOpponent = j.value("local_opponent", "");
    if (j.contains("tab_visible") && j["tab_visible"].is_boolean()) {
        p.tabVisible = j["tab_visible"].get<bool>();
    } else {
        p.tabVisible = true;
    }
    if (j.contains("active_sessions") && j["active_sessions"].is_number_integer()) {
        p.activeSessions = j["active_sessions"].get<int>();
    } else {
        p.activeSessions = (p.status == "OFFLINE" || p.activity == "OFFLINE") ? 0 : 1;
    }
    p.onlineSec = j.value("online_sec", static_cast<std::int64_t>(0));
    p.idleSec = j.value("idle_sec", static_cast<std::int64_t>(0));
    p.isRobot = j.value("is_robot", false);
    p.robotUuid = j.value("robot_uuid", "");
    p.description = j.value("description", j.value("robot_description", ""));
    p.ownerUuid = j.value("owner_uuid", "");
    p.ownerHandle = j.value("owner_handle", "");
    int gp = j.value("games_played", 0);
    int w = j.value("wins", 0);
    int l = j.value("losses", 0);
    int d = j.value("draws", 0);
    p.robotGamesPlayed = j.value("robot_games_played", p.isRobot ? gp : 0);
    p.robotWins = j.value("robot_wins", p.isRobot ? w : 0);
    p.robotLosses = j.value("robot_losses", p.isRobot ? l : 0);
    p.robotDraws = j.value("robot_draws", p.isRobot ? d : 0);
    if (j.contains("clients") && j["clients"].is_array()) {
        for (std::size_t ci = 0; ci < j["clients"].size(); ++ci) {
            if (j["clients"][ci].is_string()) {
                p.clients.push_back(j["clients"][ci].get<std::string>());
            }
        }
    }
    p.supportedVariants = parseSupportedVariantsField(j, "supported_variants");
    p.engineVersion = jsonStringField(j, "engine_version", "");
    return p;
}

std::string urlEncode(const std::string &val)
{
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(val.size() * 3);
    for (std::size_t i = 0; i < val.size(); ++i) {
        unsigned char c = static_cast<unsigned char>(val[i]);
        if (std::isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(hex[(c >> 4) & 0x0F]);
            out.push_back(hex[c & 0x0F]);
        }
    }
    return out;
}

LinkedIdentityInfo parseLinkedIdentity(const Json &j)
{
    LinkedIdentityInfo info;
    if (!j.is_object()) {
        return info;
    }
    info.provider = j.value("provider", "");
    info.providerEmail = j.value("provider_email", "");
    info.displayHint = j.value("display_hint", "");
    info.linkedAt = j.value("linked_at", static_cast<std::int64_t>(0));
    info.lastLoginAt = j.value("last_login_at", static_cast<std::int64_t>(0));
    return info;
}

std::vector<LinkedIdentityInfo> parseLinkedIdentities(const Json &arr)
{
    std::vector<LinkedIdentityInfo> out;
    if (!arr.is_array()) {
        return out;
    }
    for (std::size_t i = 0; i < arr.size(); ++i) {
        out.push_back(parseLinkedIdentity(arr[i]));
    }
    return out;
}

ArchivedGameSummary parseArchivedGameSummary(const Json &j)
{
    ArchivedGameSummary g;
    if (!j.is_object()) {
        return g;
    }
    g.gameId = j.value("game_id", j.value("room_id", ""));
    g.mode = j.value("mode", "2P");
    g.bases = j.value("bases", 3);
    g.superProngs = j.value("super_prongs", false);
    g.edgeless = j.value("edgeless", false);
    g.variant = j.value("variant", "");
    g.twoPrincipals = parseTwoPrincipalsFromJson(j, nullptr, g.mode, g.variant);
    const std::string gModeUp = toUpperAscii(g.mode);
    const bool gIs4P = (gModeUp == "4P" || gModeUp == "4P2" || gModeUp == "4" ||
                        toUpperAscii(g.variant).rfind("4P", 0) == 0);
    g.principals = gIs4P ? (g.twoPrincipals ? 2 : 4) : 2;
    if (g.variant.empty() || !isValidOctiVariantCode(g.variant)) {
        g.variant = octiVariantCodeFromModeStr(
            g.mode, g.bases, g.superProngs, g.edgeless, g.twoPrincipals);
    } else {
        g.variant = octiVariantCodeFromModeStr(
            g.variant, g.bases, g.superProngs, g.edgeless, g.twoPrincipals);
    }
    if (j.contains("time_control") && j["time_control"].is_string()) {
        g.timeControl = j["time_control"].get<std::string>();
    }
    if (j.contains("players") && j["players"].is_array()) {
        const Json &pl = j["players"];
        for (std::size_t i = 0; i < pl.size(); ++i) {
            if (!pl[i].is_object()) {
                continue;
            }
            ArchivedGamePlayer p;
            p.seat = pl[i].value("seat", static_cast<int>(i) + 1);
            p.handle = pl[i].value("handle", "");
            if (pl[i].contains("player_uuid") &&
                pl[i]["player_uuid"].is_string()) {
                p.playerUuid = pl[i]["player_uuid"].get<std::string>();
            }
            if (pl[i].contains("is_robot") && pl[i]["is_robot"].is_boolean()) {
                p.isRobot = pl[i]["is_robot"].get<bool>();
            }
            if (pl[i].contains("robot_uuid") &&
                pl[i]["robot_uuid"].is_string()) {
                p.robotUuid = pl[i]["robot_uuid"].get<std::string>();
            }
            g.players.push_back(p);
        }
    }
    g.result = j.value("result", "");
    g.winnerSeat = j.value("winner_seat", 0);
    g.termination = j.value("termination", "");
    g.plyCount = j.value("ply_count", 0);
    g.startedAt = j.value("started_at", static_cast<std::int64_t>(0));
    g.endedAt = j.value("ended_at", static_cast<std::int64_t>(0));
    g.rated = j.value("rated", false);
    g.eloPool = j.value("elo_pool", 0);
    g.finalFen = j.value("final_fen", j.value("fen", ""));
    g.octiTranscript = j.value("octi_transcript", "");
    return g;
}

/* Parses a 14-ladder map {"OVERALL": {elo, games, wins, losses, draws}, ...}.
 * Non-object input or malformed ladders are skipped. */
std::map<std::string, LadderRatingStats> parseLadderRatings(const Json &j)
{
    std::map<std::string, LadderRatingStats> out;
    if (!j.is_object()) {
        return out;
    }
    for (Json::const_iterator it = j.begin(); it != j.end(); ++it) {
        if (!it.value().is_object()) {
            continue;
        }
        const Json &r = it.value();
        LadderRatingStats st;
        st.elo = r.value("elo", 1200);
        st.games = r.value("games", 0);
        st.wins = r.value("wins", 0);
        st.losses = r.value("losses", 0);
        st.draws = r.value("draws", 0);
        out[it.key()] = st;
    }
    return out;
}

RatingHistorySummaryInfo parseRatingHistorySummary(const Json &j)
{
    RatingHistorySummaryInfo s;
    if (!j.is_object()) {
        return s;
    }
    s.elo = j.value("elo", 1200);
    s.peakElo = j.value("peak_elo", s.elo);
    s.minElo = j.value("min_elo", s.elo);
    s.games = j.value("games", 0);
    s.wins = j.value("wins", 0);
    s.losses = j.value("losses", 0);
    s.draws = j.value("draws", 0);
    s.winRate = j.value("win_rate", 0.0);
    return s;
}

std::vector<RatingHistoryPointInfo> parseRatingHistoryPoints(const Json &j)
{
    std::vector<RatingHistoryPointInfo> out;
    if (!j.is_array()) {
        return out;
    }
    out.reserve(j.size());
    for (std::size_t i = 0; i < j.size(); ++i) {
        if (!j[i].is_object()) {
            continue;
        }
        RatingHistoryPointInfo p;
        p.gameId = j[i].value("game_id", "");
        p.endedAt = j[i].value("ended_at", static_cast<std::int64_t>(0));
        p.eloAfter = j[i].value("elo_after", 1200);
        p.delta = j[i].value("delta", 0);
        p.eloBefore = j[i].value("elo_before", p.eloAfter - p.delta);
        out.push_back(std::move(p));
    }
    return out;
}

PlayerProfileInfo parsePlayerProfile(const Json &j)
{
    PlayerProfileInfo p;
    if (!j.is_object()) {
        return p;
    }
    p.uuid = j.value("uuid", "");
    p.handle = j.value("handle", "");
    p.displayName = j.value("display_name", "");
    p.avatarUrl = j.value("avatar_url", "");
    p.bio = j.value("bio", "");
    p.location = j.value("location", "");
    p.elo2p = j.value("elo_2p", j.value("elo_2p_3b", 1200));
    p.elo2p3b = j.value("elo_2p_3b", p.elo2p);
    p.elo2p1b = j.value("elo_2p_1b", 1200);
    p.elo4p = j.value("elo_4p", 1200);
    p.elo4p2 = j.value("elo_4p2", 1200);
    p.eloOfk = j.value("elo_ofk", 1200);
    p.gamesPlayed = j.value("games_played", 0);
    p.wins = j.value("wins", 0);
    p.losses = j.value("losses", 0);
    p.draws = j.value("draws", 0);
    p.createdAt = j.value("created_at", static_cast<std::int64_t>(0));
    p.lastSeenAt = j.value("last_seen_at", static_cast<std::int64_t>(0));
    p.isAdmin = j.value("is_admin", false);
    p.isRobot = j.value("is_robot", false);
    p.arenaElo2p3b = j.value("arena_elo_2p_3b", p.isRobot ? p.elo2p3b : 1200);
    p.arenaElo2p1b = j.value("arena_elo_2p_1b", p.isRobot ? p.elo2p1b : 1200);
    p.arenaElo4p2 = j.value("arena_elo_4p2", p.isRobot ? p.elo4p2 : 1200);
    p.arenaEloOfk = j.value("arena_elo_ofk", p.isRobot ? p.eloOfk : 1200);
    p.arenaGamesPlayed = j.value("arena_games_played", p.isRobot ? p.gamesPlayed : 0);
    p.arenaWins = j.value("arena_wins", p.isRobot ? p.wins : 0);
    p.arenaLosses = j.value("arena_losses", p.isRobot ? p.losses : 0);
    p.arenaDraws = j.value("arena_draws", p.isRobot ? p.draws : 0);
    p.eloOverall = j.value("elo_overall", 1200);
    p.gamesOverall = j.value("games_overall", 0);
    p.arenaEloOverall =
        j.value("arena_elo_overall", p.isRobot ? p.eloOverall : 1200);
    p.arenaGamesOverall =
        j.value("arena_games_overall", p.isRobot ? p.gamesOverall : 0);
    if (j.contains("ratings")) {
        p.ratings = parseLadderRatings(j["ratings"]);
    }
    if (j.contains("arena_ratings")) {
        p.arenaRatings = parseLadderRatings(j["arena_ratings"]);
    } else if (p.isRobot) {
        p.arenaRatings = p.ratings;
    }
    if (!j.contains("elo_4p2") && p.ratings.count("4P2") > 0) {
        p.elo4p2 = p.ratings["4P2"].elo;
    }
    if (!j.contains("arena_elo_4p2")) {
        if (p.arenaRatings.count("4P2") > 0) {
            p.arenaElo4p2 = p.arenaRatings["4P2"].elo;
        } else if (p.isRobot) {
            p.arenaElo4p2 = p.elo4p2;
        }
    }
    p.robotUuid = j.value("robot_uuid", "");
    p.description = j.value("description", j.value("robot_description", ""));
    p.ownerUuid = j.value("owner_uuid", "");
    p.ownerHandle = j.value("owner_handle", "");
    p.robotGamesPlayed = j.value("robot_games_played", p.isRobot ? p.gamesPlayed : 0);
    p.robotWins = j.value("robot_wins", p.isRobot ? p.wins : 0);
    p.robotLosses = j.value("robot_losses", p.isRobot ? p.losses : 0);
    p.robotDraws = j.value("robot_draws", p.isRobot ? p.draws : 0);
    if (j.contains("linked_identities")) {
        p.identities = parseLinkedIdentities(j["linked_identities"]);
    }
    if (j.contains("recent_games") && j["recent_games"].is_array()) {
        const Json &rg = j["recent_games"];
        for (std::size_t i = 0; i < rg.size(); ++i) {
            p.recentGames.push_back(parseArchivedGameSummary(rg[i]));
        }
    }
    return p;
}

int parseClampedRuleInt(const Json &j,
                        const Json *cfg,
                        const char *key,
                        int defaultVal,
                        int maxVal)
{
    auto extract = [maxVal](const Json &v) -> int {
        if (v.is_number_unsigned()) {
            const std::uint64_t u = v.get<std::uint64_t>();
            return (u > static_cast<std::uint64_t>(maxVal))
                ? maxVal
                : static_cast<int>(u);
        }
        const std::int64_t s = v.get<std::int64_t>();
        if (s <= 0) {
            return 0;
        }
        if (s >= static_cast<std::int64_t>(maxVal)) {
            return maxVal;
        }
        return static_cast<int>(s);
    };
    if (j.contains(key) && !j[key].is_boolean() &&
        j[key].is_number_integer()) {
        return extract(j[key]);
    }
    if (cfg != nullptr && cfg->contains(key) &&
        !(*cfg)[key].is_boolean() &&
        (*cfg)[key].is_number_integer()) {
        return extract((*cfg)[key]);
    }
    return defaultVal;
}

OctiGameMode parsedModeForRuleDefault(const std::string &modeStr,
                                      const std::string &variantStr)
{
    const std::string um = toUpperAscii(modeStr);
    const std::string uv = toUpperAscii(variantStr);
    if (um == "4P" || um == "4P2" || um == "4" || uv.rfind("4P", 0) == 0) {
        return GAME_MODE_4;
    }
    if (um == "OFK" || uv == "OFK") {
        return GAME_MODE_OFK;
    }
    return GAME_MODE_2;
}

TableSummaryInfo parseTableSummaryJson(const Json &j)
{
    TableSummaryInfo t;
    if (!j.is_object()) {
        return t;
    }
    const Json *cfg =
        (j.contains("config") && j["config"].is_object()) ? &j["config"] : nullptr;
    t.roomId = j.value("room_id", "");
    if (j.contains("mode") && j["mode"].is_string()) {
        t.mode = j["mode"].get<std::string>();
    } else if (cfg != nullptr && cfg->contains("mode") && (*cfg)["mode"].is_string()) {
        t.mode = (*cfg)["mode"].get<std::string>();
    } else {
        t.mode = "2P";
    }
    t.bases = j.value("bases", (cfg != nullptr) ? cfg->value("bases", 3) : 3);
    t.superProngs = j.value("super_prongs",
                            (cfg != nullptr) ? cfg->value("super_prongs", false) : false);
    t.edgeless = j.value("edgeless",
                         (cfg != nullptr) ? cfg->value("edgeless", false) : false);
    t.variant = j.value("variant",
                        (cfg != nullptr) ? cfg->value("variant", std::string("")) : std::string(""));
    t.twoPrincipals = parseTwoPrincipalsFromJson(j, cfg, t.mode, t.variant);
    if (t.variant.empty() || !isValidOctiVariantCode(t.variant)) {
        t.variant = octiVariantCodeFromModeStr(
            t.mode, t.bases, t.superProngs, t.edgeless, t.twoPrincipals);
    } else {
        t.variant = octiVariantCodeFromModeStr(
            t.variant, t.bases, t.superProngs, t.edgeless, t.twoPrincipals);
    }
    const OctiGameMode tModeEarly = parsedModeForRuleDefault(t.mode, t.variant);
    t.principals = (tModeEarly == GAME_MODE_4) ? (t.twoPrincipals ? 2 : 4) : 2;
    if (j.contains("time_control") && j["time_control"].is_object()) {
        const Json &tc = j["time_control"];
        t.timeControlEnabled = tc.value("enabled", false);
        t.initialMs = tc.value("initial_ms", static_cast<std::int64_t>(0));
        t.incrementMs = tc.value("increment_ms", static_cast<std::int64_t>(0));
        t.disconnectGraceMs =
            tc.value("disconnect_grace_ms", static_cast<std::int64_t>(90000));
    }
    t.rated = j.value("rated", true);
    t.allowTakeback = j.value("allow_takeback", false);
    t.observerPolicy = j.value("observer_policy", "OPEN");
    t.phase = j.value("phase", "WAITING_FOR_PLAYERS");
    t.hasPasscode = j.value("has_passcode", false);
    t.allowRobots = j.value("allow_robots", true);
    if (j.contains("host_uuid") && j["host_uuid"].is_string()) {
        t.hostUuid = j["host_uuid"].get<std::string>();
    }
    t.hostHandle = j.value("host_handle", "");
    t.createdAtMs =
        j.value("created_at_ms", static_cast<std::int64_t>(0));
    t.lastMoveAtMs =
        j.value("last_move_at_ms", static_cast<std::int64_t>(0));
    t.idleMs = j.value("idle_ms", static_cast<std::int64_t>(0));
    t.ttlRemainingMs =
        j.value("ttl_remaining_ms", static_cast<std::int64_t>(-1));
    t.seatsTotal = j.value("seats_total", 2);
    t.seatsFilled = j.value("seats_filled", 0);
    if (j.contains("seats") && j["seats"].is_array()) {
        const Json &seatsArr = j["seats"];
        for (std::size_t i = 0; i < seatsArr.size(); ++i) {
            if (!seatsArr[i].is_object()) {
                continue;
            }
            TableSeatInfo si;
            si.seat = seatsArr[i].value("seat", static_cast<int>(i) + 1);
            if (seatsArr[i].contains("player_uuid") &&
                seatsArr[i]["player_uuid"].is_string()) {
                si.playerUuid = seatsArr[i]["player_uuid"].get<std::string>();
            }
            if (seatsArr[i].contains("handle") &&
                seatsArr[i]["handle"].is_string()) {
                si.handle = seatsArr[i]["handle"].get<std::string>();
            }
            si.rating = seatsArr[i].value("rating", 1500);
            si.connected = seatsArr[i].value("connected", false);
            si.isRobot = seatsArr[i].value("is_robot", false);
            si.robotUuid = seatsArr[i].value("robot_uuid", "");
            si.description = seatsArr[i].value(
                "description", seatsArr[i].value("robot_description", ""));
            si.ownerUuid = seatsArr[i].value("owner_uuid", "");
            si.ownerHandle = seatsArr[i].value("owner_handle", "");
            si.avatarUrl = seatsArr[i].value("avatar_url", "");
            int gp = seatsArr[i].value("games_played", 0);
            int w = seatsArr[i].value("wins", 0);
            int l = seatsArr[i].value("losses", 0);
            int d = seatsArr[i].value("draws", 0);
            si.robotGamesPlayed =
                seatsArr[i].value("robot_games_played", si.isRobot ? gp : 0);
            si.robotWins = seatsArr[i].value("robot_wins", si.isRobot ? w : 0);
            si.robotLosses = seatsArr[i].value("robot_losses", si.isRobot ? l : 0);
            si.robotDraws = seatsArr[i].value("robot_draws", si.isRobot ? d : 0);
            t.seats.push_back(si);
        }
    }
    if (j.contains("host_is_robot") && j["host_is_robot"].is_boolean()) {
        t.hostIsRobot = j["host_is_robot"].get<bool>();
    } else if (j.contains("host_detail") && j["host_detail"].is_object() &&
               j["host_detail"].contains("is_robot") &&
               j["host_detail"]["is_robot"].is_boolean()) {
        t.hostIsRobot = j["host_detail"]["is_robot"].get<bool>();
    } else {
        for (std::size_t i = 0; i < t.seats.size(); ++i) {
            const TableSeatInfo &si = t.seats[i];
            if ((!t.hostUuid.empty() &&
                 (si.playerUuid == t.hostUuid || si.robotUuid == t.hostUuid)) ||
                (!t.hostHandle.empty() && si.handle == t.hostHandle)) {
                t.hostIsRobot = si.isRobot;
                break;
            }
        }
    }
    if (j.contains("players") && j["players"].is_array()) {
        for (std::size_t i = 0; i < j["players"].size(); ++i) {
            if (j["players"][i].is_string()) {
                t.players.push_back(j["players"][i].get<std::string>());
            }
        }
    }
    if (j.contains("observer_handles") && j["observer_handles"].is_array()) {
        for (std::size_t i = 0; i < j["observer_handles"].size(); ++i) {
            t.observerHandles.push_back(
                j["observer_handles"][i].is_string()
                    ? j["observer_handles"][i].get<std::string>()
                    : std::string());
        }
    }
    t.observerCount = j.value(
        "observer_count", static_cast<int>(t.observerHandles.size()));
    const OctiGameMode tMode = parsedModeForRuleDefault(t.mode, t.variant);
    t.noProgressDraw = parseClampedRuleInt(
        j, cfg, "no_progress_draw",
        defaultNoProgressDrawLimit(tMode),
        OCTI_MAX_NO_PROGRESS_DRAW_LIMIT);
    t.maxPliesPerGame = parseClampedRuleInt(
        j, cfg, "max_plies_per_game",
        0,
        OCTI_MAX_PLIES_PER_GAME_LIMIT);
    if (j.contains("is_tournament_room") &&
        j["is_tournament_room"].is_boolean()) {
        t.isTournamentRoom = j["is_tournament_room"].get<bool>();
    } else if (cfg != nullptr &&
               cfg->contains("is_tournament_room") &&
               (*cfg)["is_tournament_room"].is_boolean()) {
        t.isTournamentRoom = (*cfg)["is_tournament_room"].get<bool>();
    }
    if (j.contains("is_exhibition_room") &&
        j["is_exhibition_room"].is_boolean()) {
        t.isExhibitionRoom = j["is_exhibition_room"].get<bool>();
    } else if (cfg != nullptr &&
               cfg->contains("is_exhibition_room") &&
               (*cfg)["is_exhibition_room"].is_boolean()) {
        t.isExhibitionRoom = (*cfg)["is_exhibition_room"].get<bool>();
    }
    if (j.contains("tournament_id") &&
        j["tournament_id"].is_number_integer()) {
        t.tournamentId = j["tournament_id"].get<std::int64_t>();
    } else if (cfg != nullptr &&
               cfg->contains("tournament_id") &&
               (*cfg)["tournament_id"].is_number_integer()) {
        t.tournamentId = (*cfg)["tournament_id"].get<std::int64_t>();
    }
    if (j.contains("tournament_slug") && j["tournament_slug"].is_string()) {
        t.tournamentSlug = j["tournament_slug"].get<std::string>();
    } else if (cfg != nullptr &&
               cfg->contains("tournament_slug") &&
               (*cfg)["tournament_slug"].is_string()) {
        t.tournamentSlug = (*cfg)["tournament_slug"].get<std::string>();
    }
    if (j.contains("tournament_title") && j["tournament_title"].is_string()) {
        t.tournamentTitle = j["tournament_title"].get<std::string>();
    } else if (cfg != nullptr &&
               cfg->contains("tournament_title") &&
               (*cfg)["tournament_title"].is_string()) {
        t.tournamentTitle = (*cfg)["tournament_title"].get<std::string>();
    }
    if (j.contains("tournament_round") &&
        j["tournament_round"].is_number_integer()) {
        t.tournamentRound = j["tournament_round"].get<int>();
    } else if (cfg != nullptr &&
               cfg->contains("tournament_round") &&
               (*cfg)["tournament_round"].is_number_integer()) {
        t.tournamentRound = (*cfg)["tournament_round"].get<int>();
    }
    if (j.contains("tournament_match_id") &&
        j["tournament_match_id"].is_string()) {
        t.tournamentMatchId = j["tournament_match_id"].get<std::string>();
    } else if (cfg != nullptr &&
               cfg->contains("tournament_match_id") &&
               (*cfg)["tournament_match_id"].is_string()) {
        t.tournamentMatchId = (*cfg)["tournament_match_id"].get<std::string>();
    }
    return t;
}

ChallengeInfo parseChallengeJson(const Json &raw)
{
    ChallengeInfo c;
    if (!raw.is_object()) {
        return c;
    }
    const Json &j =
        (raw.contains("challenge") && raw["challenge"].is_object())
            ? raw["challenge"]
            : raw;
    const Json *cfg =
        (j.contains("config") && j["config"].is_object()) ? &j["config"] : nullptr;

    c.challengeId = j.value("challenge_id", raw.value("challenge_id", std::string("")));
    c.status = j.value("status", raw.value("status", std::string("")));
    c.challengerUuid = j.value("challenger_uuid", std::string(""));
    c.challengerHandle = j.value("challenger_handle", std::string(""));
    c.challengerIsRobot = j.value("challenger_is_robot", false);
    c.challengerElo = j.value("challenger_elo", 1200);
    c.challengerAvatarUrl = j.value("challenger_avatar_url", std::string(""));
    c.challengerOwnerUuid = j.value("challenger_owner_uuid", std::string(""));
    c.challengerOwnerHandle = j.value("challenger_owner_handle", std::string(""));
    c.targetUuid = j.value("target_uuid", std::string(""));
    c.targetHandle = j.value("target_handle", std::string(""));
    c.targetIsRobot = j.value("target_is_robot", false);
    c.targetElo = j.value("target_elo", 1200);
    c.targetAvatarUrl = j.value("target_avatar_url", std::string(""));

    if (j.contains("mode") && j["mode"].is_string()) {
        c.mode = j["mode"].get<std::string>();
    } else if (cfg != nullptr && cfg->contains("mode") && (*cfg)["mode"].is_string()) {
        c.mode = (*cfg)["mode"].get<std::string>();
    } else {
        c.mode = "2P";
    }
    c.bases = j.value("bases", (cfg != nullptr) ? cfg->value("bases", 3) : 3);
    c.superProngs = j.value("super_prongs",
                            (cfg != nullptr) ? cfg->value("super_prongs", false) : false);
    c.edgeless = j.value("edgeless",
                         (cfg != nullptr) ? cfg->value("edgeless", false) : false);
    c.variant = j.value("variant",
                        (cfg != nullptr) ? cfg->value("variant", std::string("")) : std::string(""));
    c.twoPrincipals = parseTwoPrincipalsFromJson(j, cfg, c.mode, c.variant);
    if (c.variant.empty() || !isValidOctiVariantCode(c.variant)) {
        c.variant = octiVariantCodeFromModeStr(
            c.mode, c.bases, c.superProngs, c.edgeless, c.twoPrincipals);
    } else {
        c.variant = octiVariantCodeFromModeStr(
            c.variant, c.bases, c.superProngs, c.edgeless, c.twoPrincipals);
    }
    c.rated = j.value("rated", (cfg != nullptr) ? cfg->value("rated", true) : true);

    const Json *tc = nullptr;
    if (j.contains("time_control") && j["time_control"].is_object()) {
        tc = &j["time_control"];
    } else if (cfg != nullptr && cfg->contains("time_control") &&
               (*cfg)["time_control"].is_object()) {
        tc = &(*cfg)["time_control"];
    }
    if (tc != nullptr) {
        c.timeControlEnabled = tc->value("enabled", false);
        c.initialMs = tc->value("initial_ms", static_cast<std::int64_t>(0));
        c.incrementMs = tc->value("increment_ms", static_cast<std::int64_t>(0));
        c.disconnectGraceMs =
            tc->value("disconnect_grace_ms", static_cast<std::int64_t>(90000));
    }

    c.createdAtMs = j.value("created_at_ms", static_cast<std::int64_t>(0));
    c.expiresAtMs = j.value("expires_at_ms",
                            raw.value("expires_at_ms", static_cast<std::int64_t>(0)));
    c.expiresInMs = j.value("expires_in_ms",
                            raw.value("expires_in_ms", static_cast<std::int64_t>(0)));
    c.secondsRemaining = j.value("seconds_remaining",
                                 raw.value("seconds_remaining", 0));
    c.rejectReason = j.value("reject_reason",
                             raw.value("reject_reason", std::string("")));
    c.roomId = j.value("room_id", raw.value("room_id", std::string("")));
    return c;
}

GameViewData parseGameViewJson(const Json &j)
{
    GameViewData v;
    if (!j.is_object()) {
        return v;
    }
    const Json *cfg =
        (j.contains("config") && j["config"].is_object()) ? &j["config"] : nullptr;
    v.live = j.value("live", true);
    v.roomId = j.value("room_id", j.value("game_id", ""));
    if (j.contains("mode") && j["mode"].is_string()) {
        v.mode = j["mode"].get<std::string>();
    } else if (cfg != nullptr && cfg->contains("mode") && (*cfg)["mode"].is_string()) {
        v.mode = (*cfg)["mode"].get<std::string>();
    } else {
        v.mode = "2P";
    }
    v.bases = j.value("bases", (cfg != nullptr) ? cfg->value("bases", 3) : 3);
    v.superProngs = j.value("super_prongs",
                            (cfg != nullptr) ? cfg->value("super_prongs", false) : false);
    v.edgeless = j.value("edgeless",
                         (cfg != nullptr) ? cfg->value("edgeless", false) : false);
    v.variant = j.value("variant",
                        (cfg != nullptr) ? cfg->value("variant", std::string("")) : std::string(""));
    v.twoPrincipals = parseTwoPrincipalsFromJson(j, cfg, v.mode, v.variant);
    if (v.variant.empty() || !isValidOctiVariantCode(v.variant)) {
        v.variant = octiVariantCodeFromModeStr(
            v.mode, v.bases, v.superProngs, v.edgeless, v.twoPrincipals);
    } else {
        v.variant = octiVariantCodeFromModeStr(
            v.variant, v.bases, v.superProngs, v.edgeless, v.twoPrincipals);
    }
    const OctiGameMode vModeEarly = parsedModeForRuleDefault(v.mode, v.variant);
    v.principals = (vModeEarly == GAME_MODE_4) ? (v.twoPrincipals ? 2 : 4) : 2;
    if (j.contains("time_control") && j["time_control"].is_object()) {
        const Json &tc = j["time_control"];
        v.timeControlEnabled = tc.value("enabled", false);
        v.initialMs = tc.value("initial_ms", static_cast<std::int64_t>(0));
        v.incrementMs = tc.value("increment_ms", static_cast<std::int64_t>(0));
        v.disconnectGraceMs =
            tc.value("disconnect_grace_ms", static_cast<std::int64_t>(90000));
    }
    v.rated = j.value("rated", true);
    v.allowTakeback = j.value("allow_takeback", false);
    v.observerPolicy = j.value("observer_policy", "OPEN");
    v.phase = j.value("phase", "WAITING_FOR_PLAYERS");
    v.paused = j.value("paused", false);
    v.hasPasscode = j.value("has_passcode", false);
    v.hostUuid = j.value("host_uuid", "");
    v.allowRobots = j.value("allow_robots", true);
    v.viewerSeat = j.value("viewer_seat", 0);
    if (j.contains("seats") && j["seats"].is_array()) {
        const Json &arr = j["seats"];
        for (std::size_t i = 0; i < arr.size(); ++i) {
            if (!arr[i].is_object()) {
                continue;
            }
            GameSeatInfo s;
            s.seat = arr[i].value("seat", static_cast<int>(i) + 1);
            if (arr[i].contains("player_uuid") &&
                arr[i]["player_uuid"].is_string()) {
                s.playerUuid = arr[i]["player_uuid"].get<std::string>();
            }
            s.handle = arr[i].value("handle", "");
            s.rating = arr[i].value("rating", 1200);
            s.connected = arr[i].value("connected", true);
            s.disconnectedForMs = arr[i].value(
                "disconnected_for_ms", static_cast<std::int64_t>(0));
            s.forfeitClaimable = arr[i].value("forfeit_claimable", false);
            s.clockMs =
                arr[i].value("clock_ms", static_cast<std::int64_t>(-1));
            s.eliminated = arr[i].value("eliminated", false);
            s.isRobot = arr[i].value("is_robot", false);
            s.robotUuid = arr[i].value("robot_uuid", "");
            s.description = arr[i].value(
                "description", arr[i].value("robot_description", ""));
            s.ownerUuid = arr[i].value("owner_uuid", "");
            s.ownerHandle = arr[i].value("owner_handle", "");
            s.avatarUrl = arr[i].value("avatar_url", "");
            int gp = arr[i].value("games_played", 0);
            int w = arr[i].value("wins", 0);
            int l = arr[i].value("losses", 0);
            int d = arr[i].value("draws", 0);
            s.robotGamesPlayed =
                arr[i].value("robot_games_played", s.isRobot ? gp : 0);
            s.robotWins = arr[i].value("robot_wins", s.isRobot ? w : 0);
            s.robotLosses = arr[i].value("robot_losses", s.isRobot ? l : 0);
            s.robotDraws = arr[i].value("robot_draws", s.isRobot ? d : 0);
            v.seats.push_back(s);
        }
    }
    if (j.contains("observers") && j["observers"].is_array()) {
        for (std::size_t i = 0; i < j["observers"].size(); ++i) {
            v.observers.push_back(
                j["observers"][i].is_string()
                    ? j["observers"][i].get<std::string>()
                    : std::string());
        }
    }
    if (j.contains("observer_handles") && j["observer_handles"].is_array()) {
        for (std::size_t i = 0; i < j["observer_handles"].size(); ++i) {
            v.observerHandles.push_back(
                j["observer_handles"][i].is_string()
                    ? j["observer_handles"][i].get<std::string>()
                    : std::string());
        }
    }
    v.observerCount = j.value(
        "observer_count",
        static_cast<int>(std::max(v.observers.size(), v.observerHandles.size())));
    v.fen = j.value("fen", "");
    v.turnSeat = j.value("turn_seat", 0);
    deriveBoardTurnFields(
        j, v.fen, v.twoPrincipals, v.turnSeat, v.boardTurn, v.boardTurnSeat);
    v.plyCount = j.value("ply_count", 0);
    v.noProgressPlies = j.value("no_progress_plies", 0);
    if (j.contains("moves") && j["moves"].is_array()) {
        for (std::size_t i = 0; i < j["moves"].size(); ++i) {
            if (j["moves"][i].is_string()) {
                v.moves.push_back(j["moves"][i].get<std::string>());
            }
        }
    }
    v.result = j.value("result", "");
    v.termination = j.value("termination", "");
    v.winnerSeat = j.value("winner_seat", 0);
    if (j.contains("proposals") && j["proposals"].is_array()) {
        const Json &pr = j["proposals"];
        for (std::size_t i = 0; i < pr.size(); ++i) {
            if (!pr[i].is_object()) {
                continue;
            }
            GameProposalInfo p;
            p.type = pr[i].value("type", "");
            p.proposerUuid = pr[i].value("proposer_uuid", "");
            if (pr[i].contains("accepted_by") &&
                pr[i]["accepted_by"].is_array()) {
                for (std::size_t k = 0; k < pr[i]["accepted_by"].size(); ++k) {
                    if (pr[i]["accepted_by"][k].is_string()) {
                        p.acceptedBy.push_back(
                            pr[i]["accepted_by"][k].get<std::string>());
                    }
                }
            }
            if (pr[i].contains("awaiting") && pr[i]["awaiting"].is_array()) {
                for (std::size_t k = 0; k < pr[i]["awaiting"].size(); ++k) {
                    if (pr[i]["awaiting"][k].is_string()) {
                        p.awaiting.push_back(
                            pr[i]["awaiting"][k].get<std::string>());
                    }
                }
            }
            p.expiresAtMs = pr[i].value(
                "expires_at_ms", static_cast<std::int64_t>(0));
            v.proposals.push_back(p);
        }
    }
    v.seq = j.value("seq", static_cast<std::int64_t>(0));
    v.archived = j.value("archived", false);
    v.rematchRoomId = j.value("rematch_room_id", "");
    v.createdAtMs = j.value("created_at_ms", static_cast<std::int64_t>(0));
    v.lastMoveAtMs =
        j.value("last_move_at_ms", static_cast<std::int64_t>(0));
    v.idleMs = j.value("idle_ms", static_cast<std::int64_t>(0));
    v.ttlRemainingMs =
        j.value("ttl_remaining_ms", static_cast<std::int64_t>(-1));
    const OctiGameMode vMode = parsedModeForRuleDefault(v.mode, v.variant);
    v.noProgressDraw = parseClampedRuleInt(
        j, cfg, "no_progress_draw",
        defaultNoProgressDrawLimit(vMode),
        OCTI_MAX_NO_PROGRESS_DRAW_LIMIT);
    v.maxPliesPerGame = parseClampedRuleInt(
        j, cfg, "max_plies_per_game",
        0,
        OCTI_MAX_PLIES_PER_GAME_LIMIT);
    if (j.contains("is_tournament_room") &&
        j["is_tournament_room"].is_boolean()) {
        v.isTournamentRoom = j["is_tournament_room"].get<bool>();
    } else if (cfg != nullptr &&
               cfg->contains("is_tournament_room") &&
               (*cfg)["is_tournament_room"].is_boolean()) {
        v.isTournamentRoom = (*cfg)["is_tournament_room"].get<bool>();
    }
    if (j.contains("is_exhibition_room") &&
        j["is_exhibition_room"].is_boolean()) {
        v.isExhibitionRoom = j["is_exhibition_room"].get<bool>();
    } else if (cfg != nullptr &&
               cfg->contains("is_exhibition_room") &&
               (*cfg)["is_exhibition_room"].is_boolean()) {
        v.isExhibitionRoom = (*cfg)["is_exhibition_room"].get<bool>();
    }
    if (j.contains("tournament_id") &&
        j["tournament_id"].is_number_integer()) {
        v.tournamentId = j["tournament_id"].get<std::int64_t>();
    } else if (cfg != nullptr &&
               cfg->contains("tournament_id") &&
               (*cfg)["tournament_id"].is_number_integer()) {
        v.tournamentId = (*cfg)["tournament_id"].get<std::int64_t>();
    }
    if (j.contains("tournament_slug") && j["tournament_slug"].is_string()) {
        v.tournamentSlug = j["tournament_slug"].get<std::string>();
    } else if (cfg != nullptr &&
               cfg->contains("tournament_slug") &&
               (*cfg)["tournament_slug"].is_string()) {
        v.tournamentSlug = (*cfg)["tournament_slug"].get<std::string>();
    }
    if (j.contains("tournament_title") && j["tournament_title"].is_string()) {
        v.tournamentTitle = j["tournament_title"].get<std::string>();
    } else if (cfg != nullptr &&
               cfg->contains("tournament_title") &&
               (*cfg)["tournament_title"].is_string()) {
        v.tournamentTitle = (*cfg)["tournament_title"].get<std::string>();
    }
    if (j.contains("tournament_round") &&
        j["tournament_round"].is_number_integer()) {
        v.tournamentRound = j["tournament_round"].get<int>();
    } else if (cfg != nullptr &&
               cfg->contains("tournament_round") &&
               (*cfg)["tournament_round"].is_number_integer()) {
        v.tournamentRound = (*cfg)["tournament_round"].get<int>();
    }
    if (j.contains("tournament_match_id") &&
        j["tournament_match_id"].is_string()) {
        v.tournamentMatchId = j["tournament_match_id"].get<std::string>();
    } else if (cfg != nullptr &&
               cfg->contains("tournament_match_id") &&
               (*cfg)["tournament_match_id"].is_string()) {
        v.tournamentMatchId = (*cfg)["tournament_match_id"].get<std::string>();
    }
    std::int64_t rawTurnElapsedMs = 0;
    if (j.contains("turn_elapsed_ms") &&
        j["turn_elapsed_ms"].is_number_integer()) {
        rawTurnElapsedMs = j["turn_elapsed_ms"].get<std::int64_t>();
    } else if (cfg != nullptr &&
               cfg->contains("turn_elapsed_ms") &&
               (*cfg)["turn_elapsed_ms"].is_number_integer()) {
        rawTurnElapsedMs = (*cfg)["turn_elapsed_ms"].get<std::int64_t>();
    }
    v.turnElapsedMs = std::max<std::int64_t>(0, rawTurnElapsedMs);

    if (j.contains("admin_paused") && j["admin_paused"].is_boolean()) {
        v.adminPaused = j["admin_paused"].get<bool>();
    } else if (cfg != nullptr &&
               cfg->contains("admin_paused") &&
               (*cfg)["admin_paused"].is_boolean()) {
        v.adminPaused = (*cfg)["admin_paused"].get<bool>();
    }

    std::int64_t rawPauseRemMs = 0;
    if (j.contains("pause_remaining_ms") &&
        j["pause_remaining_ms"].is_number_integer()) {
        rawPauseRemMs = j["pause_remaining_ms"].get<std::int64_t>();
    } else if (cfg != nullptr &&
               cfg->contains("pause_remaining_ms") &&
               (*cfg)["pause_remaining_ms"].is_number_integer()) {
        rawPauseRemMs = (*cfg)["pause_remaining_ms"].get<std::int64_t>();
    }
    v.pauseRemainingMs = std::max<std::int64_t>(0, rawPauseRemMs);

    int rawPausesUsed = 0;
    if (j.contains("pauses_used") && j["pauses_used"].is_number_integer()) {
        rawPausesUsed = j["pauses_used"].get<int>();
    } else if (cfg != nullptr &&
               cfg->contains("pauses_used") &&
               (*cfg)["pauses_used"].is_number_integer()) {
        rawPausesUsed = (*cfg)["pauses_used"].get<int>();
    }
    v.pausesUsed = std::max(0, rawPausesUsed);

    int rawMaxPauses = 0;
    if (j.contains("max_pauses_per_match") &&
        j["max_pauses_per_match"].is_number_integer()) {
        rawMaxPauses = j["max_pauses_per_match"].get<int>();
    } else if (cfg != nullptr &&
               cfg->contains("max_pauses_per_match") &&
               (*cfg)["max_pauses_per_match"].is_number_integer()) {
        rawMaxPauses = (*cfg)["max_pauses_per_match"].get<int>();
    }
    v.maxPausesPerMatch = std::max(0, rawMaxPauses);

    if (j.contains("allow_mutual_pause") &&
        j["allow_mutual_pause"].is_boolean()) {
        v.allowMutualPause = j["allow_mutual_pause"].get<bool>();
    } else if (cfg != nullptr &&
               cfg->contains("allow_mutual_pause") &&
               (*cfg)["allow_mutual_pause"].is_boolean()) {
        v.allowMutualPause = (*cfg)["allow_mutual_pause"].get<bool>();
    }

    if (j.contains("disable_disconnect_forfeit") &&
        j["disable_disconnect_forfeit"].is_boolean()) {
        v.disableDisconnectForfeit =
            j["disable_disconnect_forfeit"].get<bool>();
    } else if (cfg != nullptr &&
               cfg->contains("disable_disconnect_forfeit") &&
               (*cfg)["disable_disconnect_forfeit"].is_boolean()) {
        v.disableDisconnectForfeit =
            (*cfg)["disable_disconnect_forfeit"].get<bool>();
    } else {
        v.disableDisconnectForfeit =
            ((v.isTournamentRoom || v.isExhibitionRoom) &&
             v.disconnectGraceMs == 0);
    }
    return v;
}

GameEventData parseGameEventJson(const Json &j)
{
    GameEventData e;
    if (!j.is_object()) {
        return e;
    }
    e.seq = j.value("seq", static_cast<std::int64_t>(0));
    e.type = j.value("type", "");
    e.atMs = j.value("at_ms", j.value("created_at_ms", static_cast<std::int64_t>(0)));
    e.mode = j.value("mode", "");
    e.variant = j.value("variant", "");
    e.twoPrincipals = parseTwoPrincipalsFromJson(j, nullptr, e.mode, e.variant);
    const OctiGameMode eMode = parsedModeForRuleDefault(e.mode, e.variant);
    e.principals = (eMode == GAME_MODE_4) ? (e.twoPrincipals ? 2 : 4) : 2;
    e.playerUuid = j.value("player_uuid", "");
    e.handle = j.value("handle", "");
    e.targetUuid = j.value("target_uuid", "");
    e.targetHandle = j.value("target_handle", "");
    e.seat = j.value("seat", 0);
    e.turnSeat = j.value("turn_seat", 0);
    deriveBoardTurnFields(
        j, j.value("fen", ""), e.twoPrincipals, e.turnSeat,
        e.boardTurn, e.boardTurnSeat);
    e.ply = j.value("ply", 0);
    e.move = j.value("move", "");
    e.clockMs = j.value("clock_ms", static_cast<std::int64_t>(-1));
    e.elapsedMs = j.value("elapsed_ms", static_cast<std::int64_t>(0));
    e.scope = j.value("scope", "");
    e.text = j.value("text", "");
    e.detail = j.value("detail", "");
    e.proposal = j.value("proposal", "");
    e.note = j.value("note", "");
    e.reason = j.value("reason", "");
    e.observerPolicy = j.value("observer_policy", "");
    e.muteChat = j.value("mute_chat", false);
    e.roomId = j.value("room_id", "");
    e.result = j.value("result", "");
    e.termination = j.value("termination", "");
    e.winnerSeat = j.value("winner_seat", 0);
    e.isRobot = j.value("is_robot", false);
    e.robotUuid = j.value("robot_uuid", "");
    e.robotDescription = j.value("robot_description", j.value("description", ""));
    e.ownerUuid = j.value("owner_uuid", "");
    e.ownerHandle = j.value("owner_handle", "");
    e.avatarUrl = j.value("avatar_url", "");
    const Json *cfg =
        (j.contains("config") && j["config"].is_object()) ? &j["config"] : nullptr;
    if (j.contains("is_tournament_room") &&
        j["is_tournament_room"].is_boolean()) {
        e.isTournamentRoom = j["is_tournament_room"].get<bool>();
    } else if (cfg != nullptr &&
               cfg->contains("is_tournament_room") &&
               (*cfg)["is_tournament_room"].is_boolean()) {
        e.isTournamentRoom = (*cfg)["is_tournament_room"].get<bool>();
    }
    if (j.contains("is_exhibition_room") &&
        j["is_exhibition_room"].is_boolean()) {
        e.isExhibitionRoom = j["is_exhibition_room"].get<bool>();
    } else if (cfg != nullptr &&
               cfg->contains("is_exhibition_room") &&
               (*cfg)["is_exhibition_room"].is_boolean()) {
        e.isExhibitionRoom = (*cfg)["is_exhibition_room"].get<bool>();
    }
    return e;
}

ServerArenaPolicySnapshot parseServerArenaPolicyJson(const Json &j)
{
    ServerArenaPolicySnapshot p;
    if (!j.is_object() || !j.contains("arena_policy") ||
        !j["arena_policy"].is_object()) {
        return p;
    }
    const Json &ap = j["arena_policy"];
    p.presentOnServer = true;
    p.robotMaxPlies2p3b = jsonIntField(
        ap, "robot_max_plies_2p_3b", OCTI_ROBOT_MAX_PLIES_2P_3B);
    p.robotMaxPlies2p1b = jsonIntField(
        ap, "robot_max_plies_2p_1b", OCTI_ROBOT_MAX_PLIES_2P_1B);
    p.robotMaxPlies4p = jsonIntField(
        ap, "robot_max_plies_4p", OCTI_ROBOT_MAX_PLIES_4P);
    p.robotMaxPliesOfk = jsonIntField(
        ap, "robot_max_plies_ofk", OCTI_ROBOT_MAX_PLIES_OFK);
    p.noProgressDrawPlies2p = jsonIntField(
        ap, "no_progress_draw_plies_2p", OCTI_NO_PROGRESS_DRAW_PLIES_2P);
    p.noProgressDrawPlies4p = jsonIntField(
        ap, "no_progress_draw_plies_4p", OCTI_NO_PROGRESS_DRAW_PLIES_4P);
    p.minRatedResignPliesCasual = jsonIntField(
        ap, "min_rated_resign_plies_casual",
        OCTI_MIN_RATED_RESIGN_PLIES_CASUAL);
    p.minRatedResignPliesTournament2Seat = jsonIntField(
        ap, "min_rated_resign_plies_tournament_2seat",
        OCTI_MIN_RATED_RESIGN_PLIES_TOURNAMENT_2SEAT);
    p.arenaRatedPairCap24h = jsonIntField(
        ap, "arena_rated_pair_cap_24h", OCTI_ARENA_RATED_PAIR_CAP_24H);
    p.arenaRatedQuartetCap24h = jsonIntField(
        ap, "arena_rated_quartet_cap_24h", OCTI_ARENA_RATED_QUARTET_CAP_24H);
    return p;
}

HeadToHeadSeatBreakdown parseHeadToHeadSeatBreakdownJson(const Json &j)
{
    HeadToHeadSeatBreakdown b;
    if (!j.is_object()) {
        return b;
    }
    b.wins = jsonIntField(j, "wins", 0);
    b.losses = jsonIntField(j, "losses", 0);
    b.draws = jsonIntField(j, "draws", 0);
    b.games = jsonIntField(j, "games", b.wins + b.losses + b.draws);
    return b;
}

HeadToHeadRecordStats parseHeadToHeadRecordStatsJson(
    const Json &j,
    const std::string &fallbackVariant = "")
{
    HeadToHeadRecordStats st;
    st.variant = fallbackVariant;
    if (!j.is_object()) {
        return st;
    }
    st.variant = jsonStringField(j, "variant", fallbackVariant);
    st.wins = jsonIntField(j, "wins", 0);
    st.losses = jsonIntField(j, "losses", 0);
    st.draws = jsonIntField(j, "draws", 0);
    st.games = jsonIntField(j, "games", st.wins + st.losses + st.draws);
    const double defaultWinRate =
        (st.games > 0) ? (static_cast<double>(st.wins) / st.games) : 0.0;
    const double defaultDrawRate =
        (st.games > 0) ? (static_cast<double>(st.draws) / st.games) : 0.0;
    st.winRate = jsonDoubleField(j, "win_rate", defaultWinRate);
    st.drawRate = jsonDoubleField(j, "draw_rate", defaultDrawRate);
    st.avgPlies = jsonDoubleField(j, "avg_plies", 0.0);
    if (j.contains("as_seat1") && j["as_seat1"].is_object()) {
        st.asSeat1 = parseHeadToHeadSeatBreakdownJson(j["as_seat1"]);
    }
    if (j.contains("as_seat2") && j["as_seat2"].is_object()) {
        st.asSeat2 = parseHeadToHeadSeatBreakdownJson(j["as_seat2"]);
    }
    return st;
}

HeadToHeadData parseHeadToHeadDataJson(const Json &j)
{
    HeadToHeadData out;
    if (!j.is_object()) {
        return out;
    }
    if (j.contains("actor") && j["actor"].is_object()) {
        const Json &a = j["actor"];
        out.actor.uuid = jsonStringField(a, "uuid", "");
        out.actor.handle = jsonStringField(a, "handle", "");
        out.actor.isRobot = jsonBoolField(a, "is_robot", false);
    }
    if (j.contains("opponent") && j["opponent"].is_object()) {
        const Json &o = j["opponent"];
        out.opponent.uuid = jsonStringField(o, "uuid", "");
        out.opponent.handle = jsonStringField(o, "handle", "");
        out.opponent.isRobot = jsonBoolField(o, "is_robot", false);
    }
    out.variant = jsonStringField(j, "variant", "");
    out.eloPool = jsonIntField(j, "elo_pool", 0);
    if (j.contains("overall") && j["overall"].is_object()) {
        out.overall = parseHeadToHeadRecordStatsJson(j["overall"], "OVERALL");
    }
    if (j.contains("by_variant") && j["by_variant"].is_object()) {
        const Json &bv = j["by_variant"];
        for (Json::const_iterator it = bv.begin(); it != bv.end(); ++it) {
            if (it.value().is_object()) {
                out.byVariant[it.key()] =
                    parseHeadToHeadRecordStatsJson(it.value(), it.key());
            }
        }
    }
    if (j.contains("requested_variant") && j["requested_variant"].is_object()) {
        out.requestedVariant = parseHeadToHeadRecordStatsJson(
            j["requested_variant"], out.variant);
    }
    if (j.contains("recent_games") && j["recent_games"].is_array()) {
        const Json &rg = j["recent_games"];
        out.recentGames.reserve(rg.size());
        for (std::size_t i = 0; i < rg.size(); ++i) {
            if (!rg[i].is_object()) {
                continue;
            }
            HeadToHeadRecentGame g;
            g.gameId = jsonStringField(rg[i], "game_id", "");
            g.variant = jsonStringField(rg[i], "variant", "");
            g.actorSeat = jsonIntField(rg[i], "actor_seat", 0);
            g.outcome = jsonStringField(rg[i], "outcome", "");
            g.result = jsonStringField(rg[i], "result", "");
            g.plyCount = jsonIntField(rg[i], "ply_count", 0);
            g.termination = jsonStringField(rg[i], "termination", "");
            g.endedAt = jsonInt64Field(rg[i], "ended_at", 0);
            g.rated = jsonBoolField(rg[i], "rated", false);
            out.recentGames.push_back(std::move(g));
        }
    }
    if (j.contains("recent_streak")) {
        if (!j["recent_streak"].is_boolean() &&
            j["recent_streak"].is_number_integer()) {
            out.recentStreak = j["recent_streak"].get<int>();
            if (out.recentStreak > 0) {
                out.recentStreakLabel = "W" + std::to_string(out.recentStreak);
            } else if (out.recentStreak < 0) {
                out.recentStreakLabel =
                    "L" + std::to_string(-out.recentStreak);
            }
        } else if (j["recent_streak"].is_string()) {
            out.recentStreakLabel = j["recent_streak"].get<std::string>();
            if (!out.recentStreakLabel.empty()) {
                const char c0 = out.recentStreakLabel[0];
                if ((c0 == 'W' || c0 == 'w') &&
                    out.recentStreakLabel.size() > 1) {
                    char *endPtr = nullptr;
                    long n = std::strtol(
                        out.recentStreakLabel.c_str() + 1, &endPtr, 10);
                    if (endPtr != out.recentStreakLabel.c_str() + 1 && n > 0) {
                        out.recentStreak = static_cast<int>(n);
                    }
                } else if ((c0 == 'L' || c0 == 'l') &&
                           out.recentStreakLabel.size() > 1) {
                    char *endPtr = nullptr;
                    long n = std::strtol(
                        out.recentStreakLabel.c_str() + 1, &endPtr, 10);
                    if (endPtr != out.recentStreakLabel.c_str() + 1 && n > 0) {
                        out.recentStreak = -static_cast<int>(n);
                    }
                } else if (c0 == '+' || c0 == '-' ||
                           (c0 >= '0' && c0 <= '9')) {
                    char *endPtr = nullptr;
                    long n = std::strtol(
                        out.recentStreakLabel.c_str(), &endPtr, 10);
                    if (endPtr != out.recentStreakLabel.c_str()) {
                        out.recentStreak = static_cast<int>(n);
                    }
                }
            }
        }
    }
    out.eloSelf = jsonIntField(j, "elo_self", 1200);
    out.eloOpp = jsonIntField(j, "elo_opp", 1200);
    out.eloDiff = jsonIntField(j, "elo_diff", out.eloSelf - out.eloOpp);
    out.recentRatedPairGames24h =
        jsonIntField(j, "recent_rated_pair_games_24h", 0);
    out.pairCap =
        jsonIntField(j, "pair_cap", OCTI_ARENA_RATED_PAIR_CAP_24H);
    return out;
}

RobotSelfData parseRobotSelfDataJson(const Json &j)
{
    RobotSelfData d;
    if (!j.is_object()) {
        return d;
    }
    d.robotId = jsonInt64Field(j, "robot_id", 0);
    d.robotUuid = jsonStringField(j, "robot_uuid", jsonStringField(j, "uuid", ""));
    d.robotName = jsonStringField(
        j, "robot_name", jsonStringField(j, "handle", ""));
    d.handle = jsonStringField(j, "handle", d.robotName);
    d.description = jsonStringField(
        j, "description", jsonStringField(j, "robot_description", ""));
    d.avatarUrl = jsonStringField(j, "avatar_url", "");
    d.ownerUuid = jsonStringField(j, "owner_uuid", "");
    d.ownerHandle = jsonStringField(j, "owner_handle", "");
    d.resourceGroup = jsonStringField(j, "resource_group", "");
    d.supportedVariants = parseSupportedVariantsField(j, "supported_variants");
    d.engineVersion = jsonStringField(j, "engine_version", "");
    d.activeRoomId = jsonStringField(j, "active_room_id", "");
    d.inGame = jsonBoolField(j, "in_game", !d.activeRoomId.empty());
    d.roomChatMuted = jsonBoolField(
        j, "room_chat_muted", jsonBoolField(j, "muted", false));
    d.muted = jsonBoolField(j, "muted", d.roomChatMuted);
    d.ownerForumMuted = jsonBoolField(j, "owner_forum_muted", false);
    d.banned = jsonBoolField(j, "banned", false);
    d.pairCap = jsonIntField(j, "pair_cap", OCTI_ARENA_RATED_PAIR_CAP_24H);
    if (j.contains("ratings")) {
        d.ratings = parseLadderRatings(j["ratings"]);
    }
    if (j.contains("arena_ratings")) {
        d.arenaRatings = parseLadderRatings(j["arena_ratings"]);
    } else {
        d.arenaRatings = d.ratings;
    }
    d.eloOverall = jsonIntField(
        j, "elo_overall", ladderStatsFor(d.ratings, "OVERALL").elo);
    d.arenaEloOverall = jsonIntField(
        j, "arena_elo_overall", d.eloOverall);
    d.gamesOverall = jsonIntField(
        j, "games_overall", ladderStatsFor(d.ratings, "OVERALL").games);
    d.elo2p3b = jsonIntField(
        j, "elo_2p_3b", ladderStatsFor(d.ratings, "2P_3B").elo);
    d.elo2p1b = jsonIntField(
        j, "elo_2p_1b", ladderStatsFor(d.ratings, "2P_1B").elo);
    d.elo4p = jsonIntField(
        j, "elo_4p", ladderStatsFor(d.ratings, "4P").elo);
    d.elo4p2 = jsonIntField(
        j, "elo_4p2", ladderStatsFor(d.ratings, "4P2").elo);
    d.eloOfk = jsonIntField(
        j, "elo_ofk", ladderStatsFor(d.ratings, "OFK").elo);
    d.gamesPlayed = jsonIntField(
        j, "games_played", jsonIntField(j, "robot_games_played", 0));
    d.wins = jsonIntField(j, "wins", jsonIntField(j, "robot_wins", 0));
    d.losses = jsonIntField(j, "losses", jsonIntField(j, "robot_losses", 0));
    d.draws = jsonIntField(j, "draws", jsonIntField(j, "robot_draws", 0));
    return d;
}

TournamentSummaryInfo parseTournamentSummaryJson(const Json &j)
{
    TournamentSummaryInfo t;
    if (!j.is_object()) {
        return t;
    }
    t.tournamentId = jsonInt64Field(j, "tournament_id", 0);
    t.slug = jsonStringField(j, "slug", "");
    t.title = jsonStringField(j, "title", "");
    t.description = jsonStringField(j, "description", "");
    t.announcementText = jsonStringField(j, "announcement_text", "");
    t.rulesNotes = jsonStringField(j, "rules_notes", "");
    t.templateId = jsonStringField(j, "template_id", "");
    t.crestPreset = jsonStringField(j, "crest_preset", "");
    t.accentColor = jsonStringField(j, "accent_color", "");
    t.schoolName = jsonStringField(j, "school_name", "");
    t.schoolUrl = jsonStringField(j, "school_url", "");
    t.infoUrl = jsonStringField(j, "info_url", "");
    if (j.contains("extra_links") && j["extra_links"].is_array()) {
        const Json &links = j["extra_links"];
        for (std::size_t i = 0; i < links.size(); ++i) {
            if (!links[i].is_object()) {
                continue;
            }
            TournamentExtraLinkInfo lk;
            lk.label = jsonStringField(links[i], "label", "");
            lk.url = jsonStringField(links[i], "url", "");
            t.extraLinks.push_back(std::move(lk));
        }
    }
    t.status = jsonStringField(j, "status", "");
    t.visibility = jsonStringField(j, "visibility", "");
    t.format = jsonStringField(j, "format", "");
    t.variantCode = jsonStringField(j, "variant_code", "");
    t.initialMs = jsonInt64Field(j, "initial_ms", 0);
    t.incrementMs = jsonInt64Field(j, "increment_ms", 0);
    t.disconnectGraceMs = jsonInt64Field(j, "disconnect_grace_ms", 0);
    t.rated = jsonBoolField(j, "rated", true);
    t.minPlayers = jsonIntField(j, "min_players", 0);
    t.maxPlayers = jsonIntField(j, "max_players", 0);
    t.participantCount = jsonIntField(j, "participant_count", 0);
    t.numRounds = jsonIntField(j, "num_rounds", 0);
    t.maxConcurrentMatches = jsonIntField(j, "max_concurrent_matches", 0);
    t.thirdPlacePlayoff = jsonBoolField(j, "third_place_playoff", false);
    t.knockoutBestOf = jsonIntField(j, "knockout_best_of", 1);
    t.seedingMode = jsonStringField(j, "seeding_mode", "");
    t.pacingMode = jsonStringField(j, "pacing_mode", "");
    t.autoAdvanceDelaySec = jsonIntField(j, "auto_advance_delay_sec", 0);
    t.autoAdvancePaused = jsonBoolField(j, "auto_advance_paused", false);
    t.checkinWindowSec = jsonIntField(j, "checkin_window_sec", 0);
    t.roundDeadlineSec = jsonIntField(j, "round_deadline_sec", 0);
    t.roundDeadlineAction = jsonStringField(j, "round_deadline_action", "");
    t.joinTimeoutSec = jsonIntField(j, "join_timeout_sec", 0);
    t.firstMoveTimeoutSec = jsonIntField(j, "first_move_timeout_sec", 0);
    t.autoDropAfterNoShows = jsonIntField(j, "auto_drop_after_no_shows", 0);
    t.observerPolicy = jsonStringField(j, "observer_policy", "");
    t.participantMode = jsonStringField(j, "participant_mode", "");
    t.authMode = jsonStringField(j, "auth_mode", "");
    t.registrationMode = jsonStringField(j, "registration_mode", "");
    t.hasJoinCode = jsonBoolField(j, "has_join_code", false);
    t.joinCode = jsonStringField(j, "join_code", "");
    t.requireApproval = jsonBoolField(j, "require_approval", false);
    t.registrationOpensAt = jsonInt64Field(j, "registration_opens_at", 0);
    t.registrationClosesAt = jsonInt64Field(j, "registration_closes_at", 0);
    t.scheduledStartAt = jsonInt64Field(j, "scheduled_start_at", 0);
    t.startedAt = jsonInt64Field(j, "started_at", 0);
    t.endedAt = jsonInt64Field(j, "ended_at", 0);
    t.expiresAt = jsonInt64Field(j, "expires_at", 0);
    t.currentRound = jsonIntField(j, "current_round", 0);
    t.championActorId = jsonInt64Field(j, "champion_actor_id", 0);
    t.runnerUpActorId = jsonInt64Field(j, "runner_up_actor_id", 0);
    t.thirdPlaceActorId = jsonInt64Field(j, "third_place_actor_id", 0);
    t.roundIntervalSec = jsonIntField(j, "round_interval_sec", 0);
    if (j.contains("round_schedule") && j["round_schedule"].is_array()) {
        const Json &rs = j["round_schedule"];
        for (std::size_t i = 0; i < rs.size(); ++i) {
            if (!rs[i].is_boolean() && rs[i].is_number_integer()) {
                t.roundSchedule.push_back(rs[i].get<std::int64_t>());
            }
        }
    }
    t.autoStartOnSchedule = jsonBoolField(j, "auto_start_on_schedule", false);
    t.nextRoundStartsAt = jsonInt64Field(j, "next_round_starts_at", 0);
    t.perRoundCheckin = jsonBoolField(j, "per_round_checkin", false);
    t.missedCheckinPolicy = jsonStringField(j, "missed_checkin_policy", "");
    t.allowSelfReentry = jsonBoolField(j, "allow_self_reentry", false);
    t.lateEntryCutoffRound = jsonIntField(j, "late_entry_cutoff_round", 0);
    t.maxHalfPointByes = jsonIntField(j, "max_half_point_byes", 0);
    t.halfByeCutoffRound = jsonIntField(j, "half_bye_cutoff_round", 0);
    t.allowMutualPause = jsonBoolField(j, "allow_mutual_pause", false);
    t.maxPauseSec = jsonIntField(j, "max_pause_sec", 0);
    t.maxPausesPerMatch = jsonIntField(j, "max_pauses_per_match", 0);
    t.maxQueueBreakSec = jsonIntField(j, "max_queue_break_sec", 0);
    t.maxHostDeferralSec = jsonIntField(j, "max_host_deferral_sec", 0);
    t.createdAt = jsonInt64Field(j, "created_at", 0);
    t.updatedAt = jsonInt64Field(j, "updated_at", 0);
    t.hasLogo = jsonBoolField(j, "has_logo", false);
    t.hasBanner = jsonBoolField(j, "has_banner", false);
    t.logoUrl = jsonStringField(j, "logo_url", "");
    t.bannerUrl = jsonStringField(j, "banner_url", "");
    return t;
}

TournamentOrganizerInfo parseTournamentOrganizerJson(const Json &j)
{
    TournamentOrganizerInfo o;
    if (!j.is_object()) {
        return o;
    }
    o.playerId = jsonInt64Field(j, "player_id", 0);
    o.playerUuid = jsonStringField(j, "player_uuid", "");
    o.handle = jsonStringField(j, "handle", "");
    o.displayName = jsonStringField(j, "display_name", "");
    o.avatarUrl = jsonStringField(j, "avatar_url", "");
    o.assignedAt = jsonInt64Field(j, "assigned_at", 0);
    return o;
}

TournamentParticipantInfo parseTournamentParticipantJson(const Json &j)
{
    TournamentParticipantInfo p;
    if (!j.is_object()) {
        return p;
    }
    p.actorId = jsonInt64Field(j, "actor_id", 0);
    p.actorType = jsonStringField(j, "actor_type", "");
    p.status = jsonStringField(j, "status", "");
    p.seed = jsonIntField(j, "seed", 0);
    p.projectedSeed = jsonIntField(j, "projected_seed", 0);
    p.pointsX2 = jsonIntField(j, "points_x2", 0);
    p.score = jsonDoubleField(
        j, "score", static_cast<double>(p.pointsX2) * 0.5);
    p.wins = jsonIntField(j, "wins", 0);
    p.draws = jsonIntField(j, "draws", 0);
    p.losses = jsonIntField(j, "losses", 0);
    p.byes = jsonIntField(j, "byes", 0);
    p.nextRoundBye = jsonBoolField(j, "next_round_bye", false);
    p.seat1Count = jsonIntField(j, "seat1_count", 0);
    p.seat2Count = jsonIntField(j, "seat2_count", 0);
    p.lastSeat = jsonIntField(j, "last_seat", 0);
    p.seatStreak = jsonIntField(j, "seat_streak", 0);
    p.consecutiveNoShows = jsonIntField(j, "consecutive_no_shows", 0);
    p.buchholzCut1X2 = jsonIntField(j, "buchholz_cut1_x2", 0);
    p.buchholzX2 = jsonIntField(j, "buchholz_x2", 0);
    p.sonnebornBergerX2 = jsonIntField(j, "sonneborn_berger_x2", 0);
    p.finalRank = jsonIntField(j, "final_rank", 0);
    p.roundCheckedInFor = jsonIntField(j, "round_checked_in_for", 0);
    p.queueAwayUntil = jsonInt64Field(j, "queue_away_until", 0);
    p.queueBreaksUsed = jsonIntField(j, "queue_breaks_used", 0);
    p.joinedAt = jsonInt64Field(j, "joined_at", 0);
    p.updatedAt = jsonInt64Field(j, "updated_at", 0);
    p.uuid = jsonStringField(j, "uuid", "");
    p.handle = jsonStringField(j, "handle", "");
    p.displayName = jsonStringField(j, "display_name", "");
    p.avatarUrl = jsonStringField(j, "avatar_url", "");
    p.rating = jsonIntField(j, "rating", 1200);
    p.online = jsonBoolField(j, "online", false);
    return p;
}

TournamentMatchInfo parseTournamentMatchJson(const Json &j)
{
    TournamentMatchInfo m;
    if (!j.is_object()) {
        return m;
    }
    m.matchId = jsonStringField(j, "match_id", "");
    m.tournamentId = jsonInt64Field(j, "tournament_id", 0);
    m.roundNum = jsonIntField(j, "round_num", 0);
    m.bracketSlot = jsonIntField(j, "bracket_slot", 0);
    m.p1ActorId = jsonInt64Field(j, "p1_actor_id", 0);
    m.p2ActorId = jsonInt64Field(j, "p2_actor_id", 0);
    m.p1Handle = jsonStringField(j, "p1_handle", "");
    m.p1DisplayName = jsonStringField(j, "p1_display_name", "");
    m.p1Uuid = jsonStringField(j, "p1_uuid", "");
    m.p1ActorType = jsonStringField(j, "p1_actor_type", "");
    m.p1AvatarUrl = jsonStringField(j, "p1_avatar_url", "");
    m.p2Handle = jsonStringField(j, "p2_handle", "");
    m.p2DisplayName = jsonStringField(j, "p2_display_name", "");
    m.p2Uuid = jsonStringField(j, "p2_uuid", "");
    m.p2ActorType = jsonStringField(j, "p2_actor_type", "");
    m.p2AvatarUrl = jsonStringField(j, "p2_avatar_url", "");
    m.isBye = jsonBoolField(j, "is_bye", false);
    m.isThirdPlace = jsonBoolField(j, "is_third_place", false);
    m.roomId = jsonStringField(j, "room_id", "");
    m.gameId = jsonStringField(j, "game_id", "");
    m.attemptNum = jsonIntField(j, "attempt_num", 0);
    m.status = jsonStringField(j, "status", "");
    m.winnerActorId = jsonInt64Field(j, "winner_actor_id", 0);
    m.resultCode = jsonStringField(j, "result_code", "");
    m.ratedEligible = jsonBoolField(j, "rated_eligible", false);
    m.deadlineAt = jsonInt64Field(j, "deadline_at", 0);
    m.startedAt = jsonInt64Field(j, "started_at", 0);
    m.completedAt = jsonInt64Field(j, "completed_at", 0);
    m.seriesGameNum = jsonIntField(j, "series_game_num", 0);
    m.seriesP1PointsX2 = jsonIntField(j, "series_p1_points_x2", 0);
    m.seriesP2PointsX2 = jsonIntField(j, "series_p2_points_x2", 0);
    m.deferredSince = jsonInt64Field(j, "deferred_since", 0);
    m.roomPhase = jsonStringField(j, "room_phase", "");
    m.plyCount = jsonIntField(j, "ply_count", 0);
    m.clock1Ms = jsonInt64Field(j, "clock1_ms", -1);
    m.clock2Ms = jsonInt64Field(j, "clock2_ms", -1);
    m.seat1Joined = jsonBoolField(j, "seat1_joined", false);
    m.seat2Joined = jsonBoolField(j, "seat2_joined", false);
    m.paused = jsonBoolField(j, "paused", false);
    m.adminPaused = jsonBoolField(j, "admin_paused", false);
    return m;
}

TournamentDetailData parseTournamentDetailJson(const Json &j)
{
    TournamentDetailData d;
    if (!j.is_object()) {
        return d;
    }
    if (j.contains("tournament") && j["tournament"].is_object()) {
        d.tournament = parseTournamentSummaryJson(j["tournament"]);
    } else {
        d.tournament = parseTournamentSummaryJson(j);
    }
    d.viewerIsOrganizer = jsonBoolField(j, "viewer_is_organizer", false);
    d.viewerActorId = jsonInt64Field(j, "viewer_actor_id", 0);
    d.maxSwissRounds = jsonIntField(j, "max_swiss_rounds", 0);
    if (j.contains("organizers") && j["organizers"].is_array()) {
        const Json &orgs = j["organizers"];
        for (std::size_t i = 0; i < orgs.size(); ++i) {
            if (orgs[i].is_object()) {
                d.organizers.push_back(parseTournamentOrganizerJson(orgs[i]));
            }
        }
    }
    if (j.contains("participants") && j["participants"].is_array()) {
        const Json &parts = j["participants"];
        for (std::size_t i = 0; i < parts.size(); ++i) {
            if (parts[i].is_object()) {
                d.participants.push_back(
                    parseTournamentParticipantJson(parts[i]));
            }
        }
    }
    if (j.contains("matches") && j["matches"].is_array()) {
        const Json &matches = j["matches"];
        for (std::size_t i = 0; i < matches.size(); ++i) {
            if (matches[i].is_object()) {
                d.matches.push_back(parseTournamentMatchJson(matches[i]));
            }
        }
    }
    if (j.contains("round_progress") && j["round_progress"].is_object()) {
        const Json &rp = j["round_progress"];
        d.roundProgress.currentRound = jsonIntField(rp, "current_round", 0);
        d.roundProgress.inProgressCount =
            jsonIntField(rp, "in_progress_count", 0);
        d.roundProgress.completedCount =
            jsonIntField(rp, "completed_count", 0);
        d.roundProgress.autoAdvanceAt =
            jsonInt64Field(rp, "auto_advance_at", 0);
        d.roundProgress.autoAdvancePaused =
            jsonBoolField(rp, "auto_advance_paused", false);
    }
    if (j.contains("round_timetable") && j["round_timetable"].is_array()) {
        const Json &tt = j["round_timetable"];
        for (std::size_t i = 0; i < tt.size(); ++i) {
            if (!tt[i].is_object()) {
                continue;
            }
            TournamentRoundTimetableInfo ent;
            ent.roundNum = jsonIntField(tt[i], "round_num", 0);
            ent.scheduledAt = jsonInt64Field(tt[i], "scheduled_at", 0);
            ent.status = jsonStringField(tt[i], "status", "");
            d.roundTimetable.push_back(std::move(ent));
        }
    }
    if (j.contains("checkin_status") && j["checkin_status"].is_object()) {
        const Json &cs = j["checkin_status"];
        d.checkinStatus.open = jsonBoolField(cs, "open", false);
        d.checkinStatus.targetRound = jsonIntField(cs, "target_round", 0);
        d.checkinStatus.opensAt = jsonInt64Field(cs, "opens_at", 0);
        d.checkinStatus.closesAt = jsonInt64Field(cs, "closes_at", 0);
    }
    return d;
}

} // namespace

/* ================================================================== */
/* OAuthLoopbackListener                                              */
/* ================================================================== */

struct OAuthLoopbackListener::Impl {
    httplib::Server server;
    std::thread listenThread;
    mutable std::mutex mutex;
    std::condition_variable cv;
    std::atomic<bool> running{false};
    std::atomic<int> port{0};
    bool received = false;
    std::string provider;
    std::string token;
    std::function<void(const std::string &, const std::string &)> callback;

    ~Impl()
    {
        stop();
    }

    bool start(
        std::function<void(const std::string &, const std::string &)> cb,
        std::string &errorOut)
    {
        stop();
        {
            std::lock_guard<std::mutex> lock(mutex);
            received = false;
            provider.clear();
            token.clear();
            callback = std::move(cb);
        }

        auto handleOAuthRedirect =
            [this](const httplib::Request &req, httplib::Response &res) {
                std::string prov = "google";
                if (req.has_param("provider")) {
                    prov = req.get_param_value("provider");
                }
                std::string tok;
                if (req.has_param("token")) {
                    tok = req.get_param_value("token");
                } else if (req.has_param("id_token")) {
                    tok = req.get_param_value("id_token");
                } else if (req.has_param("access_token")) {
                    tok = req.get_param_value("access_token");
                }

                if (tok.empty()) {
                    res.status = 400;
                    res.set_content(
                        "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
                        "<title>OCTI Sign-In Incomplete</title></head>"
                        "<body><h2>OCTI Sign-In Incomplete: missing token</h2>"
                        "</body></html>",
                        "text/html; charset=utf-8");
                    return;
                }

                std::function<void(const std::string &, const std::string &)>
                    cbCopy;
                {
                    std::lock_guard<std::mutex> lock(mutex);
                    received = true;
                    provider = prov;
                    token = tok;
                    cbCopy = callback;
                }
                cv.notify_all();
                if (cbCopy) {
                    cbCopy(prov, tok);
                }

                res.status = 200;
                res.set_content(
                    "<!DOCTYPE html><html><head><meta charset=\"utf-8\">"
                    "<title>Sign-in complete</title></head>"
                    "<body style=\"background:#0B0F17;color:#F8FAFC;"
                    "font-family:sans-serif;text-align:center;padding:48px;\">"
                    "<h2 style=\"color:#C8A253;\">Sign-in complete — "
                    "you may return to OCTI</h2>"
                    "<p>Your desktop session has been authenticated.</p>"
                    "</body></html>",
                    "text/html; charset=utf-8");
            };

        server.Get("/callback", handleOAuthRedirect);
        server.Get("/oauth/callback", handleOAuthRedirect);

        int bound = server.bind_to_any_port("127.0.0.1");
        if (bound <= 0) {
            errorOut = "failed to bind OAuth loopback listener on 127.0.0.1:0";
            return false;
        }
        port.store(bound);
        running.store(true);
        listenThread = std::thread([this]() {
            server.listen_after_bind();
            running.store(false);
        });
        server.wait_until_ready();
        return true;
    }

    void stop()
    {
        if (server.is_running()) {
            server.stop();
        }
        running.store(false);
        cv.notify_all();
        if (listenThread.joinable()) {
            listenThread.join();
        }
        port.store(0);
    }
};

OAuthLoopbackListener::OAuthLoopbackListener()
    : _impl(new Impl())
{
}

OAuthLoopbackListener::~OAuthLoopbackListener()
{
    stop();
}

bool OAuthLoopbackListener::start(
    std::function<void(const std::string &provider,
                       const std::string &token)> onCallback,
    std::string &errorOut)
{
    return _impl->start(std::move(onCallback), errorOut);
}

void OAuthLoopbackListener::stop()
{
    _impl->stop();
}

bool OAuthLoopbackListener::isRunning() const
{
    return _impl->running.load();
}

int OAuthLoopbackListener::boundPort() const
{
    return _impl->port.load();
}

std::string OAuthLoopbackListener::callbackUrl() const
{
    int p = boundPort();
    if (p <= 0) {
        return std::string();
    }
    return "http://127.0.0.1:" + std::to_string(p) + "/callback";
}

bool OAuthLoopbackListener::waitForCallback(
    int timeoutMs,
    std::string &outProvider,
    std::string &outToken)
{
    std::unique_lock<std::mutex> lock(_impl->mutex);
    if (!_impl->received && timeoutMs > 0) {
        _impl->cv.wait_for(
            lock, std::chrono::milliseconds(timeoutMs),
            [this]() { return _impl->received || !_impl->running.load(); });
    }
    if (_impl->received) {
        outProvider = _impl->provider;
        outToken = _impl->token;
        return true;
    }
    return false;
}

/* ================================================================== */
/* OctiNetworkClient::parseSseBuffer                                  */
/* ================================================================== */

std::vector<SseEvent> OctiNetworkClient::parseSseBuffer(std::string &buffer)
{
    std::vector<SseEvent> events;

    for (;;) {
        std::size_t sepPos = std::string::npos;
        std::size_t sepLen = 0;
        for (std::size_t i = 0; i + 1 < buffer.size(); ++i) {
            if (buffer[i] == '\n' && buffer[i + 1] == '\n') {
                sepPos = i;
                sepLen = 2;
                break;
            }
            if (i + 3 < buffer.size() && buffer[i] == '\r' &&
                buffer[i + 1] == '\n' && buffer[i + 2] == '\r' &&
                buffer[i + 3] == '\n') {
                sepPos = i;
                sepLen = 4;
                break;
            }
        }
        if (sepPos == std::string::npos) {
            break;
        }

        std::string rawBlock = buffer.substr(0, sepPos);
        buffer.erase(0, sepPos + sepLen);

        SseEvent ev;
        bool hasEventOrData = false;
        std::istringstream iss(rawBlock);
        std::string line;
        while (std::getline(iss, line)) {
            if (!line.empty() && line.back() == '\r') {
                line.pop_back();
            }
            if (line.empty() || line[0] == ':') {
                continue;
            }
            if (line.compare(0, 3, "id:") == 0) {
                std::string val = line.substr(3);
                while (!val.empty() && val.front() == ' ') {
                    val.erase(val.begin());
                }
                char *endPtr = nullptr;
                unsigned long long parsed =
                    std::strtoull(val.c_str(), &endPtr, 10);
                if (endPtr != val.c_str()) {
                    ev.id = static_cast<std::uint64_t>(parsed);
                }
            } else if (line.compare(0, 6, "event:") == 0) {
                std::string val = line.substr(6);
                while (!val.empty() && val.front() == ' ') {
                    val.erase(val.begin());
                }
                ev.event = val;
                hasEventOrData = true;
            } else if (line.compare(0, 5, "data:") == 0) {
                std::string val = line.substr(5);
                if (!val.empty() && val.front() == ' ') {
                    val.erase(val.begin());
                }
                if (!ev.dataJson.empty()) {
                    ev.dataJson.push_back('\n');
                }
                ev.dataJson += val;
                hasEventOrData = true;
            }
        }

        if (hasEventOrData && !ev.event.empty()) {
            events.push_back(std::move(ev));
        }
    }

    return events;
}

/* ================================================================== */
/* OctiNetworkClient::Impl                                            */
/* ================================================================== */

struct OctiNetworkClient::Impl {
    struct RawResponse {
        bool transportOk = false;
        int status = 0;
        std::string body;
        std::string contentType;
        std::string transportError;
        int retryAfterSec = 0;
        std::string etag;
        Json json;
    };

    struct AuthState {
        mutable std::mutex mutex;
        std::string host;
        int port = 0;
        std::string sessionToken;
        std::string installId;
        std::string installDeleteToken;
        std::string presenceSessionId;
        std::string clientType{"desktop"};
        bool explicitClientType = false;
        std::string robotLeaseId;
        std::string robotResourceGroup;

        AuthState(const std::string &h, int p)
            : host(h), port(p)
        {
        }

        void setEndpoint(const std::string &h, int p)
        {
            std::lock_guard<std::mutex> lock(mutex);
            host = h;
            port = p;
        }

        void getEndpoint(std::string &outHost, int &outPort) const
        {
            std::lock_guard<std::mutex> lock(mutex);
            outHost = host;
            outPort = port;
        }

        std::string currentToken() const
        {
            std::lock_guard<std::mutex> lock(mutex);
            return sessionToken;
        }

        std::string currentInstallId() const
        {
            std::lock_guard<std::mutex> lock(mutex);
            return installId;
        }

        void setInstallId(const std::string &id)
        {
            std::lock_guard<std::mutex> lock(mutex);
            installId = id;
        }

        std::string currentInstallDeleteToken() const
        {
            std::lock_guard<std::mutex> lock(mutex);
            return installDeleteToken;
        }

        void setInstallDeleteToken(const std::string &tok)
        {
            std::lock_guard<std::mutex> lock(mutex);
            installDeleteToken = tok;
        }

        std::string currentPresenceSessionId() const
        {
            std::lock_guard<std::mutex> lock(mutex);
            return presenceSessionId;
        }

        void setPresenceSessionId(const std::string &sid)
        {
            std::lock_guard<std::mutex> lock(mutex);
            presenceSessionId = sid;
        }

        std::string currentClientType() const
        {
            std::lock_guard<std::mutex> lock(mutex);
            return clientType.empty() ? "desktop" : clientType;
        }

        std::string currentRobotLeaseId() const
        {
            std::lock_guard<std::mutex> lock(mutex);
            return robotLeaseId;
        }

        std::string currentRobotResourceGroup() const
        {
            std::lock_guard<std::mutex> lock(mutex);
            return robotResourceGroup;
        }

        httplib::Headers authHeaders(
            const httplib::Headers &extra = httplib::Headers()) const
        {
            httplib::Headers h = extra;
            h.emplace("X-Octi-Protocol-Version",
                      std::to_string(OCTI_PROTOCOL_VERSION));
            std::string cType = currentClientType();
            h.emplace("X-Octi-Client-Type", cType);
            h.emplace("User-Agent",
                      std::string("octi-") + cType + "/" + OCTI_APP_VERSION);
            std::string tok = currentToken();
            if (!tok.empty()) {
                h.emplace("Authorization", "Bearer " + tok);
            }
            std::string inst = currentInstallId();
            if (!inst.empty()) {
                h.emplace("X-Octi-Install-Id", inst);
            }
            std::string instTok = currentInstallDeleteToken();
            if (!instTok.empty() && h.find("X-Octi-Install-Token") == h.end()) {
                h.emplace("X-Octi-Install-Token", instTok);
            }
            std::string presSid = currentPresenceSessionId();
            if (!presSid.empty() && h.find("X-Octi-Session-Id") == h.end()) {
                h.emplace("X-Octi-Session-Id", presSid);
            }
            std::string lease = currentRobotLeaseId();
            if (!lease.empty()) {
                h.emplace("X-Octi-Robot-Lease", lease);
                std::string rg = currentRobotResourceGroup();
                if (!rg.empty() &&
                    h.find("X-Octi-Resource-Group") == h.end()) {
                    h.emplace("X-Octi-Resource-Group", rg);
                }
            }
            return h;
        }
    };

    struct SseRunner {
        struct State {
            std::mutex mutex;
            std::condition_variable cv;
            std::shared_ptr<httplib::Client> activeClient;
#ifdef _WIN32
            HINTERNET activeRequest = nullptr;
#endif
            std::thread worker;
            std::thread::id workerThreadId;
            int runningWorkers = 0;
            std::atomic<bool> stopRequested{false};
            std::atomic<bool> active{false};
            std::atomic<std::uint64_t> lastId{0};
            std::atomic<std::uint64_t> generation{0};
        };

        std::shared_ptr<State> state{std::make_shared<State>()};

        ~SseRunner()
        {
            stop();
        }

        void stop()
        {
            std::shared_ptr<State> st = state;
            st->generation.fetch_add(1);
            st->stopRequested.store(true);
            std::shared_ptr<httplib::Client> cli;
#ifdef _WIN32
            HINTERNET req = nullptr;
#endif
            {
                std::lock_guard<std::mutex> lock(st->mutex);
                cli = st->activeClient;
#ifdef _WIN32
                req = st->activeRequest;
                st->activeRequest = nullptr;
#endif
            }
            if (cli) {
                cli->stop();
            }
#ifdef _WIN32
            if (req) {
                WinHttpCloseHandle(req);
            }
#endif
            st->cv.notify_all();
            bool isSelf = false;
            std::thread toFinish;
            {
                std::lock_guard<std::mutex> lock(st->mutex);
                if (st->worker.joinable()) {
                    if (st->worker.get_id() == std::this_thread::get_id()) {
                        isSelf = true;
                    }
                    toFinish = std::move(st->worker);
                } else if (st->workerThreadId == std::this_thread::get_id()) {
                    isSelf = true;
                }
            }
            if (toFinish.joinable()) {
                if (isSelf) {
                    toFinish.detach();
                } else {
                    toFinish.join();
                }
            }
            if (!isSelf) {
                std::unique_lock<std::mutex> lock(st->mutex);
                st->cv.wait(lock, [&st]() { return st->runningWorkers == 0; });
            }
            {
                std::lock_guard<std::mutex> lock(st->mutex);
                st->activeClient.reset();
            }
            st->active.store(false);
        }
    };

    std::shared_ptr<AuthState> auth;
    std::string host;
    int port;
    mutable std::mutex tokenMutex;
    std::string sessionToken;
    PlayerProfileInfo cachedProfile;
    std::string installId;
    std::string installDeleteToken;
    std::string presenceSessionId;
    std::string clientType;
    bool explicitClientType = false;
    std::string robotLeaseId;
    std::string robotResourceGroup;
    bool hasRobotHostResources = false;
    RobotHostCapacity robotHostResources;
    bool hasRobotSupportedVariants = false;
    std::vector<std::string> robotSupportedVariants;
    std::string robotEngineVersion;

    SseRunner lobbyStream;
    SseRunner gameStream;

    struct PooledRestClient {
        std::unique_ptr<httplib::Client> client;
        std::string endpoint;
        int timeoutSec = 10;
        std::uint64_t generation = 0;
    };

    static constexpr std::size_t kMaxIdleRestClients = 8;
    mutable std::mutex _restPoolMutex;
    mutable std::uint64_t _restPoolGeneration = 0;
    mutable std::vector<PooledRestClient> _idleRestClients;

    /*
     * Per-instance ETag / If-None-Match snapshot cache.  Keys embed the
     * endpoint and bearer token so a token or endpoint switch can never
     * replay another principal's cached body.  _etagGeneration advances on
     * every clear so an in-flight request issued before the clear never
     * stores its response afterwards.
     */
    struct EtagCacheEntry {
        std::string etag;
        std::string body;
        std::string contentType;
    };
    typedef std::list<std::pair<std::string, EtagCacheEntry>> EtagLruList;

    static constexpr std::size_t kMaxEtagCacheEntries = 64;
    mutable std::mutex _etagMutex;
    mutable EtagLruList _etagLru;
    mutable std::unordered_map<std::string, EtagLruList::iterator> _etagCache;
    mutable std::uint64_t _etagGeneration = 0;

    Impl(const std::string &h, int p)
        : auth(std::make_shared<AuthState>(h, p)),
          host(h),
          port(p),
          clientType("desktop"),
          explicitClientType(false)
    {
#ifndef _WIN32
        ::signal(SIGPIPE, SIG_IGN);
#endif
    }

    ~Impl()
    {
        lobbyStream.stop();
        gameStream.stop();
        std::lock_guard<std::mutex> poolLock(_restPoolMutex);
        _idleRestClients.clear();
    }

    void syncAuthStateLocked()
    {
        std::lock_guard<std::mutex> authLock(auth->mutex);
        auth->host = host;
        auth->port = port;
        auth->sessionToken = sessionToken;
        auth->installId = installId;
        auth->installDeleteToken = installDeleteToken;
        auth->presenceSessionId = presenceSessionId;
        auth->clientType = clientType;
        auth->explicitClientType = explicitClientType;
        auth->robotLeaseId = robotLeaseId;
        auth->robotResourceGroup = robotResourceGroup;
    }

    std::string currentToken() const
    {
        std::lock_guard<std::mutex> lock(tokenMutex);
        return sessionToken;
    }

    std::string currentInstallId() const
    {
        std::lock_guard<std::mutex> lock(tokenMutex);
        return installId;
    }

    void setInstallId(const std::string &id)
    {
        std::lock_guard<std::mutex> lock(tokenMutex);
        installId = id;
        syncAuthStateLocked();
    }

    std::string currentInstallDeleteToken() const
    {
        std::lock_guard<std::mutex> lock(tokenMutex);
        return installDeleteToken;
    }

    void setInstallDeleteToken(const std::string &tok)
    {
        std::lock_guard<std::mutex> lock(tokenMutex);
        installDeleteToken = tok;
        syncAuthStateLocked();
    }

    std::string currentPresenceSessionId() const
    {
        std::lock_guard<std::mutex> lock(tokenMutex);
        return presenceSessionId;
    }

    void setPresenceSessionId(const std::string &sid)
    {
        std::lock_guard<std::mutex> lock(tokenMutex);
        presenceSessionId = sid;
        syncAuthStateLocked();
    }

    std::string currentClientType() const
    {
        std::lock_guard<std::mutex> lock(tokenMutex);
        return clientType.empty() ? "desktop" : clientType;
    }

    std::string currentRobotLeaseId() const
    {
        std::lock_guard<std::mutex> lock(tokenMutex);
        return robotLeaseId;
    }

    std::string currentRobotResourceGroup() const
    {
        std::lock_guard<std::mutex> lock(tokenMutex);
        return robotResourceGroup;
    }

    httplib::Headers authHeaders(
        const httplib::Headers &extra = httplib::Headers()) const
    {
        return auth->authHeaders(extra);
    }

    std::unique_ptr<httplib::Client> makeClient(int readTimeoutSec = 10) const
    {
        std::string curHost;
        int curPort = 0;
        auth->getEndpoint(curHost, curPort);

        if (curPort == 443) {
#ifdef CPPHTTPLIB_SSL_ENABLED
            try {
                std::unique_ptr<httplib::Client> cli(
                    new httplib::Client("https://" + curHost));
                cli->set_keep_alive(true);
                cli->set_connection_timeout(5, 0);
                cli->set_read_timeout(readTimeoutSec, 0);
                cli->set_write_timeout(10, 0);
                return cli;
            } catch (...) {
                return nullptr;
            }
#else
            return nullptr;
#endif
        }

        try {
            std::unique_ptr<httplib::Client> cli(
                new httplib::Client(curHost, curPort));
            cli->set_keep_alive(true);
            cli->set_connection_timeout(5, 0);
            cli->set_read_timeout(readTimeoutSec, 0);
            cli->set_write_timeout(10, 0);
            return cli;
        } catch (...) {
            return nullptr;
        }
    }

    std::unique_ptr<httplib::Client> acquireRestClient(
        int timeoutSec,
        std::string &outEndpoint,
        std::uint64_t &outGen) const
    {
        std::string curHost;
        int curPort = 0;
        auth->getEndpoint(curHost, curPort);
        outEndpoint = (curPort == 443)
            ? ("https://" + curHost)
            : ("http://" + curHost + ":" + std::to_string(curPort));

        {
            std::lock_guard<std::mutex> lock(_restPoolMutex);
            outGen = _restPoolGeneration;
            for (std::size_t i = _idleRestClients.size(); i > 0; --i) {
                std::size_t idx = i - 1;
                if (_idleRestClients[idx].endpoint == outEndpoint &&
                    _idleRestClients[idx].timeoutSec == timeoutSec &&
                    _idleRestClients[idx].generation == outGen) {
                    std::unique_ptr<httplib::Client> cli =
                        std::move(_idleRestClients[idx].client);
                    _idleRestClients.erase(
                        _idleRestClients.begin() +
                        static_cast<std::ptrdiff_t>(idx));
                    return cli;
                }
            }
        }

        return makeClient(timeoutSec);
    }

    void releaseRestClient(
        std::unique_ptr<httplib::Client> cli,
        const std::string &endpoint,
        int timeoutSec,
        std::uint64_t gen) const
    {
        if (!cli) {
            return;
        }
        std::lock_guard<std::mutex> lock(_restPoolMutex);
        if (gen != _restPoolGeneration ||
            _idleRestClients.size() >= kMaxIdleRestClients) {
            return;
        }
        PooledRestClient item;
        item.client = std::move(cli);
        item.endpoint = endpoint;
        item.timeoutSec = timeoutSec;
        item.generation = gen;
        _idleRestClients.push_back(std::move(item));
    }

    static RawResponse wrapResult(const httplib::Result &res)
    {
        RawResponse r;
        if (!res) {
            r.transportOk = false;
            r.transportError = httplib::to_string(res.error());
            return r;
        }
        r.transportOk = true;
        r.status = res->status;
        r.body = res->body;
        r.contentType = res->get_header_value("Content-Type");
        /* httplib::Headers compares field names case-insensitively. */
        r.etag = res->get_header_value("ETag");
        if (res->has_header("Retry-After")) {
            r.retryAfterSec =
                std::max(0, std::atoi(res->get_header_value("Retry-After").c_str()));
        }
        parseJsonBody(r);
        return r;
    }

    static void parseJsonBody(RawResponse &r)
    {
        if (!r.body.empty() && (r.body[0] == '{' || r.body[0] == '[')) {
            r.json = Json::parse(r.body, nullptr, false);
            if (r.json.is_discarded()) {
                r.json = Json();
            }
        }
    }

    static httplib::Result executeHttplib(
        httplib::Client *cli,
        const std::string &verb,
        const std::string &path,
        const httplib::Headers &headers,
        const std::string &body,
        const std::string &contentType)
    {
        if (!cli) {
            return httplib::Result(nullptr, httplib::Error::Connection);
        }
        try {
            if (verb == "GET") {
                return cli->Get(path, headers);
            } else if (verb == "POST") {
                return cli->Post(path, headers, body,
                                 contentType.empty() ? "application/json" : contentType);
            } else if (verb == "PATCH") {
                return cli->Patch(path, headers, body,
                                  contentType.empty() ? "application/json" : contentType);
            } else if (verb == "DELETE") {
                return cli->Delete(path, headers);
            }
        } catch (...) {
            return httplib::Result(nullptr, httplib::Error::Connection);
        }
        return httplib::Result(nullptr, httplib::Error::Connection);
    }

#ifdef _WIN32
    static bool isLoopbackHost(const std::string &h)
    {
        return h == "127.0.0.1" || h == "localhost" || h == "::1" ||
               h == "[::1]";
    }

    static std::string winHttpQueryCustomHeader(
        HINTERNET hRequest, const wchar_t *name)
    {
        DWORD size = 0;
        WinHttpQueryHeaders(
            hRequest,
            WINHTTP_QUERY_CUSTOM,
            name,
            nullptr,
            &size,
            WINHTTP_NO_HEADER_INDEX);
        if (GetLastError() != ERROR_INSUFFICIENT_BUFFER || size == 0) {
            return std::string();
        }
        std::vector<wchar_t> buf(size / sizeof(wchar_t) + 1, 0);
        if (!WinHttpQueryHeaders(
                hRequest,
                WINHTTP_QUERY_CUSTOM,
                name,
                buf.data(),
                &size,
                WINHTTP_NO_HEADER_INDEX)) {
            return std::string();
        }
        std::wstring wVal(buf.data());
        int len = WideCharToMultiByte(
            CP_UTF8, 0, wVal.c_str(), -1, nullptr, 0, nullptr, nullptr);
        if (len <= 1) {
            return std::string();
        }
        std::vector<char> out(static_cast<std::size_t>(len), 0);
        WideCharToMultiByte(
            CP_UTF8, 0, wVal.c_str(), -1, out.data(), len, nullptr, nullptr);
        return std::string(out.data());
    }

    /*
     * Universal Windows REST transport: every _WIN32 REST request (HTTPS
     * :443, plain HTTP :6874 fallback, loopback test servers) goes through
     * WinHTTP with native gzip/deflate decompression.  Never used for SSE.
     */
    httplib::Result executeWinHttp(
        const std::string &targetHost,
        int targetPort,
        const std::string &verb,
        const std::string &path,
        const httplib::Headers &headers,
        const std::string &body = "",
        const std::string &contentType = "",
        int timeoutSec = 10) const
    {
        try {
            std::string ua = std::string("octi-") + currentClientType() + "/" + OCTI_APP_VERSION;
            const bool loopback = isLoopbackHost(targetHost);
            HINTERNET hSession = WinHttpOpen(
                toWide(ua).c_str(),
                loopback ? WINHTTP_ACCESS_TYPE_NO_PROXY
                         : WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                WINHTTP_NO_PROXY_NAME,
                WINHTTP_NO_PROXY_BYPASS,
                0);
            if (!hSession) {
                return httplib::Result(nullptr, httplib::Error::Connection);
            }

            WinHttpSetTimeouts(
                hSession,
                5000,
                5000,
                timeoutSec * 1000,
                timeoutSec * 1000);

            std::wstring wideHost = toWide(targetHost);
            HINTERNET hConnect = WinHttpConnect(
                hSession,
                wideHost.c_str(),
                static_cast<INTERNET_PORT>(targetPort),
                0);
            if (!hConnect) {
                WinHttpCloseHandle(hSession);
                return httplib::Result(nullptr, httplib::Error::Connection);
            }

            std::wstring wideVerb = toWide(verb);
            std::wstring widePath = toWide(path);
            DWORD flags = (targetPort == 443) ? WINHTTP_FLAG_SECURE : 0;
            HINTERNET hRequest = WinHttpOpenRequest(
                hConnect,
                wideVerb.c_str(),
                widePath.c_str(),
                nullptr,
                WINHTTP_NO_REFERER,
                WINHTTP_DEFAULT_ACCEPT_TYPES,
                flags);
            if (!hRequest) {
                WinHttpCloseHandle(hConnect);
                WinHttpCloseHandle(hSession);
                return httplib::Result(nullptr, httplib::Error::Connection);
            }

            /*
             * WinHTTP adds "Accept-Encoding: gzip, deflate" and inflates the
             * body transparently once decompression is enabled.  If the
             * option is rejected (pre-8.1 WinHTTP), advertise identity
             * explicitly: a request without Accept-Encoding permits any
             * coding (RFC 9110 12.5.3), and we could not inflate it.  The
             * server then answers identity or 406 COMPRESSION_REQUIRED.
             */
            DWORD decompFlags = WINHTTP_DECOMPRESSION_FLAG_GZIP |
                                WINHTTP_DECOMPRESSION_FLAG_DEFLATE;
            const BOOL decompOk = WinHttpSetOption(
                hRequest,
                WINHTTP_OPTION_DECOMPRESSION,
                &decompFlags,
                sizeof(decompFlags));

            std::string headerStr;
            for (const auto &kv : headers) {
                headerStr += kv.first + ": " + kv.second + "\r\n";
            }
            if (!contentType.empty()) {
                headerStr += "Content-Type: " + contentType + "\r\n";
            }
            headerStr += "User-Agent: " + ua + "\r\n";
            if (!decompOk) {
                headerStr += "Accept-Encoding: identity\r\n";
            }

            std::wstring wideHeaders = toWide(headerStr);
            if (!wideHeaders.empty()) {
                WinHttpAddRequestHeaders(
                    hRequest,
                    wideHeaders.c_str(),
                    static_cast<DWORD>(wideHeaders.length()),
                    WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);
            }

            DWORD bodyLen = static_cast<DWORD>(body.size());
            LPVOID bodyPtr = bodyLen > 0
                ? const_cast<char *>(body.data())
                : WINHTTP_NO_REQUEST_DATA;

            BOOL sent = WinHttpSendRequest(
                hRequest,
                WINHTTP_NO_ADDITIONAL_HEADERS,
                0,
                bodyPtr,
                bodyLen,
                bodyLen,
                0);
            if (!sent) {
                WinHttpCloseHandle(hRequest);
                WinHttpCloseHandle(hConnect);
                WinHttpCloseHandle(hSession);
                return httplib::Result(nullptr, httplib::Error::Connection);
            }

            BOOL received = WinHttpReceiveResponse(hRequest, nullptr);
            if (!received) {
                WinHttpCloseHandle(hRequest);
                WinHttpCloseHandle(hConnect);
                WinHttpCloseHandle(hSession);
                return httplib::Result(nullptr, httplib::Error::Connection);
            }

            DWORD statusCode = 0;
            DWORD statusSize = sizeof(statusCode);
            if (!WinHttpQueryHeaders(
                    hRequest,
                    WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                    WINHTTP_HEADER_NAME_BY_INDEX,
                    &statusCode,
                    &statusSize,
                    WINHTTP_NO_HEADER_INDEX)) {
                WinHttpCloseHandle(hRequest);
                WinHttpCloseHandle(hConnect);
                WinHttpCloseHandle(hSession);
                return httplib::Result(nullptr, httplib::Error::Connection);
            }

            std::unique_ptr<httplib::Response> res(new httplib::Response());
            res->status = static_cast<int>(statusCode);

            DWORD headersSize = 0;
            WinHttpQueryHeaders(
                hRequest,
                WINHTTP_QUERY_RAW_HEADERS_CRLF,
                WINHTTP_HEADER_NAME_BY_INDEX,
                nullptr,
                &headersSize,
                WINHTTP_NO_HEADER_INDEX);
            if (GetLastError() == ERROR_INSUFFICIENT_BUFFER && headersSize > 0) {
                std::vector<wchar_t> rawHdr(headersSize / sizeof(wchar_t) + 1, 0);
                if (WinHttpQueryHeaders(
                        hRequest,
                        WINHTTP_QUERY_RAW_HEADERS_CRLF,
                        WINHTTP_HEADER_NAME_BY_INDEX,
                        rawHdr.data(),
                        &headersSize,
                        WINHTTP_NO_HEADER_INDEX)) {
                    std::wstring wHeaders(rawHdr.data());
                    std::wistringstream wiss(wHeaders);
                    std::wstring wLine;
                    while (std::getline(wiss, wLine)) {
                        if (!wLine.empty() && wLine.back() == L'\r') {
                            wLine.pop_back();
                        }
                        size_t colon = wLine.find(L':');
                        if (colon != std::wstring::npos) {
                            std::wstring wKey = wLine.substr(0, colon);
                            std::wstring wVal = wLine.substr(colon + 1);
                            while (!wVal.empty() && wVal.front() == L' ') {
                                wVal.erase(wVal.begin());
                            }
                            int kLen = WideCharToMultiByte(
                                CP_UTF8, 0, wKey.c_str(), -1, nullptr, 0, nullptr, nullptr);
                            int vLen = WideCharToMultiByte(
                                CP_UTF8, 0, wVal.c_str(), -1, nullptr, 0, nullptr, nullptr);
                            if (kLen > 0 && vLen > 0) {
                                std::vector<char> kBuf(kLen);
                                std::vector<char> vBuf(vLen);
                                WideCharToMultiByte(
                                    CP_UTF8, 0, wKey.c_str(), -1, kBuf.data(), kLen, nullptr, nullptr);
                                WideCharToMultiByte(
                                    CP_UTF8, 0, wVal.c_str(), -1, vBuf.data(), vLen, nullptr, nullptr);
                                res->headers.emplace(kBuf.data(), vBuf.data());
                            }
                        }
                    }
                }
            }

            /*
             * ETag drives the If-None-Match cache and Retry-After the 429
             * back-off; query them by name if the raw block lacked them.
             */
            if (!res->has_header("ETag")) {
                std::string etagVal = winHttpQueryCustomHeader(hRequest, L"ETag");
                if (!etagVal.empty()) {
                    res->set_header("ETag", etagVal);
                }
            }
            if (!res->has_header("Retry-After")) {
                std::string retryVal =
                    winHttpQueryCustomHeader(hRequest, L"Retry-After");
                if (!retryVal.empty()) {
                    res->set_header("Retry-After", retryVal);
                }
            }

            for (;;) {
                DWORD bytesAvail = 0;
                if (!WinHttpQueryDataAvailable(hRequest, &bytesAvail) || bytesAvail == 0) {
                    break;
                }
                std::vector<char> chunk(bytesAvail);
                DWORD bytesRead = 0;
                if (!WinHttpReadData(hRequest, chunk.data(), bytesAvail, &bytesRead) || bytesRead == 0) {
                    break;
                }
                res->body.append(chunk.data(), bytesRead);
            }

            WinHttpCloseHandle(hRequest);
            WinHttpCloseHandle(hConnect);
            WinHttpCloseHandle(hSession);

            return httplib::Result(std::move(res), httplib::Error::Success);
        } catch (...) {
            return httplib::Result(nullptr, httplib::Error::Connection);
        }
    }
#endif

    RawResponse executeWithRetry(
        const std::string &verb,
        const std::string &path,
        const httplib::Headers &headers,
        const std::string &body = "",
        const std::string &contentType = "") const
    {
        try {
            httplib::Result res;

#ifdef _WIN32
            /*
             * Every Windows REST request uses WinHTTP (native gzip/deflate
             * decompression, no zlib1.dll): primary endpoint on any port,
             * then the plain-HTTP fallback host for the canonical server.
             */
            std::string curHost;
            int curPort = 0;
            auth->getEndpoint(curHost, curPort);
            for (int attempt = 1; attempt <= 5; ++attempt) {
                res = executeWinHttp(
                    curHost, curPort, verb, path, headers, body, contentType);
                if (res) {
                    return wrapResult(res);
                }
                if (attempt < 5) {
                    std::this_thread::sleep_for(
                        std::chrono::milliseconds(100 * attempt));
                }
            }
            if (curHost == OCTI_SERVER_HOST && curPort == OCTI_SERVER_PORT) {
                httplib::Result fbRes = executeWinHttp(
                    OCTI_SERVER_FALLBACK_HOST, OCTI_SERVER_FALLBACK_PORT,
                    verb, path, headers, body, contentType);
                if (fbRes) {
                    return wrapResult(fbRes);
                }
            }
            return wrapResult(res);
#else
            for (int attempt = 1; attempt <= 5; ++attempt) {
                std::string usedEndpoint;
                std::uint64_t usedGen = 0;
                std::unique_ptr<httplib::Client> cli =
                    acquireRestClient(10, usedEndpoint, usedGen);
                if (cli) {
                    res = executeHttplib(
                        cli.get(), verb, path, headers, body, contentType);
                    if (res) {
                        releaseRestClient(
                            std::move(cli), usedEndpoint, 10, usedGen);
                        return wrapResult(res);
                    }
                    cli.reset();
                    if (attempt == 1) {
                        std::unique_ptr<httplib::Client> freshCli =
                            makeClient(10);
                        if (freshCli) {
                            res = executeHttplib(
                                freshCli.get(), verb, path, headers, body,
                                contentType);
                            if (res) {
                                releaseRestClient(
                                    std::move(freshCli), usedEndpoint, 10,
                                    usedGen);
                                return wrapResult(res);
                            }
                        }
                    }
                } else {
                    res = httplib::Result(nullptr, httplib::Error::Connection);
                    break;
                }
                if (attempt < 5) {
                    std::this_thread::sleep_for(
                        std::chrono::milliseconds(100 * attempt));
                }
            }

            std::string curHost;
            int curPort = 0;
            auth->getEndpoint(curHost, curPort);
            if (curHost == OCTI_SERVER_HOST && curPort == OCTI_SERVER_PORT) {
                try {
                    std::unique_ptr<httplib::Client> fbCli(
                        new httplib::Client(
                            OCTI_SERVER_FALLBACK_HOST,
                            OCTI_SERVER_FALLBACK_PORT));
                    fbCli->set_connection_timeout(5, 0);
                    fbCli->set_read_timeout(10, 0);
                    fbCli->set_write_timeout(10, 0);
                    httplib::Result fbRes = executeHttplib(
                        fbCli.get(), verb, path, headers, body, contentType);
                    if (fbRes) {
                        return wrapResult(fbRes);
                    }
                } catch (...) {
                }
            }
            return wrapResult(res);
#endif
        } catch (const std::exception &e) {
            RawResponse err;
            err.transportOk = false;
            err.transportError = e.what();
            return err;
        } catch (...) {
            RawResponse err;
            err.transportOk = false;
            err.transportError = "Unknown exception in network execution";
            return err;
        }
    }

    /*
     * Snapshot GET routes whose server responses carry an ETag and honour
     * If-None-Match.  Streams (?stream=1) never pass through doGet(), but
     * are excluded defensively.
     */
    static bool isEtagCacheablePath(const std::string &path)
    {
        if (path.find("stream=1") != std::string::npos) {
            return false;
        }
        static const char *const kExactPaths[] = {
            "/api/v1/tables",
            "/api/v1/lobby/state",
            "/api/v1/challenges",
            "/api/v1/arena-policy",
            "/api/v1/archive/stats",
        };
        for (const char *exact : kExactPaths) {
            if (path == exact) {
                return true;
            }
        }
        static const char *const kPrefixPaths[] = {
            "/api/v1/tables?",
            "/api/v1/leaderboard",
            "/api/v1/robots/directory",
        };
        for (const char *prefix : kPrefixPaths) {
            if (path.rfind(prefix, 0) == 0) {
                return true;
            }
        }
        return false;
    }

    /* Bearer token actually carried by a prepared header set. */
    static std::string bearerTokenOf(const httplib::Headers &hdrs)
    {
        static const std::string kBearer = "Bearer ";
        for (const auto &kv : hdrs) {
            if (toLowerAscii(kv.first) == "authorization" &&
                kv.second.compare(0, kBearer.size(), kBearer) == 0) {
                return kv.second.substr(kBearer.size());
            }
        }
        return std::string();
    }

    static std::string etagCacheKey(const std::string &targetHost,
                                    int targetPort,
                                    const std::string &token,
                                    const std::string &path)
    {
        return targetHost + ":" + std::to_string(targetPort) + "\n" +
               token + "\n" + path;
    }

    std::uint64_t etagGeneration() const
    {
        std::lock_guard<std::mutex> lock(_etagMutex);
        return _etagGeneration;
    }

    std::string etagLookup(const std::string &key) const
    {
        std::lock_guard<std::mutex> lock(_etagMutex);
        auto it = _etagCache.find(key);
        if (it == _etagCache.end()) {
            return std::string();
        }
        return it->second->second.etag;
    }

    /*
     * Copy out the cached 200 body for key when its ETag still equals the
     * validator we sent; false when it was evicted or replaced meanwhile.
     */
    bool etagRestore(const std::string &key,
                     const std::string &sentEtag,
                     EtagCacheEntry &out) const
    {
        std::lock_guard<std::mutex> lock(_etagMutex);
        auto it = _etagCache.find(key);
        if (it == _etagCache.end() || it->second->second.etag != sentEtag) {
            return false;
        }
        _etagLru.splice(_etagLru.begin(), _etagLru, it->second);
        out = it->second->second;
        return true;
    }

    /*
     * Record a completed GET: 200 + ETag stores, 200 without ETag drops
     * the stale entry, anything else (304/406/429/5xx/transport) leaves
     * the cache untouched.  Responses to requests issued before the last
     * clear (token / endpoint change) are never stored.
     */
    void etagNoteResponse(const std::string &key,
                          std::uint64_t gen,
                          const RawResponse &r) const
    {
        if (!r.transportOk || r.status != 200) {
            return;
        }
        std::lock_guard<std::mutex> lock(_etagMutex);
        if (gen != _etagGeneration) {
            return;
        }
        auto it = _etagCache.find(key);
        if (r.etag.empty()) {
            if (it != _etagCache.end()) {
                _etagLru.erase(it->second);
                _etagCache.erase(it);
            }
            return;
        }
        EtagCacheEntry entry;
        entry.etag = r.etag;
        entry.body = r.body;
        entry.contentType = r.contentType;
        if (it != _etagCache.end()) {
            it->second->second = std::move(entry);
            _etagLru.splice(_etagLru.begin(), _etagLru, it->second);
            return;
        }
        _etagLru.emplace_front(key, std::move(entry));
        _etagCache[key] = _etagLru.begin();
        while (_etagLru.size() > kMaxEtagCacheEntries) {
            _etagCache.erase(_etagLru.back().first);
            _etagLru.pop_back();
        }
    }

    void clearEtagCache()
    {
        std::lock_guard<std::mutex> lock(_etagMutex);
        _etagCache.clear();
        _etagLru.clear();
        ++_etagGeneration;
    }

    RawResponse doGet(const std::string &path,
                      const httplib::Headers &extra = httplib::Headers()) const
    {
        if (!isEtagCacheablePath(path)) {
            return executeWithRetry("GET", path, authHeaders(extra));
        }

        const std::uint64_t gen = etagGeneration();
        std::string curHost;
        int curPort = 0;
        auth->getEndpoint(curHost, curPort);
        const httplib::Headers baseHdrs = authHeaders(extra);
        const std::string key =
            etagCacheKey(curHost, curPort, bearerTokenOf(baseHdrs), path);

        const std::string cachedEtag = etagLookup(key);
        if (cachedEtag.empty()) {
            RawResponse r = executeWithRetry("GET", path, baseHdrs);
            etagNoteResponse(key, gen, r);
            return r;
        }

        httplib::Headers condHdrs = baseHdrs;
        condHdrs.emplace("If-None-Match", cachedEtag);
        RawResponse r = executeWithRetry("GET", path, condHdrs);
        if (!r.transportOk || r.status != 304) {
            etagNoteResponse(key, gen, r);
            return r;
        }

        EtagCacheEntry entry;
        if (etagRestore(key, cachedEtag, entry)) {
            RawResponse restored;
            restored.transportOk = true;
            restored.status = 200;
            restored.body = std::move(entry.body);
            restored.contentType = std::move(entry.contentType);
            restored.etag = std::move(entry.etag);
            restored.retryAfterSec = r.retryAfterSec;
            parseJsonBody(restored);
            return restored;
        }

        /* Entry evicted/cleared while in flight: refetch unconditionally. */
        RawResponse fresh = executeWithRetry("GET", path, baseHdrs);
        etagNoteResponse(key, gen, fresh);
        return fresh;
    }

    RawResponse doPost(const std::string &path,
                       const Json &body,
                       const httplib::Headers &extra = httplib::Headers()) const
    {
        return executeWithRetry("POST", path, authHeaders(extra), body.dump(), "application/json");
    }

    RawResponse doPostShortTimeout(
        const std::string &path,
        const Json &body,
        const httplib::Headers &extra = httplib::Headers(),
        int timeoutMs = 1500) const
    {
        try {
            const httplib::Headers hdrs = authHeaders(extra);
            const std::string payload = body.dump();
            std::string curHost;
            int curPort = 0;
            auth->getEndpoint(curHost, curPort);
#ifdef _WIN32
            const int winSec = std::max(1, (timeoutMs + 999) / 1000);
            return wrapResult(executeWinHttp(
                curHost, curPort, "POST", path, hdrs, payload,
                "application/json", winSec));
#else
            const int sec = std::max(0, timeoutMs / 1000);
            const int usec = std::max(0, (timeoutMs % 1000) * 1000);
            std::unique_ptr<httplib::Client> cli;
            if (curPort == 443) {
#ifdef CPPHTTPLIB_SSL_ENABLED
                cli.reset(new httplib::Client("https://" + curHost));
#endif
            } else {
                cli.reset(new httplib::Client(curHost, curPort));
            }
            if (!cli) {
                return wrapResult(httplib::Result(nullptr, httplib::Error::Connection));
            }
            cli->set_connection_timeout(sec, usec);
            cli->set_read_timeout(sec, usec);
            cli->set_write_timeout(sec, usec);
            return wrapResult(
                executeHttplib(cli.get(), "POST", path, hdrs, payload, "application/json"));
#endif
        } catch (const std::exception &e) {
            RawResponse err;
            err.transportOk = false;
            err.transportError = e.what();
            return err;
        } catch (...) {
            RawResponse err;
            err.transportOk = false;
            err.transportError = "Unknown exception in short-timeout POST";
            return err;
        }
    }

    RawResponse doPatch(const std::string &path, const Json &body) const
    {
        return executeWithRetry("PATCH", path, authHeaders(), body.dump(), "application/json");
    }

    RawResponse doDelete(const std::string &path,
                         const httplib::Headers &extra = httplib::Headers()) const
    {
        return executeWithRetry("DELETE", path, authHeaders(extra));
    }

    template <typename T>
    static void populateError(const RawResponse &raw, ApiResult<T> &out)
    {
        out.ok = false;
        out.httpStatus = raw.status;
        out.retryAfterSec = raw.retryAfterSec;
        if (!raw.transportOk) {
            out.errorCode = "TRANSPORT_ERROR";
            out.errorMessage = raw.transportError;
            return;
        }
        if (raw.json.is_object()) {
            if (raw.json.contains("error") && raw.json["error"].is_string()) {
                out.errorCode = raw.json["error"].get<std::string>();
            } else if (raw.json.contains("error") &&
                       raw.json["error"].is_object() &&
                       raw.json["error"].contains("code") &&
                       raw.json["error"]["code"].is_string()) {
                out.errorCode = raw.json["error"]["code"].get<std::string>();
            } else {
                out.errorCode = "HTTP_ERROR";
            }
            std::string msg;
            if (raw.json.contains("message") &&
                raw.json["message"].is_string()) {
                msg = raw.json["message"].get<std::string>();
            } else if (raw.json.contains("error") &&
                       raw.json["error"].is_object() &&
                       raw.json["error"].contains("message") &&
                       raw.json["error"]["message"].is_string()) {
                msg = raw.json["error"]["message"].get<std::string>();
            }
            if (msg.empty() && raw.json.contains("error") &&
                raw.json["error"].is_string()) {
                msg = raw.json["error"].get<std::string>();
            }
            if (msg.empty()) {
                msg = raw.body;
            }
            out.errorMessage = msg;
        } else {
            out.errorCode = "HTTP_" + std::to_string(raw.status);
            out.errorMessage = raw.body;
        }
    }

#ifdef _WIN32
    static bool streamWinHttpSse(
        const std::shared_ptr<AuthState> &auth,
        const std::shared_ptr<SseRunner::State> &runnerState,
        std::uint64_t myGen,
        const std::string &targetHost,
        int targetPort,
        const std::string &path,
        std::uint64_t curSeq,
        const std::function<void(const SseEvent &)> &onEvent)
    {
        try {
            HINTERNET hSession = WinHttpOpen(
                L"octi-desktop/2.1",
                WINHTTP_ACCESS_TYPE_DEFAULT_PROXY,
                WINHTTP_NO_PROXY_NAME,
                WINHTTP_NO_PROXY_BYPASS,
                0);
            if (!hSession) {
                return false;
            }

            WinHttpSetTimeouts(hSession, 5000, 5000, 30000, 120000);

            std::wstring wideHost = toWide(targetHost);
            HINTERNET hConnect = WinHttpConnect(
                hSession, wideHost.c_str(), static_cast<INTERNET_PORT>(targetPort), 0);
            if (!hConnect) {
                WinHttpCloseHandle(hSession);
                return false;
            }

            std::wstring widePath = toWide(path);
            HINTERNET hRequest = WinHttpOpenRequest(
                hConnect,
                L"GET",
                widePath.c_str(),
                nullptr,
                WINHTTP_NO_REFERER,
                WINHTTP_DEFAULT_ACCEPT_TYPES,
                WINHTTP_FLAG_SECURE);
            if (!hRequest) {
                WinHttpCloseHandle(hConnect);
                WinHttpCloseHandle(hSession);
                return false;
            }

            {
                std::lock_guard<std::mutex> lock(runnerState->mutex);
                if (runnerState->stopRequested.load() ||
                    runnerState->generation.load() != myGen) {
                    WinHttpCloseHandle(hRequest);
                    WinHttpCloseHandle(hConnect);
                    WinHttpCloseHandle(hSession);
                    return false;
                }
                runnerState->activeRequest = hRequest;
            }

            std::string headerStr;
            httplib::Headers hdrs = auth->authHeaders();
            for (const auto &kv : hdrs) {
                headerStr += kv.first + ": " + kv.second + "\r\n";
            }
            headerStr += "Accept: text/event-stream\r\n";
            if (curSeq > 0) {
                headerStr += "Last-Event-ID: " + std::to_string(curSeq) + "\r\n";
            }
            std::wstring wideHeaders = toWide(headerStr);
            WinHttpAddRequestHeaders(
                hRequest,
                wideHeaders.c_str(),
                static_cast<DWORD>(wideHeaders.length()),
                WINHTTP_ADDREQ_FLAG_ADD | WINHTTP_ADDREQ_FLAG_REPLACE);

            BOOL sent = WinHttpSendRequest(
                hRequest,
                WINHTTP_NO_ADDITIONAL_HEADERS,
                0,
                WINHTTP_NO_REQUEST_DATA,
                0,
                0,
                0);
            if (!sent) {
                {
                    std::lock_guard<std::mutex> lock(runnerState->mutex);
                    runnerState->activeRequest = nullptr;
                }
                WinHttpCloseHandle(hRequest);
                WinHttpCloseHandle(hConnect);
                WinHttpCloseHandle(hSession);
                return false;
            }

            BOOL received = WinHttpReceiveResponse(hRequest, nullptr);
            if (!received) {
                {
                    std::lock_guard<std::mutex> lock(runnerState->mutex);
                    runnerState->activeRequest = nullptr;
                }
                WinHttpCloseHandle(hRequest);
                WinHttpCloseHandle(hConnect);
                WinHttpCloseHandle(hSession);
                return false;
            }

            DWORD statusCode = 0;
            DWORD statusSize = sizeof(statusCode);
            WinHttpQueryHeaders(
                hRequest,
                WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER,
                WINHTTP_HEADER_NAME_BY_INDEX,
                &statusCode,
                &statusSize,
                WINHTTP_NO_HEADER_INDEX);

            if (statusCode != 200) {
                if (statusCode >= 400 && statusCode < 500 && statusCode != 429) {
                    runnerState->stopRequested.store(true);
                }
                {
                    std::lock_guard<std::mutex> lock(runnerState->mutex);
                    runnerState->activeRequest = nullptr;
                }
                WinHttpCloseHandle(hRequest);
                WinHttpCloseHandle(hConnect);
                WinHttpCloseHandle(hSession);
                return (statusCode < 500);
            }

            std::string sseBuffer;
            bool terminalEventSeen = false;
            while (!runnerState->stopRequested.load() &&
                   runnerState->generation.load() == myGen) {
                DWORD bytesAvail = 0;
                if (!WinHttpQueryDataAvailable(hRequest, &bytesAvail) || bytesAvail == 0) {
                    break;
                }
                std::vector<char> buf(bytesAvail);
                DWORD bytesRead = 0;
                if (!WinHttpReadData(hRequest, buf.data(), bytesAvail, &bytesRead) || bytesRead == 0) {
                    break;
                }
                sseBuffer.append(buf.data(), bytesRead);
                std::vector<SseEvent> parsed =
                    OctiNetworkClient::parseSseBuffer(sseBuffer);
                for (std::size_t i = 0; i < parsed.size(); ++i) {
                    if (parsed[i].id > runnerState->lastId.load()) {
                        runnerState->lastId.store(parsed[i].id);
                    }
                    if (parsed[i].event == "closed") {
                        terminalEventSeen = true;
                    }
                    if (onEvent) {
                        onEvent(parsed[i]);
                    }
                    if (runnerState->stopRequested.load() ||
                        runnerState->generation.load() != myGen) {
                        break;
                    }
                }
                if (terminalEventSeen) {
                    break;
                }
            }

            {
                std::lock_guard<std::mutex> lock(runnerState->mutex);
                runnerState->activeRequest = nullptr;
            }
            WinHttpCloseHandle(hRequest);
            WinHttpCloseHandle(hConnect);
            WinHttpCloseHandle(hSession);
            return true;
        } catch (...) {
            {
                std::lock_guard<std::mutex> lock(runnerState->mutex);
                runnerState->activeRequest = nullptr;
            }
            return false;
        }
    }
#endif

    static bool streamHttplibSse(
        const std::shared_ptr<AuthState> &auth,
        const std::shared_ptr<SseRunner::State> &runnerState,
        std::uint64_t myGen,
        const std::string &targetHost,
        int targetPort,
        const std::string &path,
        std::uint64_t curSeq,
        const std::function<void(const SseEvent &)> &onEvent)
    {
        try {
            std::shared_ptr<httplib::Client> cli;
            if (targetPort == 443) {
#ifdef CPPHTTPLIB_SSL_ENABLED
                try {
                    cli.reset(new httplib::Client("https://" + targetHost));
                } catch (...) {
                    return false;
                }
#else
                return false;
#endif
            } else {
                try {
                    cli.reset(new httplib::Client(targetHost, targetPort));
                } catch (...) {
                    return false;
                }
            }
            if (!cli) {
                return false;
            }
            cli->set_connection_timeout(5, 0);
            cli->set_read_timeout(30, 0);
            cli->set_write_timeout(5, 0);

            {
                std::lock_guard<std::mutex> lock(runnerState->mutex);
                if (runnerState->stopRequested.load() ||
                    runnerState->generation.load() != myGen) {
                    return false;
                }
                runnerState->activeClient = cli;
            }

            httplib::Headers hdrs = auth->authHeaders();
            /*
             * SSE stays identity-coded: never add Accept-Encoding here.
             * Passing a content_receiver also stops httplib from injecting
             * its CPPHTTPLIB_ZLIB_SUPPORT default "gzip, deflate".
             */
            hdrs.emplace("Accept", "text/event-stream");
            if (curSeq > 0) {
                hdrs.emplace("Last-Event-ID", std::to_string(curSeq));
            }

            int httpStatus = 0;
            bool terminalEventSeen = false;
            std::string chunkBuffer;

            httplib::Result res = cli->Get(
                path, hdrs,
                [&runnerState, myGen, &httpStatus](const httplib::Response &resp) {
                    httpStatus = resp.status;
                    return !runnerState->stopRequested.load() &&
                           runnerState->generation.load() == myGen &&
                           resp.status == 200;
                },
                [&runnerState, myGen, &chunkBuffer, &terminalEventSeen, &onEvent](
                    const char *data, std::size_t len) {
                    if (runnerState->stopRequested.load() ||
                        runnerState->generation.load() != myGen) {
                        return false;
                    }
                    chunkBuffer.append(data, len);
                    std::vector<SseEvent> parsed =
                        OctiNetworkClient::parseSseBuffer(chunkBuffer);
                    for (std::size_t i = 0; i < parsed.size(); ++i) {
                        if (parsed[i].id > runnerState->lastId.load()) {
                            runnerState->lastId.store(parsed[i].id);
                        }
                        if (parsed[i].event == "closed") {
                            terminalEventSeen = true;
                        }
                        if (onEvent) {
                            onEvent(parsed[i]);
                        }
                        if (runnerState->stopRequested.load() ||
                            runnerState->generation.load() != myGen) {
                            break;
                        }
                    }
                    return !runnerState->stopRequested.load() &&
                           runnerState->generation.load() == myGen;
                });

            {
                std::lock_guard<std::mutex> lock(runnerState->mutex);
                runnerState->activeClient.reset();
            }

            if (terminalEventSeen || (httpStatus >= 400 && httpStatus < 500 && httpStatus != 429)) {
                runnerState->stopRequested.store(true);
            }
            return (httpStatus == 200);
        } catch (...) {
            {
                std::lock_guard<std::mutex> lock(runnerState->mutex);
                runnerState->activeClient.reset();
            }
            return false;
        }
    }

    void launchSseStream(
        SseRunner &runner,
        const std::string &basePath,
        std::uint64_t sinceSeq,
        std::function<void(const SseEvent &)> onEvent)
    {
        runner.stop();
        std::shared_ptr<SseRunner::State> runnerState = runner.state;
        std::shared_ptr<AuthState> authState = auth;
        std::uint64_t myGen = runnerState->generation.fetch_add(1) + 1;
        runnerState->stopRequested.store(false);
        runnerState->lastId.store(sinceSeq);
        runnerState->active.store(true);

        std::lock_guard<std::mutex> startLock(runnerState->mutex);
        runnerState->runningWorkers++;
        try {
            runnerState->worker = std::thread(
                [authState, runnerState, basePath, onEvent, myGen]() mutable {
                    try {
                        while (!runnerState->stopRequested.load() &&
                               runnerState->generation.load() == myGen) {
                            std::uint64_t curSeq = runnerState->lastId.load();
                            std::string path = basePath +
                                               (basePath.find('?') == std::string::npos
                                                    ? "?stream=1&since_seq="
                                                    : "&stream=1&since_seq=") +
                                               std::to_string(curSeq);
                            std::string lease = authState->currentRobotLeaseId();
                            if (!lease.empty()) {
                                path += "&lease_id=" + urlEncode(lease);
                            }

                            std::string curHost;
                            int curPort = 0;
                            authState->getEndpoint(curHost, curPort);

#ifdef _WIN32
                            if (curPort == 443) {
                                bool winHttpOk = streamWinHttpSse(
                                    authState, runnerState, myGen,
                                    curHost, curPort, path, curSeq, onEvent);
                                if (runnerState->stopRequested.load() ||
                                    runnerState->generation.load() != myGen) {
                                    break;
                                }
                                if (!winHttpOk && curHost == OCTI_SERVER_HOST && curPort == OCTI_SERVER_PORT) {
                                    streamHttplibSse(
                                        authState, runnerState, myGen,
                                        OCTI_SERVER_FALLBACK_HOST,
                                        OCTI_SERVER_FALLBACK_PORT, path, curSeq, onEvent);
                                }
                            } else {
                                streamHttplibSse(
                                    authState, runnerState, myGen,
                                    curHost, curPort, path, curSeq, onEvent);
                            }
#else
                            bool clientConstructed = false;
                            if (curPort == 443) {
#ifdef CPPHTTPLIB_SSL_ENABLED
                                clientConstructed = true;
                                streamHttplibSse(
                                    authState, runnerState, myGen,
                                    curHost, curPort, path, curSeq, onEvent);
#else
                                clientConstructed = false;
#endif
                            } else {
                                clientConstructed = true;
                                streamHttplibSse(
                                    authState, runnerState, myGen,
                                    curHost, curPort, path, curSeq, onEvent);
                            }
                            if (!clientConstructed && curHost == OCTI_SERVER_HOST && curPort == OCTI_SERVER_PORT) {
                                streamHttplibSse(
                                    authState, runnerState, myGen,
                                    OCTI_SERVER_FALLBACK_HOST,
                                    OCTI_SERVER_FALLBACK_PORT, path, curSeq, onEvent);
                            }
#endif

                            if (runnerState->stopRequested.load() ||
                                runnerState->generation.load() != myGen) {
                                break;
                            }

                            std::unique_lock<std::mutex> lock(runnerState->mutex);
                            runnerState->cv.wait_for(
                                lock, std::chrono::milliseconds(150),
                                [&runnerState, myGen]() {
                                    return runnerState->stopRequested.load() ||
                                           runnerState->generation.load() != myGen;
                                });
                        }
                    } catch (const std::exception &) {
                    } catch (...) {
                    }
                    onEvent = nullptr;
                    {
                        std::lock_guard<std::mutex> lock(runnerState->mutex);
                        if (runnerState->generation.load() == myGen) {
                            runnerState->active.store(false);
                            runnerState->workerThreadId = std::thread::id();
                        }
                        runnerState->runningWorkers--;
                    }
                    runnerState->cv.notify_all();
                });
            runnerState->workerThreadId = runnerState->worker.get_id();
        } catch (...) {
            runnerState->runningWorkers--;
            runnerState->active.store(false);
            throw;
        }
    }
};

/* ================================================================== */
/* OctiNetworkClient                                                  */
/* ================================================================== */

OctiNetworkClient::OctiNetworkClient()
    : _impl(new Impl(OCTI_SERVER_HOST, OCTI_SERVER_PORT)),
      _host(OCTI_SERVER_HOST),
      _port(OCTI_SERVER_PORT)
{
}

OctiNetworkClient::OctiNetworkClient(const std::string &host, int port)
    : _impl(new Impl(host, port)),
      _host(host),
      _port(port)
{
}

OctiNetworkClient::~OctiNetworkClient()
{
    stopEventStreams();
}

std::unique_ptr<OctiNetworkClient> OctiNetworkClient::createForLoopbackTest(
    int loopbackPort)
{
    return std::unique_ptr<OctiNetworkClient>(
        new OctiNetworkClient("127.0.0.1", loopbackPort));
}

const std::string &OctiNetworkClient::host() const
{
    return _host;
}

int OctiNetworkClient::port() const
{
    return _port;
}

void OctiNetworkClient::setEndpoint(const std::string &host, int port)
{
    _host = host;
    _port = port;
    {
        std::lock_guard<std::mutex> lock(_impl->tokenMutex);
        _impl->host = host;
        _impl->port = port;
        _impl->syncAuthStateLocked();
    }
    {
        std::lock_guard<std::mutex> poolLock(_impl->_restPoolMutex);
        ++_impl->_restPoolGeneration;
        _impl->_idleRestClients.clear();
    }
    _impl->clearEtagCache();
}

void OctiNetworkClient::clearHttpCache()
{
    _impl->clearEtagCache();
}

std::string OctiNetworkClient::buildUrl(const std::string &path) const
{
    std::string prefix;
    if (_port == 443 || (_host == "octi.selfso.com" && _port == 443)) {
        prefix = "https://" + _host;
    } else {
        prefix = "http://" + _host + ":" + std::to_string(_port);
    }
    if (path.empty()) {
        return prefix;
    }
    if (path.front() != '/') {
        return prefix + "/" + path;
    }
    return prefix + path;
}

void OctiNetworkClient::setSessionToken(const std::string &token)
{
    {
        std::lock_guard<std::mutex> lock(_impl->tokenMutex);
        _impl->sessionToken = token;
        if (!_impl->explicitClientType) {
            if (token.rfind("octi_bot_", 0) == 0) {
                _impl->clientType = "robot";
            } else {
                _impl->clientType = "desktop";
            }
        }
        _impl->syncAuthStateLocked();
    }
    _impl->clearEtagCache();
}

std::string OctiNetworkClient::sessionToken() const
{
    return _impl->currentToken();
}

void OctiNetworkClient::clearSessionToken()
{
    {
        std::lock_guard<std::mutex> lock(_impl->tokenMutex);
        _impl->sessionToken.clear();
        _impl->cachedProfile = PlayerProfileInfo();
        if (!_impl->explicitClientType) {
            _impl->clientType = "desktop";
        }
        _impl->syncAuthStateLocked();
    }
    _impl->clearEtagCache();
}

PlayerProfileInfo OctiNetworkClient::currentProfile() const
{
    std::lock_guard<std::mutex> lock(_impl->tokenMutex);
    return _impl->cachedProfile;
}

void OctiNetworkClient::setCurrentProfile(const PlayerProfileInfo &profile)
{
    std::lock_guard<std::mutex> lock(_impl->tokenMutex);
    _impl->cachedProfile = profile;
}

void OctiNetworkClient::setBotToken(const std::string &token)
{
    {
        std::lock_guard<std::mutex> lock(_impl->tokenMutex);
        _impl->sessionToken = token;
        if (!_impl->explicitClientType) {
            _impl->clientType = "robot";
        }
        _impl->syncAuthStateLocked();
    }
    _impl->clearEtagCache();
}

bool OctiNetworkClient::isRobotToken() const
{
    std::string tok = sessionToken();
    return tok.rfind("octi_bot_", 0) == 0;
}

void OctiNetworkClient::setClientType(const std::string &clientType)
{
    std::lock_guard<std::mutex> lock(_impl->tokenMutex);
    _impl->clientType = clientType;
    _impl->explicitClientType = true;
    _impl->syncAuthStateLocked();
}

std::string OctiNetworkClient::clientType() const
{
    return _impl->currentClientType();
}

void OctiNetworkClient::setRobotLeaseId(const std::string &leaseId)
{
    std::lock_guard<std::mutex> lock(_impl->tokenMutex);
    _impl->robotLeaseId = leaseId;
    _impl->syncAuthStateLocked();
}

std::string OctiNetworkClient::robotLeaseId() const
{
    return _impl->currentRobotLeaseId();
}

void OctiNetworkClient::clearRobotLeaseId()
{
    std::lock_guard<std::mutex> lock(_impl->tokenMutex);
    _impl->robotLeaseId.clear();
    _impl->syncAuthStateLocked();
}

void OctiNetworkClient::setRobotResourceGroup(const std::string &resourceGroup)
{
    std::lock_guard<std::mutex> lock(_impl->tokenMutex);
    _impl->robotResourceGroup = resourceGroup;
    _impl->syncAuthStateLocked();
}

std::string OctiNetworkClient::robotResourceGroup() const
{
    return _impl->currentRobotResourceGroup();
}

void OctiNetworkClient::clearRobotResourceGroup()
{
    std::lock_guard<std::mutex> lock(_impl->tokenMutex);
    _impl->robotResourceGroup.clear();
    _impl->syncAuthStateLocked();
}

namespace {

Json robotHostResourcesToJson(const RobotHostCapacity &r)
{
    Json budget = Json::object();
    budget["cpu_cores"] = r.budgetCpuCores;
    budget["gpu_streams"] = r.budgetGpuStreams;
    budget["ram_mib"] = r.budgetRamMiB;
    budget["vram_mib"] = r.budgetVramMiB;
    Json reservation = Json::object();
    reservation["cpu_threads"] = r.reserveCpuThreads;
    reservation["gpu_streams"] = r.reserveGpuStreams;
    reservation["static_ram_mib"] = r.reserveStaticRamMiB;
    reservation["scratch_ram_mib"] = r.reserveScratchRamMiB;
    reservation["static_vram_mib"] = r.reserveStaticVramMiB;
    reservation["scratch_vram_mib"] = r.reserveScratchVramMiB;
    Json out = Json::object();
    out["budget"] = std::move(budget);
    out["reservation"] = std::move(reservation);
    return out;
}

} // namespace

void OctiNetworkClient::setRobotHostResources(const RobotHostCapacity &resources)
{
    std::lock_guard<std::mutex> lock(_impl->tokenMutex);
    _impl->robotHostResources = resources;
    _impl->hasRobotHostResources = true;
}

bool OctiNetworkClient::robotHostResources(RobotHostCapacity &out) const
{
    std::lock_guard<std::mutex> lock(_impl->tokenMutex);
    if (!_impl->hasRobotHostResources) {
        return false;
    }
    out = _impl->robotHostResources;
    return true;
}

void OctiNetworkClient::clearRobotHostResources()
{
    std::lock_guard<std::mutex> lock(_impl->tokenMutex);
    _impl->robotHostResources = RobotHostCapacity();
    _impl->hasRobotHostResources = false;
}

void OctiNetworkClient::setRobotSupportedVariants(
    const std::vector<std::string> &supportedVariants)
{
    std::lock_guard<std::mutex> lock(_impl->tokenMutex);
    _impl->hasRobotSupportedVariants = true;
    std::vector<std::string> normalized;
    std::string err;
    if (normalizeSupportedVariants(supportedVariants, normalized, err)) {
        _impl->robotSupportedVariants = std::move(normalized);
    } else {
        _impl->robotSupportedVariants = supportedVariants;
    }
}

std::vector<std::string> OctiNetworkClient::robotSupportedVariants() const
{
    std::lock_guard<std::mutex> lock(_impl->tokenMutex);
    return _impl->robotSupportedVariants;
}

void OctiNetworkClient::clearRobotSupportedVariants()
{
    std::lock_guard<std::mutex> lock(_impl->tokenMutex);
    _impl->hasRobotSupportedVariants = false;
    _impl->robotSupportedVariants.clear();
}

void OctiNetworkClient::setRobotEngineVersion(const std::string &engineVersion)
{
    std::lock_guard<std::mutex> lock(_impl->tokenMutex);
    _impl->robotEngineVersion = engineVersion;
}

std::string OctiNetworkClient::robotEngineVersion() const
{
    std::lock_guard<std::mutex> lock(_impl->tokenMutex);
    return _impl->robotEngineVersion;
}

void OctiNetworkClient::clearRobotEngineVersion()
{
    std::lock_guard<std::mutex> lock(_impl->tokenMutex);
    _impl->robotEngineVersion.clear();
}

void OctiNetworkClient::setInstallId(const std::string &installId)
{
    _impl->setInstallId(installId);
}

std::string OctiNetworkClient::installId() const
{
    return _impl->currentInstallId();
}

void OctiNetworkClient::setInstallDeleteToken(const std::string &token)
{
    _impl->setInstallDeleteToken(token);
}

std::string OctiNetworkClient::installDeleteToken() const
{
    return _impl->currentInstallDeleteToken();
}

void OctiNetworkClient::setPresenceSessionId(const std::string &sessionId)
{
    _impl->setPresenceSessionId(sessionId);
}

std::string OctiNetworkClient::presenceSessionId() const
{
    return _impl->currentPresenceSessionId();
}

/* ---- 1..10: Health, Auth, Profile & Leaderboard ---- */

ApiResult<HealthInfo> OctiNetworkClient::fetchHealth()
{
    ApiResult<HealthInfo> res;
    Impl::RawResponse raw = _impl->doGet("/api/v1/health");
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data.status = raw.json.value("status", "");
    res.data.version = raw.json.value("version", "");
    res.data.uptimeSec =
        raw.json.value("uptime_sec", static_cast<std::int64_t>(0));
    res.data.activeTables =
        raw.json.value("active_tables", static_cast<std::int64_t>(0));
    res.data.onlinePlayers =
        raw.json.value("online_players", static_cast<std::int64_t>(0));
    res.data.protocolVersion =
        raw.json.value("protocol_version", OCTI_PROTOCOL_VERSION);
    res.data.minProtocolVersion =
        raw.json.value("min_protocol_version", OCTI_MIN_PROTOCOL_VERSION);
    res.data.arenaPolicy = parseServerArenaPolicyJson(raw.json);
    return res;
}

ApiResult<ServerArenaPolicySnapshot> OctiNetworkClient::fetchServerPolicy()
{
    ApiResult<ServerArenaPolicySnapshot> res;
    ApiResult<HealthInfo> health = fetchHealth();
    if (!health.ok) {
        res.ok = false;
        res.httpStatus = health.httpStatus;
        res.errorCode = health.errorCode;
        res.errorMessage = health.errorMessage;
        res.retryAfterSec = health.retryAfterSec;
        return res;
    }
    res.ok = true;
    res.httpStatus = health.httpStatus;
    res.data = health.data.arenaPolicy;
    return res;
}

ApiResult<std::vector<AuthProviderInfo>> OctiNetworkClient::fetchAuthProviders()
{
    ApiResult<std::vector<AuthProviderInfo>> res;
    Impl::RawResponse raw = _impl->doGet("/api/v1/auth/providers");
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    if (raw.json.contains("providers") && raw.json["providers"].is_array()) {
        const Json &arr = raw.json["providers"];
        for (std::size_t i = 0; i < arr.size(); ++i) {
            if (!arr[i].is_object()) {
                continue;
            }
            AuthProviderInfo info;
            info.name = arr[i].value("name", "");
            info.displayName = arr[i].value("display_name", "");
            if (arr[i].contains("client_ids") &&
                arr[i]["client_ids"].is_array()) {
                for (std::size_t k = 0; k < arr[i]["client_ids"].size(); ++k) {
                    if (arr[i]["client_ids"][k].is_string()) {
                        info.clientIds.push_back(
                            arr[i]["client_ids"][k].get<std::string>());
                    }
                }
            }
            res.data.push_back(info);
        }
    }
    return res;
}

ApiResult<SsoLoginData> OctiNetworkClient::loginWithSso(
    const std::string &provider,
    const std::string &token,
    const std::string &desiredHandle,
    bool isAccessToken)
{
    ApiResult<SsoLoginData> res;
    Json body;
    body["provider"] = provider;
    body["client_agent"] = "octi-desktop";
    if (isAccessToken) {
        body["access_token"] = token;
    } else {
        body["id_token"] = token;
    }

    Impl::RawResponse raw = _impl->doPost("/api/v1/auth/sso", body);
    if (!raw.transportOk || (raw.status != 200 && raw.status != 201) ||
        !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }

    res.ok = true;
    res.httpStatus = raw.status;
    res.data.sessionToken = raw.json.value("session_token", "");
    res.data.expiresAt =
        raw.json.value("expires_at", static_cast<std::int64_t>(0));
    res.data.isNewAccount =
        (raw.status == 201) || raw.json.value("created", false);
    if (raw.json.contains("profile")) {
        res.data.profile = parsePlayerProfile(raw.json["profile"]);
    }
    if (raw.json.contains("linked_identities")) {
        res.data.identities =
            parseLinkedIdentities(raw.json["linked_identities"]);
        res.data.profile.identities = res.data.identities;
    }

    if (!res.data.sessionToken.empty()) {
        setSessionToken(res.data.sessionToken);
    }

    if (!desiredHandle.empty() && !res.data.sessionToken.empty()) {
        ApiResult<PlayerProfileInfo> patched = updateMyProfile(desiredHandle);
        if (patched.ok) {
            res.data.profile = patched.data;
            res.data.profile.identities = res.data.identities;
        }
    }

    setCurrentProfile(res.data.profile);

    return res;
}

ApiResult<LinkIdentityData> OctiNetworkClient::linkIdentity(
    const std::string &provider,
    const std::string &idToken,
    const std::string &accessToken,
    bool forceRelink)
{
    ApiResult<LinkIdentityData> res;
    Json body;
    body["provider"] = provider;
    if (!accessToken.empty()) {
        body["access_token"] = accessToken;
    }
    if (!idToken.empty() || accessToken.empty()) {
        body["id_token"] = idToken;
    }
    if (forceRelink) {
        body["force_relink"] = true;
    }

    Impl::RawResponse raw = _impl->doPost("/api/v1/auth/link", body);
    if (!raw.transportOk) {
        Impl::populateError(raw, res);
        return res;
    }

    if (raw.status == 409 && raw.json.is_object()) {
        Impl::populateError(raw, res);
        res.data.conflictAlreadyLinked = true;
        if (raw.json.contains("existing_profile") &&
            raw.json["existing_profile"].is_object()) {
            res.data.existingProfile =
                parsePlayerProfile(raw.json["existing_profile"]);
        }
        return res;
    }

    if (raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }

    res.ok = true;
    res.httpStatus = raw.status;
    res.data.status = raw.json.value("status", "linked");
    if (raw.json.contains("linked_identities")) {
        res.data.identities =
            parseLinkedIdentities(raw.json["linked_identities"]);
    }
    return res;
}

ApiResult<LinkIdentityData> OctiNetworkClient::linkIdentity(
    const std::string &provider,
    const std::string &token,
    bool isAccessToken,
    bool forceRelink)
{
    return linkIdentity(provider,
                        isAccessToken ? "" : token,
                        isAccessToken ? token : "",
                        forceRelink);
}

ApiResult<UnlinkIdentityData> OctiNetworkClient::unlinkIdentity(
    const std::string &provider)
{
    ApiResult<UnlinkIdentityData> res;
    Impl::RawResponse raw =
        _impl->doDelete("/api/v1/auth/link/" + urlEncode(provider));
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data.status = raw.json.value("status", "unlinked");
    if (raw.json.contains("linked_identities")) {
        res.data.identities =
            parseLinkedIdentities(raw.json["linked_identities"]);
    }
    return res;
}

ApiResult<bool> OctiNetworkClient::logout()
{
    ApiResult<bool> res;
    Impl::RawResponse raw = _impl->doPost("/api/v1/auth/logout", Json::object());
    if (!raw.transportOk || raw.status != 200) {
        Impl::populateError(raw, res);
        return res;
    }
    clearSessionToken();
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = true;
    return res;
}

ApiResult<PlayerProfileInfo> OctiNetworkClient::fetchMyProfile()
{
    ApiResult<PlayerProfileInfo> res;
    Impl::RawResponse raw = _impl->doGet("/api/v1/profile/me");
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = parsePlayerProfile(raw.json);
    setCurrentProfile(res.data);
    return res;
}

ApiResult<PlayerProfileInfo> OctiNetworkClient::updateMyProfile(
    const std::string &handle,
    const std::string &avatarUrl,
    const std::string &displayName,
    const std::string &bio,
    const std::string &location,
    bool clearAvatar)
{
    ApiResult<PlayerProfileInfo> res;
    Json body = Json::object();
    if (!handle.empty()) {
        body["handle"] = handle;
    }
    if (!displayName.empty()) {
        body["display_name"] = displayName;
    }
    body["bio"] = bio;
    body["location"] = location;
    if (clearAvatar) {
        body["avatar_url"] = "";
    } else if (!avatarUrl.empty()) {
        body["avatar_url"] = avatarUrl;
    }
    Impl::RawResponse raw = _impl->doPatch("/api/v1/profile/me", body);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = parsePlayerProfile(raw.json);
    setCurrentProfile(res.data);
    return res;
}

ApiResult<PlayerProfileInfo> OctiNetworkClient::updateMyProfile(
    const std::string &handle,
    const std::string &avatarUrl,
    const std::string &displayName)
{
    ApiResult<PlayerProfileInfo> res;
    Json body = Json::object();
    if (!handle.empty()) {
        body["handle"] = handle;
    }
    if (!displayName.empty()) {
        body["display_name"] = displayName;
    }
    if (!avatarUrl.empty()) {
        body["avatar_url"] = avatarUrl;
    }
    Impl::RawResponse raw = _impl->doPatch("/api/v1/profile/me", body);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = parsePlayerProfile(raw.json);
    return res;
}

bool OctiNetworkClient::fetchAvatarBytes(const std::string &avatarUrl,
                                        std::string &outBytes,
                                        std::string &outContentType)
{
    outBytes.clear();
    outContentType.clear();
    if (avatarUrl.empty() || avatarUrl.rfind("data:", 0) == 0) {
        return false;
    }
    std::string path = avatarUrl;
    if (path.rfind("http://", 0) == 0 || path.rfind("https://", 0) == 0) {
        auto slash = path.find('/', 8);
        if (slash != std::string::npos) {
            path = path.substr(slash);
        } else {
            path = "/";
        }
    }
    if (path.empty() || path[0] != '/') {
        path = "/" + path;
    }
    Impl::RawResponse raw = _impl->doGet(path);
    if (!raw.transportOk || raw.status != 200) {
        return false;
    }
    outBytes = std::move(raw.body);
    outContentType = std::move(raw.contentType);
    return true;
}

ApiResult<PlayerProfileInfo> OctiNetworkClient::fetchPlayerProfile(
    const std::string &playerUuid)
{
    ApiResult<PlayerProfileInfo> res;
    Impl::RawResponse raw =
        _impl->doGet("/api/v1/players/" + urlEncode(playerUuid));
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = parsePlayerProfile(raw.json);
    return res;
}

ApiResult<std::vector<LeaderboardRow>> OctiNetworkClient::fetchLeaderboard(
    const std::string &mode,
    int limit,
    bool playedOnly)
{
    ApiResult<std::vector<LeaderboardRow>> res;
    std::string path = "/api/v1/leaderboard?mode=" +
                       urlEncode(mode.empty() ? std::string("overall") : mode) +
                       "&limit=" + std::to_string(limit);
    if (playedOnly) {
        path += "&played_only=1";
    }
    Impl::RawResponse raw = _impl->doGet(path);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    if (raw.json.contains("entries") && raw.json["entries"].is_array()) {
        const Json &arr = raw.json["entries"];
        for (std::size_t i = 0; i < arr.size(); ++i) {
            if (!arr[i].is_object()) {
                continue;
            }
            LeaderboardRow row;
            row.rank = arr[i].value("rank", static_cast<int>(i) + 1);
            row.uuid = arr[i].value("uuid", "");
            row.handle = arr[i].value("handle", "");
            row.displayName = arr[i].value("display_name", "");
            row.elo = arr[i].value("elo", 1200);
            row.gamesPlayed = arr[i].value("games_played", 0);
            row.wins = arr[i].value("wins", 0);
            row.losses = arr[i].value("losses", 0);
            row.draws = arr[i].value("draws", 0);
            row.ladderGames = arr[i].value("ladder_games", 0);
            row.ranked = arr[i].value("ranked", row.ladderGames > 0);
            row.winRate = arr[i].value("win_rate", 0.0);
            row.eloOverall = arr[i].value("elo_overall", 1200);
            if (arr[i].contains("ratings")) {
                row.ratings = parseLadderRatings(arr[i]["ratings"]);
            }
            res.data.push_back(row);
        }
    }
    return res;
}

ApiResult<RatingHistoryInfo> OctiNetworkClient::fetchRatingHistory(
    const std::string &actorUuid,
    bool isRobot,
    const std::string &ladder,
    std::int64_t fromSec)
{
    ApiResult<RatingHistoryInfo> res;
    if (actorUuid.empty()) {
        res.errorMessage = "actor uuid is empty";
        return res;
    }
    std::string path = std::string(isRobot ? "/api/v1/robots/"
                                           : "/api/v1/users/") +
                       urlEncode(actorUuid) + "/rating-history?ladder=" +
                       urlEncode(ladder.empty() ? std::string("OVERALL")
                                                : ladder) +
                       "&pool=" + (isRobot ? "2" : "both");
    if (fromSec > 0) {
        path += "&from=" + std::to_string(fromSec);
    }
    Impl::RawResponse raw = _impl->doGet(path);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    const Json &j = raw.json;
    RatingHistoryInfo &d = res.data;
    d.ladder = j.value("ladder", std::string("OVERALL"));
    d.uuid = j.value("uuid", "");
    d.handle = j.value("handle", "");
    d.isRobot = j.value("is_robot", isRobot);
    d.fromSec = j.value("from", static_cast<std::int64_t>(0));
    d.toSec = j.value("to", static_cast<std::int64_t>(0));
    if (j.contains("pool1_summary")) {
        d.pool1Summary = parseRatingHistorySummary(j["pool1_summary"]);
    }
    if (j.contains("pool2_summary")) {
        d.pool2Summary = parseRatingHistorySummary(j["pool2_summary"]);
    } else if (j.contains("summary")) {
        d.pool2Summary = parseRatingHistorySummary(j["summary"]);
    }
    if (j.contains("pool1")) {
        d.pool1 = parseRatingHistoryPoints(j["pool1"]);
    }
    if (j.contains("pool2")) {
        d.pool2 = parseRatingHistoryPoints(j["pool2"]);
    } else if (j.contains("history")) {
        d.pool2 = parseRatingHistoryPoints(j["history"]);
    }
    return res;
}

/* ---- 11..22: Lobby, Tables & Matchmaking ---- */

ApiResult<LobbyStateData> OctiNetworkClient::fetchLobbyState()
{
    ApiResult<LobbyStateData> res;
    Impl::RawResponse raw = _impl->doGet("/api/v1/lobby/state");
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    if (raw.json.contains("players") && raw.json["players"].is_array()) {
        const Json &pl = raw.json["players"];
        for (std::size_t i = 0; i < pl.size(); ++i) {
            if (!pl[i].is_object()) {
                continue;
            }
            res.data.players.push_back(parseLobbyPlayerInfoJson(pl[i]));
        }
    }
    if (raw.json.contains("tables") && raw.json["tables"].is_array()) {
        const Json &tb = raw.json["tables"];
        for (std::size_t i = 0; i < tb.size(); ++i) {
            res.data.tables.push_back(parseTableSummaryJson(tb[i]));
        }
    }
    if (raw.json.contains("recent_chat") && raw.json["recent_chat"].is_array()) {
        const Json &ch = raw.json["recent_chat"];
        for (std::size_t i = 0; i < ch.size(); ++i) {
            if (!ch[i].is_object()) {
                continue;
            }
            res.data.recentChat.push_back(
                OctiNetworkClient::parseLobbyChatEntry(ch[i].dump()));
        }
    }
    res.data.latestSeq =
        raw.json.value("latest_seq", static_cast<std::int64_t>(0));
    return res;
}

ApiResult<PresenceHeartbeatData> OctiNetworkClient::sendPresenceHeartbeat(
    const PresenceHeartbeatRequest &req)
{
    ApiResult<PresenceHeartbeatData> res;
    std::string sid = !req.sessionId.empty() ? req.sessionId : presenceSessionId();
    Json body = Json::object();
    if (!sid.empty()) {
        body["session_id"] = sid;
    }
    body["activity"] = req.activity.empty() ? "IN_LOBBY" : req.activity;
    body["activity_detail"] = req.activityDetail;
    body["local_mode"] = req.localMode;
    body["local_opponent"] = req.localOpponent;
    body["visible"] = req.visible;
    body["interactive"] = req.interactive;
    std::string rg = !req.resourceGroup.empty() ? req.resourceGroup
                                                : robotResourceGroup();
    if (!rg.empty()) {
        body["resource_group"] = rg;
    }
    RobotHostCapacity hostRes;
    if (robotHostResources(hostRes)) {
        body["host_resources"] = robotHostResourcesToJson(hostRes);
    }

    httplib::Headers extra;
    if (!sid.empty()) {
        extra.emplace("X-Octi-Session-Id", sid);
    }

    Impl::RawResponse raw =
        _impl->doPost("/api/v1/lobby/presence/heartbeat", body, extra);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data.ok = raw.json.value("ok", true);
    res.data.status = raw.json.value("status", "IN_LOBBY");
    std::string rawAct = raw.json.value("activity", "");
    res.data.activity =
        rawAct.empty() ? defaultActivityForStatus(res.data.status) : rawAct;
    res.data.activityDetail = raw.json.value("activity_detail", "");
    res.data.localMode = raw.json.value("local_mode", "");
    res.data.localOpponent = raw.json.value("local_opponent", "");
    if (raw.json.contains("tab_visible") && raw.json["tab_visible"].is_boolean()) {
        res.data.tabVisible = raw.json["tab_visible"].get<bool>();
    } else {
        res.data.tabVisible = req.visible;
    }
    res.data.activeSessions = raw.json.value("active_sessions", 1);
    return res;
}

ApiResult<PresenceHeartbeatData> OctiNetworkClient::sendPresenceHeartbeat(
    const std::string &activity,
    const std::string &activityDetail,
    const std::string &localMode,
    const std::string &localOpponent,
    bool visible,
    bool interactive)
{
    PresenceHeartbeatRequest req;
    req.sessionId = presenceSessionId();
    req.activity = activity;
    req.activityDetail = activityDetail;
    req.localMode = localMode;
    req.localOpponent = localOpponent;
    req.visible = visible;
    req.interactive = interactive;
    return sendPresenceHeartbeat(req);
}

ApiResult<PresenceLeaveData> OctiNetworkClient::sendPresenceLeave(
    const std::string &sessionId,
    const std::string &reason)
{
    ApiResult<PresenceLeaveData> res;
    std::string sid = !sessionId.empty() ? sessionId : presenceSessionId();
    Json body = Json::object();
    if (!sid.empty()) {
        body["session_id"] = sid;
    }
    body["client_type"] = clientType();
    body["reason"] = reason.empty() ? "app_close" : reason;

    httplib::Headers extra;
    if (!sid.empty()) {
        extra.emplace("X-Octi-Session-Id", sid);
    }

    Impl::RawResponse raw =
        _impl->doPostShortTimeout("/api/v1/lobby/presence/leave", body, extra, 1500);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data.ok = raw.json.value("ok", true);
    res.data.online = raw.json.value("online", false);
    res.data.remainingSessions = raw.json.value("remaining_sessions", 0);
    return res;
}

LobbyPlayerInfo OctiNetworkClient::parsePresenceSseEvent(
    const std::string &dataJson)
{
    if (dataJson.empty()) {
        return LobbyPlayerInfo();
    }
    Json j = Json::parse(dataJson, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        return LobbyPlayerInfo();
    }
    return parseLobbyPlayerInfoJson(j);
}

LobbyChatEntry OctiNetworkClient::parseLobbyChatEntry(
    const std::string &dataJson)
{
    LobbyChatEntry c;
    if (dataJson.empty()) {
        return c;
    }
    Json j = Json::parse(dataJson, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        return c;
    }
    c.seq = jsonInt64Field(j, "seq", 0);
    const std::int64_t createdMs = jsonInt64Field(j, "created_at_ms", 0);
    const std::int64_t rawAtMs = jsonInt64Field(j, "at_ms", 0);
    c.createdAtMs = (createdMs > 0) ? createdMs : rawAtMs;
    c.atMs = c.createdAtMs;
    c.playerUuid = jsonStringField(j, "player_uuid", "");
    c.handle = jsonStringField(j, "handle", "");
    c.text = jsonStringField(j, "text", "");
    c.isRobot = jsonBoolField(j, "is_robot", false);
    c.robotUuid = jsonStringField(j, "robot_uuid", "");
    c.ownerUuid = jsonStringField(j, "owner_uuid", "");
    c.ownerHandle = jsonStringField(j, "owner_handle", "");
    c.isSystem = jsonBoolField(j, "is_system", false);
    if (c.isSystem && c.handle.empty()) {
        c.handle = "system";
    }
    if (j.contains("announcement")) {
        if (j["announcement"].is_object()) {
            c.announcementJson = j["announcement"].dump();
        } else if (j["announcement"].is_string()) {
            const std::string rawAnn = j["announcement"].get<std::string>();
            if (!rawAnn.empty()) {
                Json parsedAnn = Json::parse(rawAnn, nullptr, false);
                if (!parsedAnn.is_discarded() && parsedAnn.is_object()) {
                    c.announcementJson = parsedAnn.dump();
                }
            }
        }
    }
    return c;
}

TableSummaryInfo OctiNetworkClient::parseTableSummary(
    const std::string &dataJson)
{
    if (dataJson.empty()) {
        return TableSummaryInfo();
    }
    Json j = Json::parse(dataJson, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        return TableSummaryInfo();
    }
    return parseTableSummaryJson(j);
}

ChallengeInfo OctiNetworkClient::parseChallenge(
    const std::string &dataJson)
{
    if (dataJson.empty()) {
        return ChallengeInfo();
    }
    Json j = Json::parse(dataJson, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        return ChallengeInfo();
    }
    return parseChallengeJson(j);
}

GameViewData OctiNetworkClient::parseGameView(
    const std::string &dataJson)
{
    if (dataJson.empty()) {
        return GameViewData();
    }
    Json j = Json::parse(dataJson, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        return GameViewData();
    }
    return parseGameViewJson(j);
}

GameEventData OctiNetworkClient::parseGameEvent(
    const std::string &dataJson)
{
    if (dataJson.empty()) {
        return GameEventData();
    }
    Json j = Json::parse(dataJson, nullptr, false);
    if (j.is_discarded() || !j.is_object()) {
        return GameEventData();
    }
    return parseGameEventJson(j);
}

ApiResult<std::int64_t> OctiNetworkClient::postLobbyChat(
    const std::string &text)
{
    ApiResult<std::int64_t> res;
    Json body;
    body["text"] = text;
    Impl::RawResponse raw = _impl->doPost("/api/v1/lobby/chat", body);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = raw.json.value("seq", static_cast<std::int64_t>(0));
    return res;
}

ApiResult<std::vector<TableSummaryInfo>> OctiNetworkClient::listTables(
    bool includeFinished)
{
    ApiResult<std::vector<TableSummaryInfo>> res;
    std::string path =
        includeFinished ? "/api/v1/tables?include_finished=1" : "/api/v1/tables";
    Impl::RawResponse raw = _impl->doGet(path);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    if (raw.json.contains("tables") && raw.json["tables"].is_array()) {
        const Json &arr = raw.json["tables"];
        for (std::size_t i = 0; i < arr.size(); ++i) {
            res.data.push_back(parseTableSummaryJson(arr[i]));
        }
    }
    return res;
}

ApiResult<CreateTableResponse> OctiNetworkClient::createTable(
    const CreateTableRequest &req)
{
    ApiResult<CreateTableResponse> res;
    Json body;
    std::string mode = req.mode;
    int bases = req.bases;
    bool sp = req.superProngs;
    bool ed = req.edgeless;
    bool tp = req.twoPrincipals;
    {
        const std::string um = toUpperAscii(mode);
        if (um == "4P2") {
            tp = true;
            mode = "4P2";
            bases = 3;
        } else if ((um == "4P" || um == "4") && tp) {
            mode = "4P2";
            bases = 3;
        } else if (um != "4P" && um != "4" && um != "4P2") {
            tp = false;
        }
    }
    if (!req.variant.empty()) {
        OctiGameMode vm = GAME_MODE_2;
        int vb = 3;
        bool vsp = false;
        bool ved = false;
        bool vtp = false;
        if (parseOctiVariantCode(req.variant, vm, vb, vsp, ved, vtp)) {
            tp = (vm == GAME_MODE_4) && (vtp || req.twoPrincipals);
            mode = (vm == GAME_MODE_OFK) ? "OFK"
                 : (vm == GAME_MODE_4)   ? (tp ? "4P2" : "4P")
                                         : "2P";
            bases = vb;
            sp = vsp;
            ed = ved;
            body["variant"] = octiVariantCode(vm, vb, vsp, ved, tp);
        } else {
            body["variant"] = req.variant;
        }
    }
    body["mode"] = mode;
    if (tp) {
        body["principals"] = 2;
    }
    body["bases"] = bases;
    body["super_prongs"] = sp;
    body["edgeless"] = ed;
    body["allow_robots"] = req.allowRobots;
    body["rated"] = req.rated;
    body["allow_takeback"] = req.allowTakeback;
    body["observer_policy"] = req.observerPolicy;
    body["seat"] = req.seat;
    if (!req.passcode.empty()) {
        body["passcode"] = req.passcode;
    }
    if (req.noProgressDraw >= 0) {
        body["no_progress_draw"] = req.noProgressDraw;
    }
    if (req.maxPliesPerGame >= 0) {
        body["max_plies_per_game"] = req.maxPliesPerGame;
    }
    if (req.timeControlEnabled && req.initialMs > 0) {
        Json tc;
        tc["initial_ms"] = req.initialMs;
        tc["increment_ms"] = req.incrementMs;
        tc["disconnect_grace_ms"] = req.disconnectGraceMs;
        body["time_control"] = tc;
    } else {
        body["time_control"] = "untimed";
    }

    Impl::RawResponse raw = _impl->doPost("/api/v1/tables", body);
    if (!raw.transportOk || (raw.status != 201 && raw.status != 200) ||
        !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data.roomId = raw.json.value("room_id", "");
    res.data.seat = raw.json.value("seat", 1);
    return res;
}

ApiResult<JoinTableResponse> OctiNetworkClient::joinTable(
    const std::string &roomId,
    int seat,
    const std::string &passcode)
{
    ApiResult<JoinTableResponse> res;
    Json body;
    body["seat"] = seat;
    if (!passcode.empty()) {
        body["passcode"] = passcode;
    }
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/tables/" + urlEncode(roomId) + "/join", body);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data.roomId = raw.json.value("room_id", roomId);
    res.data.seat = raw.json.value("seat", seat);
    res.data.gameStarted = raw.json.value("game_started", false);
    return res;
}

ApiResult<bool> OctiNetworkClient::leaveTable(const std::string &roomId,
                                              bool abortIfPly0)
{
    ApiResult<bool> res;
    Json body = abortIfPly0 ? Json{{"abort_if_ply0", true}} : Json::object();
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/tables/" + urlEncode(roomId) + "/leave", body);
    if (!raw.transportOk || raw.status != 200) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = true;
    return res;
}

ApiResult<bool> OctiNetworkClient::vacateSeat(const std::string &roomId)
{
    ApiResult<bool> res;
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/tables/" + urlEncode(roomId) + "/vacate", Json::object());
    if (!raw.transportOk || raw.status != 200) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = true;
    return res;
}

ApiResult<bool> OctiNetworkClient::purgeTable(const std::string &roomId)
{
    ApiResult<bool> res;
    Impl::RawResponse raw =
        _impl->doDelete("/api/v1/tables/" + urlEncode(roomId));
    if (!raw.transportOk || raw.status != 200) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = true;
    return res;
}

ApiResult<bool> OctiNetworkClient::kickSeat(
    const std::string &roomId,
    const std::string &targetPlayerUuid)
{
    ApiResult<bool> res;
    Json body;
    body["target"] = targetPlayerUuid;
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/tables/" + urlEncode(roomId) + "/kick", body);
    if (!raw.transportOk || raw.status != 200) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = true;
    return res;
}

ApiResult<bool> OctiNetworkClient::kickSeat(
    const std::string &roomId,
    int seat)
{
    ApiResult<GameViewData> gv = fetchGameView(roomId);
    if (!gv.ok) {
        ApiResult<bool> res;
        res.ok = false;
        res.httpStatus = gv.httpStatus;
        res.errorCode = gv.errorCode;
        res.errorMessage = gv.errorMessage;
        return res;
    }
    for (std::size_t i = 0; i < gv.data.seats.size(); ++i) {
        if (gv.data.seats[i].seat == seat &&
            !gv.data.seats[i].playerUuid.empty()) {
            return kickSeat(roomId, gv.data.seats[i].playerUuid);
        }
    }
    return kickSeat(roomId, std::string());
}

ApiResult<bool> OctiNetworkClient::observeTable(
    const std::string &roomId,
    const std::string &passcode)
{
    ApiResult<bool> res;
    Json body = Json::object();
    if (!passcode.empty()) {
        body["passcode"] = passcode;
    }
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/tables/" + urlEncode(roomId) + "/observe", body);
    if (!raw.transportOk || raw.status != 200) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = true;
    return res;
}

ApiResult<bool> OctiNetworkClient::unobserveTable(const std::string &roomId)
{
    ApiResult<bool> res;
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/tables/" + urlEncode(roomId) + "/unobserve", Json::object());
    if (!raw.transportOk || raw.status != 200) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = true;
    return res;
}

ApiResult<bool> OctiNetworkClient::enqueueMatchmaking(
    const MatchmakingRequest &req)
{
    ApiResult<bool> res;
    Json body;
    std::string mode = req.mode;
    int bases = req.bases;
    bool sp = req.superProngs;
    bool ed = req.edgeless;
    bool tp = req.twoPrincipals;
    {
        const std::string um = toUpperAscii(mode);
        if (um == "4P2") {
            tp = true;
            mode = "4P2";
            bases = 3;
        } else if ((um == "4P" || um == "4") && tp) {
            mode = "4P2";
            bases = 3;
        } else if (um != "4P" && um != "4" && um != "4P2") {
            tp = false;
        }
    }
    if (!req.variant.empty()) {
        OctiGameMode vm = GAME_MODE_2;
        int vb = 3;
        bool vsp = false;
        bool ved = false;
        bool vtp = false;
        if (parseOctiVariantCode(req.variant, vm, vb, vsp, ved, vtp)) {
            tp = (vm == GAME_MODE_4) && (vtp || req.twoPrincipals);
            mode = (vm == GAME_MODE_OFK) ? "OFK"
                 : (vm == GAME_MODE_4)   ? (tp ? "4P2" : "4P")
                                         : "2P";
            bases = vb;
            sp = vsp;
            ed = ved;
            body["variant"] = octiVariantCode(vm, vb, vsp, ved, tp);
        } else {
            body["variant"] = req.variant;
        }
    }
    body["mode"] = mode;
    if (tp) {
        body["principals"] = 2;
    }
    body["bases"] = bases;
    body["super_prongs"] = sp;
    body["edgeless"] = ed;
    body["allow_robots"] = req.allowRobots;
    if (req.timeControlEnabled && req.initialMs > 0) {
        Json tc;
        tc["initial_ms"] = req.initialMs;
        tc["increment_ms"] = req.incrementMs;
        body["time_control"] = tc;
    } else {
        body["time_control"] = "untimed";
    }
    Impl::RawResponse raw =
        _impl->doPost("/api/v1/matchmaking/enqueue", body);
    if (!raw.transportOk || raw.status != 200) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = true;
    return res;
}

ApiResult<bool> OctiNetworkClient::dequeueMatchmaking()
{
    ApiResult<bool> res;
    Impl::RawResponse raw =
        _impl->doPost("/api/v1/matchmaking/dequeue", Json::object());
    if (!raw.transportOk || raw.status != 200) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = true;
    return res;
}

ApiResult<MatchmakingStatusData> OctiNetworkClient::fetchMatchmakingStatus()
{
    ApiResult<MatchmakingStatusData> res;
    Impl::RawResponse raw = _impl->doGet("/api/v1/matchmaking/status");
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data.queued = raw.json.value("queued", false);
    res.data.waitedMs =
        raw.json.value("waited_ms", static_cast<std::int64_t>(0));
    res.data.window = raw.json.value("window", 0);
    res.data.rating = raw.json.value("rating", 1200);
    res.data.matchedRoomId = raw.json.value("matched_room_id", "");
    return res;
}

/* ---- Direct Player/Robot Challenges ---- */

ApiResult<CreateChallengeResponse> OctiNetworkClient::createChallenge(
    const CreateChallengeRequest &req)
{
    ApiResult<CreateChallengeResponse> res;
    Json body = Json::object();
    if (!req.targetUuid.empty()) {
        body["target_uuid"] = req.targetUuid;
    }
    if (!req.targetHandle.empty()) {
        body["target_handle"] = req.targetHandle;
    }

    std::string mode = req.mode;
    int bases = req.bases;
    bool sp = req.superProngs;
    bool ed = req.edgeless;
    bool tp = req.twoPrincipals;
    {
        const std::string um = toUpperAscii(mode);
        if (um == "4P2") {
            tp = true;
            mode = "4P2";
            bases = 3;
        } else if ((um == "4P" || um == "4") && tp) {
            mode = "4P2";
            bases = 3;
        } else if (um != "4P" && um != "4" && um != "4P2") {
            tp = false;
        }
    }
    if (!req.variant.empty()) {
        OctiGameMode vm = GAME_MODE_2;
        int vb = 3;
        bool vsp = false;
        bool ved = false;
        bool vtp = false;
        if (parseOctiVariantCode(req.variant, vm, vb, vsp, ved, vtp)) {
            tp = (vm == GAME_MODE_4) && (vtp || req.twoPrincipals);
            mode = (vm == GAME_MODE_OFK) ? "OFK"
                 : (vm == GAME_MODE_4)   ? (tp ? "4P2" : "4P")
                                         : "2P";
            bases = vb;
            sp = vsp;
            ed = ved;
            body["variant"] = octiVariantCode(vm, vb, vsp, ved, tp);
        } else {
            body["variant"] = req.variant;
        }
    }
    body["mode"] = mode;
    if (tp) {
        body["principals"] = 2;
    }
    body["bases"] = bases;
    body["super_prongs"] = sp;
    body["edgeless"] = ed;
    body["rated"] = req.rated;
    if (req.timeControlEnabled && req.initialMs > 0) {
        Json tc;
        tc["enabled"] = true;
        tc["initial_ms"] = req.initialMs;
        tc["increment_ms"] = req.incrementMs;
        tc["disconnect_grace_ms"] = req.disconnectGraceMs;
        body["time_control"] = tc;
    } else {
        body["time_control"] = "untimed";
    }

    Impl::RawResponse raw = _impl->doPost("/api/v1/challenges", body);
    if (!raw.transportOk || (raw.status != 201 && raw.status != 200) ||
        !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data.challenge = parseChallengeJson(raw.json);
    return res;
}

ApiResult<ListChallengesResponse> OctiNetworkClient::listChallenges()
{
    ApiResult<ListChallengesResponse> res;
    Impl::RawResponse raw = _impl->doGet("/api/v1/challenges");
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    if (raw.json.contains("incoming") && raw.json["incoming"].is_array()) {
        const Json &inc = raw.json["incoming"];
        for (std::size_t i = 0; i < inc.size(); ++i) {
            if (inc[i].is_object()) {
                res.data.incoming.push_back(parseChallengeJson(inc[i]));
            }
        }
    }
    if (raw.json.contains("outgoing") && raw.json["outgoing"].is_array()) {
        const Json &out = raw.json["outgoing"];
        for (std::size_t i = 0; i < out.size(); ++i) {
            if (out[i].is_object()) {
                res.data.outgoing.push_back(parseChallengeJson(out[i]));
            }
        }
    }
    return res;
}

ApiResult<AcceptChallengeResponse> OctiNetworkClient::acceptChallenge(
    const std::string &challengeId)
{
    ApiResult<AcceptChallengeResponse> res;
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/challenges/" + urlEncode(challengeId) + "/accept",
        Json::object());
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data.challengeId = raw.json.value("challenge_id", challengeId);
    res.data.roomId = raw.json.value("room_id", std::string(""));
    if (raw.json.contains("challenge") && raw.json["challenge"].is_object()) {
        res.data.challenge = parseChallengeJson(raw.json["challenge"]);
    }
    if (res.data.challenge.challengeId.empty()) {
        res.data.challenge.challengeId = res.data.challengeId;
    }
    if (res.data.challenge.roomId.empty()) {
        res.data.challenge.roomId = res.data.roomId;
    }
    return res;
}

ApiResult<bool> OctiNetworkClient::rejectChallenge(
    const std::string &challengeId,
    const std::string &reason)
{
    ApiResult<bool> res;
    Json body = Json::object();
    if (!reason.empty()) {
        body["reason"] = reason;
    }
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/challenges/" + urlEncode(challengeId) + "/reject",
        body);
    if (!raw.transportOk || raw.status != 200) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = true;
    return res;
}

ApiResult<bool> OctiNetworkClient::cancelChallenge(
    const std::string &challengeId)
{
    ApiResult<bool> res;
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/challenges/" + urlEncode(challengeId) + "/cancel",
        Json::object());
    if (!raw.transportOk || raw.status != 200) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = true;
    return res;
}

/* ---- 23..30: Live Game, Chat & Moderation ---- */

ApiResult<GameViewData> OctiNetworkClient::fetchGameView(
    const std::string &roomId)
{
    ApiResult<GameViewData> res;
    Impl::RawResponse raw =
        _impl->doGet("/api/v1/games/" + urlEncode(roomId));
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = parseGameViewJson(raw.json);
    return res;
}

ApiResult<MoveSubmitData> OctiNetworkClient::submitMove(
    const std::string &roomId,
    const std::string &moveStr)
{
    return submitMove(roomId, moveStr, MoveTelemetryData());
}

ApiResult<MoveSubmitData> OctiNetworkClient::submitMove(
    const std::string &roomId,
    const std::string &moveStr,
    const MoveTelemetryData &telemetry)
{
    ApiResult<MoveSubmitData> res;
    Json body;
    body["move"] = moveStr;
    if (telemetry.present) {
        Json ai;
        ai["depth"] = telemetry.depth;
        ai["nodes"] = telemetry.nodes;
        ai["score"] = telemetry.score;
        ai["elapsed_ms"] = telemetry.elapsedMs;
        body["ai"] = ai;
    }
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/games/" + urlEncode(roomId) + "/move", body);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data.move = raw.json.value("move", moveStr);
    res.data.clockMs =
        raw.json.value("clock_ms", static_cast<std::int64_t>(-1));
    res.data.elapsedMs =
        raw.json.value("elapsed_ms", static_cast<std::int64_t>(0));
    res.data.gameOver = raw.json.value("game_over", false);
    res.data.seq = raw.json.value("seq", static_cast<std::int64_t>(0));
    return res;
}

ApiResult<bool> OctiNetworkClient::resignGame(const std::string &roomId)
{
    ApiResult<bool> res;
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/games/" + urlEncode(roomId) + "/resign", Json::object());
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = raw.json.value("game_over", true);
    return res;
}

ApiResult<GameActionData> OctiNetworkClient::abortGame(
    const std::string &roomId)
{
    return submitGameAction(roomId, "abort");
}

ApiResult<GameActionData> OctiNetworkClient::submitGameAction(
    const std::string &roomId,
    const std::string &action)
{
    ApiResult<GameActionData> res;
    Json body;
    body["action"] = action;
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/games/" + urlEncode(roomId) + "/action", body);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data.action = raw.json.value("action", action);
    res.data.roomId = raw.json.value("room_id", roomId);
    res.data.gameOver = raw.json.value("game_over", false);
    res.data.stoodUpPly0 = raw.json.value("stood_up_ply0", false);
    res.data.detail = raw.json.value("detail", "");
    res.data.seq = raw.json.value("seq", static_cast<std::int64_t>(0));
    return res;
}

ApiResult<std::int64_t> OctiNetworkClient::postGameChat(
    const std::string &roomId,
    const std::string &scope,
    const std::string &text)
{
    ApiResult<std::int64_t> res;
    Json body;
    body["scope"] = toLowerAscii(scope.empty() ? "all" : scope);
    body["text"] = text;
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/games/" + urlEncode(roomId) + "/chat", body);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = raw.json.value("seq", static_cast<std::int64_t>(0));
    return res;
}

ApiResult<bool> OctiNetworkClient::banObserver(
    const std::string &roomId,
    const std::string &targetPlayerUuid,
    const std::string &reason)
{
    ApiResult<bool> res;
    Json body;
    body["target"] = targetPlayerUuid;
    if (!reason.empty()) {
        body["reason"] = reason;
    }
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/games/" + urlEncode(roomId) + "/ban", body);
    if (!raw.transportOk || raw.status != 200) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = true;
    return res;
}

ApiResult<bool> OctiNetworkClient::muteParticipant(
    const std::string &roomId,
    const std::string &targetPlayerUuid,
    bool muteChat)
{
    ApiResult<bool> res;
    Json body;
    body["target"] = targetPlayerUuid;
    body["mute_chat"] = muteChat;
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/games/" + urlEncode(roomId) + "/mute", body);
    if (!raw.transportOk || raw.status != 200) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = true;
    return res;
}

ApiResult<RoomSettingsData> OctiNetworkClient::updateRoomSettings(
    const std::string &roomId,
    const std::string &observerPolicy)
{
    ApiResult<RoomSettingsData> res;
    Json body = Json::object();
    if (!observerPolicy.empty()) {
        body["observer_policy"] = observerPolicy;
    }
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/games/" + urlEncode(roomId) + "/settings", body);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data.observerPolicy =
        raw.json.value("observer_policy", observerPolicy);
    res.data.seq = raw.json.value("seq", static_cast<std::int64_t>(0));
    return res;
}

/* ---- 33..35: Game Archive & .octi Transcript ---- */

ApiResult<ArchivedGamesPage> OctiNetworkClient::listArchivedGames(
    const std::string &mode,
    const std::string &playerUuid,
    int limit,
    int offset)
{
    return listArchivedGames(mode, playerUuid, "", limit, offset);
}

ApiResult<ArchivedGamesPage> OctiNetworkClient::listArchivedGames(
    const std::string &mode,
    const std::string &playerUuid,
    const std::string &robotUuid,
    int limit,
    int offset)
{
    ApiResult<ArchivedGamesPage> res;
    std::string path = "/api/v1/archive/games?limit=" +
                       std::to_string(limit) +
                       "&offset=" + std::to_string(offset);
    if (!mode.empty()) {
        std::string u = mode;
        for (std::size_t i = 0; i < u.size(); ++i) {
            if (u[i] >= 'a' && u[i] <= 'z') {
                u[i] = static_cast<char>(u[i] - 'a' + 'A');
            }
        }
        OctiGameMode pm = GAME_MODE_2;
        int pb = 3;
        bool psp = false;
        bool ped = false;
        bool ptp = false;
        if (u == "2P" || u == "2P_ALL") {
            path += "&mode=2P";
        } else if (u == "4P_ALL") {
            path += "&mode=4P";
        } else if (u == "4P2_ALL") {
            path += "&mode=4P2";
        } else if (parseOctiVariantCode(u, pm, pb, psp, ped, ptp)) {
            path += "&variant=" + urlEncode(octiVariantCode(pm, pb, psp, ped, ptp));
        } else {
            path += "&mode=" + urlEncode(mode);
        }
    }
    if (!playerUuid.empty()) {
        path += "&player=" + urlEncode(playerUuid);
    }
    if (!robotUuid.empty()) {
        path += "&robot=" + urlEncode(robotUuid);
    }
    Impl::RawResponse raw = _impl->doGet(path);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data.total = raw.json.value("total", static_cast<std::int64_t>(0));
    res.data.limit = raw.json.value("limit", limit);
    res.data.offset = raw.json.value("offset", offset);
    if (raw.json.contains("games") && raw.json["games"].is_array()) {
        const Json &arr = raw.json["games"];
        for (std::size_t i = 0; i < arr.size(); ++i) {
            res.data.games.push_back(parseArchivedGameSummary(arr[i]));
        }
    }
    return res;
}

ApiResult<ArchivedGamesPage> OctiNetworkClient::listArchivedGamesForPair(
    const std::string &actor,
    const std::string &opponent,
    const std::string &variant,
    int limit,
    int offset)
{
    ApiResult<ArchivedGamesPage> res;
    std::string path = "/api/v1/archive/games?limit=" +
                       std::to_string(limit) +
                       "&offset=" + std::to_string(offset) +
                       "&actor=" + urlEncode(actor) +
                       "&opponent=" + urlEncode(opponent);
    if (!variant.empty()) {
        std::string u = toUpperAscii(variant);
        OctiGameMode pm = GAME_MODE_2;
        int pb = 3;
        bool psp = false;
        bool ped = false;
        bool ptp = false;
        if (u == "2P" || u == "2P_ALL") {
            path += "&mode=2P";
        } else if (u == "4P_ALL") {
            path += "&mode=4P";
        } else if (u == "4P2_ALL") {
            path += "&mode=4P2";
        } else if (parseOctiVariantCode(u, pm, pb, psp, ped, ptp)) {
            path += "&variant=" +
                    urlEncode(octiVariantCode(pm, pb, psp, ped, ptp));
        } else {
            path += "&variant=" + urlEncode(variant);
        }
    }
    Impl::RawResponse raw = _impl->doGet(path);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data.total = jsonInt64Field(raw.json, "total", 0);
    res.data.limit = jsonIntField(raw.json, "limit", limit);
    res.data.offset = jsonIntField(raw.json, "offset", offset);
    if (raw.json.contains("games") && raw.json["games"].is_array()) {
        const Json &arr = raw.json["games"];
        for (std::size_t i = 0; i < arr.size(); ++i) {
            res.data.games.push_back(parseArchivedGameSummary(arr[i]));
        }
    }
    return res;
}

ApiResult<HeadToHeadData> OctiNetworkClient::fetchHeadToHead(
    const std::string &opponentUuidOrHandle,
    const std::string &variant,
    int recent,
    const std::string &actorUuidOrHandle)
{
    ApiResult<HeadToHeadData> res;
    const int clampedRecent = std::clamp(recent, 1, 50);
    std::string path = "/api/v1/archive/head-to-head?opponent=" +
                       urlEncode(opponentUuidOrHandle) +
                       "&recent=" + std::to_string(clampedRecent);
    if (!actorUuidOrHandle.empty()) {
        path += "&actor=" + urlEncode(actorUuidOrHandle);
    }
    if (!variant.empty()) {
        OctiGameMode pm = GAME_MODE_2;
        int pb = 3;
        bool psp = false;
        bool ped = false;
        bool ptp = false;
        if (parseOctiVariantCode(variant, pm, pb, psp, ped, ptp)) {
            path += "&variant=" +
                    urlEncode(octiVariantCode(pm, pb, psp, ped, ptp));
        } else {
            path += "&variant=" + urlEncode(variant);
        }
    }
    Impl::RawResponse raw = _impl->doGet(path);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    const Json &d =
        (raw.json.contains("data") && raw.json["data"].is_object())
            ? raw.json["data"]
            : raw.json;
    res.data = parseHeadToHeadDataJson(d);
    return res;
}

ApiResult<ArchivedGameSummary> OctiNetworkClient::fetchArchivedGame(
    const std::string &gameId)
{
    ApiResult<ArchivedGameSummary> res;
    Impl::RawResponse raw =
        _impl->doGet("/api/v1/archive/games/" + urlEncode(gameId));
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = parseArchivedGameSummary(raw.json);
    return res;
}

ApiResult<bool> OctiNetworkClient::purgeArchivedGame(
    const std::string &gameId)
{
    ApiResult<bool> res;
    Impl::RawResponse raw =
        _impl->doDelete("/api/v1/archive/games/" + urlEncode(gameId));
    if (!raw.transportOk || raw.status != 200) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = true;
    return res;
}

ApiResult<std::string> OctiNetworkClient::downloadOctiTranscript(
    const std::string &gameId)
{
    ApiResult<std::string> res;
    Impl::RawResponse raw =
        _impl->doGet("/api/v1/archive/games/" + urlEncode(gameId) + "/transcript");
    if (!raw.transportOk || raw.status != 200) {
        raw = _impl->doGet("/api/v1/archive/games/" + urlEncode(gameId) + "/octi");
        if (!raw.transportOk || raw.status != 200) {
            Impl::populateError(raw, res);
            return res;
        }
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = raw.body;
    return res;
}

ApiResult<UploadTranscriptResponse> OctiNetworkClient::uploadTrainingTranscript(
    const UploadTranscriptRequest &req)
{
    ApiResult<UploadTranscriptResponse> res;
    Json body;
    Json parsed = Json::parse(req.transcriptJson, nullptr, false);
    if (!parsed.is_discarded() && parsed.is_object()) {
        body["transcript"] = parsed;
    } else {
        body["transcript"] = req.transcriptJson;
    }
    if (!req.clientId.empty()) {
        body["clientId"] = req.clientId;
    }

    httplib::Headers extra;
    if (!req.installDeleteToken.empty()) {
        extra.emplace("X-Octi-Install-Token", req.installDeleteToken);
    }

    Impl::RawResponse raw = _impl->doPost("/api/v1/archive/upload", body, extra);
    if (!raw.transportOk || raw.status != 200) {
        Impl::populateError(raw, res);
        return res;
    }

    res.ok = true;
    res.httpStatus = raw.status;
    if (raw.json.is_object()) {
        if (raw.json.contains("game_id") && raw.json["game_id"].is_string()) {
            res.data.gameId = raw.json["game_id"].get<std::string>();
        } else if (raw.json.contains("gameId") && raw.json["gameId"].is_string()) {
            res.data.gameId = raw.json["gameId"].get<std::string>();
        }
        if (raw.json.contains("ply_count") && raw.json["ply_count"].is_number_integer()) {
            res.data.plyCount = raw.json["ply_count"].get<int>();
        } else if (raw.json.contains("plyCount") && raw.json["plyCount"].is_number_integer()) {
            res.data.plyCount = raw.json["plyCount"].get<int>();
        }
    }
    return res;
}

CrashReportResponse OctiNetworkClient::uploadCrashReport(
    const CrashReportRequest &req)
{
    CrashReportResponse res;
    Json body;
    if (!req.crashId.empty()) {
        body["crash_id"] = req.crashId;
    }
    if (req.createdAt > 0) {
        body["created_at"] = req.createdAt;
    }
    body["platform"] = req.platform;
    body["app_version"] = req.appVersion;
    body["os_version"] = req.osVersion;
    body["exception_type"] = req.exceptionType;
    body["exception_message"] = req.exceptionMessage;
    body["thread_name"] = req.threadName;
    body["stack_trace"] = req.stackTrace;

    Json ctx = Json::parse(req.contextJson, nullptr, false);
    if (!ctx.is_discarded() && ctx.is_object()) {
        body["context"] = ctx;
    } else if (!req.contextJson.empty()) {
        body["context"] = req.contextJson;
    } else {
        body["context"] = Json::object();
    }

    if (!req.installId.empty()) {
        body["install_id"] = req.installId;
    }

    httplib::Headers extra;
    if (!req.installDeleteToken.empty()) {
        extra.emplace("X-Octi-Install-Token", req.installDeleteToken);
    }

    Impl::RawResponse raw = _impl->doPost("/api/v1/telemetry/crash", body, extra);
    res.httpStatus = raw.status;

    if (raw.transportOk && (raw.status == 200 || raw.status == 201)) {
        res.ok = true;
        if (raw.json.is_object()) {
            res.crashId = raw.json.value("crash_id", "");
            res.deduplicated = raw.json.value("deduplicated", false);
        }
    } else {
        res.ok = false;
        if (raw.json.is_object()) {
            res.errorMessage =
                raw.json.value("message", raw.json.value("error", ""));
        }
        if (res.errorMessage.empty() && !raw.transportError.empty()) {
            res.errorMessage = raw.transportError;
        }
    }
    return res;
}

ApiResult<int> OctiNetworkClient::deleteInstallArchiveData(
    const std::string &installId,
    const std::string &installDeleteToken)
{
    ApiResult<int> res;
    httplib::Headers extra;
    if (!installDeleteToken.empty()) {
        extra.emplace("X-Octi-Install-Token", installDeleteToken);
    }
    Impl::RawResponse raw =
        _impl->doDelete("/api/v1/archive/install/" + urlEncode(installId), extra);
    if (!raw.transportOk || raw.status != 200) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    if (raw.json.is_object() && raw.json.contains("deleted") &&
        raw.json["deleted"].is_number_integer()) {
        res.data = raw.json["deleted"].get<int>();
    }
    return res;
}

/* ---- 36..38: Robot Protocol, Tournaments & Administration ---- */

ApiResult<RobotConnectData> OctiNetworkClient::connectRobot(
    bool ifUnused,
    const std::vector<std::string> &supportedVariants,
    const std::string &engineVersion)
{
    setRobotSupportedVariants(supportedVariants);
    if (!engineVersion.empty()) {
        setRobotEngineVersion(engineVersion);
    }
    return connectRobot(ifUnused);
}

ApiResult<RobotConnectData> OctiNetworkClient::connectRobot(bool ifUnused)
{
    ApiResult<RobotConnectData> res;
    Json body;
    body["if_unused"] = ifUnused;

    std::string rg;
    bool hasVars = false;
    std::vector<std::string> vars;
    std::string engVer;
    RobotHostCapacity hostRes;
    bool hasHostRes = false;
    {
        std::lock_guard<std::mutex> lock(_impl->tokenMutex);
        rg = _impl->robotResourceGroup;
        hasHostRes = _impl->hasRobotHostResources;
        hostRes = _impl->robotHostResources;
        hasVars = _impl->hasRobotSupportedVariants;
        vars = _impl->robotSupportedVariants;
        engVer = _impl->robotEngineVersion;
    }

    if (!rg.empty()) {
        body["resource_group"] = rg;
    }
    if (hasHostRes) {
        body["host_resources"] = robotHostResourcesToJson(hostRes);
    }
    if (hasVars) {
        Json arr = Json::array();
        for (std::size_t i = 0; i < vars.size(); ++i) {
            arr.push_back(vars[i]);
        }
        body["supported_variants"] = std::move(arr);
    }
    if (!engVer.empty()) {
        body["engine_version"] = engVer;
    }

    Impl::RawResponse raw = _impl->doPost("/api/v1/robots/connect", body);
    if (!raw.transportOk || (raw.status != 200 && raw.status != 201) ||
        !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    const Json &d = (raw.json.contains("data") && raw.json["data"].is_object())
        ? raw.json["data"]
        : raw.json;
    res.data.leaseId = jsonStringField(d, "lease_id", "");
    res.data.robotUuid = jsonStringField(d, "robot_uuid", "");
    res.data.handle = jsonStringField(
        d, "handle", jsonStringField(d, "robot_name", ""));
    res.data.description = jsonStringField(
        d, "description", jsonStringField(d, "robot_description", ""));
    res.data.ownerUuid = jsonStringField(d, "owner_uuid", "");
    res.data.ownerHandle = jsonStringField(d, "owner_handle", "");
    res.data.avatarUrl = jsonStringField(d, "avatar_url", "");
    res.data.activeRoomId = jsonStringField(d, "active_room_id", "");
    res.data.gamesPlayed = jsonIntField(
        d, "games_played", jsonIntField(d, "robot_games_played", 0));
    res.data.wins = jsonIntField(
        d, "wins", jsonIntField(d, "robot_wins", 0));
    res.data.losses = jsonIntField(
        d, "losses", jsonIntField(d, "robot_losses", 0));
    res.data.draws = jsonIntField(
        d, "draws", jsonIntField(d, "robot_draws", 0));
    res.data.supportedVariants =
        parseSupportedVariantsField(d, "supported_variants");
    res.data.engineVersion = jsonStringField(d, "engine_version", "");

    if (!res.data.leaseId.empty()) {
        setRobotLeaseId(res.data.leaseId);
    }
    return res;
}

ApiResult<RobotSelfData> OctiNetworkClient::fetchRobotSelf()
{
    ApiResult<RobotSelfData> res;
    Impl::RawResponse raw = _impl->doGet("/api/v1/robots/me");
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    const Json &d = (raw.json.contains("data") && raw.json["data"].is_object())
        ? raw.json["data"]
        : raw.json;
    res.data = parseRobotSelfDataJson(d);
    return res;
}

ApiResult<bool> OctiNetworkClient::disconnectRobot()
{
    ApiResult<bool> res;
    Impl::RawResponse raw =
        _impl->doPost("/api/v1/robots/disconnect", Json::object());
    clearRobotLeaseId();
    if (!raw.transportOk || raw.status != 200) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = true;
    return res;
}

ApiResult<std::string> OctiNetworkClient::exportRobotTokensConf()
{
    ApiResult<std::string> res;
    Impl::RawResponse raw = _impl->doGet("/api/v1/robots/export-conf");
    if (!raw.transportOk || raw.status != 200) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    if (raw.json.is_object() && raw.json.contains("conf") &&
        raw.json["conf"].is_string()) {
        res.data = raw.json["conf"].get<std::string>();
    } else {
        res.data = raw.body;
    }
    return res;
}

ApiResult<TournamentsPage> OctiNetworkClient::listTournaments(
    const std::string &status,
    int limit,
    int offset)
{
    ApiResult<TournamentsPage> res;
    const int clampedLimit = std::clamp(limit, 1, 100);
    const int clampedOffset = std::max(0, offset);
    std::string path = "/api/v1/tournaments?limit=" +
                       std::to_string(clampedLimit) +
                       "&offset=" + std::to_string(clampedOffset);
    if (!status.empty()) {
        path += "&status=" + urlEncode(status);
    }
    Impl::RawResponse raw = _impl->doGet(path);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data.total = jsonInt64Field(raw.json, "total", 0);
    res.data.limit = clampedLimit;
    res.data.offset = clampedOffset;
    if (raw.json.contains("tournaments") &&
        raw.json["tournaments"].is_array()) {
        const Json &arr = raw.json["tournaments"];
        res.data.tournaments.reserve(arr.size());
        for (std::size_t i = 0; i < arr.size(); ++i) {
            if (arr[i].is_object()) {
                res.data.tournaments.push_back(
                    parseTournamentSummaryJson(arr[i]));
            }
        }
    }
    return res;
}

ApiResult<TournamentDetailData> OctiNetworkClient::fetchTournament(
    const std::string &idOrSlug)
{
    ApiResult<TournamentDetailData> res;
    Impl::RawResponse raw =
        _impl->doGet("/api/v1/tournaments/" + urlEncode(idOrSlug));
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = parseTournamentDetailJson(raw.json);
    return res;
}

ApiResult<TournamentParticipantInfo> OctiNetworkClient::joinTournament(
    const std::string &idOrSlug,
    const std::string &joinCode)
{
    ApiResult<TournamentParticipantInfo> res;
    Json body;
    body["join_code"] = joinCode;
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/tournaments/" + urlEncode(idOrSlug) + "/join", body);
    if (!raw.transportOk || (raw.status != 200 && raw.status != 201) ||
        !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    if (raw.json.contains("participant") &&
        raw.json["participant"].is_object()) {
        res.data = parseTournamentParticipantJson(raw.json["participant"]);
    }
    return res;
}

ApiResult<TournamentParticipantInfo> OctiNetworkClient::checkInTournament(
    const std::string &idOrSlug)
{
    ApiResult<TournamentParticipantInfo> res;
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/tournaments/" + urlEncode(idOrSlug) + "/check-in",
        Json::object());
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    if (raw.json.contains("participant") &&
        raw.json["participant"].is_object()) {
        res.data = parseTournamentParticipantJson(raw.json["participant"]);
    }
    return res;
}

ApiResult<TournamentParticipantInfo> OctiNetworkClient::rejoinTournament(
    const std::string &idOrSlug)
{
    ApiResult<TournamentParticipantInfo> res;
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/tournaments/" + urlEncode(idOrSlug) + "/rejoin",
        Json::object());
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    if (raw.json.contains("participant") &&
        raw.json["participant"].is_object()) {
        res.data = parseTournamentParticipantJson(raw.json["participant"]);
    }
    return res;
}

ApiResult<TournamentQueueStatusData> OctiNetworkClient::setTournamentQueueStatus(
    const std::string &idOrSlug,
    bool away)
{
    ApiResult<TournamentQueueStatusData> res;
    Json body;
    body["away"] = away;
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/tournaments/" + urlEncode(idOrSlug) + "/queue-status", body);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data.away = jsonBoolField(raw.json, "away", away);
    if (raw.json.contains("participant") &&
        raw.json["participant"].is_object()) {
        res.data.participant =
            parseTournamentParticipantJson(raw.json["participant"]);
    }
    return res;
}

ApiResult<bool> OctiNetworkClient::withdrawTournament(
    const std::string &idOrSlug)
{
    ApiResult<bool> res;
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/tournaments/" + urlEncode(idOrSlug) + "/withdraw",
        Json::object());
    if (!raw.transportOk || raw.status != 200) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = true;
    return res;
}

ApiResult<TournamentMatchJoinData> OctiNetworkClient::joinTournamentMatch(
    const std::string &idOrSlug,
    const std::string &matchId)
{
    ApiResult<TournamentMatchJoinData> res;
    Impl::RawResponse raw = _impl->doPost(
        "/api/v1/tournaments/" + urlEncode(idOrSlug) +
            "/matches/" + urlEncode(matchId) + "/join",
        Json::object());
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data.roomId = jsonStringField(raw.json, "room_id", "");
    res.data.seat = jsonIntField(raw.json, "seat", 0);
    res.data.tournamentId = jsonInt64Field(raw.json, "tournament_id", 0);
    res.data.slug = jsonStringField(raw.json, "slug", "");
    res.data.title = jsonStringField(raw.json, "title", "");
    res.data.roundNum = jsonIntField(raw.json, "round_num", 0);
    res.data.matchId = jsonStringField(raw.json, "match_id", matchId);
    return res;
}

ApiResult<std::vector<PublicDocInfo>> OctiNetworkClient::fetchPublicDocs()
{
    ApiResult<std::vector<PublicDocInfo>> res;
    res.data = std::vector<PublicDocInfo>();
    Impl::RawResponse raw = _impl->doGet("/api/v1/docs");
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object() ||
        !raw.json.contains("docs") || !raw.json["docs"].is_array()) {
        Impl::populateError(raw, res);
        if (res.errorCode.empty()) {
            res.errorCode = "INVALID_RESPONSE";
            res.errorMessage = "docs index response is malformed";
        }
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    for (const auto &item : raw.json["docs"]) {
        if (!item.is_object()) {
            continue;
        }
        PublicDocInfo info;
        info.slug = item.value("slug", "");
        info.title = item.value("title", "");
        info.bytes = item.value("bytes", static_cast<std::int64_t>(0));
        if (!info.slug.empty()) {
            res.data.push_back(std::move(info));
        }
    }
    return res;
}

ApiResult<std::string> OctiNetworkClient::fetchPublicDoc(
    const std::string &slug)
{
    ApiResult<std::string> res;
    Impl::RawResponse raw = _impl->doGet(
        "/api/v1/docs/" + urlEncode(slug) + "?format=json");
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object() ||
        !raw.json.contains("content") || !raw.json["content"].is_string()) {
        Impl::populateError(raw, res);
        if (res.errorCode.empty()) {
            res.errorCode = "INVALID_RESPONSE";
            res.errorMessage = "docs response is malformed";
        }
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    res.data = raw.json["content"].get<std::string>();
    return res;
}

ApiResult<std::vector<RobotDirectoryEntry>> OctiNetworkClient::fetchRobotsDirectory(
    const std::string &query,
    const std::string &participantType,
    const std::string &sortField,
    bool sortAsc,
    int limit,
    int offset)
{
    ApiResult<std::vector<RobotDirectoryEntry>> res;
    res.data = std::vector<RobotDirectoryEntry>();
    std::string pType = participantType.empty() ? "all" : participantType;
    std::string sField = sortField.empty() ? "elo_overall" : sortField;
    int clampedLimit = limit < 1 ? 1 : (limit > 100 ? 100 : limit);
    int clampedOffset = offset < 0 ? 0 : offset;
    std::string path = "/api/v1/robots/directory?participant_type=" + urlEncode(pType) +
                       "&sort=" + urlEncode(sField) +
                       "&order=" + std::string(sortAsc ? "asc" : "desc") +
                       "&limit=" + std::to_string(clampedLimit) +
                       "&offset=" + std::to_string(clampedOffset);
    if (!query.empty()) {
        path += "&q=" + urlEncode(query);
    }
    Impl::RawResponse raw = _impl->doGet(path);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    const Json *arrPtr = nullptr;
    if (raw.json.contains("entries") && raw.json["entries"].is_array()) {
        arrPtr = &raw.json["entries"];
    } else if (raw.json.contains("robots") && raw.json["robots"].is_array()) {
        arrPtr = &raw.json["robots"];
    }
    if (arrPtr != nullptr) {
        for (const auto &item : *arrPtr) {
            if (!item.is_object()) {
                continue;
            }
            RobotDirectoryEntry ent;
            bool isRob = item.value("is_robot", true);
            ent.entryType = item.value("entry_type", isRob ? "robot" : "human");
            ent.robotUuid = item.value("robot_uuid", "");
            ent.uuid = item.value("uuid", ent.robotUuid);
            ent.handle = item.value(
                "handle", item.value("robot_name", item.value("name", "")));
            ent.displayName = item.value("display_name", ent.handle);
            ent.avatarUrl = item.value(
                "avatar_url", item.value("owner_avatar_url", ""));
            ent.description = item.value("description", item.value("bio", ""));
            ent.robotUrl = item.value("robot_url", "");
            ent.ownerUuid = item.value("owner_uuid", "");
            ent.ownerHandle = item.value("owner_handle", "");
            ent.status = item.value("status", "Active");
            ent.gamesPlayed = item.value("games_played", 0);
            ent.wins = item.value("wins", 0);
            ent.losses = item.value("losses", 0);
            ent.draws = item.value("draws", 0);
            ent.winRate = item.value("win_rate", 0.0);
            ent.elo2p3b = item.value(
                "elo_2p_3b", item.value("elo_2p", item.value("elo", 1200)));
            ent.elo2p1b = item.value("elo_2p_1b", 1200);
            ent.elo4p2 = item.value("elo_4p2", 1200);
            ent.eloOfk = item.value("elo_ofk", 1200);
            ent.elo2p = ent.elo2p3b;
            ent.eloOverall = item.value("elo_overall", 1200);
            ent.arenaEloOverall = item.value("arena_elo_overall", 1200);
            ent.gamesOverall = item.value("games_overall", 0);
            ent.ladderGames = item.value("ladder_games", ent.gamesOverall);
            if (item.contains("ratings")) {
                ent.ratings = parseLadderRatings(item["ratings"]);
            }
            if (item.contains("arena_ratings")) {
                ent.arenaRatings = parseLadderRatings(item["arena_ratings"]);
            }
            ent.createdAt = item.value("created_at", static_cast<std::int64_t>(0));
            res.data.push_back(std::move(ent));
        }
    }
    return res;
}

/* ---- Poll & Server-Sent Events (SSE) Live Streams ---- */

ApiResult<std::vector<SseEvent>> OctiNetworkClient::pollLobbyEvents(
    std::uint64_t sinceSeq,
    int limit)
{
    ApiResult<std::vector<SseEvent>> res;
    std::string path = "/api/v1/lobby/events?since_seq=" +
                       std::to_string(sinceSeq) +
                       "&limit=" + std::to_string(limit);
    std::string lease = _impl->currentRobotLeaseId();
    if (!lease.empty()) {
        path += "&lease_id=" + urlEncode(lease);
    }
    Impl::RawResponse raw = _impl->doGet(path);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    if (raw.json.contains("events") && raw.json["events"].is_array()) {
        const Json &arr = raw.json["events"];
        for (std::size_t i = 0; i < arr.size(); ++i) {
            if (!arr[i].is_object()) {
                continue;
            }
            SseEvent ev;
            ev.id = arr[i].value("seq", static_cast<std::uint64_t>(0));
            ev.event = arr[i].value("type", "");
            ev.dataJson = arr[i].dump();
            res.data.push_back(std::move(ev));
        }
    }
    return res;
}

ApiResult<std::vector<SseEvent>> OctiNetworkClient::pollGameEvents(
    const std::string &roomId,
    std::uint64_t sinceSeq,
    int limit)
{
    ApiResult<std::vector<SseEvent>> res;
    std::string path = "/api/v1/games/" + urlEncode(roomId) +
                       "/events?since_seq=" + std::to_string(sinceSeq) +
                       "&limit=" + std::to_string(limit);
    std::string lease = _impl->currentRobotLeaseId();
    if (!lease.empty()) {
        path += "&lease_id=" + urlEncode(lease);
    }
    Impl::RawResponse raw = _impl->doGet(path);
    if (!raw.transportOk || raw.status != 200 || !raw.json.is_object()) {
        Impl::populateError(raw, res);
        return res;
    }
    res.ok = true;
    res.httpStatus = raw.status;
    if (raw.json.contains("events") && raw.json["events"].is_array()) {
        const Json &arr = raw.json["events"];
        for (std::size_t i = 0; i < arr.size(); ++i) {
            if (!arr[i].is_object()) {
                continue;
            }
            SseEvent ev;
            ev.id = arr[i].value("seq", static_cast<std::uint64_t>(0));
            ev.event = arr[i].value("type", "");
            ev.dataJson = arr[i].dump();
            res.data.push_back(std::move(ev));
        }
    }
    return res;
}

void OctiNetworkClient::startLobbyEventStream(
    std::uint64_t sinceSeq,
    std::function<void(const SseEvent &)> onEvent)
{
    _impl->launchSseStream(_impl->lobbyStream, "/api/v1/lobby/events",
                           sinceSeq, std::move(onEvent));
}

void OctiNetworkClient::stopLobbyEventStream()
{
    _impl->lobbyStream.stop();
}

bool OctiNetworkClient::isLobbyEventStreamActive() const
{
    return _impl->lobbyStream.state->active.load();
}

std::uint64_t OctiNetworkClient::lastLobbyEventId() const
{
    return _impl->lobbyStream.state->lastId.load();
}

void OctiNetworkClient::startGameEventStream(
    const std::string &roomId,
    std::uint64_t sinceSeq,
    std::function<void(const SseEvent &)> onEvent)
{
    _impl->launchSseStream(
        _impl->gameStream,
        "/api/v1/games/" + urlEncode(roomId) + "/events",
        sinceSeq,
        std::move(onEvent));
}

void OctiNetworkClient::stopGameEventStream()
{
    _impl->gameStream.stop();
}

bool OctiNetworkClient::isGameEventStreamActive() const
{
    return _impl->gameStream.state->active.load();
}

std::uint64_t OctiNetworkClient::lastGameEventId() const
{
    return _impl->gameStream.state->lastId.load();
}

void OctiNetworkClient::stopEventStreams()
{
    stopLobbyEventStream();
    stopGameEventStream();
}

} // namespace octi

/*
 * Local variables:
 * mode: C++
 * c-file-style: "BSD"
 * c-basic-offset: 4
 * tab-width: 4
 * indent-tabs-mode: nil
 * End:
 */
