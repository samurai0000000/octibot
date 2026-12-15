/*
 * OctiDefs.hxx
 *
 * Copyright (C) 2026, Charles Chiou
 */

#ifndef OCTI_DEFS_HXX
#define OCTI_DEFS_HXX

#include "OctiCore.hxx"

#include <cstddef>
#include <string>
#include <vector>

#ifndef OCTI_APP_VERSION
#define OCTI_APP_VERSION (::octi::OctiCore::versionString())
#endif

#ifndef OCTI_SERVER_HOST_DEFAULT
#define OCTI_SERVER_HOST_DEFAULT "octi.selfso.com"
#endif

#ifndef OCTI_SERVER_FALLBACK_HOST_DEFAULT
#define OCTI_SERVER_FALLBACK_HOST_DEFAULT "trumpet.selfso.com"
#endif

#ifndef OCTI_DATA_ATTRIBUTION_DEFAULT
#define OCTI_DATA_ATTRIBUTION_DEFAULT OCTI_SERVER_HOST_DEFAULT
#endif

namespace octi {

constexpr const char *OCTI_SERVER_HOST = OCTI_SERVER_HOST_DEFAULT;
constexpr int OCTI_SERVER_PORT = 443;
constexpr const char *OCTI_SERVER_FALLBACK_HOST = OCTI_SERVER_FALLBACK_HOST_DEFAULT;
constexpr int OCTI_SERVER_FALLBACK_PORT = 6874;
constexpr int OCTI_SERVER_DAEMON_PORT = 6874;
constexpr int OCTI_PROTOCOL_VERSION = 1;
constexpr int OCTI_MIN_PROTOCOL_VERSION = 1;
constexpr const char *OCTI_DATA_ATTRIBUTION = OCTI_DATA_ATTRIBUTION_DEFAULT;

constexpr int OCTI_NO_PROGRESS_DRAW_PLIES_2P = 30;
constexpr int OCTI_NO_PROGRESS_DRAW_PLIES_4P = 60;

constexpr int OCTI_ROBOT_MAX_PLIES_2P_3B = 300;
constexpr int OCTI_ROBOT_MAX_PLIES_2P_1B = 200;
constexpr int OCTI_ROBOT_MAX_PLIES_4P    = 240;
constexpr int OCTI_ROBOT_MAX_PLIES_OFK   = 100;

constexpr int OCTI_MIN_RATED_RESIGN_PLIES_CASUAL           = 8;
constexpr int OCTI_MIN_RATED_RESIGN_PLIES_TOURNAMENT_2SEAT = 2;
constexpr int OCTI_ARENA_RATED_PAIR_CAP_24H                = 4;
constexpr int OCTI_ARENA_RATED_QUARTET_CAP_24H             = 4;
constexpr std::size_t OCTI_MAX_SUPPORTED_VARIANTS_ITEMS    = 64;

constexpr int OCTI_MAX_NO_PROGRESS_DRAW_LIMIT = 1000;
constexpr int OCTI_MAX_PLIES_PER_GAME_LIMIT   = 10000;

enum OctiGameMode {
    GAME_MODE_UNDEF = 0,
    GAME_MODE_2     = 1,
    GAME_MODE_4     = 2,
    GAME_MODE_OFK   = 3,
};

enum OctiGameBases {
    GAME_BASES_1 = 1,
    GAME_BASES_3 = 3,
};

inline int defaultNoProgressDrawLimit(OctiGameMode mode)
{
    return (mode == GAME_MODE_4)
        ? OCTI_NO_PROGRESS_DRAW_PLIES_4P
        : OCTI_NO_PROGRESS_DRAW_PLIES_2P;
}

inline int defaultRobotMaxPliesForVariant(OctiGameMode mode,
                                          OctiGameBases bases,
                                          bool useSuperProngs,
                                          bool useEdgelessBoard)
{
    (void)useSuperProngs;
    (void)useEdgelessBoard;
    if (mode == GAME_MODE_OFK) return OCTI_ROBOT_MAX_PLIES_OFK;
    if (mode == GAME_MODE_4)   return OCTI_ROBOT_MAX_PLIES_4P;
    return (bases == GAME_BASES_1) ? OCTI_ROBOT_MAX_PLIES_2P_1B
                                   : OCTI_ROBOT_MAX_PLIES_2P_3B;
}

inline int defaultRobotMaxPliesForVariant(OctiGameMode mode,
                                          int bases,
                                          bool useSuperProngs,
                                          bool useEdgelessBoard)
{
    return defaultRobotMaxPliesForVariant(
        mode,
        (bases == 1) ? GAME_BASES_1 : GAME_BASES_3,
        useSuperProngs,
        useEdgelessBoard);
}

enum OctiPlayer {
    PLAYER_UNDEF = 0,
    PLAYER_A     = 1,
    PLAYER_B     = 2,
    PLAYER_C     = 3,
    PLAYER_D     = 4,
};

enum OctiPodType {
    POD_UNDEF = 0,
    A_POD     = 1,
    B_POD     = 2,
    C_POD     = 3,
    D_POD     = 4,
};

enum OctiProngType {
    NO_PRONG     = 0,
    NORMAL_PRONG = 1,
    SUPER_PRONG  = 2,
};

enum OctiSquareType {
    NEUTRAL_SQUARE      = 0,
    A_HOME_SQUARE       = 1,
    B_HOME_SQUARE       = 2,
    C_HOME_SQUARE       = 3,
    D_HOME_SQUARE       = 4,
    NEUTRAL_OCTI_SQUARE = 5,
};

enum OctiDir {
    DIR_UNDEF = -1,
    DIR_N     = 0,
    DIR_NE    = 1,
    DIR_E     = 2,
    DIR_SE    = 3,
    DIR_S     = 4,
    DIR_SW    = 5,
    DIR_W     = 6,
    DIR_NW    = 7,
    DIR_MAX   = 8,
};

inline OctiDir charToDir(char c)
{
    if (c >= 'A' && c <= 'H') {
        return static_cast<OctiDir>(c - 'A');
    }
    if (c >= 'a' && c <= 'h') {
        return static_cast<OctiDir>(c - 'a');
    }
    return DIR_UNDEF;
}

inline char dirToChar(OctiDir dir)
{
    if (dir >= DIR_N && dir <= DIR_NW) {
        return static_cast<char>('a' + static_cast<int>(dir));
    }
    return '?';
}

inline int dirDeltaX(OctiDir dir)
{
    switch (dir) {
    case DIR_N:  return 0;
    case DIR_NE: return 1;
    case DIR_E:  return 1;
    case DIR_SE: return 1;
    case DIR_S:  return 0;
    case DIR_SW: return -1;
    case DIR_W:  return -1;
    case DIR_NW: return -1;
    default:     return 0;
    }
}

inline int dirDeltaY(OctiDir dir)
{
    switch (dir) {
    case DIR_N:  return 1;
    case DIR_NE: return 1;
    case DIR_E:  return 0;
    case DIR_SE: return -1;
    case DIR_S:  return -1;
    case DIR_SW: return -1;
    case DIR_W:  return 0;
    case DIR_NW: return 1;
    default:     return 0;
    }
}

inline OctiDir deltaToDir(int dx, int dy)
{
    if (dx == 0 && dy == 1)   return DIR_N;
    if (dx == 1 && dy == 1)   return DIR_NE;
    if (dx == 1 && dy == 0)   return DIR_E;
    if (dx == 1 && dy == -1)  return DIR_SE;
    if (dx == 0 && dy == -1)  return DIR_S;
    if (dx == -1 && dy == -1) return DIR_SW;
    if (dx == -1 && dy == 0)  return DIR_W;
    if (dx == -1 && dy == 1)  return DIR_NW;
    return DIR_UNDEF;
}

inline OctiPodType playerToPodType(OctiPlayer p)
{
    switch (p) {
    case PLAYER_A: return A_POD;
    case PLAYER_B: return B_POD;
    case PLAYER_C: return C_POD;
    case PLAYER_D: return D_POD;
    default:       return POD_UNDEF;
    }
}

inline OctiPlayer podTypeToPlayer(OctiPodType t)
{
    switch (t) {
    case A_POD: return PLAYER_A;
    case B_POD: return PLAYER_B;
    case C_POD: return PLAYER_C;
    case D_POD: return PLAYER_D;
    default:    return PLAYER_UNDEF;
    }
}

inline bool areAlliedPlayers(OctiGameMode mode, OctiPlayer p1, OctiPlayer p2)
{
    if (p1 == PLAYER_UNDEF || p2 == PLAYER_UNDEF) {
        return false;
    }
    if (p1 == p2) {
        return true;
    }
    if (mode == GAME_MODE_4) {
        if ((p1 == PLAYER_A && p2 == PLAYER_C) || (p1 == PLAYER_C && p2 == PLAYER_A)) {
            return true;
        }
        if ((p1 == PLAYER_B && p2 == PLAYER_D) || (p1 == PLAYER_D && p2 == PLAYER_B)) {
            return true;
        }
    }
    return false;
}

inline bool areAlliedPodTypes(OctiGameMode mode, OctiPodType t1, OctiPodType t2)
{
    return areAlliedPlayers(mode, podTypeToPlayer(t1), podTypeToPlayer(t2));
}

#ifndef OCTI_VARIANT_CODE_HELPERS_DEFINED
#define OCTI_VARIANT_CODE_HELPERS_DEFINED

inline std::vector<std::string> allOctiVariantCodes()
{
    return {
        "2P_3B",    "2P_3B_SP", "2P_3B_ED", "2P_3B_SPED",
        "2P_1B",    "2P_1B_SP", "2P_1B_ED", "2P_1B_SPED",
        "4P",       "4P_SP",    "4P_ED",    "4P_SPED",
        "4P2",      "4P2_SP",   "4P2_ED",   "4P2_SPED",
        "OFK"
    };
}

inline std::string octiVariantCode(OctiGameMode mode, int bases,
                                   bool superProngs, bool edgeless,
                                   bool twoPrincipals = false)
{
    if (mode == GAME_MODE_OFK) {
        return "OFK";
    }
    std::string code;
    if (mode == GAME_MODE_4) {
        code = twoPrincipals ? "4P2" : "4P";
    } else {
        code = (bases == 1) ? "2P_1B" : "2P_3B";
    }
    if (superProngs && edgeless) {
        code += "_SPED";
    } else if (superProngs) {
        code += "_SP";
    } else if (edgeless) {
        code += "_ED";
    }
    return code;
}

inline std::string octiVariantCode(OctiGameMode mode, OctiGameBases bases,
                                   bool superProngs, bool edgeless,
                                   bool twoPrincipals = false)
{
    return octiVariantCode(mode, static_cast<int>(bases),
                           superProngs, edgeless, twoPrincipals);
}

inline bool parseOctiVariantCode(const std::string &code,
                                 OctiGameMode &modeOut,
                                 int &basesOut,
                                 bool &superProngsOut,
                                 bool &edgelessOut,
                                 bool &twoPrincipalsOut)
{
    std::string u = code;
    for (size_t i = 0; i < u.size(); ++i) {
        if (u[i] >= 'a' && u[i] <= 'z') {
            u[i] = static_cast<char>(u[i] - 'a' + 'A');
        }
    }
    if (u == "OFK") {
        modeOut = GAME_MODE_OFK;
        basesOut = 1;
        superProngsOut = false;
        edgelessOut = false;
        twoPrincipalsOut = false;
        return true;
    }
    if (u == "4P2" || u == "4P2_SP" || u == "4P2_ED" || u == "4P2_SPED") {
        modeOut = GAME_MODE_4;
        basesOut = 3;
        superProngsOut = (u == "4P2_SP" || u == "4P2_SPED");
        edgelessOut = (u == "4P2_ED" || u == "4P2_SPED");
        twoPrincipalsOut = true;
        return true;
    }
    if (u == "4P" || u == "4P_SP" || u == "4P_ED" || u == "4P_SPED") {
        modeOut = GAME_MODE_4;
        basesOut = 3;
        superProngsOut = (u == "4P_SP" || u == "4P_SPED");
        edgelessOut = (u == "4P_ED" || u == "4P_SPED");
        twoPrincipalsOut = false;
        return true;
    }
    if (u == "2P_3B" || u == "2P_3B_SP" || u == "2P_3B_ED" || u == "2P_3B_SPED") {
        modeOut = GAME_MODE_2;
        basesOut = 3;
        superProngsOut = (u == "2P_3B_SP" || u == "2P_3B_SPED");
        edgelessOut = (u == "2P_3B_ED" || u == "2P_3B_SPED");
        twoPrincipalsOut = false;
        return true;
    }
    if (u == "2P_1B" || u == "2P_1B_SP" || u == "2P_1B_ED" || u == "2P_1B_SPED") {
        modeOut = GAME_MODE_2;
        basesOut = 1;
        superProngsOut = (u == "2P_1B_SP" || u == "2P_1B_SPED");
        edgelessOut = (u == "2P_1B_ED" || u == "2P_1B_SPED");
        twoPrincipalsOut = false;
        return true;
    }
    return false;
}

inline bool parseOctiVariantCode(const std::string &code,
                                 OctiGameMode &modeOut,
                                 int &basesOut,
                                 bool &superProngsOut,
                                 bool &edgelessOut,
                                 bool *twoPrincipalsOut)
{
    bool tp = false;
    if (!parseOctiVariantCode(code, modeOut, basesOut, superProngsOut, edgelessOut, tp)) {
        return false;
    }
    if (twoPrincipalsOut != nullptr) {
        *twoPrincipalsOut = tp;
    }
    return true;
}

inline bool parseOctiVariantCode(const std::string &code,
                                 OctiGameMode &modeOut,
                                 int &basesOut,
                                 bool &superProngsOut,
                                 bool &edgelessOut)
{
    bool tp = false;
    return parseOctiVariantCode(code, modeOut, basesOut, superProngsOut, edgelessOut, tp);
}

inline bool parseOctiVariantCode(const std::string &code,
                                 OctiGameMode &modeOut,
                                 OctiGameBases &basesOut,
                                 bool &superProngsOut,
                                 bool &edgelessOut,
                                 bool &twoPrincipalsOut)
{
    int b = 3;
    if (!parseOctiVariantCode(code, modeOut, b, superProngsOut, edgelessOut, twoPrincipalsOut)) {
        return false;
    }
    basesOut = (b == 1) ? GAME_BASES_1 : GAME_BASES_3;
    return true;
}

inline bool parseOctiVariantCode(const std::string &code,
                                 OctiGameMode &modeOut,
                                 OctiGameBases &basesOut,
                                 bool &superProngsOut,
                                 bool &edgelessOut,
                                 bool *twoPrincipalsOut)
{
    bool tp = false;
    if (!parseOctiVariantCode(code, modeOut, basesOut, superProngsOut, edgelessOut, tp)) {
        return false;
    }
    if (twoPrincipalsOut != nullptr) {
        *twoPrincipalsOut = tp;
    }
    return true;
}

inline bool parseOctiVariantCode(const std::string &code,
                                 OctiGameMode &modeOut,
                                 OctiGameBases &basesOut,
                                 bool &superProngsOut,
                                 bool &edgelessOut)
{
    bool tp = false;
    return parseOctiVariantCode(code, modeOut, basesOut, superProngsOut, edgelessOut, tp);
}

inline bool isValidOctiVariantCode(const std::string &code)
{
    OctiGameMode m = GAME_MODE_2;
    int b = 3;
    bool sp = false;
    bool ed = false;
    return parseOctiVariantCode(code, m, b, sp, ed);
}

inline std::string octiVariantCodeFromModeStr(const std::string &modeStr,
                                              int bases,
                                              bool superProngs,
                                              bool edgeless,
                                              bool twoPrincipals = false)
{
    std::string u = modeStr;
    for (size_t i = 0; i < u.size(); ++i) {
        if (u[i] >= 'a' && u[i] <= 'z') {
            u[i] = static_cast<char>(u[i] - 'a' + 'A');
        }
    }
    if (u == "OFK") {
        return "OFK";
    }
    if (u == "4P2") {
        return octiVariantCode(GAME_MODE_4, bases, superProngs, edgeless, true);
    }
    if (u == "4P" || u == "4") {
        return octiVariantCode(GAME_MODE_4, bases, superProngs, edgeless, twoPrincipals);
    }
    if (u == "2P" || u == "2" || u.empty()) {
        return octiVariantCode(GAME_MODE_2, bases, superProngs, edgeless);
    }
    OctiGameMode pm = GAME_MODE_2;
    int pb = 3;
    bool psp = false;
    bool ped = false;
    bool ptp = false;
    if (parseOctiVariantCode(u, pm, pb, psp, ped, ptp)) {
        return octiVariantCode(pm, pb, psp, ped,
                               ptp || (pm == GAME_MODE_4 && twoPrincipals));
    }
    return octiVariantCode(GAME_MODE_2, bases, superProngs, edgeless);
}

#ifndef OCTI_LADDER_RATING_STATS_DEFINED
#define OCTI_LADDER_RATING_STATS_DEFINED

struct LadderRatingStats {
    int elo = 1200;
    int games = 0;
    int wins = 0;
    int losses = 0;
    int draws = 0;
};

#endif // OCTI_LADDER_RATING_STATS_DEFINED

inline std::vector<std::string> allOctiLadderCodes()
{
    std::vector<std::string> out;
    out.reserve(18);
    out.push_back("OVERALL");
    std::vector<std::string> variants = allOctiVariantCodes();
    out.insert(out.end(), variants.begin(), variants.end());
    return out;
}

inline std::string canonicalRatingLadder(const std::string &code)
{
    size_t b = 0;
    while (b < code.size() &&
           (code[b] == ' ' || code[b] == '\t' ||
            code[b] == '\r' || code[b] == '\n')) {
        ++b;
    }
    size_t e = code.size();
    while (e > b &&
           (code[e - 1] == ' ' || code[e - 1] == '\t' ||
            code[e - 1] == '\r' || code[e - 1] == '\n')) {
        --e;
    }
    std::string u = code.substr(b, e - b);
    for (size_t i = 0; i < u.size(); ++i) {
        if (u[i] >= 'a' && u[i] <= 'z') {
            u[i] = static_cast<char>(u[i] - 'a' + 'A');
        }
    }
    if (u == "OVERALL") {
        return "OVERALL";
    }
    if (u == "2P") {
        return "2P_3B";
    }
    if (u == "4") {
        return "4P";
    }
    OctiGameMode m = GAME_MODE_2;
    int bases = 3;
    bool sp = false;
    bool ed = false;
    bool tp = false;
    if (parseOctiVariantCode(u, m, bases, sp, ed, tp)) {
        return octiVariantCode(m, bases, sp, ed, tp);
    }
    return "";
}

inline bool isOfficialRatedVariant(OctiGameMode mode, int bases,
                                   bool superProngs, bool edgeless)
{
    if (mode == GAME_MODE_OFK) {
        return !superProngs && !edgeless;
    }
    if (mode == GAME_MODE_4) {
        return true;
    }
    if (mode == GAME_MODE_2) {
        return bases == 1 || bases == 3;
    }
    return false;
}

inline bool isOfficialRatedVariant(OctiGameMode mode, OctiGameBases bases,
                                   bool superProngs, bool edgeless)
{
    return isOfficialRatedVariant(mode, static_cast<int>(bases),
                                  superProngs, edgeless);
}

inline bool isOfficialRatedVariantCode(const std::string &code)
{
    OctiGameMode m = GAME_MODE_2;
    int b = 3;
    bool sp = false;
    bool ed = false;
    if (!parseOctiVariantCode(code, m, b, sp, ed)) {
        return false;
    }
    return isOfficialRatedVariant(m, b, sp, ed);
}

inline std::vector<std::string> allTwoSeatOctiVariantCodes()
{
    return {
        "2P_3B",    "2P_3B_SP", "2P_3B_ED", "2P_3B_SPED",
        "2P_1B",    "2P_1B_SP", "2P_1B_ED", "2P_1B_SPED",
        "4P2",      "4P2_SP",   "4P2_ED",   "4P2_SPED",
        "OFK"
    };
}

inline bool isTwoSeatOctiVariantCode(const std::string &code)
{
    OctiGameMode m = GAME_MODE_2;
    int b = 3;
    bool sp = false;
    bool ed = false;
    bool tp = false;
    if (!parseOctiVariantCode(code, m, b, sp, ed, tp)) {
        return false;
    }
    if (m == GAME_MODE_4) {
        return tp;
    }
    return m == GAME_MODE_2 || m == GAME_MODE_OFK;
}

inline bool normalizeSupportedVariants(const std::vector<std::string> &in,
                                       std::vector<std::string> &out,
                                       std::string &errOut)
{
    out.clear();
    errOut.clear();

    if (in.size() > OCTI_MAX_SUPPORTED_VARIANTS_ITEMS) {
        errOut = "supported_variants exceeds maximum of 64 items";
        return false;
    }

    const std::vector<std::string> canonicalAll = allOctiVariantCodes();
    std::vector<bool> present(canonicalAll.size(), false);

    for (std::size_t idx = 0; idx < in.size(); ++idx) {
        const std::string &raw = in[idx];
        std::size_t b = 0;
        while (b < raw.size() &&
               (raw[b] == ' ' || raw[b] == '\t' ||
                raw[b] == '\r' || raw[b] == '\n' ||
                raw[b] == '\v' || raw[b] == '\f')) {
            ++b;
        }
        std::size_t e = raw.size();
        while (e > b &&
               (raw[e - 1] == ' ' || raw[e - 1] == '\t' ||
                raw[e - 1] == '\r' || raw[e - 1] == '\n' ||
                raw[e - 1] == '\v' || raw[e - 1] == '\f')) {
            --e;
        }
        if (e <= b) {
            errOut = "supported_variants contains a blank variant code";
            return false;
        }
        std::string tok = raw.substr(b, e - b);
        for (std::size_t k = 0; k < tok.size(); ++k) {
            if (tok[k] >= 'a' && tok[k] <= 'z') {
                tok[k] = static_cast<char>(tok[k] - 'a' + 'A');
            }
        }
        if (tok == "OVERALL") {
            errOut = "OVERALL is a rating ladder, not a playable variant code";
            return false;
        }

        OctiGameMode m = GAME_MODE_2;
        int bases = 3;
        bool sp = false;
        bool ed = false;
        bool tp = false;
        if (!parseOctiVariantCode(tok, m, bases, sp, ed, tp)) {
            errOut = "invalid variant code in supported_variants: " + tok;
            return false;
        }
        const std::string canonical = octiVariantCode(m, bases, sp, ed, tp);
        for (std::size_t ci = 0; ci < canonicalAll.size(); ++ci) {
            if (canonicalAll[ci] == canonical) {
                present[ci] = true;
                break;
            }
        }
    }

    for (std::size_t ci = 0; ci < canonicalAll.size(); ++ci) {
        if (present[ci]) {
            out.push_back(canonicalAll[ci]);
        }
    }
    return true;
}

#endif // OCTI_VARIANT_CODE_HELPERS_DEFINED

} // namespace octi

#endif // OCTI_DEFS_HXX

/*
 * Local variables:
 * mode: C++
 * c-file-style: "BSD"
 * c-basic-offset: 4
 * tab-width: 4
 * indent-tabs-mode: nil
 * End:
 */
