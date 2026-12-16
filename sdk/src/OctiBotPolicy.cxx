/*
 * OctiBotPolicy.cxx
 *
 * Copyright (C) 2026, Charles Chiou
 */

#include "OctiBotPolicy.hxx"
#include "OctiDefs.hxx"
#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <random>
#include <sstream>
#include <utility>

namespace octi {

namespace {

std::string trim(const std::string &s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        start++;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        end--;
    }
    return s.substr(start, end - start);
}

std::string toLower(const std::string &s) {
    std::string res = s;
    std::transform(res.begin(), res.end(), res.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return res;
}

std::set<std::string> splitSet(const std::string &input, bool lowerCase = false) {
    std::set<std::string> res;
    std::stringstream ss(input);
    std::string item;
    while (std::getline(ss, item, ',')) {
        std::string t = trim(item);
        if (!t.empty()) {
            res.insert(lowerCase ? toLower(t) : t);
        }
    }
    return res;
}

bool caseInsensitiveEqual(const std::string &a, const std::string &b) {
    return toLower(a) == toLower(b);
}

} // namespace

OctiBotPolicyEngine::OctiBotPolicyEngine(const OctiBotConfigStore &config) {
    configure(config);
}

bool OctiBotPolicyEngine::parseHostVariants(const std::string &raw,
                                            std::vector<HostVariantSpec> &outSpecs,
                                            std::string &errorOut) {
    outSpecs.clear();
    errorOut.clear();
    std::string trimmed = trim(raw);
    if (trimmed.empty()) {
        return true;
    }
    static const HostVariantSpec kKnownVariants[17] = {
        {"2P_3B",      "2P",  3, false, false},
        {"2P_3B_SP",   "2P",  3, true,  false},
        {"2P_3B_ED",   "2P",  3, false, true},
        {"2P_3B_SPED", "2P",  3, true,  true},
        {"2P_1B",      "2P",  1, false, false},
        {"2P_1B_SP",   "2P",  1, true,  false},
        {"2P_1B_ED",   "2P",  1, false, true},
        {"2P_1B_SPED", "2P",  1, true,  true},
        {"4P",         "4P",  1, false, false},
        {"4P_SP",      "4P",  1, true,  false},
        {"4P_ED",      "4P",  1, false, true},
        {"4P_SPED",    "4P",  1, true,  true},
        {"4P2",        "4P2", 3, false, false},
        {"4P2_SP",     "4P2", 3, true,  false},
        {"4P2_ED",     "4P2", 3, false, true},
        {"4P2_SPED",   "4P2", 3, true,  true},
        {"OFK",        "OFK", 1, false, false}
    };
    std::size_t start = 0;
    while (start <= trimmed.size()) {
        std::size_t comma = trimmed.find(',', start);
        std::string item = (comma == std::string::npos)
            ? trim(trimmed.substr(start))
            : trim(trimmed.substr(start, comma - start));
        if (item.empty()) {
            outSpecs.clear();
            errorOut = "Empty variant name in host_variants";
            return false;
        }
        const HostVariantSpec *matched = nullptr;
        for (std::size_t i = 0; i < 17; ++i) {
            if (item == kKnownVariants[i].name) {
                matched = &kKnownVariants[i];
                break;
            }
        }
        if (!matched) {
            outSpecs.clear();
            errorOut = "Invalid variant name '" + item + "' in host_variants";
            return false;
        }
        outSpecs.push_back(*matched);
        if (comma == std::string::npos) {
            break;
        }
        start = comma + 1;
    }
    return true;
}

void OctiBotPolicyEngine::configure(const OctiBotConfigStore &config) {
    std::string dummyErr;
    configure(config, dummyErr);
}

bool OctiBotPolicyEngine::configure(const OctiBotConfigStore &config, std::string &errorOut) {
    std::lock_guard<std::mutex> lock(_mutex);
    errorOut.clear();

    _tableBehavior = config.getString("table_behavior", "auto");
    _acceptModes = splitSet(config.getString("accept_modes", "2P, 4P, 4P2, OFK"));
    _acceptBases = config.getString("accept_bases", "any");
    _acceptSuperProngs = config.getString("accept_super_prongs", "any");
    _acceptEdgeless = config.getString("accept_edgeless", "any");
    _acceptTimeControl = config.getString("accept_time_control", "any");
    _minInitialTimeSec = config.getInt("min_initial_time_sec", 0);
    _maxInitialTimeSec = config.getInt("max_initial_time_sec", 14400);
    _minIncrementSec = config.getInt("min_increment_sec", 0);
    _acceptTakeback = config.getString("accept_takeback", "any");

    _friendList = splitSet(config.getString("friend_list", ""), true);
    _banList = splitSet(config.getString("ban_list", ""), true);
    _friendsOnly = config.getBool("friends_only", false);
    _opponentFilter = config.getString("opponent_filter", "any");

    _acceptDrawEvalThreshold = config.getInt("accept_draw_eval_threshold", -1500);
    _acceptUndo = config.getString("accept_undo", "friends_only");
    _acceptPause = config.getString("accept_pause", "always");
    _acceptRematch = config.getString("accept_rematch", "always");
    _maxConsecutiveRematches = config.getInt("max_consecutive_rematches", 5);
    _claimForfeitDelaySec = config.getInt("claim_forfeit_delay_sec", 10);
    _minMoveThinkMs = config.getInt("min_move_think_ms", 0);

    _acceptChallenges = config.getBool("accept_challenges", true);
    _acceptTournamentMatches = config.getBool("accept_tournament_matches", true);
    _autoJoinTournaments = config.getBool("auto_join_tournaments", false);
    _autoCheckinTournaments = config.getBool("auto_checkin_tournaments", false);
    _tournamentPostGameLingerSec = std::max(0, config.getInt("tournament_post_game_linger_sec", 2));
    _tournamentSuppressCasualChat = config.getBool("tournament_suppress_casual_chat", true);
    _timedClockPolicy = TimedClockBudgetPolicy{};
    applyConfigToTimedClockPolicy(config, _timedClockPolicy);

    _hostMode = config.getString("host_mode", "2P");
    _hostBases = config.getInt("host_bases", 3);
    _hostSuperProngs = config.getBool("host_super_prongs", false);
    _hostEdgeless = config.getBool("host_edgeless", false);
    _hostTimeControlEnabled = config.getBool("host_time_control_enabled", false);
    _hostInitialMs = config.getInt64("host_initial_ms", 600000);
    _hostIncrementMs = config.getInt64("host_increment_ms", 5000);
    _hostAllowRobots = config.getBool("host_allow_robots", _opponentFilter != "humans_only");
    _hostSeat = trim(config.getString("host_seat", "wait_for_human"));

    std::vector<HostVariantSpec> parsedVariants;
    if (!parseHostVariants(config.getString("host_variants", ""), parsedVariants, errorOut)) {
        _hostVariants.clear();
        _nextHostVariantIndex = 0;
        return false;
    }
    _hostVariants = std::move(parsedVariants);
    _nextHostVariantIndex = 0;
    return true;
}

bool OctiBotPolicyEngine::isFriend(const std::string &handle) const {
    std::lock_guard<std::mutex> lock(_mutex);
    return _friendList.count(toLower(handle)) > 0;
}

bool OctiBotPolicyEngine::isBanned(const std::string &handle) const {
    std::lock_guard<std::mutex> lock(_mutex);
    return _banList.count(toLower(handle)) > 0;
}

void OctiBotPolicyEngine::addFriend(const std::string &handle) {
    std::lock_guard<std::mutex> lock(_mutex);
    if (!handle.empty()) {
        _friendList.insert(toLower(handle));
    }
}

void OctiBotPolicyEngine::removeFriend(const std::string &handle) {
    std::lock_guard<std::mutex> lock(_mutex);
    _friendList.erase(toLower(handle));
}

void OctiBotPolicyEngine::addBan(const std::string &handle) {
    std::lock_guard<std::mutex> lock(_mutex);
    if (!handle.empty()) {
        _banList.insert(toLower(handle));
    }
}

void OctiBotPolicyEngine::removeBan(const std::string &handle) {
    std::lock_guard<std::mutex> lock(_mutex);
    _banList.erase(toLower(handle));
}

bool OctiBotPolicyEngine::isTableCompatible(const TableSummaryInfo &table,
                                           const std::string &ownerHandle,
                                           const std::string &myHandle) const {
    std::lock_guard<std::mutex> lock(_mutex);

    if (table.phase != "WAITING_FOR_PLAYERS") {
        return false;
    }
    const bool isOfficialRoom = table.isTournamentRoom || table.isExhibitionRoom;
    if (isOfficialRoom && !_acceptTournamentMatches) {
        return false;
    }
    if (table.hasPasscode) {
        return false;
    }
    if (table.seatsFilled >= table.seatsTotal) {
        return false;
    }
    if (!table.allowRobots) {
        return false;
    }
    if (!myHandle.empty() && caseInsensitiveEqual(table.hostHandle, myHandle)) {
        return false;
    }

    const std::string effectiveMode =
        (table.twoPrincipals &&
         (table.mode == "4P" || table.mode == "4p" || table.mode == "4"))
            ? std::string("4P2")
            : table.mode;

    // Casual variant, time-control, and takeback filters (tournament & exhibition rooms follow TD/organizer rules)
    if (!isOfficialRoom) {
        // Mode filter
        if (!_acceptModes.empty() && _acceptModes.count(effectiveMode) == 0) {
            return false;
        }

        // Bases filter (only applies to 2P; 4P, 4P2, and OFK have fixed base counts)
        if (_acceptBases != "any" && effectiveMode != "OFK" &&
            effectiveMode != "4P" && effectiveMode != "4P2" &&
            std::to_string(table.bases) != _acceptBases) {
            return false;
        }

        // Super prongs filter
        if (_acceptSuperProngs != "any") {
            bool wantSuper = (_acceptSuperProngs == "true" || _acceptSuperProngs == "1" || _acceptSuperProngs == "yes");
            if (table.superProngs != wantSuper) {
                return false;
            }
        }

        // Edgeless filter
        if (_acceptEdgeless != "any") {
            bool wantEdgeless = (_acceptEdgeless == "true" || _acceptEdgeless == "1" || _acceptEdgeless == "yes");
            if (table.edgeless != wantEdgeless) {
                return false;
            }
        }

        if (_acceptTimeControl == "timed_only" && !table.timeControlEnabled) {
            return false;
        }
        if (_acceptTimeControl == "untimed_only" && table.timeControlEnabled) {
            return false;
        }
        if (table.timeControlEnabled) {
            int initialSec = static_cast<int>(table.initialMs / 1000);
            int incSec = static_cast<int>(table.incrementMs / 1000);
            if (initialSec < _minInitialTimeSec || initialSec > _maxInitialTimeSec) {
                return false;
            }
            if (incSec < _minIncrementSec) {
                return false;
            }
        }

        if (_acceptTakeback != "any") {
            bool wantTakeback = (_acceptTakeback == "true" || _acceptTakeback == "1" || _acceptTakeback == "yes");
            if (table.allowTakeback != wantTakeback) {
                return false;
            }
        }
    }

    // Check seated players
    for (const auto &seat : table.seats) {
        if (seat.handle.empty()) {
            continue;
        }
        if (caseInsensitiveEqual(seat.handle, myHandle)) {
            return false; // Already in table
        }
        if (!isOfficialRoom) {
            if (_banList.count(toLower(seat.handle)) > 0) {
                return false; // Banned player seated
            }
            if (_friendsOnly) {
                if (_friendList.count(toLower(seat.handle)) == 0 &&
                    !caseInsensitiveEqual(seat.handle, ownerHandle)) {
                    return false;
                }
            }
            if (_opponentFilter == "humans_only" && seat.isRobot) {
                return false;
            }
            if (_opponentFilter == "robots_only" && !seat.isRobot &&
                !caseInsensitiveEqual(seat.handle, ownerHandle)) {
                return false;
            }
            if (_opponentFilter == "owner_only" &&
                !caseInsensitiveEqual(seat.handle, ownerHandle)) {
                return false;
            }
        }
    }

    return true;
}

bool OctiBotPolicyEngine::isChallengeCompatible(const ChallengeInfo &challenge,
                                                const std::string &ownerHandle,
                                                const std::string &myHandle,
                                                std::string &outRejectReason) const {
    std::lock_guard<std::mutex> lock(_mutex);
    outRejectReason.clear();

    if (!_acceptChallenges) {
        outRejectReason = "challenges_disabled";
        return false;
    }

    if (!myHandle.empty() && caseInsensitiveEqual(challenge.challengerHandle, myHandle)) {
        outRejectReason = "self_challenge";
        return false;
    }

    if (!challenge.challengerHandle.empty()) {
        if (_banList.count(toLower(challenge.challengerHandle)) > 0) {
            outRejectReason = "banned";
            return false;
        }
        if (_friendsOnly &&
            _friendList.count(toLower(challenge.challengerHandle)) == 0 &&
            !caseInsensitiveEqual(challenge.challengerHandle, ownerHandle)) {
            outRejectReason = "friends_only";
            return false;
        }
        if (_opponentFilter == "humans_only" && challenge.challengerIsRobot) {
            outRejectReason = "humans_only";
            return false;
        }
        if (_opponentFilter == "robots_only" && !challenge.challengerIsRobot &&
            !caseInsensitiveEqual(challenge.challengerHandle, ownerHandle)) {
            outRejectReason = "robots_only";
            return false;
        }
        if (_opponentFilter == "owner_only" &&
            !caseInsensitiveEqual(challenge.challengerHandle, ownerHandle)) {
            outRejectReason = "owner_only";
            return false;
        }
    }

    const std::string effectiveMode =
        (challenge.twoPrincipals &&
         (challenge.mode == "4P" || challenge.mode == "4p" || challenge.mode == "4"))
            ? std::string("4P2")
            : challenge.mode;

    if (!_acceptModes.empty() && _acceptModes.count(effectiveMode) == 0) {
        outRejectReason = "mode_not_accepted";
        return false;
    }

    if (_acceptBases != "any" && effectiveMode != "OFK" &&
        effectiveMode != "4P" && effectiveMode != "4P2" &&
        std::to_string(challenge.bases) != _acceptBases) {
        outRejectReason = "bases_not_accepted";
        return false;
    }

    if (_acceptSuperProngs != "any") {
        bool wantSuper = (_acceptSuperProngs == "true" || _acceptSuperProngs == "1" || _acceptSuperProngs == "yes");
        if (challenge.superProngs != wantSuper) {
            outRejectReason = "super_prongs_not_accepted";
            return false;
        }
    }

    if (_acceptEdgeless != "any") {
        bool wantEdgeless = (_acceptEdgeless == "true" || _acceptEdgeless == "1" || _acceptEdgeless == "yes");
        if (challenge.edgeless != wantEdgeless) {
            outRejectReason = "edgeless_not_accepted";
            return false;
        }
    }

    if (_acceptTimeControl == "timed_only" && !challenge.timeControlEnabled) {
        outRejectReason = "timed_only";
        return false;
    }
    if (_acceptTimeControl == "untimed_only" && challenge.timeControlEnabled) {
        outRejectReason = "untimed_only";
        return false;
    }
    if (challenge.timeControlEnabled) {
        int initialSec = static_cast<int>(challenge.initialMs / 1000);
        int incSec = static_cast<int>(challenge.incrementMs / 1000);
        if (initialSec < _minInitialTimeSec || initialSec > _maxInitialTimeSec ||
            incSec < _minIncrementSec) {
            outRejectReason = "time_control_not_accepted";
            return false;
        }
    }

    return true;
}

std::vector<TableSummaryInfo> OctiBotPolicyEngine::rankCompatibleTables(
    const std::vector<TableSummaryInfo> &tables,
    const std::string &ownerHandle,
    const std::string &myHandle) const {

    std::vector<TableSummaryInfo> compatible;
    for (const auto &t : tables) {
        if (isTableCompatible(t, ownerHandle, myHandle)) {
            compatible.push_back(t);
        }
    }

    std::sort(compatible.begin(), compatible.end(),
        [this, &ownerHandle](const TableSummaryInfo &a, const TableSummaryInfo &b) {
            const bool aOfficial = a.isTournamentRoom || a.isExhibitionRoom;
            const bool bOfficial = b.isTournamentRoom || b.isExhibitionRoom;
            if (aOfficial != bOfficial) {
                return aOfficial; // Tournament & exhibition assignments first
            }

            bool aOwner = caseInsensitiveEqual(a.hostHandle, ownerHandle);
            bool bOwner = caseInsensitiveEqual(b.hostHandle, ownerHandle);
            if (aOwner != bOwner) {
                return aOwner; // Owner tables next
            }

            bool aFriend = isFriend(a.hostHandle);
            bool bFriend = isFriend(b.hostHandle);
            if (aFriend != bFriend) {
                return aFriend; // Friend tables next
            }

            if (a.seatsFilled != b.seatsFilled) {
                return a.seatsFilled > b.seatsFilled; // More filled seats first
            }

            return a.createdAtMs < b.createdAtMs; // Older tables first
        });

    return compatible;
}

bool OctiBotPolicyEngine::shouldKickSeatedPlayer(const TableSeatInfo &seat,
                                                const std::string &ownerHandle,
                                                bool isTournamentRoom) const {
    if (isTournamentRoom) {
        return false;
    }
    std::lock_guard<std::mutex> lock(_mutex);
    if (_banList.count(toLower(seat.handle)) > 0) {
        return true;
    }
    if (_opponentFilter == "humans_only" && seat.isRobot) {
        return true;
    }
    if (_friendsOnly) {
        if (_friendList.count(toLower(seat.handle)) == 0 &&
            !caseInsensitiveEqual(seat.handle, ownerHandle)) {
            return true;
        }
    }
    return false;
}

bool OctiBotPolicyEngine::shouldAcceptProposal(const GameProposalInfo &proposal,
                                              const std::string &proposerHandle,
                                              int currentEvalScore,
                                              int consecutiveRematches) const {
    std::lock_guard<std::mutex> lock(_mutex);

    if (_banList.count(toLower(proposerHandle)) > 0) {
        return false;
    }

    bool friendProposer = (_friendList.count(toLower(proposerHandle)) > 0);

    if (proposal.type == "DRAW_OFFER") {
        return currentEvalScore <= _acceptDrawEvalThreshold;
    }
    if (proposal.type == "UNDO_REQUEST") {
        if (_acceptUndo == "always") {
            return true;
        }
        if (_acceptUndo == "friends_only") {
            return friendProposer;
        }
        return false;
    }
    if (proposal.type == "PAUSE_REQUEST") {
        if (_acceptPause == "always") {
            return true;
        }
        if (_acceptPause == "friends_only") {
            return friendProposer;
        }
        return false;
    }
    if (proposal.type == "REMATCH_REQUEST") {
        if (consecutiveRematches >= _maxConsecutiveRematches) {
            return false;
        }
        if (_acceptRematch == "always") {
            return true;
        }
        if (_acceptRematch == "friends_only") {
            return friendProposer;
        }
        return false;
    }

    return false;
}

CreateTableRequest OctiBotPolicyEngine::buildHostTableRequest() const {
    std::lock_guard<std::mutex> lock(_mutex);
    CreateTableRequest req;
    req.mode = _hostMode;
    req.bases = _hostBases;
    req.superProngs = _hostSuperProngs;
    req.edgeless = _hostEdgeless;
    if (!_hostVariants.empty()) {
        const HostVariantSpec &v = _hostVariants[_nextHostVariantIndex % _hostVariants.size()];
        _nextHostVariantIndex = (_nextHostVariantIndex + 1) % _hostVariants.size();
        req.mode = v.mode;
        req.bases = v.bases;
        req.superProngs = v.superProngs;
        req.edgeless = v.edgeless;
    }
    req.twoPrincipals = caseInsensitiveEqual(trim(req.mode), "4P2");
    if (req.twoPrincipals) {
        req.mode = "4P2";
    }
    req.timeControlEnabled = _hostTimeControlEnabled;
    req.initialMs = _hostInitialMs;
    req.incrementMs = _hostIncrementMs;
    req.allowRobots = _hostAllowRobots && (_opponentFilter != "humans_only");

    int seatCount = (req.mode == "4P") ? 4 : 2;
    std::string hs = toLower(trim(_hostSeat));
    if (hs == "wait_for_human" || hs == "0" || hs == "unseated") {
        req.seat = 0;
    } else if (hs == "1" || hs == "a") {
        req.seat = 1;
    } else if (hs == "2" || hs == "b") {
        req.seat = 2;
    } else if ((hs == "3" || hs == "c") && seatCount == 4) {
        req.seat = 3;
    } else if ((hs == "4" || hs == "d") && seatCount == 4) {
        req.seat = 4;
    } else {
        thread_local std::mt19937 rng(std::random_device{}());
        std::uniform_int_distribution<int> dist(1, seatCount);
        req.seat = dist(rng);
    }
    return req;
}

MatchmakingRequest OctiBotPolicyEngine::buildMatchmakingRequest() const {
    std::lock_guard<std::mutex> lock(_mutex);
    MatchmakingRequest req;
    req.mode = _hostMode;
    req.bases = _hostBases;
    req.superProngs = _hostSuperProngs;
    req.edgeless = _hostEdgeless;
    req.twoPrincipals = caseInsensitiveEqual(trim(req.mode), "4P2");
    if (req.twoPrincipals) {
        req.mode = "4P2";
    }
    req.timeControlEnabled = _hostTimeControlEnabled;
    req.initialMs = _hostInitialMs;
    req.incrementMs = _hostIncrementMs;
    req.allowRobots = _hostAllowRobots && (_opponentFilter != "humans_only");
    return req;
}

namespace {

// Allocation-free helpers so the noexcept clock helpers below cannot throw.
void trimmedBounds(const std::string &s, std::size_t &begin, std::size_t &end) noexcept {
    begin = 0;
    end = s.size();
    while (begin < end && std::isspace(static_cast<unsigned char>(s[begin]))) {
        ++begin;
    }
    while (end > begin && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
}

bool isBlank(const std::string &s) noexcept {
    std::size_t begin = 0;
    std::size_t end = 0;
    trimmedBounds(s, begin, end);
    return begin == end;
}

// Case-insensitive comparison of the trimmed s against a lowercase token.
bool trimmedEqualsLowerToken(const std::string &s, const char *lowerToken) noexcept {
    std::size_t begin = 0;
    std::size_t end = 0;
    trimmedBounds(s, begin, end);
    const std::size_t len = std::strlen(lowerToken);
    if (end - begin != len) {
        return false;
    }
    for (std::size_t i = 0; i < len; ++i) {
        const int c = std::tolower(static_cast<unsigned char>(s[begin + i]));
        if (c != static_cast<unsigned char>(lowerToken[i])) {
            return false;
        }
    }
    return true;
}

} // namespace

const char *timedMaxEffortModeToString(TimedMaxEffortMode mode) noexcept {
    switch (mode) {
    case TimedMaxEffortMode::Always:
        return "always";
    case TimedMaxEffortMode::Never:
        return "never";
    case TimedMaxEffortMode::Auto:
        break;
    }
    return "auto";
}

bool parseTimedMaxEffortMode(const std::string &raw,
                             TimedMaxEffortMode &outMode) noexcept {
    if (trimmedEqualsLowerToken(raw, "auto")) {
        outMode = TimedMaxEffortMode::Auto;
        return true;
    }
    if (trimmedEqualsLowerToken(raw, "always")) {
        outMode = TimedMaxEffortMode::Always;
        return true;
    }
    if (trimmedEqualsLowerToken(raw, "never")) {
        outMode = TimedMaxEffortMode::Never;
        return true;
    }
    return false;
}

bool isBotToBotGame(const GameViewData &game) noexcept {
    int occupiedCount = 0;
    for (const auto &s : game.seats) {
        const bool hasHandle =
            !isBlank(s.handle) && !trimmedEqualsLowerToken(s.handle, "(empty)");
        const bool hasPlayerUuid = !isBlank(s.playerUuid);
        const bool hasRobotUuid = !isBlank(s.robotUuid);
        const bool occupied = hasHandle || hasPlayerUuid || hasRobotUuid || s.isRobot;
        if (!occupied) {
            continue;
        }
        ++occupiedCount;
        const bool seatIsRobot = s.isRobot || hasRobotUuid;
        if (!seatIsRobot) {
            return false;
        }
    }
    return occupiedCount >= 2;
}

bool isMaxEffortTimedGame(const TimedClockBudgetPolicy &policy,
                          const GameViewData &game) noexcept {
    if (!game.timeControlEnabled) {
        return false;
    }
    switch (policy.timedMaxEffortMode) {
    case TimedMaxEffortMode::Always:
        return true;
    case TimedMaxEffortMode::Never:
        return false;
    case TimedMaxEffortMode::Auto:
        break;
    }
    return game.isTournamentRoom || game.isExhibitionRoom || isBotToBotGame(game);
}

void applyConfigToTimedClockPolicy(const OctiBotConfigStore &config,
                                   TimedClockBudgetPolicy &policy) {
    policy.timedAutoPace =
        config.getBool("timed_auto_pace", policy.timedAutoPace);
    policy.timedVariantAware =
        config.getBool("timed_variant_aware", policy.timedVariantAware);
    policy.timedSoftStop =
        config.getBool("timed_soft_stop", policy.timedSoftStop);
    if (config.hasKey("timed_max_effort_mode")) {
        TimedMaxEffortMode parsedMode = TimedMaxEffortMode::Auto;
        policy.timedMaxEffortMode =
            parseTimedMaxEffortMode(config.getString("timed_max_effort_mode"), parsedMode)
                ? parsedMode
                : TimedMaxEffortMode::Auto;
    }
    policy.timedTimeBudgetMinMs =
        config.getInt("timed_time_budget_min_ms", policy.timedTimeBudgetMinMs);
    policy.timedTimeBudgetMaxMs =
        config.getInt("timed_time_budget_max_ms", policy.timedTimeBudgetMaxMs);
    policy.tournamentTimedTimeBudgetMaxMs = normalizeTournamentTimedBudgetMaxMs(
        config.getInt("tournament_timed_time_budget_max_ms",
                      policy.tournamentTimedTimeBudgetMaxMs));
    policy.clockSafetyMarginMs =
        config.getInt("clock_safety_margin_ms", policy.clockSafetyMarginMs);
    policy.timedOpeningTaperMaxPly =
        config.getInt("timed_opening_taper_max_ply", policy.timedOpeningTaperMaxPly);
    policy.timedOpeningTaperPct =
        config.getInt("timed_opening_taper_pct", policy.timedOpeningTaperPct);
    policy.timedMidgameHorizonMoves =
        config.getInt("timed_midgame_horizon_moves", policy.timedMidgameHorizonMoves);
    policy.timedEndgameHorizonMoves =
        config.getInt("timed_endgame_horizon_moves", policy.timedEndgameHorizonMoves);
    policy.timedEndgameMinPly =
        config.getInt("timed_endgame_min_ply", policy.timedEndgameMinPly);
    policy.timedIncrementWeightPct =
        config.getInt("timed_increment_weight_pct", policy.timedIncrementWeightPct);
    policy.timedMaxBankFractionPct =
        config.getInt("timed_max_bank_fraction_pct", policy.timedMaxBankFractionPct);
    policy.timedEmergencyFloorMs =
        config.getInt("timed_emergency_floor_ms", policy.timedEmergencyFloorMs);
    policy.timedNoIncHorizonScalePct =
        config.getInt("timed_no_inc_horizon_scale_pct", policy.timedNoIncHorizonScalePct);
}

void serializeTimedClockPolicyToMap(const TimedClockBudgetPolicy &policy,
                                    std::map<std::string, std::string> &out) {
    out["timed_auto_pace"] = policy.timedAutoPace ? "true" : "false";
    out["timed_variant_aware"] = policy.timedVariantAware ? "true" : "false";
    out["timed_soft_stop"] = policy.timedSoftStop ? "true" : "false";
    out["timed_max_effort_mode"] = timedMaxEffortModeToString(policy.timedMaxEffortMode);
    out["timed_time_budget_min_ms"] = std::to_string(policy.timedTimeBudgetMinMs);
    out["timed_time_budget_max_ms"] = std::to_string(policy.timedTimeBudgetMaxMs);
    out["tournament_timed_time_budget_max_ms"] =
        std::to_string(normalizeTournamentTimedBudgetMaxMs(policy.tournamentTimedTimeBudgetMaxMs));
    out["clock_safety_margin_ms"] = std::to_string(policy.clockSafetyMarginMs);
    out["timed_opening_taper_max_ply"] = std::to_string(policy.timedOpeningTaperMaxPly);
    out["timed_opening_taper_pct"] = std::to_string(policy.timedOpeningTaperPct);
    out["timed_midgame_horizon_moves"] = std::to_string(policy.timedMidgameHorizonMoves);
    out["timed_endgame_horizon_moves"] = std::to_string(policy.timedEndgameHorizonMoves);
    out["timed_endgame_min_ply"] = std::to_string(policy.timedEndgameMinPly);
    out["timed_increment_weight_pct"] = std::to_string(policy.timedIncrementWeightPct);
    out["timed_max_bank_fraction_pct"] = std::to_string(policy.timedMaxBankFractionPct);
    out["timed_emergency_floor_ms"] = std::to_string(policy.timedEmergencyFloorMs);
    out["timed_no_inc_horizon_scale_pct"] = std::to_string(policy.timedNoIncHorizonScalePct);
}

ResolvedVariantClockParams resolveVariantTimedClockParams(
    const TimedClockBudgetPolicy &policy,
    const GameViewData &game) {
    const int baseOpen = std::max(0, policy.timedOpeningTaperMaxPly);
    const int basePct = std::clamp(policy.timedOpeningTaperPct, 1, 200);
    const int baseMid = std::clamp(policy.timedMidgameHorizonMoves, 1, 200);
    const int baseEnd = std::max(0, policy.timedEndgameMinPly);
    const int baseEndH = std::clamp(policy.timedEndgameHorizonMoves, 1, 200);

    ResolvedVariantClockParams res;
    res.openingMaxPly = baseOpen;
    res.openingPct = basePct;
    res.midHorizon = baseMid;
    res.endMinPly = baseEnd;
    res.endHorizon = baseEndH;

    if (policy.timedVariantAware) {
        std::string vMode = game.mode;
        int vBases = game.bases;
        bool vSuperProngs = game.superProngs;
        bool vEdgeless = game.edgeless;
        bool vTwoPrincipals = game.twoPrincipals;
        if (!game.variant.empty() && isValidOctiVariantCode(game.variant)) {
            OctiGameMode pm = GAME_MODE_2;
            int pb = 3;
            bool psp = false;
            bool ped = false;
            bool ptp = false;
            if (parseOctiVariantCode(game.variant, pm, pb, psp, ped, ptp)) {
                vTwoPrincipals = (pm == GAME_MODE_4) && (ptp || game.twoPrincipals);
                vMode = (pm == GAME_MODE_4)
                            ? (vTwoPrincipals ? "4P2" : "4P")
                            : ((pm == GAME_MODE_OFK) ? "OFK" : "2P");
                vBases = pb;
                vSuperProngs = psp;
                vEdgeless = ped;
            }
        } else {
            for (char &c : vMode) {
                c = static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
            }
            if ((vMode == "4P" || vMode == "4") && vTwoPrincipals) {
                vMode = "4P2";
            }
        }

        auto scalePosInt = [](int base, int num, int den, int minVal, int maxVal) -> int {
            if (base <= 0 && minVal == 0) {
                return 0;
            }
            const std::int64_t scaled =
                (static_cast<std::int64_t>(base) * num + den / 2) / den;
            return static_cast<int>(
                std::clamp<std::int64_t>(scaled, std::max(1, minVal), maxVal));
        };

        const int openMaxUpper = std::max(200, baseOpen * 2);
        const int endMaxUpper = std::max(400, baseEnd * 2);
        const int horizonMaxUpper = (vMode == "4P2") ? 400 : 200;

        if (vMode == "OFK") {
            res.openingMaxPly = scalePosInt(baseOpen, 4, 12, 0, openMaxUpper);
            res.openingPct = scalePosInt(basePct, 75, 50, 1, 200);
            res.midHorizon = scalePosInt(baseMid, 14, 24, 1, 200);
            res.endMinPly = scalePosInt(baseEnd, 20, 64, 0, endMaxUpper);
            res.endHorizon = scalePosInt(baseEndH, 10, 16, 1, 200);
        } else if (vMode == "2P" && vBases == 1) {
            res.openingMaxPly = scalePosInt(baseOpen, 8, 12, 0, openMaxUpper);
            res.openingPct = scalePosInt(basePct, 55, 50, 1, 200);
            res.midHorizon = scalePosInt(baseMid, 20, 24, 1, 200);
            res.endMinPly = scalePosInt(baseEnd, 40, 64, 0, endMaxUpper);
            res.endHorizon = scalePosInt(baseEndH, 14, 16, 1, 200);
        } else if (vMode == "4P") {
            res.openingMaxPly = scalePosInt(baseOpen, 16, 12, 0, openMaxUpper);
            res.openingPct = scalePosInt(basePct, 60, 50, 1, 200);
            res.midHorizon = scalePosInt(baseMid, 22, 24, 1, 200);
            res.endMinPly = scalePosInt(baseEnd, 96, 64, 0, endMaxUpper);
            res.endHorizon = scalePosInt(baseEndH, 16, 16, 1, 200);
        } else if (vMode == "4P2") {
            // 1 shared principal clock funds 2 moves per 4-ply round (2x 4P move horizons).
            res.openingMaxPly = scalePosInt(baseOpen, 16, 12, 0, openMaxUpper);
            res.openingPct = scalePosInt(basePct, 60, 50, 1, 200);
            res.midHorizon = scalePosInt(baseMid, 44, 24, 1, horizonMaxUpper);
            res.endMinPly = scalePosInt(baseEnd, 96, 64, 0, endMaxUpper);
            res.endHorizon = scalePosInt(baseEndH, 32, 16, 1, horizonMaxUpper);
        }

        if (vMode != "OFK" && (vSuperProngs || vEdgeless)) {
            if (res.openingMaxPly > 0) {
                res.openingMaxPly = std::max(1, (res.openingMaxPly * 3 + 2) / 4);
            }
            res.openingPct = std::min(std::max(90, basePct), res.openingPct + 15);
        }

        res.midHorizon = std::clamp(res.midHorizon, 1, horizonMaxUpper);
        res.endHorizon = std::clamp(res.endHorizon, 1, horizonMaxUpper);
        res.openingPct = std::clamp(res.openingPct, 1, 200);
        if (baseEnd > baseOpen) {
            res.endMinPly = std::max(res.endMinPly, res.openingMaxPly);
        }
    }

    return res;
}

TimedMoveBudgetBreakdown computeClockManagedMoveBudget(
    const TimedClockBudgetPolicy &policy,
    int configuredUntimedBudgetMs,
    const GameViewData &game,
    std::int64_t remainingClockMs,
    int currentPly,
    int extraEngineStopOverheadMs) {
    constexpr std::int64_t kMaxSafeMs = 86400000LL * 365;
    const int safeUntimedMs = static_cast<int>(
        std::clamp<std::int64_t>(configuredUntimedBudgetMs, 1, 36000000LL));

    const ResolvedVariantClockParams resolved =
        resolveVariantTimedClockParams(policy, game);
    const int openingMaxPly = resolved.openingMaxPly;
    const int openingPctCfg = resolved.openingPct;
    const int midHorizon = resolved.midHorizon;
    const int endMinPly = resolved.endMinPly;
    const int endHorizon = resolved.endHorizon;

    const int baseHorizon = (currentPly >= endMinPly) ? endHorizon : midHorizon;

    TimedMoveBudgetBreakdown bd;
    bd.allocatedBudgetMs = safeUntimedMs;
    bd.hardClockCeilingMs = safeUntimedMs;
    bd.usableClockMs = 0;
    bd.horizonMoves = baseHorizon;
    bd.usedDynamicClock = false;

    if (!game.timeControlEnabled) {
        return bd;
    }

    bd.usedDynamicClock = true;
    const std::int64_t remMs =
        std::clamp<std::int64_t>(remainingClockMs, -kMaxSafeMs, kMaxSafeMs);
    const std::int64_t incMs =
        std::clamp<std::int64_t>(game.incrementMs, 0, kMaxSafeMs);
    const int noIncScalePct =
        (incMs == 0)
            ? std::clamp(policy.timedNoIncHorizonScalePct, 100, 300)
            : 100;
    const int horizon = std::clamp((baseHorizon * noIncScalePct) / 100, 1, 600);
    bd.horizonMoves = horizon;

    const std::int64_t baseSafetyMs =
        std::clamp<std::int64_t>(policy.clockSafetyMarginMs, 50, 36000000LL);
    const std::int64_t extraStopMs =
        std::clamp<std::int64_t>(extraEngineStopOverheadMs, 0, 36000000LL);
    const std::int64_t effectiveSafetyMs = baseSafetyMs + extraStopMs;
    const std::int64_t emergencyFloorMs =
        std::clamp<std::int64_t>(policy.timedEmergencyFloorMs, 50, 36000000LL);

    if (remMs <= effectiveSafetyMs) {
        const std::int64_t thirdRem = (remMs > 0) ? (remMs / 3) : 0;
        const int emergMs = static_cast<int>(
            std::clamp<std::int64_t>(thirdRem, 50, emergencyFloorMs));
        bd.usableClockMs = 0;
        bd.allocatedBudgetMs = emergMs;
        bd.hardClockCeilingMs = emergMs;
        bd.clampedBySafetyCeiling = true;
        bd.inEmergencyTimeTrouble = true;
        return bd;
    }

    const std::int64_t usableMs = remMs - effectiveSafetyMs;
    bd.usableClockMs = usableMs;

    const std::int64_t incWeightPct =
        std::clamp<std::int64_t>(policy.timedIncrementWeightPct, 0, 100);
    const std::int64_t maxBankPct =
        std::clamp<std::int64_t>(policy.timedMaxBankFractionPct, 1, 100);

    const std::int64_t bankTargetMs =
        usableMs / static_cast<std::int64_t>(horizon);
    const std::int64_t incTargetMs = (incMs * incWeightPct) / 100;
    const std::int64_t rawUntaperedMs = bankTargetMs + incTargetMs;

    const std::int64_t effMinMs =
        std::clamp<std::int64_t>(policy.timedTimeBudgetMinMs, 10, 36000000LL);
    const std::int64_t configuredMaxMs = policy.timedAutoPace
        ? std::clamp<std::int64_t>(
              effectiveTimedTimeBudgetMaxMs(policy, game),
              10,
              36000000LL)
        : static_cast<std::int64_t>(safeUntimedMs);
    const std::int64_t effMaxMs = std::max<std::int64_t>(effMinMs, configuredMaxMs);

    std::int64_t softTargetMs = rawUntaperedMs;
    if (softTargetMs < effMinMs) {
        softTargetMs = effMinMs;
        bd.clampedByMin = true;
    }
    if (softTargetMs > effMaxMs) {
        softTargetMs = effMaxMs;
        bd.clampedByMax = true;
    }

    if (openingMaxPly > 0 && currentPly >= 0 && currentPly < openingMaxPly) {
        const std::int64_t startPct = static_cast<std::int64_t>(openingPctCfg);
        const std::int64_t ply64 = static_cast<std::int64_t>(currentPly);
        const std::int64_t span64 = static_cast<std::int64_t>(openingMaxPly);
        const std::int64_t effOpenPct =
            startPct + ((100 - startPct) * ply64 * ply64) / (span64 * span64);
        softTargetMs = (softTargetMs * effOpenPct) / 100;
        if (softTargetMs < effMinMs) {
            softTargetMs = effMinMs;
            bd.clampedByMin = true;
        }
        if (softTargetMs > effMaxMs) {
            softTargetMs = effMaxMs;
            bd.clampedByMax = true;
        }
    }

    const std::int64_t bankFractionCapMs = (usableMs * maxBankPct) / 100;
    const std::int64_t hardCeiling64 = std::min<std::int64_t>(
        usableMs,
        std::max<std::int64_t>(emergencyFloorMs, bankFractionCapMs));
    const std::int64_t clampedHardCeiling64 =
        std::clamp<std::int64_t>(hardCeiling64, 1, 36000000LL);
    bd.hardClockCeilingMs = static_cast<int>(clampedHardCeiling64);

    std::int64_t finalMs = softTargetMs;
    if (finalMs > clampedHardCeiling64) {
        finalMs = clampedHardCeiling64;
        bd.clampedBySafetyCeiling = true;
    }
    bd.allocatedBudgetMs = static_cast<int>(finalMs);
    return bd;
}

std::int64_t computeEffectiveRemainingClockMs(
    const GameViewData &game,
    int mySeat,
    std::int64_t snapshotFetchedAtMs,
    std::int64_t nowAtTurnStartMs) {
    std::int64_t rawClockMs = -1;
    bool foundSeat = false;
    for (const auto &s : game.seats) {
        if (s.seat == mySeat) {
            rawClockMs = s.clockMs;
            foundSeat = true;
            break;
        }
    }
    if (!foundSeat) {
        return 0;
    }
    if (!game.timeControlEnabled || rawClockMs < 0) {
        return rawClockMs;
    }
    if (game.phase != "IN_PROGRESS" || game.paused || game.turnSeat != mySeat) {
        return std::max<std::int64_t>(0, rawClockMs);
    }

    const std::int64_t localSinceFetchMs =
        (snapshotFetchedAtMs > 0 && nowAtTurnStartMs > snapshotFetchedAtMs)
            ? (nowAtTurnStartMs - snapshotFetchedAtMs)
            : 0;

    // On octi-server, liveClockLocked already subtracts turnElapsedMs from seat.clockMs
    // at snapshot generation time. Only deduct turnElapsedMs if a caller supplied an
    // un-decremented full initial bank on a player's opening turn.
    const bool isFourCornerMode =
        game.twoPrincipals ||
        trimmedEqualsLowerToken(game.mode, "4p") ||
        trimmedEqualsLowerToken(game.mode, "4p2") ||
        trimmedEqualsLowerToken(game.mode, "4");
    const int firstTurnPlies = isFourCornerMode ? 4 : 2;
    const std::int64_t turnElapsed = std::max<std::int64_t>(0, game.turnElapsedMs);
    const std::int64_t unaccountedServerTurnElapsedMs =
        (game.plyCount >= 0 && game.plyCount < firstTurnPlies &&
         game.initialMs > 0 && rawClockMs >= game.initialMs && turnElapsed > 0)
            ? turnElapsed
            : 0;

    return std::max<std::int64_t>(
        0, rawClockMs - unaccountedServerTurnElapsedMs - localSinceFetchMs);
}

OctiBotTurnClockAdvisor::OctiBotTurnClockAdvisor(TurnClockAdvisorConfig config)
    : _cfg(std::move(config))
    , _resolved(resolveVariantTimedClockParams(_cfg.policy, _cfg.game))
    , _activeBudgetMs(static_cast<std::int64_t>(_cfg.baseBudgetMs)) {
}

SearchClockAction OctiBotTurnClockAdvisor::evaluateIteration(
    const SearchIterationProgress &p) {
    const bool hasPrev = _hasPrev;
    const int scoreDelta = hasPrev ? (p.bestScore - _prevBestScore) : 0;

    bool effectivePvChanged = p.pvChanged;
    if (hasPrev && !effectivePvChanged) {
        if (!p.bestMove.empty() && !_prevBestMove.empty() &&
            p.bestMove != _prevBestMove) {
            effectivePvChanged = true;
        } else if (p.bestMoveKey != 0ULL && _prevBestMoveKey != 0ULL &&
                   p.bestMoveKey != _prevBestMoveKey) {
            effectivePvChanged = true;
        }
    }

    if (!hasPrev || effectivePvChanged) {
        _stableBestDepths = 1;
    } else {
        ++_stableBestDepths;
    }

    if (hasPrev && _prevIterElapsedMs >= 50 && p.iterElapsedMs >= 50) {
        _observedEbf = std::clamp(
            static_cast<double>(p.iterElapsedMs) /
                static_cast<double>(_prevIterElapsedMs),
            2.0, 6.0);
    }

    _hasPrev = true;
    _prevBestScore = p.bestScore;
    _prevBestMove = p.bestMove;
    _prevBestMoveKey = p.bestMoveKey;
    _prevIterElapsedMs = p.iterElapsedMs;

    const bool inOpeningTaper =
        (_resolved.openingMaxPly > 0 &&
         _cfg.currentPly >= 0 &&
         _cfg.currentPly < _resolved.openingMaxPly);

    if (_cfg.game.timeControlEnabled &&
        _cfg.allowInPlaceExtension &&
        _extensionsUsed < _cfg.maxInPlaceExtensions &&
        p.depth >= 5 &&
        !p.isMateScore &&
        _activeBudgetMs > 0) {
        const std::int64_t remActiveMs = _activeBudgetMs - p.elapsedMs;
        const std::int64_t nearDeadlineThreshMs = std::max<std::int64_t>(
            p.iterElapsedMs * 2, (_activeBudgetMs * 25) / 100);
        const int effSwingCp = std::max(1, _cfg.swingThresholdCp);
        const bool unstable =
            effectivePvChanged ||
            (hasPrev && scoreDelta <= -effSwingCp) ||
            (hasPrev && !inOpeningTaper && std::abs(scoreDelta) >= effSwingCp);

        if (remActiveMs < nearDeadlineThreshMs && unstable) {
            const std::int64_t safetyMs = std::clamp<std::int64_t>(
                _cfg.policy.clockSafetyMarginMs, 50, 36000000LL);
            const std::int64_t clockCeilingFromRemMs =
                _cfg.remainingClockMs - safetyMs;
            const std::int64_t effectiveHardCeilingMs = std::min<std::int64_t>(
                static_cast<std::int64_t>(_cfg.hardClockCeilingMs),
                clockCeilingFromRemMs);

            if ((_cfg.remainingClockMs - p.elapsedMs) > safetyMs &&
                effectiveHardCeilingMs >= _activeBudgetMs + 500) {
                int grantedExtra = _cfg.maxExtraBudgetMs;
                bool permitted = true;
                if (_cfg.tryGrantExtension) {
                    grantedExtra = 0;
                    permitted = _cfg.tryGrantExtension(
                        p.elapsedMs, _cfg.baseBudgetMs, grantedExtra);
                }
                if (permitted && grantedExtra > 0) {
                    const std::int64_t newBudgetMs = std::min<std::int64_t>(
                        effectiveHardCeilingMs,
                        _activeBudgetMs + static_cast<std::int64_t>(grantedExtra));
                    if (newBudgetMs >= _activeBudgetMs + 500) {
                        _activeBudgetMs = newBudgetMs;
                        ++_extensionsUsed;
                        return SearchClockAction{
                            SearchClockDecision::EXTEND_BUDGET,
                            newBudgetMs,
                            "instability_extend"
                        };
                    }
                }
            }
        }
    }

    const int effDropGuardCp = std::max(0, _cfg.dropGuardCp);
    if (!_cfg.game.timeControlEnabled ||
        !_cfg.allowSoftStop ||
        _activeBudgetMs <= 0 ||
        _extensionsUsed > 0 ||
        p.isLosingMate ||
        (hasPrev && scoreDelta < -effDropGuardCp)) {
        return SearchClockAction{SearchClockDecision::CONTINUE, 0, ""};
    }

    if (inOpeningTaper &&
        p.depth >= 6 &&
        _stableBestDepths >= 3 &&
        !effectivePvChanged &&
        std::abs(scoreDelta) <= std::max(0, _cfg.openingStableMaxDeltaCp) &&
        p.elapsedMs >= std::max<std::int64_t>(400, (_activeBudgetMs * 30) / 100)) {
        return SearchClockAction{
            SearchClockDecision::STOP_NOW, 0, "opening_stable"};
    }

    if (p.depth >= 4 && !effectivePvChanged && p.iterElapsedMs >= 50) {
        const std::int64_t predictedNextMs =
            static_cast<std::int64_t>(static_cast<double>(p.iterElapsedMs) * _observedEbf);
        const std::int64_t remBudgetMs =
            std::max<std::int64_t>(0, _activeBudgetMs - p.elapsedMs);
        if (remBudgetMs < (predictedNextMs * 65) / 100 ||
            (p.elapsedMs >= (_activeBudgetMs * 60) / 100 && _stableBestDepths >= 2)) {
            return SearchClockAction{
                SearchClockDecision::STOP_NOW, 0, "ebf_next_iter_unlikely"};
        }
    }

    if (p.depth >= 7 &&
        _stableBestDepths >= 4 &&
        !effectivePvChanged &&
        p.elapsedMs >= std::max<std::int64_t>(500, (_activeBudgetMs * 45) / 100)) {
        return SearchClockAction{
            SearchClockDecision::STOP_NOW, 0, "stable_pv"};
    }

    return SearchClockAction{SearchClockDecision::CONTINUE, 0, ""};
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
