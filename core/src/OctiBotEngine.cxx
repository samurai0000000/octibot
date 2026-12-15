/*
 * OctiBotEngine.cxx
 *
 * Copyright (C) 2026, Charles Chiou
 */

#include "OctiBotEngine.hxx"
#include "OctiOpeningBookData.hxx"
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <thread>
#include <tuple>
#include <vector>

namespace octi {

namespace {

constexpr int WIN_SCORE = 1000000;
constexpr int INF_SCORE = 2000000;
constexpr int DEFAULT_TT_SIZE_LOG2 = 18; // 256K entries (1 << 18)
constexpr int MIN_TT_SIZE_LOG2 = 12;     // 4K entries
constexpr int MAX_TT_SIZE_LOG2 = 26;     // 64M entries
constexpr std::size_t TT_MUTEX_COUNT = 16384;
constexpr int MAX_SEARCH_PLY = 128;
constexpr std::size_t HISTORY_SIZE = 4096;
constexpr std::size_t HISTORY_MASK = HISTORY_SIZE - 1;
constexpr int MAX_HISTORY_VAL = 4096;

constexpr int clampTtSizeLog2(int log2Val) noexcept
{
    return (log2Val < MIN_TT_SIZE_LOG2)
        ? MIN_TT_SIZE_LOG2
        : ((log2Val > MAX_TT_SIZE_LOG2) ? MAX_TT_SIZE_LOG2 : log2Val);
}

void accumulateSearchDiagnostics(BotSearchDiagnostics &dst,
                                 const BotSearchDiagnostics &src) noexcept
{
    dst.pvsReSearches += src.pvsReSearches;
    dst.aspirationReSearches += src.aspirationReSearches;
    dst.aspirationFailLows += src.aspirationFailLows;
    dst.aspirationFailHighs += src.aspirationFailHighs;
    dst.killerUpdates += src.killerUpdates;
    dst.killerHits += src.killerHits;
    dst.historyUpdates += src.historyUpdates;
    dst.lmrReductions += src.lmrReductions;
    dst.lmrReSearches += src.lmrReSearches;
    dst.nullMoveTries += src.nullMoveTries;
    dst.nullMoveVerifications += src.nullMoveVerifications;
    dst.nullMoveCutoffs += src.nullMoveCutoffs;
    dst.qsearchTtProbes += src.qsearchTtProbes;
    dst.qsearchTtHits += src.qsearchTtHits;
}

long steadyClockMs()
{
    using namespace std::chrono;
    return static_cast<long>(
        duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count());
}

inline bool isDeadlineExpired(long &deadlineMs,
                              const std::atomic<long> *sharedDeadlineMs) noexcept
{
    if (deadlineMs == std::numeric_limits<long>::max()) {
        return false;
    }
    const long now = steadyClockMs();
    if (now < deadlineMs) {
        return false;
    }
    if (sharedDeadlineMs != nullptr) {
        deadlineMs = sharedDeadlineMs->load(std::memory_order_relaxed);
        if (deadlineMs == std::numeric_limits<long>::max() || now < deadlineMs) {
            return false;
        }
    }
    return true;
}

// ---------------------------------------------------------------------------
// 64-bit Zobrist Binary Hashing Tables
// ---------------------------------------------------------------------------

struct ZobristTables {
    std::uint64_t piece[81][7][4];
    std::uint64_t prong[81][7][8][3];
    std::uint64_t baseCaptured[81][5];
    std::uint64_t freePods[5][8];
    std::uint64_t capturedPods[5][8];
    std::uint64_t freeProngs[5][51];
    std::uint64_t freeSuperProngs[5][9];
    std::uint64_t turn[5];
    std::uint64_t mode[4];
    std::uint64_t basesToWin[5];
    std::uint64_t edgeless[2];
    std::uint64_t superProngs[2];

    ZobristTables()
    {
        std::uint64_t state = 0x9E3779B97F4A7C15ULL;
        auto splitmix64 = [&state]() -> std::uint64_t {
            std::uint64_t z = (state += 0x9E3779B97F4A7C15ULL);
            z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
            z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
            return z ^ (z >> 31);
        };

        for (int sq = 0; sq < 81; ++sq) {
            for (int p = 0; p < 7; ++p) {
                for (int t = 0; t < 4; ++t) {
                    piece[sq][p][t] = splitmix64();
                }
                for (int d = 0; d < 8; ++d) {
                    for (int pt = 0; pt < 3; ++pt) {
                        prong[sq][p][d][pt] = splitmix64();
                    }
                }
            }
            for (int c = 0; c < 5; ++c) {
                baseCaptured[sq][c] = splitmix64();
            }
        }
        for (int pl = 0; pl < 5; ++pl) {
            for (int i = 0; i < 8; ++i) {
                freePods[pl][i] = splitmix64();
                capturedPods[pl][i] = splitmix64();
            }
            for (int i = 0; i < 33; ++i) {
                freeProngs[pl][i] = splitmix64();
            }
            for (int i = 0; i < 9; ++i) {
                freeSuperProngs[pl][i] = splitmix64();
            }
            turn[pl] = splitmix64();
        }
        for (int m = 0; m < 4; ++m) {
            mode[m] = splitmix64();
        }
        for (int b = 0; b < 5; ++b) {
            basesToWin[b] = splitmix64();
        }
        for (int e = 0; e < 2; ++e) {
            edgeless[e] = splitmix64();
        }
        for (int s = 0; s < 2; ++s) {
            superProngs[s] = splitmix64();
        }
        // Populate extended freeProngs indices 33..50 after existing tables so
        // precomputed opening-book keys (where freeProngs <= 32) remain identical.
        for (int pl = 0; pl < 5; ++pl) {
            for (int i = 33; i < 51; ++i) {
                freeProngs[pl][i] = splitmix64();
            }
        }
    }
};

static const ZobristTables g_zobrist;

struct alignas(64) AlignedTtMutex {
    std::mutex mtx;
    void lock() { mtx.lock(); }
    void unlock() { mtx.unlock(); }
    bool try_lock() { return mtx.try_lock(); }
};

static std::array<AlignedTtMutex, TT_MUTEX_COUNT> g_ttMutexes;

// ---------------------------------------------------------------------------
// Board Square & Target Queries
// ---------------------------------------------------------------------------

bool isEnemyHomeSquareFor(OctiSquareType sqType, OctiGameMode mode, OctiPlayer p)
{
    if (mode == GAME_MODE_2 || mode == GAME_MODE_OFK) {
        if (p == PLAYER_A) {
            return sqType == B_HOME_SQUARE;
        }
        if (p == PLAYER_B) {
            return sqType == A_HOME_SQUARE;
        }
        return false;
    }
    if (mode == GAME_MODE_4) {
        if (p == PLAYER_A || p == PLAYER_C) {
            return sqType == B_HOME_SQUARE || sqType == D_HOME_SQUARE;
        }
        if (p == PLAYER_B || p == PLAYER_D) {
            return sqType == A_HOME_SQUARE || sqType == C_HOME_SQUARE;
        }
    }
    return false;
}

bool isAlliedHomeSquareFor(OctiSquareType sqType, OctiGameMode mode, OctiPlayer p)
{
    if (mode == GAME_MODE_2 || mode == GAME_MODE_OFK) {
        if (p == PLAYER_A) {
            return sqType == A_HOME_SQUARE;
        }
        if (p == PLAYER_B) {
            return sqType == B_HOME_SQUARE;
        }
        return false;
    }
    if (mode == GAME_MODE_4) {
        if (p == PLAYER_A || p == PLAYER_C) {
            return sqType == A_HOME_SQUARE || sqType == C_HOME_SQUARE;
        }
        if (p == PLAYER_B || p == PLAYER_D) {
            return sqType == B_HOME_SQUARE || sqType == D_HOME_SQUARE;
        }
    }
    return false;
}

OctiPlayer seatOfHomeSquareType(OctiSquareType sqType) noexcept
{
    switch (sqType) {
    case A_HOME_SQUARE: return PLAYER_A;
    case B_HOME_SQUARE: return PLAYER_B;
    case C_HOME_SQUARE: return PLAYER_C;
    case D_HOME_SQUARE: return PLAYER_D;
    default:            return PLAYER_UNDEF;
    }
}

OctiPlayer partnerOf4P(OctiPlayer p) noexcept
{
    switch (p) {
    case PLAYER_A: return PLAYER_C;
    case PLAYER_C: return PLAYER_A;
    case PLAYER_B: return PLAYER_D;
    case PLAYER_D: return PLAYER_B;
    default:       return PLAYER_UNDEF;
    }
}

bool isActiveEnemyHomeSquareFor(const OctiBoard &board,
                                OctiSquareType sqType,
                                OctiGameMode mode,
                                OctiPlayer p,
                                bool fix4P)
{
    if (!isEnemyHomeSquareFor(sqType, mode, p)) {
        return false;
    }
    if (mode == GAME_MODE_4 && fix4P) {
        const OctiGame *game = board.getGame();
        OctiPlayer owner = seatOfHomeSquareType(sqType);
        if (game && owner != PLAYER_UNDEF && game->isPlayerEliminated(owner)) {
            return false;
        }
    }
    return true;
}

bool isActiveAlliedHomeSquareFor(const OctiBoard &board,
                                 OctiSquareType sqType,
                                 OctiGameMode mode,
                                 OctiPlayer p,
                                 bool fix4P)
{
    if (!isAlliedHomeSquareFor(sqType, mode, p)) {
        return false;
    }
    if (mode == GAME_MODE_4 && fix4P) {
        const OctiGame *game = board.getGame();
        OctiPlayer owner = seatOfHomeSquareType(sqType);
        if (game && owner != PLAYER_UNDEF && game->isPlayerEliminated(owner)) {
            return false;
        }
    }
    return true;
}

bool hasAnyActiveEnemySeat4P(const OctiBoard &board, OctiPlayer p)
{
    const OctiGame *game = board.getGame();
    if (!game) {
        return true;
    }
    for (int pl = 1; pl <= 4; ++pl) {
        OctiPlayer cand = static_cast<OctiPlayer>(pl);
        if (!areAlliedPlayers(GAME_MODE_4, cand, p) &&
            !game->isPlayerEliminated(cand)) {
            return true;
        }
    }
    return false;
}

std::vector<std::pair<int, int>> targetEnemyBases(const OctiBoard &board,
                                                  OctiPlayer p,
                                                  bool fix4P = true)
{
    std::vector<std::pair<int, int>> uncapturedActive;
    std::vector<std::pair<int, int>> allActive;
    std::vector<std::pair<int, int>> allEnemy;
    OctiGameMode mode = board.getGameMode();
    int w = board.getBoardWidth();
    int h = board.getBoardHeight();
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const OctiSquare &sq = board.squareAt(x, y);
            OctiSquareType sqType = sq.getType();
            if (isEnemyHomeSquareFor(sqType, mode, p)) {
                allEnemy.push_back({x, y});
                if (isActiveEnemyHomeSquareFor(board, sqType, mode, p, fix4P)) {
                    allActive.push_back({x, y});
                    if (!sq.isCapturedByTeamOf(p)) {
                        uncapturedActive.push_back({x, y});
                    }
                }
            }
        }
    }
    if (!uncapturedActive.empty()) {
        return uncapturedActive;
    }
    if (!allActive.empty()) {
        return allActive;
    }
    return allEnemy;
}

bool isOrthogonalDir(OctiDir dir)
{
    return dir == DIR_N || dir == DIR_E || dir == DIR_S || dir == DIR_W;
}

bool isDiagonalDir(OctiDir dir)
{
    return dir == DIR_NE || dir == DIR_SE || dir == DIR_SW || dir == DIR_NW;
}

bool hasUnarmedPodOnHomeSquare(const OctiBoard &board, OctiPlayer turn)
{
    OctiGameMode mode = board.getGameMode();
    int w = board.getBoardWidth();
    int h = board.getBoardHeight();
    OctiPodType podType = playerToPodType(turn);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const OctiSquare &sq = board.squareAt(x, y);
            if (!isAlliedHomeSquareFor(sq.getType(), mode, turn)) {
                continue;
            }
            for (int i = 0; i < sq.getNumPods(); ++i) {
                const OctiPod &pod = sq.getPodAt(i);
                if (pod.getType() == podType && pod.getNumProngs() < 2) {
                    return true;
                }
            }
        }
    }
    return false;
}

bool squareHasAllyOf(const OctiSquare &sq, OctiGameMode mode, OctiPlayer player)
{
    if (sq.isEmpty()) {
        return false;
    }
    return areAlliedPlayers(mode, podTypeToPlayer(sq.getPodAt(0).getType()), player);
}

int torusDist(int a, int b, int dim, bool edgeless)
{
    int d = std::abs(a - b);
    if (edgeless && dim > 0) {
        d = std::min(d, dim - d);
    }
    return d;
}

int chebyshevDist(int x1, int y1, int x2, int y2, int w, int h, bool edgeless)
{
    int dx = torusDist(x1, x2, w, edgeless);
    int dy = torusDist(y1, y2, h, edgeless);
    return std::max(dx, dy);
}

int minChebyshevToTargets(int x, int y,
                          const std::vector<std::pair<int, int>> &targets,
                          int w, int h, bool edgeless)
{
    if (targets.empty()) {
        return 0;
    }
    int best = 999;
    for (const auto &t : targets) {
        int dist = chebyshevDist(x, y, t.first, t.second, w, h, edgeless);
        if (dist < best) {
            best = dist;
        }
    }
    return best;
}

// ---------------------------------------------------------------------------
// 2001 Jump-Capture Reachability & Threat Evaluation
// ---------------------------------------------------------------------------

struct JumpMobilityThreat {
    int reachableSquares = 0;
    int capturablePods = 0;
    int capturableProngs = 0;
    int minJumpDistToTargets = 999;
    std::uint64_t capturedSqMask[2] = {0ULL, 0ULL};
};

void evaluateJumpCaptureRecursive(const OctiBoard &board,
                                  bool edgeless,
                                  int w,
                                  int h,
                                  int x,
                                  int y,
                                  int startX,
                                  int startY,
                                  int depth,
                                  OctiPlayer podOwner,
                                  const OctiPod &pod,
                                  const std::vector<std::pair<int, int>> &targets,
                                  std::uint64_t visitedDestMask[2],
                                  const std::uint64_t jumpedMask[2],
                                  JumpMobilityThreat &threat)
{
    if (depth > 4) {
        return;
    }

    for (int d = 0; d < DIR_MAX; ++d) {
        OctiDir dir = static_cast<OctiDir>(d);
        if (pod.prongAt(dir) == NO_PRONG) {
            continue;
        }

        int dx = dirDeltaX(dir);
        int dy = dirDeltaY(dir);

        int jx = edgeless ? (((x + dx) % w + w) % w) : (x + dx);
        int jy = edgeless ? (((y + dy) % h + h) % h) : (y + dy);
        int destX = edgeless ? (((x + 2 * dx) % w + w) % w) : (x + 2 * dx);
        int destY = edgeless ? (((y + 2 * dy) % h + h) % h) : (y + 2 * dy);

        if (!board.isValidCoord(jx, jy) || !board.isValidCoord(destX, destY)) {
            continue;
        }

        int jumpIdx = jy * 9 + jx;
        int jumpWord = (jumpIdx >> 6) & 1;
        std::uint64_t jumpBit = 1ULL << (jumpIdx & 63);
        if ((jumpedMask[jumpWord] & jumpBit) != 0ULL) {
            continue;
        }

        const OctiSquare &midSq = board.squareAt(jx, jy);
        const OctiSquare &destSq = board.squareAt(destX, destY);

        bool canLand = destSq.isEmpty() || (destX == startX && destY == startY);
        if (midSq.isEmpty() || !canLand) {
            continue;
        }

        int destIdx = destY * 9 + destX;
        int destWord = (destIdx >> 6) & 1;
        std::uint64_t destBit = 1ULL << (destIdx & 63);
        if ((visitedDestMask[destWord] & destBit) != 0ULL) {
            continue;
        }
        visitedDestMask[destWord] |= destBit;
        threat.reachableSquares++;
        threat.minJumpDistToTargets = std::min(threat.minJumpDistToTargets,
                                               minChebyshevToTargets(destX, destY, targets, w, h, edgeless));

        if (midSq.hasEnemyOf(podOwner)) {
            int midIdx = jy * 9 + jx;
            int midWord = (midIdx >> 6) & 1;
            std::uint64_t midBit = 1ULL << (midIdx & 63);
            if ((threat.capturedSqMask[midWord] & midBit) == 0ULL) {
                threat.capturedSqMask[midWord] |= midBit;
                threat.capturablePods += midSq.getNumPods();
                for (int pi = 0; pi < midSq.getNumPods(); ++pi) {
                    const OctiPod &p = midSq.getPodAt(pi);
                    threat.capturableProngs += p.getNumProngs();
                }
            }
        }

        std::uint64_t nextJumpedMask[2] = {jumpedMask[0], jumpedMask[1]};
        nextJumpedMask[jumpWord] |= jumpBit;

        evaluateJumpCaptureRecursive(board, edgeless, w, h, destX, destY, startX, startY, depth + 1,
                                     podOwner, pod, targets, visitedDestMask, nextJumpedMask, threat);
    }
}

JumpMobilityThreat evaluatePodJumpThreat(const OctiBoard &board,
                                        int x,
                                        int y,
                                        const OctiPod &pod,
                                        const std::vector<std::pair<int, int>> &targets)
{
    JumpMobilityThreat threat;
    const OctiGame *g = board.getGame();
    if (!g) {
        return threat;
    }
    bool edgeless = g->useEdgelessBoard();
    int w = board.getBoardWidth();
    int h = board.getBoardHeight();
    OctiPlayer owner = podTypeToPlayer(pod.getType());

    std::uint64_t visitedDestMask[2] = {0ULL, 0ULL};
    std::uint64_t jumpedMask[2] = {0ULL, 0ULL};

    evaluateJumpCaptureRecursive(board, edgeless, w, h, x, y, x, y, 0,
                                 owner, pod, targets, visitedDestMask, jumpedMask, threat);
    return threat;
}

} // namespace

// ---------------------------------------------------------------------------
// Dominated Move Filtering
// ---------------------------------------------------------------------------

namespace {

inline std::uint64_t mixPathKey64(std::uint64_t z)
{
    z += 0x9E3779B97F4A7C15ULL;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

bool isFriendlySquareEnemyJumpBridge(const OctiBoard &board,
                                     int mx,
                                     int my,
                                     OctiPlayer turn,
                                     bool edgeless,
                                     int w,
                                     int h)
{
    if (w <= 0 || h <= 0) {
        return false;
    }
    OctiGameMode mode = board.getGameMode();
    for (int d = 0; d < DIR_MAX; ++d) {
        OctiDir dir = static_cast<OctiDir>(d);
        int dx = dirDeltaX(dir);
        int dy = dirDeltaY(dir);
        int ex = edgeless ? (((mx - dx) % w + w) % w) : (mx - dx);
        int ey = edgeless ? (((my - dy) % h + h) % h) : (my - dy);
        int lx = edgeless ? (((mx + dx) % w + w) % w) : (mx + dx);
        int ly = edgeless ? (((my + dy) % h + h) % h) : (my + dy);
        if (!board.isValidCoord(ex, ey) || !board.isValidCoord(lx, ly)) {
            continue;
        }
        const OctiSquare &esq = board.squareAt(ex, ey);
        if (!esq.hasEnemyOf(turn)) {
            continue;
        }
        for (int pi = 0; pi < esq.getNumPods(); ++pi) {
            const OctiPod &epod = esq.getPodAt(pi);
            if (!areAlliedPlayers(mode, podTypeToPlayer(epod.getType()), turn) &&
                epod.prongAt(dir) != NO_PRONG) {
                return true;
            }
        }
    }
    return false;
}

} // namespace

std::vector<OctiMove> filterDominatedMoves(const OctiBoard &board,
                                          OctiPlayer turn,
                                          const std::vector<OctiMove> &moves)
{
    if (moves.size() <= 1) {
        return moves;
    }

    int freeProngs = board.getGame() ? board.getGame()->getFreeProngs(turn) : 0;
    if (freeProngs <= 0) {
        return moves;
    }

    int boardW = board.getBoardWidth();
    int boardH = board.getBoardHeight();
    bool edgeless = board.getGame() ? board.getGame()->useEdgelessBoard() : false;

    std::uint8_t stackPointlessSelfCap[128] = {0};
    std::vector<std::uint8_t> heapPointlessSelfCap;
    std::uint8_t *pointlessSelfCap = stackPointlessSelfCap;
    if (moves.size() > 128) {
        heapPointlessSelfCap.assign(moves.size(), 0);
        pointlessSelfCap = heapPointlessSelfCap.data();
    }

    bool anyPointlessSelfCap = false;

    for (std::size_t i = 0; i < moves.size(); ++i) {
        const auto &ops = moves[i].getOps();

        // Quick skip for single-op non-hop moves (pod add, prong add, reposition)
        if (ops.size() == 1 && ops[0].hops.empty()) {
            continue;
        }

        bool badSelfCap = false;

        for (const auto &op : ops) {
            int cx = op.x0;
            int cy = op.y0;
            for (std::size_t hIdx = 0; hIdx < op.hops.size(); ++hIdx) {
                const auto &hopItem = op.hops[hIdx];

                int dx = hopItem.x - cx;
                int dy = hopItem.y - cy;
                if (edgeless) {
                    for (int d = -2; d <= 2; d++) {
                        if (((cx + d) % boardW + boardW) % boardW == hopItem.x) { dx = d; break; }
                    }
                    for (int d = -2; d <= 2; d++) {
                        if (((cy + d) % boardH + boardH) % boardH == hopItem.y) { dy = d; break; }
                    }
                }
                bool isJump = (std::abs(dx) == 2 || std::abs(dy) == 2);
                if (isJump && hopItem.capture) {
                    int mx = edgeless ? (((cx + dx / 2) % boardW + boardW) % boardW) : (cx + dx / 2);
                    int my = edgeless ? (((cy + dy / 2) % boardH + boardH) % boardH) : (cy + dy / 2);
                    if (board.isValidCoord(mx, my)) {
                        const OctiSquare &midSq = board.squareAt(mx, my);
                        if (!midSq.hasEnemyOf(turn)) {
                            int prongsOnMid = 0;
                            for (int pi = 0; pi < midSq.getNumPods(); ++pi) {
                                prongsOnMid += midSq.getPodAt(pi).getNumProngs();
                            }
                            if (prongsOnMid == 0 &&
                                !isFriendlySquareEnemyJumpBridge(
                                    board, mx, my, turn, edgeless, boardW, boardH)) {
                                badSelfCap = true;
                                break;
                            }
                        }
                    }
                }
                cx = hopItem.x;
                cy = hopItem.y;
            }
            if (badSelfCap) {
                break;
            }
        }

        if (badSelfCap) {
            pointlessSelfCap[i] = 1;
            anyPointlessSelfCap = true;
        }
    }

    if (!anyPointlessSelfCap) {
        return moves;
    }

    std::vector<OctiMove> filtered;
    filtered.reserve(moves.size());
    for (std::size_t i = 0; i < moves.size(); ++i) {
        if (pointlessSelfCap[i] != 0) {
            continue;
        }
        filtered.push_back(moves[i]);
    }

    return filtered.empty() ? moves : filtered;
}

std::vector<OctiMove> filterDominatedMoves(const OctiBoard &board,
                                          const std::vector<OctiMove> &moves)
{
    OctiPlayer turn = board.getGame() ? board.getGame()->getTurn() : PLAYER_A;
    return filterDominatedMoves(board, turn, moves);
}

std::vector<OctiMove> filterDominatedMoves(const std::vector<OctiMove> &moves)
{
    return moves;
}

namespace {

// ---------------------------------------------------------------------------
// Composite Multi-Pod Move Generation
// ---------------------------------------------------------------------------

bool isDistOneBaseThreatProngTarget(const OctiBoard &board,
                                    OctiGameMode mode,
                                    OctiPlayer turn,
                                    bool edgeless,
                                    int w,
                                    int h,
                                    int x0,
                                    int y0,
                                    OctiDir dir,
                                    bool fix4P = true)
{
    int dx = dirDeltaX(dir);
    int dy = dirDeltaY(dir);
    int bx = edgeless ? (((x0 + dx) % w + w) % w) : (x0 + dx);
    int by = edgeless ? (((y0 + dy) % h + h) % h) : (y0 + dy);
    if (!board.isValidCoord(bx, by)) {
        return false;
    }
    const OctiSquare &baseSq = board.squareAt(bx, by);
    if (!isActiveEnemyHomeSquareFor(board, baseSq.getType(), mode, turn, fix4P) ||
        baseSq.isCapturedByTeamOf(turn)) {
        return false;
    }
    bool canStepToBase = baseSq.canEnterByStep(turn);
    if (canStepToBase) {
        return true;
    }
    if (baseSq.hasEnemyOf(turn)) {
        int jx = edgeless ? (((x0 + 2 * dx) % w + w) % w) : (x0 + 2 * dx);
        int jy = edgeless ? (((y0 + 2 * dy) % h + h) % h) : (y0 + 2 * dy);
        if (board.isValidCoord(jx, jy) && board.squareAt(jx, jy).isEmpty()) {
            return true;
        }
    }
    return false;
}

bool isTacticalOrBatteryComposite(const OctiBoard &board,
                                  OctiGameMode mode,
                                  OctiPlayer turn,
                                  bool edgeless,
                                  int w,
                                  int h,
                                  const std::vector<std::pair<int, int>> &enemyTargets,
                                  const OctiMoveOp *const *ops,
                                  std::size_t numOps,
                                  bool fix4P = true)
{
    bool allAdvance = !enemyTargets.empty();
    for (std::size_t k = 0; k < numOps; ++k) {
        const OctiMoveOp *op = ops[k];
        if (op->hops.empty()) {
            return false;
        }
        int prevX = op->x0;
        int prevY = op->y0;
        for (const auto &hop : op->hops) {
            if (hop.capture) {
                return true;
            }
            if (torusDist(hop.x, prevX, w, edgeless) >= 2 ||
                torusDist(hop.y, prevY, h, edgeless) >= 2) {
                return true;
            }
            prevX = hop.x;
            prevY = hop.y;
        }
        if (board.isValidCoord(prevX, prevY)) {
            const OctiSquare &destSq = board.squareAt(prevX, prevY);
            OctiSquareType destType = destSq.getType();
            if ((isActiveEnemyHomeSquareFor(board, destType, mode, turn, fix4P) ||
                 destType == NEUTRAL_OCTI_SQUARE) &&
                !destSq.isCapturedByTeamOf(turn)) {
                return true;
            }
        }
        if (allAdvance) {
            int startDist = minChebyshevToTargets(op->x0, op->y0, enemyTargets, w, h, edgeless);
            int endDist = minChebyshevToTargets(prevX, prevY, enemyTargets, w, h, edgeless);
            if (endDist >= startDist) {
                allAdvance = false;
            }
        }
    }

    if (allAdvance) {
        return true;
    }

    // Check pairwise leapfrog battery between the moved pods' final landing squares
    for (std::size_t a = 0; a < numOps; ++a) {
        int endAX = ops[a]->hops.back().x;
        int endAY = ops[a]->hops.back().y;
        for (std::size_t b = 0; b < numOps; ++b) {
            if (a == b) {
                continue;
            }
            int endBX = ops[b]->hops.back().x;
            int endBY = ops[b]->hops.back().y;
            if (endAX == endBX && endAY == endBY) {
                continue;
            }
            if (chebyshevDist(endAX, endAY, endBX, endBY, w, h, edgeless) == 1) {
                int dx = endBX - endAX;
                int dy = endBY - endAY;
                if (edgeless) {
                    if (dx > 1) dx -= w;
                    else if (dx < -1) dx += w;
                    if (dy > 1) dy -= h;
                    else if (dy < -1) dy += h;
                }
                OctiDir dir = deltaToDir(dx, dy);
                if (dir != DIR_UNDEF && ops[a]->pod.prongAt(dir) != NO_PRONG) {
                    return true;
                }
            }
        }
    }

    // Also retain synchronized stack relocations onto a forward leapfrog launchpad
    // behind an existing allied pivot already on the board (e.g. 57efg-47,57g-47 behind 46)
    if (!enemyTargets.empty()) {
        int startX = ops[0]->x0;
        int startY = ops[0]->y0;
        int remainOnStart = board.squareAt(startX, startY).getNumPods() -
                            static_cast<int>(numOps);
        for (std::size_t a = 0; a < numOps; ++a) {
            int endX = ops[a]->hops.back().x;
            int endY = ops[a]->hops.back().y;
            int endDist = minChebyshevToTargets(endX, endY, enemyTargets, w, h, edgeless);
            for (int d = 0; d < DIR_MAX; ++d) {
                OctiDir dir = static_cast<OctiDir>(d);
                if (ops[a]->pod.prongAt(dir) == NO_PRONG) {
                    continue;
                }
                int dx = dirDeltaX(dir);
                int dy = dirDeltaY(dir);
                int nx = edgeless ? (((endX + dx) % w + w) % w) : (endX + dx);
                int ny = edgeless ? (((endY + dy) % h + h) % h) : (endY + dy);
                int jx = edgeless ? (((endX + 2 * dx) % w + w) % w) : (endX + 2 * dx);
                int jy = edgeless ? (((endY + 2 * dy) % h + h) % h) : (endY + 2 * dy);
                if (!board.isValidCoord(nx, ny) || !board.isValidCoord(jx, jy)) {
                    continue;
                }
                if (nx == startX && ny == startY && remainOnStart <= 0) {
                    continue;
                }
                const OctiSquare &pivotSq = board.squareAt(nx, ny);
                if (!squareHasAllyOf(pivotSq, mode, turn)) {
                    continue;
                }
                const OctiSquare &jumpDestSq = board.squareAt(jx, jy);
                bool jumpLandOk = jumpDestSq.isEmpty() ||
                    (jx == startX && jy == startY && remainOnStart <= 0);
                if (!jumpLandOk) {
                    continue;
                }
                int jDist = minChebyshevToTargets(jx, jy, enemyTargets, w, h, edgeless);
                if (jDist < endDist) {
                    return true;
                }
            }
        }
    }

    return false;
}

void appendCompositeMoves(OctiBoard &scratchBoard,
                          std::vector<OctiMove> &moves,
                          OctiPlayer turn,
                          const BotTuningProfile &profile,
                          int ply)
{
    OctiGame *game = scratchBoard.getGame();
    if (!game || game->getMode() == GAME_MODE_OFK || moves.empty()) {
        return;
    }

    OctiGameMode mode = scratchBoard.getGameMode();
    bool edgeless = game->useEdgelessBoard();
    int w = scratchBoard.getBoardWidth();
    int h = scratchBoard.getBoardHeight();
    OctiPodType friendlyPodType = playerToPodType(turn);
    const bool filterTacticalOnly =
        (profile.compositeTacticalOnlyMinPly > 0 &&
         ply >= profile.compositeTacticalOnlyMinPly);
    std::vector<std::pair<int, int>> enemyTargets;
    if (filterTacticalOnly) {
        enemyTargets = targetEnemyBases(
            scratchBoard, turn, profile.fixFourPlayerCoalitionEval);
    }

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const OctiSquare &sq = scratchBoard.squareAt(x, y);
            if (sq.getNumPods() < 2) {
                continue;
            }

            std::vector<OctiPod> friendlyPods;
            for (int i = 0; i < sq.getNumPods(); ++i) {
                const OctiPod &p = sq.getPodAt(i);
                if (p.getType() == friendlyPodType && p.getNumProngs() > 0) {
                    friendlyPods.push_back(p);
                }
            }

            if (friendlyPods.size() < 2) {
                continue;
            }

            // Group single-pod movement operations from (x, y) by matching pod config
            std::vector<std::vector<OctiMoveOp>> podMoves(friendlyPods.size());
            for (std::size_t k = 0; k < friendlyPods.size(); ++k) {
                std::uint32_t targetCfg = friendlyPods[k].rawConfig() & 0xFFFFu;
                for (const auto &m : moves) {
                    const auto &ops = m.getOps();
                    if (ops.size() == 1 && ops[0].x0 == x && ops[0].y0 == y &&
                        !ops[0].hops.empty()) {
                        if ((ops[0].pod.rawConfig() & 0xFFFFu) == targetCfg) {
                            podMoves[k].push_back(ops[0]);
                        }
                    }
                }
            }

            int validPodsCount = 0;
            for (const auto &pm : podMoves) {
                if (!pm.empty()) {
                    ++validPodsCount;
                }
            }
            if (validPodsCount < 2) {
                continue;
            }

            std::size_t compositeAddedForSquare = 0;
            constexpr std::size_t MAX_COMPOSITE_PER_SQUARE = 24;

            // Generate 2-pod composite moves
            for (std::size_t i = 0; i < friendlyPods.size() && compositeAddedForSquare < MAX_COMPOSITE_PER_SQUARE; ++i) {
                if (podMoves[i].empty()) continue;
                for (std::size_t j = i + 1; j < friendlyPods.size() && compositeAddedForSquare < MAX_COMPOSITE_PER_SQUARE; ++j) {
                    if (podMoves[j].empty()) continue;

                    for (const auto &op1 : podMoves[i]) {
                        if (compositeAddedForSquare >= MAX_COMPOSITE_PER_SQUARE) break;
                        for (const auto &op2 : podMoves[j]) {
                            if (compositeAddedForSquare >= MAX_COMPOSITE_PER_SQUARE) break;

                            // Duplicate capture check across pods
                            bool dupCapture = false;
                            for (const auto &h1 : op1.hops) {
                                if (h1.capture) {
                                    for (const auto &h2 : op2.hops) {
                                        if (h2.capture && h1.x == h2.x && h1.y == h2.y) {
                                            dupCapture = true;
                                            break;
                                        }
                                    }
                                }
                                if (dupCapture) break;
                            }
                            if (dupCapture) {
                                continue;
                            }

                            if (filterTacticalOnly) {
                                const OctiMoveOp *pairOps[2] = { &op1, &op2 };
                                if (!isTacticalOrBatteryComposite(
                                        scratchBoard, mode, turn, edgeless, w, h,
                                        enemyTargets, pairOps, 2,
                                        profile.fixFourPlayerCoalitionEval)) {
                                    continue;
                                }
                            }

                            OctiGameSnapshot snap = game->captureSnapshot();
                            try {
                                OctiMove cand(std::vector<OctiMoveOp>{op1, op2});
                                game->move(cand);
                                moves.push_back(cand);
                                ++compositeAddedForSquare;
                            } catch (...) {
                            }
                            game->restoreSnapshot(snap);
                        }
                    }
                }
            }

            // If 3+ pods with moves, generate 3-pod composite moves
            if (friendlyPods.size() >= 3 && validPodsCount >= 3 &&
                compositeAddedForSquare < MAX_COMPOSITE_PER_SQUARE) {
                for (std::size_t i = 0; i < friendlyPods.size() && compositeAddedForSquare < MAX_COMPOSITE_PER_SQUARE; ++i) {
                    if (podMoves[i].empty()) continue;
                    for (std::size_t j = i + 1; j < friendlyPods.size() && compositeAddedForSquare < MAX_COMPOSITE_PER_SQUARE; ++j) {
                        if (podMoves[j].empty()) continue;
                        for (std::size_t k = j + 1; k < friendlyPods.size() && compositeAddedForSquare < MAX_COMPOSITE_PER_SQUARE; ++k) {
                            if (podMoves[k].empty()) continue;

                            for (const auto &op1 : podMoves[i]) {
                                if (compositeAddedForSquare >= MAX_COMPOSITE_PER_SQUARE) break;
                                for (const auto &op2 : podMoves[j]) {
                                    if (compositeAddedForSquare >= MAX_COMPOSITE_PER_SQUARE) break;
                                    for (const auto &op3 : podMoves[k]) {
                                        if (compositeAddedForSquare >= MAX_COMPOSITE_PER_SQUARE) break;

                                        // Capture conflict check
                                        bool dupCap = false;
                                        std::vector<std::pair<int, int>> capCoords;
                                        for (const auto *op : {&op1, &op2, &op3}) {
                                            for (const auto &hp : op->hops) {
                                                if (hp.capture) {
                                                    std::pair<int, int> c{hp.x, hp.y};
                                                    if (std::find(capCoords.begin(), capCoords.end(), c) != capCoords.end()) {
                                                        dupCap = true;
                                                        break;
                                                    }
                                                    capCoords.push_back(c);
                                                }
                                            }
                                            if (dupCap) break;
                                        }
                                        if (dupCap) continue;

                                        if (filterTacticalOnly) {
                                            const OctiMoveOp *tripleOps[3] = { &op1, &op2, &op3 };
                                            if (!isTacticalOrBatteryComposite(
                                                    scratchBoard, mode, turn, edgeless, w, h,
                                                    enemyTargets, tripleOps, 3,
                                                    profile.fixFourPlayerCoalitionEval)) {
                                                continue;
                                            }
                                        }

                                        OctiGameSnapshot snap = game->captureSnapshot();
                                        try {
                                            OctiMove cand(std::vector<OctiMoveOp>{op1, op2, op3});
                                            game->move(cand);
                                            moves.push_back(cand);
                                            ++compositeAddedForSquare;
                                        } catch (...) {
                                        }
                                        game->restoreSnapshot(snap);
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }
}

// ---------------------------------------------------------------------------
// Move Ordering & Heuristic Scoring
// ---------------------------------------------------------------------------

struct CoalitionPhaseContext {
    int basesNeeded = 1;
    int availPods = 0;
    int capturedPods = 0;
    bool feasible = true;
    int baseThreatScalePct = 100;
};

static CoalitionPhaseContext analyzeCoalitionPhase(const OctiBoard &board,
                                                   OctiPlayer side,
                                                   const BotTuningProfile &profile)
{
    CoalitionPhaseContext ctx;
    const OctiGame *game = board.getGame();
    if (!game || side == PLAYER_UNDEF) {
        return ctx;
    }
    OctiGameMode mode = board.getGameMode();
    int basesToWin = game->getBasesToWin();
    int w = board.getBoardWidth();
    int h = board.getBoardHeight();

    if (mode == GAME_MODE_4 && profile.fixFourPlayerCoalitionEval) {
        int liveUncapturedEnemyBases = 0;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const OctiSquare &sq = board.squareAt(x, y);
                if (isActiveEnemyHomeSquareFor(board, sq.getType(), mode, side, true) &&
                    !sq.isCapturedByTeamOf(side)) {
                    ++liveUncapturedEnemyBases;
                }
            }
        }
        ctx.basesNeeded = std::max(1, liveUncapturedEnemyBases);
    } else if (mode == GAME_MODE_OFK || basesToWin <= 1) {
        ctx.basesNeeded = 1;
    } else {
        int capturedEnemyBases = 0;
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const OctiSquare &sq = board.squareAt(x, y);
                if (isEnemyHomeSquareFor(sq.getType(), mode, side) &&
                    sq.isCapturedByTeamOf(side)) {
                    ++capturedEnemyBases;
                }
            }
        }
        ctx.basesNeeded = std::max(1, basesToWin - capturedEnemyBases);
    }

    int totalBoardPods = 0;
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const OctiSquare &sq = board.squareAt(x, y);
            if (squareHasAllyOf(sq, mode, side)) {
                totalBoardPods += sq.getNumPods();
            }
        }
    }

    if (mode == GAME_MODE_4 && profile.fixFourPlayerCoalitionEval) {
        int liveAllyFreePods = 0;
        int liveAllyCapturedPods = 0;
        int liberatableCapturedPods = 0;
        for (int pIdx = 1; pIdx <= 4; ++pIdx) {
            OctiPlayer p = static_cast<OctiPlayer>(pIdx);
            if (areAlliedPlayers(mode, p, side) && !game->isPlayerEliminated(p)) {
                liveAllyFreePods += game->getFreePods(p);
                int cp = game->getCapturedPods(p);
                liveAllyCapturedPods += cp;
                if (board.canLiberate(p)) {
                    liberatableCapturedPods += cp;
                }
            }
        }
        ctx.capturedPods = liveAllyCapturedPods;
        ctx.availPods = totalBoardPods + liveAllyFreePods + liberatableCapturedPods;
    } else {
        int allyFreePods = 0;
        int allyCapturedPods = 0;
        bool allyCanLiberate = false;
        int numPlayers = (mode == GAME_MODE_4) ? 4 : 2;
        for (int pIdx = 1; pIdx <= numPlayers; ++pIdx) {
            OctiPlayer p = static_cast<OctiPlayer>(pIdx);
            if (areAlliedPlayers(mode, p, side)) {
                allyFreePods += game->getFreePods(p);
                allyCapturedPods += game->getCapturedPods(p);
                if (board.canLiberate(p)) {
                    allyCanLiberate = true;
                }
            }
        }
        ctx.capturedPods = allyCapturedPods;
        ctx.availPods = totalBoardPods + allyFreePods + (allyCanLiberate ? allyCapturedPods : 0);
    }

    ctx.feasible = (ctx.availPods >= ctx.basesNeeded);

    if (!ctx.feasible) {
        ctx.baseThreatScalePct = (ctx.capturedPods > 0) ? 20 : 5;
    } else if (ctx.basesNeeded <= 1) {
        ctx.baseThreatScalePct = 100;
    } else if (ctx.basesNeeded == 2) {
        ctx.baseThreatScalePct = profile.multiBaseTwoNeededThreatScalePct;
    } else {
        ctx.baseThreatScalePct = profile.multiBaseThreeNeededThreatScalePct;
    }

    return ctx;
}

static bool doesStepVacateEnemyCaptureLanding(const OctiBoard &board,
                                              int x0, int y0,
                                              int destX, int destY,
                                              OctiPlayer turn)
{
    if (!board.isValidCoord(x0, y0) || !board.isValidCoord(destX, destY)) {
        return false;
    }
    const OctiSquare &startSq = board.squareAt(x0, y0);
    if (startSq.getNumPods() > 1) {
        return false;
    }

    int w = board.getBoardWidth();
    int h = board.getBoardHeight();
    OctiGameMode mode = board.getGameMode();
    bool edgeless = board.getGame() ? board.getGame()->useEdgelessBoard() : false;

    for (int d = 0; d < DIR_MAX; ++d) {
        OctiDir dir = static_cast<OctiDir>(d);
        int dx = dirDeltaX(dir);
        int dy = dirDeltaY(dir);

        int landX = edgeless ? (((destX + dx) % w + w) % w) : (destX + dx);
        int landY = edgeless ? (((destY + dy) % h + h) % h) : (destY + dy);
        if (landX == x0 && landY == y0) {
            int ex = edgeless ? (((destX - dx) % w + w) % w) : (destX - dx);
            int ey = edgeless ? (((destY - dy) % h + h) % h) : (destY - dy);
            if (board.isValidCoord(ex, ey)) {
                const OctiSquare &esq = board.squareAt(ex, ey);
                if (esq.hasEnemyOf(turn)) {
                    for (int pi = 0; pi < esq.getNumPods(); ++pi) {
                        const OctiPod &epod = esq.getPodAt(pi);
                        if (!areAlliedPlayers(mode, podTypeToPlayer(epod.getType()), turn) &&
                            epod.prongAt(dir) != NO_PRONG) {
                            return true;
                        }
                    }
                }
            }
        }
    }
    return false;
}

static bool isSquareThreatenedByEnemyProng(const OctiBoard &board,
                                           int x, int y,
                                           OctiGameMode mode,
                                           OctiPlayer allyPlayer)
{
    int w = board.getBoardWidth();
    int h = board.getBoardHeight();
    bool edgeless = board.getGame() ? board.getGame()->useEdgelessBoard() : false;
    for (int d = 0; d < DIR_MAX; ++d) {
        OctiDir dir = static_cast<OctiDir>(d);
        int dx = dirDeltaX(dir);
        int dy = dirDeltaY(dir);
        int ex = edgeless ? (((x - dx) % w + w) % w) : (x - dx);
        int ey = edgeless ? (((y - dy) % h + h) % h) : (y - dy);
        if (board.isValidCoord(ex, ey)) {
            const OctiSquare &esq = board.squareAt(ex, ey);
            if (esq.hasEnemyOf(allyPlayer)) {
                for (int pi = 0; pi < esq.getNumPods(); ++pi) {
                    const OctiPod &epod = esq.getPodAt(pi);
                    if (!areAlliedPlayers(mode, podTypeToPlayer(epod.getType()), allyPlayer) &&
                        epod.prongAt(dir) != NO_PRONG) {
                        return true;
                    }
                }
            }
        }
    }
    return false;
}

static bool canEnemyCaptureSquareNextTurn(const OctiBoard &board,
                                          int x0, int y0,
                                          int destX, int destY,
                                          OctiGameMode mode,
                                          OctiPlayer turn,
                                          const std::uint64_t enemyThreatMask[2])
{
    if (!board.isValidCoord(x0, y0)) {
        return false;
    }

    int w = board.getBoardWidth();
    int h = board.getBoardHeight();
    bool edgeless = board.getGame() ? board.getGame()->useEdgelessBoard() : false;

    // If (x0, y0) is currently threatened in an enemy jump-capture lane,
    // evacuating the threatened pod must NEVER be penalized.
    int startBitIdx = y0 * 9 + x0;
    if (enemyThreatMask != nullptr) {
        int startWord = (startBitIdx >> 6) & 1;
        std::uint64_t startBit = 1ULL << (startBitIdx & 63);
        if ((enemyThreatMask[startWord] & startBit) != 0ULL) {
            return false;
        }
    }

    // Direct check across all 8 directions whether an enemy pod can jump over (x0, y0)
    // and capture the pod if it stays on (x0, y0).
    for (int d = 0; d < DIR_MAX; ++d) {
        OctiDir dir = static_cast<OctiDir>(d);
        int dx = dirDeltaX(dir);
        int dy = dirDeltaY(dir);
        int ex = edgeless ? (((x0 - dx) % w + w) % w) : (x0 - dx);
        int ey = edgeless ? (((y0 - dy) % h + h) % h) : (y0 - dy);
        int lx = edgeless ? (((x0 + dx) % w + w) % w) : (x0 + dx);
        int ly = edgeless ? (((y0 + dy) % h + h) % h) : (y0 + dy);
        if (board.isValidCoord(ex, ey) && board.isValidCoord(lx, ly)) {
            const OctiSquare &esq = board.squareAt(ex, ey);
            const OctiSquare &lsq = board.squareAt(lx, ly);
            bool landEmpty = lsq.isEmpty() && !(lx == destX && ly == destY);
            if (landEmpty && esq.hasEnemyOf(turn)) {
                for (int pi = 0; pi < esq.getNumPods(); ++pi) {
                    const OctiPod &epod = esq.getPodAt(pi);
                    if (!areAlliedPlayers(mode, podTypeToPlayer(epod.getType()), turn) &&
                        epod.prongAt(dir) != NO_PRONG) {
                        return false;
                    }
                }
            }
        }
    }

    // Next, check whether any enemy pod can actually land on (x0, y0) in 1 move if (x0, y0) is vacated:
    for (int d = 0; d < DIR_MAX; ++d) {
        OctiDir dir = static_cast<OctiDir>(d);
        int dx = dirDeltaX(dir);
        int dy = dirDeltaY(dir);

        // 1-square step: enemy at (adjX, adjY) steps into (x0, y0)
        int adjX = edgeless ? (((x0 - dx) % w + w) % w) : (x0 - dx);
        int adjY = edgeless ? (((y0 - dy) % h + h) % h) : (y0 - dy);
        if (board.isValidCoord(adjX, adjY) && !(adjX == destX && adjY == destY)) {
            const OctiSquare &asq = board.squareAt(adjX, adjY);
            if (asq.hasEnemyOf(turn)) {
                for (int pi = 0; pi < asq.getNumPods(); ++pi) {
                    const OctiPod &epod = asq.getPodAt(pi);
                    if (!areAlliedPlayers(mode, podTypeToPlayer(epod.getType()), turn) &&
                        epod.prongAt(dir) != NO_PRONG) {
                        return true;
                    }
                }
            }
        }

        // 2-square jump: enemy at (jmpX, jmpY) jumps over (adjX, adjY) into (x0, y0)
        int jmpX = edgeless ? (((x0 - 2 * dx) % w + w) % w) : (x0 - 2 * dx);
        int jmpY = edgeless ? (((y0 - 2 * dy) % h + h) % h) : (y0 - 2 * dy);
        bool midOccupied = (adjX == destX && adjY == destY) ||
                           (board.isValidCoord(adjX, adjY) &&
                            !board.squareAt(adjX, adjY).isEmpty() &&
                            !(adjX == x0 && adjY == y0));
        if (midOccupied && board.isValidCoord(jmpX, jmpY) && !(jmpX == destX && jmpY == destY)) {
            const OctiSquare &jsq = board.squareAt(jmpX, jmpY);
            if (jsq.hasEnemyOf(turn)) {
                for (int pi = 0; pi < jsq.getNumPods(); ++pi) {
                    const OctiPod &epod = jsq.getPodAt(pi);
                    if (!areAlliedPlayers(mode, podTypeToPlayer(epod.getType()), turn) &&
                        epod.prongAt(dir) != NO_PRONG) {
                        return true;
                    }
                }
            }
        }
    }

    return false;
}

int prongDirectionBonus(const OctiBoard &board,
                        OctiGameMode mode,
                        OctiPlayer seat,
                        OctiDir dir,
                        int primaryBonus,
                        int diagBonus,
                        int sideBonus)
{
    if (mode != GAME_MODE_4) {
        if (seat == PLAYER_A || seat == PLAYER_C) {
            if (dir == DIR_N) {
                return primaryBonus;
            } else if (dir == DIR_NE || dir == DIR_NW) {
                return diagBonus;
            } else if (dir == DIR_E || dir == DIR_W) {
                return sideBonus;
            }
        } else if (seat == PLAYER_B || seat == PLAYER_D) {
            if (dir == DIR_S) {
                return primaryBonus;
            } else if (dir == DIR_SE || dir == DIR_SW) {
                return diagBonus;
            } else if (dir == DIR_E || dir == DIR_W) {
                return sideBonus;
            }
        }
        return 0;
    }

    OctiSquareType homeType = NEUTRAL_SQUARE;
    switch (seat) {
    case PLAYER_A: homeType = A_HOME_SQUARE; break;
    case PLAYER_B: homeType = B_HOME_SQUARE; break;
    case PLAYER_C: homeType = C_HOME_SQUARE; break;
    case PLAYER_D: homeType = D_HOME_SQUARE; break;
    default:       return 0;
    }

    int w = board.getBoardWidth();
    int h = board.getBoardHeight();
    int hx = -1;
    int hy = -1;
    for (int y = 0; y < h && hx < 0; ++y) {
        for (int x = 0; x < w; ++x) {
            if (board.squareAt(x, y).getType() == homeType) {
                hx = x;
                hy = y;
                break;
            }
        }
    }
    if (hx < 0 || hy < 0) {
        return 0;
    }

    int cx = w / 2;
    int cy = h / 2;
    int fx = (hx < cx) ? 1 : ((hx > cx) ? -1 : 0);
    int fy = (hy < cy) ? 1 : ((hy > cy) ? -1 : 0);
    int dx = dirDeltaX(dir);
    int dy = dirDeltaY(dir);

    if ((dx == 0 && dy == fy) || (dx == fx && dy == 0)) {
        return primaryBonus;
    }
    if (dx == fx && dy == fy) {
        return diagBonus;
    }
    if (dx != 0 && dy != 0 && (dx == fx || dy == fy)) {
        return sideBonus;
    }
    return 0;
}

int prongDirectionBonusAt(const OctiBoard &board,
                          OctiGameMode mode,
                          OctiPlayer seat,
                          int x,
                          int y,
                          const std::vector<std::pair<int, int>> &targets,
                          int w,
                          int h,
                          bool edgeless,
                          OctiDir dir,
                          int primaryBonus,
                          int diagBonus,
                          int sideBonus,
                          bool fix4P)
{
    if (mode != GAME_MODE_4 || !fix4P || targets.empty() || dir == DIR_UNDEF) {
        return prongDirectionBonus(
            board, mode, seat, dir, primaryBonus, diagBonus, sideBonus);
    }

    int dx = dirDeltaX(dir);
    int dy = dirDeltaY(dir);
    int nx = edgeless ? (((x + dx) % w + w) % w) : (x + dx);
    int ny = edgeless ? (((y + dy) % h + h) % h) : (y + dy);
    bool inBounds = board.isValidCoord(nx, ny);

    int bestTier = 0;
    int approachingTargets = 0;
    for (const auto &t : targets) {
        int tx = t.first;
        int ty = t.second;
        int curDX = torusDist(x, tx, w, edgeless);
        int curDY = torusDist(y, ty, h, edgeless);
        int curD = std::max(curDX, curDY);
        int tier = 0;
        if (curD == 0) {
            tier = prongDirectionBonus(board, mode, seat, dir, 3, 2, 1);
        } else {
            int vx = tx - x;
            int vy = ty - y;
            if (edgeless) {
                if (vx > w / 2) {
                    vx -= w;
                } else if (vx < -(w / 2)) {
                    vx += w;
                }
                if (vy > h / 2) {
                    vy -= h;
                } else if (vy < -(h / 2)) {
                    vy += h;
                }
            }
            int fx = (vx > 0) - (vx < 0);
            int fy = (vy > 0) - (vy < 0);
            int nextDX = inBounds ? torusDist(nx, tx, w, edgeless) : 999;
            int nextDY = inBounds ? torusDist(ny, ty, h, edgeless) : 999;
            int nextD = std::max(nextDX, nextDY);
            bool noAxisDiverges = (nextDX <= curDX && nextDY <= curDY);
            if (dx == fx && dy == fy) {
                tier = 3;
            } else if (inBounds && nextD < curD) {
                ++approachingTargets;
                tier = noAxisDiverges ? 2 : 1;
            } else if (inBounds && nextD == curD && (dx == fx || dy == fy)) {
                tier = 1;
            }
        }
        if (tier > bestTier) {
            bestTier = tier;
        }
    }

    if (approachingTargets >= 2 && bestTier < 2) {
        bestTier = 2;
    }

    if (bestTier == 3) {
        return primaryBonus;
    }
    if (bestTier == 2) {
        return diagBonus;
    }
    if (bestTier == 1) {
        return sideBonus;
    }
    return 0;
}

struct DeclinedEnemyCaptureSummary {
    int totalEnemyJumpHops = 0;
    int declinedEnemyCaps = 0;
    int exemptDeclinedEnemyCaps = 0;
    int friendlySelfCaps = 0;
    bool hasCounterJumpBlock = false;
    bool vacatesCounterJumpLanding = false;
    bool entersEnemyBase = false;
    bool hasOneStepBaseThreat = false;
    bool hasOneJumpBaseThreat = false;
};

bool doesSkippedEnemyBlockCounterJump(const OctiBoard &board,
                                      int mx,
                                      int my,
                                      int lx,
                                      int ly,
                                      OctiPlayer turn,
                                      OctiGameMode mode,
                                      bool edgeless,
                                      int w,
                                      int h,
                                      const std::uint64_t *capturedSqMask = nullptr)
{
    if (w <= 0 || h <= 0 || (mx == lx && my == ly)) {
        return false;
    }
    int stepDx = mx - lx;
    int stepDy = my - ly;
    if (edgeless) {
        bool foundX = false;
        for (int d = -1; d <= 1; ++d) {
            if (((lx + d) % w + w) % w == mx) {
                stepDx = d;
                foundX = true;
                break;
            }
        }
        bool foundY = false;
        for (int d = -1; d <= 1; ++d) {
            if (((ly + d) % h + h) % h == my) {
                stepDy = d;
                foundY = true;
                break;
            }
        }
        if (!foundX || !foundY) {
            return false;
        }
    } else if (std::abs(stepDx) > 1 || std::abs(stepDy) > 1) {
        return false;
    }
    if (stepDx == 0 && stepDy == 0) {
        return false;
    }
    OctiDir enemyDir = deltaToDir(stepDx, stepDy);
    if (enemyDir == DIR_UNDEF) {
        return false;
    }
    int ex = edgeless ? (((lx - stepDx) % w + w) % w) : (lx - stepDx);
    int ey = edgeless ? (((ly - stepDy) % h + h) % h) : (ly - stepDy);
    if (!board.isValidCoord(ex, ey)) {
        return false;
    }
    if (capturedSqMask != nullptr) {
        int eBitIdx = ey * 9 + ex;
        int eWord = (eBitIdx >> 6) & 1;
        if ((capturedSqMask[eWord] & (1ULL << (eBitIdx & 63))) != 0ULL) {
            return false;
        }
    }
    const OctiSquare &esq = board.squareAt(ex, ey);
    if (!esq.hasEnemyOf(turn)) {
        return false;
    }
    for (int pi = 0; pi < esq.getNumPods(); ++pi) {
        const OctiPod &epod = esq.getPodAt(pi);
        if (!areAlliedPlayers(mode, podTypeToPlayer(epod.getType()), turn) &&
            epod.prongAt(enemyDir) != NO_PRONG) {
            return true;
        }
    }
    return false;
}

DeclinedEnemyCaptureSummary analyzeDeclinedEnemyCaptures(
    const OctiBoard &board,
    OctiGameMode mode,
    OctiPlayer turn,
    bool edgeless,
    int w,
    int h,
    const OctiMove &move,
    bool fix4P)
{
    DeclinedEnemyCaptureSummary summary;
    const auto &ops = move.getOps();
    if (ops.empty() || (ops.size() == 1 && ops[0].hops.empty())) {
        return summary;
    }

    std::uint64_t capturedSqMask[2] = {0ULL, 0ULL};
    std::uint64_t enemyJumpSqMask[2] = {0ULL, 0ULL};

    for (std::size_t opIdx = 0; opIdx < ops.size(); ++opIdx) {
        const OctiMoveOp &op = ops[opIdx];
        if (op.hops.empty()) {
            continue;
        }
        int prevX = op.x0;
        int prevY = op.y0;
        for (const auto &hop : op.hops) {
            int dx = hop.x - prevX;
            int dy = hop.y - prevY;
            if (edgeless && w > 0 && h > 0) {
                for (int d = -2; d <= 2; ++d) {
                    if (((prevX + d) % w + w) % w == hop.x) {
                        dx = d;
                        break;
                    }
                }
                for (int d = -2; d <= 2; ++d) {
                    if (((prevY + d) % h + h) % h == hop.y) {
                        dy = d;
                        break;
                    }
                }
            }
            if (std::abs(dx) == 2 || std::abs(dy) == 2) {
                int mx = (edgeless && w > 0) ? (((prevX + dx / 2) % w + w) % w) : (prevX + dx / 2);
                int my = (edgeless && h > 0) ? (((prevY + dy / 2) % h + h) % h) : (prevY + dy / 2);
                if (board.isValidCoord(mx, my)) {
                    int midBitIdx = my * 9 + mx;
                    int midWord = (midBitIdx >> 6) & 1;
                    std::uint64_t midBit = 1ULL << (midBitIdx & 63);
                    const bool midEnemy = board.squareAt(mx, my).hasEnemyOf(turn);
                    if (hop.capture) {
                        capturedSqMask[midWord] |= midBit;
                        if (!midEnemy) {
                            ++summary.friendlySelfCaps;
                        }
                    }
                    if (midEnemy && (enemyJumpSqMask[midWord] & midBit) == 0ULL) {
                        enemyJumpSqMask[midWord] |= midBit;
                        ++summary.totalEnemyJumpHops;
                    }
                }
            }
            prevX = hop.x;
            prevY = hop.y;
        }

        const OctiHop &lastHop = op.hops.back();
        bool continuedLater = false;
        for (std::size_t j = opIdx + 1; j < ops.size(); ++j) {
            if (!ops[j].hops.empty() &&
                ops[j].x0 == lastHop.x &&
                ops[j].y0 == lastHop.y) {
                continuedLater = true;
                break;
            }
        }
        if (!continuedLater && board.isValidCoord(lastHop.x, lastHop.y)) {
            const OctiSquare &destSq = board.squareAt(lastHop.x, lastHop.y);
            if (isActiveEnemyHomeSquareFor(board, destSq.getType(), mode, turn, fix4P) &&
                !destSq.isCapturedByTeamOf(turn)) {
                summary.entersEnemyBase = true;
            }
        }
    }

    if ((enemyJumpSqMask[0] | enemyJumpSqMask[1]) == 0ULL) {
        return summary;
    }

    std::uint64_t laterOpsJumpedMask[2] = {0ULL, 0ULL};
    std::size_t opIdx = ops.size();
    while (opIdx-- > 0) {
        const OctiMoveOp &op = ops[opIdx];
        if (op.hops.empty()) {
            continue;
        }

        const OctiHop &lastHop = op.hops.back();
        bool isFinalSegmentForPod = true;
        int chainFinalX = lastHop.x;
        int chainFinalY = lastHop.y;
        OctiPod finalPod = op.pod;
        for (std::size_t j = opIdx + 1; j < ops.size(); ++j) {
            if (!ops[j].hops.empty() &&
                ops[j].x0 == chainFinalX &&
                ops[j].y0 == chainFinalY) {
                if (j == opIdx + 1 || (chainFinalX == lastHop.x && chainFinalY == lastHop.y)) {
                    isFinalSegmentForPod = false;
                }
                chainFinalX = ops[j].hops.back().x;
                chainFinalY = ops[j].hops.back().y;
                finalPod = ops[j].pod;
            } else if (ops[j].hops.empty() &&
                       ops[j].addProngDir != DIR_UNDEF &&
                       ops[j].rmProngDir == DIR_UNDEF &&
                       ops[j].x0 == chainFinalX &&
                       ops[j].y0 == chainFinalY) {
                finalPod.addProng(ops[j].addProngDir, ops[j].superProng);
            }
        }

        const std::uint64_t uncapturedEnemy0 = enemyJumpSqMask[0] & ~capturedSqMask[0];
        const std::uint64_t uncapturedEnemy1 = enemyJumpSqMask[1] & ~capturedSqMask[1];
        std::uint64_t baseJumpPivotMask[2] = {0ULL, 0ULL};
        if ((uncapturedEnemy0 | uncapturedEnemy1) != 0ULL &&
            board.isValidCoord(chainFinalX, chainFinalY)) {
            const OctiSquare &finalDestSq = board.squareAt(chainFinalX, chainFinalY);
            if (!isActiveEnemyHomeSquareFor(board, finalDestSq.getType(), mode, turn, fix4P)) {
                for (int d = 0; d < DIR_MAX; ++d) {
                    OctiDir dir = static_cast<OctiDir>(d);
                    if (finalPod.prongAt(dir) == NO_PRONG) {
                        continue;
                    }
                    int dx = dirDeltaX(dir);
                    int dy = dirDeltaY(dir);
                    int nx1 = (edgeless && w > 0) ? (((chainFinalX + dx) % w + w) % w) : (chainFinalX + dx);
                    int ny1 = (edgeless && h > 0) ? (((chainFinalY + dy) % h + h) % h) : (chainFinalY + dy);
                    if (board.isValidCoord(nx1, ny1)) {
                        const OctiSquare &sq1 = board.squareAt(nx1, ny1);
                        if (isActiveEnemyHomeSquareFor(board, sq1.getType(), mode, turn, fix4P) &&
                            !sq1.isCapturedByTeamOf(turn) &&
                            (mode != GAME_MODE_OFK || sq1.isEmpty())) {
                            if (isFinalSegmentForPod) {
                                summary.hasOneStepBaseThreat = true;
                            }
                        }
                        int nx2 = (edgeless && w > 0) ? (((chainFinalX + 2 * dx) % w + w) % w) : (chainFinalX + 2 * dx);
                        int ny2 = (edgeless && h > 0) ? (((chainFinalY + 2 * dy) % h + h) % h) : (chainFinalY + 2 * dy);
                        if (board.isValidCoord(nx2, ny2) && !sq1.isEmpty()) {
                            const OctiSquare &sq2 = board.squareAt(nx2, ny2);
                            if (isActiveEnemyHomeSquareFor(board, sq2.getType(), mode, turn, fix4P) &&
                                !sq2.isCapturedByTeamOf(turn) &&
                                sq2.isEmpty()) {
                                if (isFinalSegmentForPod) {
                                    summary.hasOneJumpBaseThreat = true;
                                }
                                int pIdx = ny1 * 9 + nx1;
                                baseJumpPivotMask[(pIdx >> 6) & 1] |= (1ULL << (pIdx & 63));
                            }
                        }
                    }
                }
            }
        }

        std::uint64_t thisOpJumpedMask[2] = {0ULL, 0ULL};
        int prevX = op.x0;
        int prevY = op.y0;
        for (const auto &hop : op.hops) {
            int dx = hop.x - prevX;
            int dy = hop.y - prevY;
            if (edgeless && w > 0 && h > 0) {
                for (int d = -2; d <= 2; ++d) {
                    if (((prevX + d) % w + w) % w == hop.x) {
                        dx = d;
                        break;
                    }
                }
                for (int d = -2; d <= 2; ++d) {
                    if (((prevY + d) % h + h) % h == hop.y) {
                        dy = d;
                        break;
                    }
                }
            }
            if (std::abs(dx) == 2 || std::abs(dy) == 2) {
                int mx = (edgeless && w > 0) ? (((prevX + dx / 2) % w + w) % w) : (prevX + dx / 2);
                int my = (edgeless && h > 0) ? (((prevY + dy / 2) % h + h) % h) : (prevY + dy / 2);
                if (board.isValidCoord(mx, my)) {
                    int midBitIdx = my * 9 + mx;
                    int midWord = (midBitIdx >> 6) & 1;
                    std::uint64_t midBit = 1ULL << (midBitIdx & 63);
                    thisOpJumpedMask[midWord] |= midBit;
                    if (board.squareAt(mx, my).hasEnemyOf(turn)) {
                        if ((capturedSqMask[midWord] & midBit) == 0ULL) {
                            if (!(op.isSuperProngBonusMove &&
                                  (laterOpsJumpedMask[midWord] & midBit) != 0ULL)) {
                                ++summary.declinedEnemyCaps;
                                bool blocksCounter = doesSkippedEnemyBlockCounterJump(
                                    board, mx, my, chainFinalX, chainFinalY,
                                    turn, mode, edgeless, w, h, capturedSqMask);
                                bool isBasePivot = ((baseJumpPivotMask[midWord] & midBit) != 0ULL);
                                if (blocksCounter) {
                                    summary.hasCounterJumpBlock = true;
                                }
                                if (blocksCounter || isBasePivot) {
                                    ++summary.exemptDeclinedEnemyCaps;
                                }
                            }
                        } else if (doesSkippedEnemyBlockCounterJump(
                                       board, mx, my, chainFinalX, chainFinalY,
                                       turn, mode, edgeless, w, h, capturedSqMask)) {
                            summary.vacatesCounterJumpLanding = true;
                        }
                    }
                }
            }
            prevX = hop.x;
            prevY = hop.y;
        }
        laterOpsJumpedMask[0] |= thisOpJumpedMask[0];
        laterOpsJumpedMask[1] |= thisOpJumpedMask[1];
    }

    return summary;
}

std::vector<OctiMove> filterQuiesceSubmaximalEnemyCaptures(
    const OctiBoard &board,
    OctiGameMode mode,
    OctiPlayer turn,
    bool edgeless,
    int w,
    int h,
    std::vector<OctiMove> &moves,
    bool fix4P)
{
    if (moves.size() <= 1) {
        return std::move(moves);
    }
    std::vector<OctiMove> kept;
    kept.reserve(moves.size());
    for (auto &mv : moves) {
        DeclinedEnemyCaptureSummary dec = analyzeDeclinedEnemyCaptures(
            board, mode, turn, edgeless, w, h, mv, fix4P);
        const int unexemptedDeclined =
            dec.declinedEnemyCaps - dec.exemptDeclinedEnemyCaps;
        if (unexemptedDeclined > 0 && !dec.entersEnemyBase) {
            continue;
        }
        if (unexemptedDeclined > 0 && dec.entersEnemyBase &&
            dec.totalEnemyJumpHops > 1) {
            continue;
        }
        kept.push_back(std::move(mv));
    }
    return kept.empty() ? std::move(moves) : kept;
}

inline bool stepBoardCoord(const OctiBoard &board,
                           int x,
                           int y,
                           int stepX,
                           int stepY,
                           int w,
                           int h,
                           bool edgeless,
                           int &outX,
                           int &outY) noexcept
{
    if (w <= 0 || h <= 0) {
        return false;
    }
    int nx = edgeless ? (((x + stepX) % w + w) % w) : (x + stepX);
    int ny = edgeless ? (((y + stepY) % h + h) % h) : (y + stepY);
    if (!board.isValidCoord(nx, ny)) {
        return false;
    }
    outX = nx;
    outY = ny;
    return true;
}

static bool hasEnemyPodWithProngAt(const OctiBoard &board,
                                   const OctiSquare &sq,
                                   OctiGameMode mode,
                                   OctiPlayer allySide,
                                   OctiDir dir,
                                   bool requireSuperProng,
                                   bool fix4P)
{
    if (!sq.hasEnemyOf(allySide)) {
        return false;
    }
    const OctiGame *game = board.getGame();
    for (int pi = 0; pi < sq.getNumPods(); ++pi) {
        const OctiPod &epod = sq.getPodAt(pi);
        OctiPlayer owner = podTypeToPlayer(epod.getType());
        if (owner == PLAYER_UNDEF || areAlliedPlayers(mode, owner, allySide)) {
            continue;
        }
        if (mode == GAME_MODE_4 && fix4P && game && game->isPlayerEliminated(owner)) {
            continue;
        }
        OctiProngType pt = epod.prongAt(dir);
        if (requireSuperProng ? (pt == SUPER_PRONG) : (pt != NO_PRONG)) {
            return true;
        }
    }
    return false;
}

static bool canEnemyEnterEmptyAlliedBaseNextTurn(const OctiBoard &board,
                                                 int sqX,
                                                 int sqY,
                                                 OctiGameMode mode,
                                                 OctiPlayer turn,
                                                 bool edgeless,
                                                 int w,
                                                 int h,
                                                 bool fix4P)
{
    if (!board.isValidCoord(sqX, sqY)) {
        return false;
    }
    const int maxRay = std::max(w, h) - 1;
    for (int d = 0; d < DIR_MAX; ++d) {
        OctiDir dir = static_cast<OctiDir>(d);
        int dx = dirDeltaX(dir);
        int dy = dirDeltaY(dir);
        int s1x = 0, s1y = 0;
        if (!stepBoardCoord(board, sqX, sqY, -dx, -dy, w, h, edgeless, s1x, s1y)) {
            continue;
        }
        const OctiSquare &s1Sq = board.squareAt(s1x, s1y);
        if (hasEnemyPodWithProngAt(board, s1Sq, mode, turn, dir, false, fix4P)) {
            return true;
        }
        if (!s1Sq.isEmpty()) {
            // 1-jump from distance 2 over occupied s1Sq
            int jx = 0, jy = 0;
            if (stepBoardCoord(board, sqX, sqY, -2 * dx, -2 * dy, w, h, edgeless, jx, jy)) {
                const OctiSquare &jSq = board.squareAt(jx, jy);
                if (hasEnemyPodWithProngAt(board, jSq, mode, turn, dir, false, fix4P)) {
                    return true;
                }
                // SuperProng bonus step (k=3 -> k=2) + regular jump (k=2 -> 0) over s1Sq
                if (jSq.isEmpty()) {
                    int s3x = 0, s3y = 0;
                    if (stepBoardCoord(board, sqX, sqY, -3 * dx, -3 * dy, w, h, edgeless, s3x, s3y) &&
                        !(s3x == sqX && s3y == sqY)) {
                        const OctiSquare &s3Sq = board.squareAt(s3x, s3y);
                        if (hasEnemyPodWithProngAt(board, s3Sq, mode, turn, dir, true, fix4P)) {
                            return true;
                        }
                    }
                }
            }
        } else {
            // Empty intermediate square(s): SuperProng slide / bonus-move entry from k >= 2
            for (int k = 2; k <= maxRay; ++k) {
                int rx = 0, ry = 0;
                if (!stepBoardCoord(board, sqX, sqY, -k * dx, -k * dy, w, h, edgeless, rx, ry) ||
                    (rx == sqX && ry == sqY)) {
                    break;
                }
                const OctiSquare &rSq = board.squareAt(rx, ry);
                if (rSq.isEmpty()) {
                    continue;
                }
                if (hasEnemyPodWithProngAt(board, rSq, mode, turn, dir, true, fix4P)) {
                    return true;
                }
                // At k == 2 occupied (with k == 1 empty): enemy at k == 3 with SUPER_PRONG can
                // bonus-jump k=3 -> k=1 over k=2 and regular-step k=1 -> 0 in 1 turn.
                if (k == 2) {
                    int s3x = 0, s3y = 0;
                    if (stepBoardCoord(board, sqX, sqY, -3 * dx, -3 * dy, w, h, edgeless, s3x, s3y) &&
                        !(s3x == sqX && s3y == sqY)) {
                        const OctiSquare &s3Sq = board.squareAt(s3x, s3y);
                        if (hasEnemyPodWithProngAt(board, s3Sq, mode, turn, dir, true, fix4P)) {
                            return true;
                        }
                    }
                }
                break;
            }
        }
    }
    return false;
}

static bool isSuperProngRayApproachingTarget(
    const OctiBoard &board,
    int x0,
    int y0,
    OctiDir addDir,
    const std::vector<std::pair<int, int>> &enemyTargets,
    int w,
    int h,
    bool edgeless)
{
    if (enemyTargets.empty() || addDir == DIR_UNDEF) {
        return false;
    }
    int dx = dirDeltaX(addDir);
    int dy = dirDeltaY(addDir);
    if (dx == 0 && dy == 0) {
        return false;
    }

    // Check bonus/regular jump chain along addDir over occupied pivots
    int cx = x0;
    int cy = y0;
    for (int hop = 0; hop < 4; ++hop) {
        int mx = 0, my = 0;
        int lx = 0, ly = 0;
        if (!stepBoardCoord(board, cx, cy, dx, dy, w, h, edgeless, mx, my) ||
            !stepBoardCoord(board, cx, cy, 2 * dx, 2 * dy, w, h, edgeless, lx, ly) ||
            (mx == x0 && my == y0) || (lx == x0 && ly == y0)) {
            break;
        }
        if (board.squareAt(mx, my).isEmpty() || !board.squareAt(lx, ly).isEmpty()) {
            break;
        }
        if (minChebyshevToTargets(lx, ly, enemyTargets, w, h, edgeless) <= 1) {
            return true;
        }
        cx = lx;
        cy = ly;
    }

    // Check ray k >= 2 over empty squares (plus 1-step + jump over k == 2 pivot)
    const int maxRay = std::max(w, h) - 1;
    for (int k = 1; k <= maxRay; ++k) {
        int rx = 0, ry = 0;
        if (!stepBoardCoord(board, x0, y0, k * dx, k * dy, w, h, edgeless, rx, ry) ||
            (rx == x0 && ry == y0)) {
            break;
        }
        if (!board.squareAt(rx, ry).isEmpty()) {
            if (k == 2) {
                int jx = 0, jy = 0;
                if (stepBoardCoord(board, x0, y0, 3 * dx, 3 * dy, w, h, edgeless, jx, jy) &&
                    !(jx == x0 && jy == y0) &&
                    board.squareAt(jx, jy).isEmpty() &&
                    minChebyshevToTargets(jx, jy, enemyTargets, w, h, edgeless) <= 1) {
                    return true;
                }
            }
            break;
        }
        if (k >= 2 && minChebyshevToTargets(rx, ry, enemyTargets, w, h, edgeless) <= 1) {
            return true;
        }
    }
    return false;
}

static bool isInImmediateBaseThreat(const OctiBoard &board,
                                    OctiPlayer side,
                                    bool fix4P)
{
    const OctiGame *game = board.getGame();
    if (!game || side == PLAYER_UNDEF) {
        return false;
    }
    OctiGameMode mode = board.getGameMode();
    int w = board.getBoardWidth();
    int h = board.getBoardHeight();
    bool edgeless = game->useEdgelessBoard();

    int sideBoardPods = 0;
    int solePodX = -1;
    int solePodY = -1;
    OctiPodType sidePodType = playerToPodType(side);

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const OctiSquare &sq = board.squareAt(x, y);
            for (int pi = 0; pi < sq.getNumPods(); ++pi) {
                if (sq.getPodAt(pi).getType() == sidePodType) {
                    ++sideBoardPods;
                    solePodX = x;
                    solePodY = y;
                }
            }
            if (!isActiveAlliedHomeSquareFor(board, sq.getType(), mode, side, fix4P) ||
                sq.isCaptured()) {
                continue;
            }
            const bool canStepIntoBase =
                (mode == GAME_MODE_OFK) ? sq.isEmpty() : !squareHasAllyOf(sq, mode, side);
            if (canStepIntoBase &&
                canEnemyEnterEmptyAlliedBaseNextTurn(board, x, y, mode, side, edgeless, w, h, fix4P)) {
                return true;
            }
            if (!sq.isEmpty()) {
                for (int d = 0; d < DIR_MAX; ++d) {
                    OctiDir dir = static_cast<OctiDir>(d);
                    int dx = dirDeltaX(dir);
                    int dy = dirDeltaY(dir);
                    int sx = 0, sy = 0;
                    int lx = 0, ly = 0;
                    if (stepBoardCoord(board, x, y, -dx, -dy, w, h, edgeless, sx, sy) &&
                        stepBoardCoord(board, x, y, dx, dy, w, h, edgeless, lx, ly) &&
                        board.squareAt(lx, ly).isEmpty() &&
                        hasEnemyPodWithProngAt(board, board.squareAt(sx, sy), mode, side, dir, false, fix4P)) {
                        return true;
                    }
                }
            }
        }
    }

    if (sideBoardPods == 1 && game->getFreePods(side) == 0 && solePodX >= 0) {
        for (int d = 0; d < DIR_MAX; ++d) {
            OctiDir dir = static_cast<OctiDir>(d);
            int dx = dirDeltaX(dir);
            int dy = dirDeltaY(dir);
            int sx = 0, sy = 0;
            int lx = 0, ly = 0;
            if (stepBoardCoord(board, solePodX, solePodY, -dx, -dy, w, h, edgeless, sx, sy) &&
                stepBoardCoord(board, solePodX, solePodY, dx, dy, w, h, edgeless, lx, ly) &&
                board.squareAt(lx, ly).isEmpty() &&
                hasEnemyPodWithProngAt(board, board.squareAt(sx, sy), mode, side, dir, false, fix4P)) {
                return true;
            }
        }
    }

    return false;
}

int scoreMoveHeuristic(const OctiBoard &board,
                       const OctiMove &move,
                       OctiPlayer turn,
                       const std::vector<std::pair<int, int>> &enemyTargets,
                       const BotTuningProfile &profile,
                       const std::uint64_t enemyThreatMask[2],
                       int baseThreatScalePct = 100,
                       int enemyBasesNeeded = -1)
{
    const OctiGame *game = board.getGame();
    OctiGameMode mode = board.getGameMode();
    int w = board.getBoardWidth();
    int h = board.getBoardHeight();
    bool edgeless = game ? game->useEdgelessBoard() : false;
    bool earlyDevelopment = game && game->getFreeProngs(turn) >= 8;

    int score = 0;

    const auto &ops = move.getOps();
    std::size_t regularOps = 0;
    std::size_t preludeOps = 0;
    for (const auto &op : ops) {
        if (op.isSuperProngBonusMove) {
            ++preludeOps;
        } else {
            ++regularOps;
        }
    }

    // Prioritize multi-pod composite moves (multiple regular ops), not superprong preludes
    if (regularOps > 1) {
        score += 8000 + static_cast<int>(regularOps - 1) * 4000;
    }

    // Pre-scan move-wide enemy capture status across all ops (preludes + regular)
    bool moveHasEnemyCapture = false;
    for (const auto &op : ops) {
        int prevX = op.x0;
        int prevY = op.y0;
        for (const auto &hop : op.hops) {
            int dx = hop.x - prevX;
            int dy = hop.y - prevY;
            if (edgeless) {
                for (int d = -2; d <= 2; d++) {
                    if (((prevX + d) % w + w) % w == hop.x) { dx = d; break; }
                }
                for (int d = -2; d <= 2; d++) {
                    if (((prevY + d) % h + h) % h == hop.y) { dy = d; break; }
                }
            }
            if ((std::abs(dx) == 2 || std::abs(dy) == 2) && hop.capture) {
                int mx = edgeless ? (((prevX + dx / 2) % w + w) % w) : (prevX + dx / 2);
                int my = edgeless ? (((prevY + dy / 2) % h + h) % h) : (prevY + dy / 2);
                if (!board.isValidCoord(mx, my) || board.squareAt(mx, my).hasEnemyOf(turn)) {
                    moveHasEnemyCapture = true;
                }
            } else if (hop.capture) {
                moveHasEnemyCapture = true;
            }
            prevX = hop.x;
            prevY = hop.y;
        }
    }

    std::uint64_t capturedSqMask[2] = {0ULL, 0ULL};

    for (std::size_t opIdx = 0; opIdx < ops.size(); ++opIdx) {
        const auto &op = ops[opIdx];
        if (!op.hops.empty()) {
            bool isInitialSegmentForPod = true;
            for (std::size_t k = 0; k < opIdx; ++k) {
                if (!ops[k].hops.empty() &&
                    ops[k].hops.back().x == op.x0 &&
                    ops[k].hops.back().y == op.y0) {
                    isInitialSegmentForPod = false;
                    break;
                }
            }

            const OctiHop &lastHop = op.hops.back();
            bool isFinalSegmentForPod = true;
            int chainFinalX = lastHop.x;
            int chainFinalY = lastHop.y;
            for (std::size_t j = opIdx + 1; j < ops.size(); ++j) {
                if (!ops[j].hops.empty() &&
                    ops[j].x0 == chainFinalX &&
                    ops[j].y0 == chainFinalY) {
                    if (j == opIdx + 1 || (chainFinalX == lastHop.x && chainFinalY == lastHop.y)) {
                        isFinalSegmentForPod = false;
                    }
                    chainFinalX = ops[j].hops.back().x;
                    chainFinalY = ops[j].hops.back().y;
                }
            }

            int startDist = minChebyshevToTargets(op.x0, op.y0, enemyTargets, w, h, edgeless);
            int endDist = minChebyshevToTargets(lastHop.x, lastHop.y, enemyTargets, w, h, edgeless);

            score += (startDist - endDist) * 550;

            bool opEnemyCapture = false;
            bool isJump = (op.hops.size() > 1);
            int prevX = op.x0;
            int prevY = op.y0;
            for (const auto &hop : op.hops) {
                int dx = hop.x - prevX;
                int dy = hop.y - prevY;
                if (edgeless) {
                    for (int d = -2; d <= 2; d++) {
                        if (((prevX + d) % w + w) % w == hop.x) { dx = d; break; }
                    }
                    for (int d = -2; d <= 2; d++) {
                        if (((prevY + d) % h + h) % h == hop.y) { dy = d; break; }
                    }
                }
                const bool hopIsJump = (std::abs(dx) == 2 || std::abs(dy) == 2);
                bool midHasEnemy = false;
                if (hopIsJump) {
                    isJump = true;
                    int mx = edgeless ? (((prevX + dx / 2) % w + w) % w) : (prevX + dx / 2);
                    int my = edgeless ? (((prevY + dy / 2) % h + h) % h) : (prevY + dy / 2);
                    if (board.isValidCoord(mx, my)) {
                        const OctiSquare &midSq = board.squareAt(mx, my);
                        midHasEnemy = midSq.hasEnemyOf(turn);
                        if (squareHasAllyOf(midSq, mode, turn)) {
                            score += profile.moveOrderLeapfrogBonus;
                        }
                        if (hop.capture) {
                            int midBitIdx = my * 9 + mx;
                            int midWord = (midBitIdx >> 6) & 1;
                            std::uint64_t midBit = 1ULL << (midBitIdx & 63);
                            bool alreadyScoredMid = ((capturedSqMask[midWord] & midBit) != 0ULL);
                            capturedSqMask[midWord] |= midBit;

                            int capturedPodsOnMid = midSq.getNumPods();
                            int capturedProngsOnMid = 0;
                            for (int pi = 0; pi < capturedPodsOnMid; ++pi) {
                                capturedProngsOnMid += midSq.getPodAt(pi).getNumProngs();
                            }
                            if (midHasEnemy) {
                                opEnemyCapture = true;
                                if (!alreadyScoredMid) {
                                    score += profile.moveOrderCaptureBonus * capturedPodsOnMid + 600 * capturedProngsOnMid;
                                }
                            } else if (!alreadyScoredMid) {
                                int freeProngs = board.getGame() ? board.getGame()->getFreeProngs(turn) : 0;
                                if (capturedProngsOnMid == 0 || mode == GAME_MODE_4) {
                                    score -= profile.moveOrderCaptureBonus;
                                } else if (freeProngs <= 2 && capturedProngsOnMid > 0) {
                                    score += 300 * capturedProngsOnMid - 800;
                                } else {
                                    score -= (profile.moveOrderCaptureBonus / 2);
                                }
                            }
                        }
                    } else if (hop.capture) {
                        opEnemyCapture = true;
                        score += profile.moveOrderCaptureBonus;
                    }
                } else if (hop.capture) {
                    opEnemyCapture = true;
                    score += profile.moveOrderCaptureBonus;
                }
                if (!hop.capture && (!hopIsJump || !midHasEnemy)) {
                    score += 250;
                }
                prevX = hop.x;
                prevY = hop.y;
            }

            if (op.isSuperProngBonusMove && !opEnemyCapture && endDist >= startDist && isFinalSegmentForPod) {
                score -= 600;
            }

            if (isFinalSegmentForPod) {
                const bool fix4P = profile.fixFourPlayerCoalitionEval;
                const OctiSquare &destSq = board.squareAt(lastHop.x, lastHop.y);
                if (isActiveEnemyHomeSquareFor(board, destSq.getType(), mode, turn, fix4P) &&
                    !destSq.isCapturedByTeamOf(turn)) {
                    if (moveHasEnemyCapture) {
                        score += profile.moveOrderBaseEntryBonus;
                    } else {
                        int effScale = std::max(55, baseThreatScalePct);
                        score += (profile.moveOrderBaseEntryBonus * effScale) / 100;
                    }
                }
                if (destSq.getType() == NEUTRAL_OCTI_SQUARE && destSq.isEmpty()) {
                    score += 3000;
                }

                // For prelude-bearing moves, reward landing on a square that creates an immediate
                // 1-step or 1-jump threat against an uncaptured enemy base
                if (preludeOps > 0 &&
                    !isActiveEnemyHomeSquareFor(board, destSq.getType(), mode, turn, fix4P)) {
                    bool hasOneStepBaseThreat = false;
                    bool hasOneJumpBaseThreat = false;
                    for (int d = 0; d < DIR_MAX; ++d) {
                        OctiDir dir = static_cast<OctiDir>(d);
                        if (op.pod.prongAt(dir) == NO_PRONG) {
                            continue;
                        }
                        int dx = dirDeltaX(dir);
                        int dy = dirDeltaY(dir);
                        int nx1 = edgeless ? (((lastHop.x + dx) % w + w) % w) : (lastHop.x + dx);
                        int ny1 = edgeless ? (((lastHop.y + dy) % h + h) % h) : (lastHop.y + dy);
                        if (board.isValidCoord(nx1, ny1)) {
                            const OctiSquare &sq1 = board.squareAt(nx1, ny1);
                            if (isActiveEnemyHomeSquareFor(board, sq1.getType(), mode, turn, fix4P) &&
                                !sq1.isCapturedByTeamOf(turn) &&
                                (mode != GAME_MODE_OFK || sq1.isEmpty())) {
                                hasOneStepBaseThreat = true;
                            }
                            int nx2 = edgeless ? (((lastHop.x + 2 * dx) % w + w) % w) : (lastHop.x + 2 * dx);
                            int ny2 = edgeless ? (((lastHop.y + 2 * dy) % h + h) % h) : (lastHop.y + 2 * dy);
                            if (board.isValidCoord(nx2, ny2) && !sq1.isEmpty()) {
                                const OctiSquare &sq2 = board.squareAt(nx2, ny2);
                                if (isActiveEnemyHomeSquareFor(board, sq2.getType(), mode, turn, fix4P) &&
                                    !sq2.isCapturedByTeamOf(turn) &&
                                    sq2.isEmpty()) {
                                    hasOneJumpBaseThreat = true;
                                }
                            }
                        }
                    }
                    if (hasOneStepBaseThreat) {
                        score += 6000;
                    } else if (hasOneJumpBaseThreat) {
                        score += 4500;
                    }
                }

                // Blunder penalty if ending square sits in enemy jump threat mask
                int destBitIdx = lastHop.y * 9 + lastHop.x;
                int destWord = (destBitIdx >> 6) & 1;
                std::uint64_t destBit = 1ULL << (destBitIdx & 63);
                if (!moveHasEnemyCapture && enemyThreatMask && (enemyThreatMask[destWord] & destBit) != 0ULL) {
                    score -= profile.moveOrderBlunderPenalty;
                } else if (!moveHasEnemyCapture && doesStepVacateEnemyCaptureLanding(board, op.x0, op.y0, lastHop.x, lastHop.y, turn)) {
                    score -= profile.moveOrderBlunderPenalty;
                } else if (preludeOps > 0 && moveHasEnemyCapture && enemyThreatMask && (enemyThreatMask[destWord] & destBit) != 0ULL) {
                    score -= (profile.moveOrderBlunderPenalty / 2);
                }

                // Avoid stacking multiple friendly pods on non-enemy-base squares
                if (!isActiveEnemyHomeSquareFor(board, destSq.getType(), mode, turn, fix4P) &&
                    destSq.getNumPods() >= 1) {
                    if (moveHasEnemyCapture) {
                        score -= 2800 * destSq.getNumPods();
                    } else {
                        score -= 5500 * destSq.getNumPods();
                    }
                }

                // Behind-home-rank retreat penalty in 2-player non-edgeless mode
                if (!opEnemyCapture && endDist >= startDist && mode == GAME_MODE_2 && !edgeless) {
                    if ((turn == PLAYER_A && lastHop.y < 2) || (turn == PLAYER_B && lastHop.y > 6)) {
                        if (endDist > startDist || op.isSuperProngBonusMove) {
                            score -= profile.moveOrderBackRankRetreatPenalty2P;
                        }
                    }
                }

                // Penalize premature 1-prong lone-pod rushes during development
                if (!moveHasEnemyCapture && !isJump && earlyDevelopment && op.pod.getNumProngs() <= 1 && endDist <= 3) {
                    score -= 3200;
                }
            }

            if (isInitialSegmentForPod) {
                const bool fix4P = profile.fixFourPlayerCoalitionEval;
                const OctiSquare &startSq = board.squareAt(op.x0, op.y0);
                const OctiSquare &chainFinalDestSq = board.squareAt(chainFinalX, chainFinalY);
                if (isActiveEnemyHomeSquareFor(board, startSq.getType(), mode, turn, fix4P)) {
                    if (startSq.getNumPods() <= 1 &&
                        !isActiveEnemyHomeSquareFor(
                            board, chainFinalDestSq.getType(), mode, turn, fix4P)) {
                        score -= 35000;
                    }
                } else if (isActiveAlliedHomeSquareFor(board, startSq.getType(), mode, turn, fix4P)) {
                    if (startSq.getNumPods() <= 1 &&
                        !moveHasEnemyCapture &&
                        !isActiveEnemyHomeSquareFor(
                            board, chainFinalDestSq.getType(), mode, turn, fix4P)) {
                        if (canEnemyCaptureSquareNextTurn(board, op.x0, op.y0,
                                                          chainFinalX, chainFinalY,
                                                          mode, turn, enemyThreatMask)) {
                            score -= 14000;
                        }
                    }
                }
            }
        } else if (op.addProngDir != DIR_UNDEF && op.rmProngDir == DIR_UNDEF) {
            const bool fix4P = profile.fixFourPlayerCoalitionEval;
            const bool isSpInsert = op.superProng;
            const bool podHasSp = op.pod.hasSuperProng();
            score += 650;
            if (profile.qsearchIncludeBaseThreatProngs &&
                isDistOneBaseThreatProngTarget(
                    board, mode, turn, edgeless, w, h, op.x0, op.y0, op.addProngDir, fix4P)) {
                score += 14000;
            }
            int nx = op.x0 + dirDeltaX(op.addProngDir);
            int ny = op.y0 + dirDeltaY(op.addProngDir);
            int curDist = minChebyshevToTargets(op.x0, op.y0, enemyTargets, w, h, edgeless);
            int nextDist = minChebyshevToTargets(nx, ny, enemyTargets, w, h, edgeless);
            if (nextDist < curDist) {
                score += 600;
            }
            if (isSpInsert) {
                score += 1200;
                if (nextDist < curDist ||
                    isSuperProngRayApproachingTarget(
                        board, op.x0, op.y0, op.addProngDir, enemyTargets, w, h, edgeless)) {
                    score += 1500;
                }
            }

            if (isAlliedHomeSquareFor(board.squareAt(op.x0, op.y0).getType(), mode, turn) &&
                op.pod.getNumProngs() >= 1 && nextDist >= curDist) {
                bool hasExistingForwardProng = false;
                for (int d = 0; d < DIR_MAX; ++d) {
                    OctiDir dDir = static_cast<OctiDir>(d);
                    if (op.pod.prongAt(dDir) != NO_PRONG) {
                        int pnx = op.x0 + dirDeltaX(dDir);
                        int pny = op.y0 + dirDeltaY(dDir);
                        if (minChebyshevToTargets(pnx, pny, enemyTargets, w, h, edgeless) < curDist) {
                            hasExistingForwardProng = true;
                            break;
                        }
                    }
                }
                if (!hasExistingForwardProng) {
                    score -= 2200;
                }
            }
            const int np = op.pod.getNumProngs();
            const bool relax4PProngOrder =
                (mode == GAME_MODE_4 && fix4P && nextDist < curDist && earlyDevelopment);
            if (isSpInsert) {
                if (np == 0) {
                    score += 900;
                } else if (np < 3) {
                    score += 450;
                }
            } else if (podHasSp) {
                if (np == 0) {
                    score += 900;
                } else if (np < 3) {
                    score += 450;
                } else if (np == 3) {
                    // 0 penalty
                } else if (curDist <= 3 || nextDist < curDist) {
                    // Exempt SuperProng carrier near or approaching enemy bases
                } else {
                    score -= 350 * (np - 3);
                }
            } else {
                if (np == 0) {
                    score += 900; // Strongly prioritize arming 0-prong pods first!
                } else if (np < 3) {
                    score += 450;
                } else if (np == 3) {
                    if (curDist >= 4 && !relax4PProngOrder) {
                        score -= 700;
                    }
                } else if (np == 4 && relax4PProngOrder) {
                    // Prong-rich 4P pod adding an approaching 5th prong: skip -1800 penalty
                } else {
                    score -= 1800 * (np - 3);
                    if (np >= 5) {
                        score -= 2500;
                    }
                }
            }

            bool hasOrth = isOrthogonalDir(op.addProngDir);
            bool hasDiag = isDiagonalDir(op.addProngDir);
            for (int d = 0; d < DIR_MAX; ++d) {
                OctiDir dir = static_cast<OctiDir>(d);
                if (op.pod.prongAt(dir) != NO_PRONG) {
                    if (isOrthogonalDir(dir)) hasOrth = true;
                    if (isDiagonalDir(dir)) hasDiag = true;
                }
            }
            if (hasOrth && hasDiag) {
                score += 650;
            }

            score += prongDirectionBonusAt(
                board, mode, turn, op.x0, op.y0, enemyTargets, w, h, edgeless,
                op.addProngDir, 1100, 750, 400, fix4P);
        } else if (op.addPod) {
            if (op.liberate) {
                const OctiSquare &sq = board.squareAt(op.x0, op.y0);
                int unarmedOnSq = 0;
                for (int pi = 0; pi < sq.getNumPods(); ++pi) {
                    if (sq.getPodAt(pi).getNumProngs() == 0) {
                        ++unarmedOnSq;
                    }
                }
                if (sq.getNumPods() >= 2) {
                    score -= 12000 + 6000 * unarmedOnSq;
                } else if (unarmedOnSq == 0 && sq.getNumPods() == 1) {
                    score += 1800;
                } else {
                    score -= 6000 * (unarmedOnSq + 1);
                }
            } else {
                const bool fix4P = profile.fixFourPlayerCoalitionEval;
                const OctiSquare &sq = board.squareAt(op.x0, op.y0);
                int podBitIdx = op.y0 * 9 + op.x0;
                int podWord = (podBitIdx >> 6) & 1;
                std::uint64_t podBit = 1ULL << (podBitIdx & 63);
                const bool isActiveAlliedHome =
                    isActiveAlliedHomeSquareFor(board, sq.getType(), mode, turn, fix4P) &&
                    !sq.isCaptured();
                if (sq.getNumPods() >= 2) {
                    score -= 12000;
                } else if (sq.getNumPods() == 1) {
                    score -= 6000;
                } else if (isActiveAlliedHome) {
                    if (canEnemyEnterEmptyAlliedBaseNextTurn(
                            board, op.x0, op.y0, mode, turn, edgeless, w, h, fix4P)) {
                        int effEnemyBasesNeeded = enemyBasesNeeded;
                        if (effEnemyBasesNeeded <= 0) {
                            OctiPlayer sampleEnemy =
                                (turn == PLAYER_A || turn == PLAYER_C) ? PLAYER_B : PLAYER_A;
                            effEnemyBasesNeeded =
                                analyzeCoalitionPhase(board, sampleEnemy, profile).basesNeeded;
                        }
                        score += (effEnemyBasesNeeded <= 1) ? 9500 : 5000;
                    } else if (enemyThreatMask && (enemyThreatMask[podWord] & podBit) != 0ULL) {
                        score += 3500;
                    } else {
                        score += 150;
                    }
                } else if (hasUnarmedPodOnHomeSquare(board, turn)) {
                    score -= 6000;
                } else if (enemyThreatMask && (enemyThreatMask[podWord] & podBit) != 0ULL) {
                    score -= profile.moveOrderBlunderPenalty;
                } else {
                    score += 150;
                }
            }
        }
    }
    const DeclinedEnemyCaptureSummary dec = analyzeDeclinedEnemyCaptures(
        board, mode, turn, edgeless, w, h, move, profile.fixFourPlayerCoalitionEval);
    if (dec.vacatesCounterJumpLanding && !dec.entersEnemyBase) {
        score -= (profile.moveOrderBlunderPenalty / 2);
    }
    if (dec.declinedEnemyCaps > 0) {
        const int unexemptedDeclined =
            dec.declinedEnemyCaps - dec.exemptDeclinedEnemyCaps;
        if (unexemptedDeclined == 0) {
            if (dec.hasCounterJumpBlock) {
                score += 9500;
            }
            if (dec.friendlySelfCaps > 0) {
                score -= 300 * dec.friendlySelfCaps;
            }
            if (preludeOps == 0 && !dec.entersEnemyBase) {
                if (dec.hasOneStepBaseThreat) {
                    score += 6000;
                } else if (dec.hasOneJumpBaseThreat) {
                    score += 4500;
                }
            } else if (dec.entersEnemyBase && !dec.hasCounterJumpBlock) {
                score -= 3000;
            }
        } else if (dec.entersEnemyBase) {
            if (dec.totalEnemyJumpHops <= 1) {
                score -= 3000;
            } else {
                score -= 18000 * unexemptedDeclined;
                score = std::min(score, -4000 - 2000 * unexemptedDeclined);
            }
        } else {
            score -= 18000 * unexemptedDeclined;
            score = std::min(score, -4000 - 2000 * unexemptedDeclined);
        }
    }

    return score;
}

bool isTacticalMoveForSearch(const OctiBoard &board,
                             OctiGameMode mode,
                             OctiPlayer turn,
                             const OctiMove &mv,
                             bool fix4P = true)
{
    const OctiGame *game = board.getGame();
    const bool edgeless = game ? game->useEdgelessBoard() : false;
    const int w = board.getBoardWidth();
    const int h = board.getBoardHeight();
    const DeclinedEnemyCaptureSummary dec = analyzeDeclinedEnemyCaptures(
        board, mode, turn, edgeless, w, h, mv, fix4P);
    if (dec.entersEnemyBase) {
        return (dec.declinedEnemyCaps - dec.exemptDeclinedEnemyCaps) == 0 ||
               dec.totalEnemyJumpHops <= 1;
    }
    if (dec.declinedEnemyCaps > dec.exemptDeclinedEnemyCaps) {
        return false;
    }
    if (dec.exemptDeclinedEnemyCaps > 0) {
        return true;
    }
    const auto &mOps = mv.getOps();
    for (const auto &op : mOps) {
        for (const auto &hop : op.hops) {
            if (hop.capture) {
                return true;
            }
        }
    }
    return false;
}

inline std::size_t historyBucketForMoveKey(std::uint64_t moveKey) noexcept
{
    return static_cast<std::size_t>(mixPathKey64(moveKey)) & HISTORY_MASK;
}

} // namespace

struct OctiBotEngine::SearchThreadState {
    std::array<std::array<std::uint64_t, 2>, MAX_SEARCH_PLY> killers{};
    std::array<std::array<std::int32_t, HISTORY_SIZE>, 5> history{};
    BotSearchDiagnostics diag{};
    const std::atomic<long> *sharedDeadlineMs = nullptr;
    OctiPlayer rootTurn = PLAYER_UNDEF;
    int contemptCp = 0;
};

template <typename ThreadStatePtr>
std::vector<OctiMove> OctiBotEngine::orderAndCapMoves(
    OctiBoard &board,
    std::vector<OctiMove> &rawMoves,
    OctiPlayer turn,
    std::uint64_t ttBestMoveKey,
    std::size_t maxBranch,
    const BotTuningProfile &profile,
    bool includeComposites,
    ThreadStatePtr threadState,
    int ply,
    bool inQuiesce) const
{
    if (includeComposites && (!board.getGame() || board.getGame()->getMode() != GAME_MODE_OFK)) {
        appendCompositeMoves(board, rawMoves, turn, profile, ply);
    }
    std::vector<OctiMove> moves = filterDominatedMoves(board, turn, rawMoves);

    const bool fix4P = profile.fixFourPlayerCoalitionEval;
    int w = board.getBoardWidth();
    int h = board.getBoardHeight();
    OctiGameMode mode = board.getGameMode();
    bool edgeless = board.getGame() ? board.getGame()->useEdgelessBoard() : false;
    if (inQuiesce) {
        moves = filterQuiesceSubmaximalEnemyCaptures(
            board, mode, turn, edgeless, w, h, moves, fix4P);
    }

    std::vector<std::pair<int, int>> targets = targetEnemyBases(board, turn, fix4P);

    // Compute enemy threat mask for blunder penalty in move ordering
    std::uint64_t enemyThreatMask[2] = {0ULL, 0ULL};
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const OctiSquare &sq = board.squareAt(x, y);
            if (sq.hasEnemyOf(turn)) {
                for (int i = 0; i < sq.getNumPods(); ++i) {
                    const OctiPod &p = sq.getPodAt(i);
                    if (!areAlliedPlayers(mode, podTypeToPlayer(p.getType()), turn) && p.getNumProngs() > 0) {
                        JumpMobilityThreat threat = evaluatePodJumpThreat(board, x, y, p, targets);
                        enemyThreatMask[0] |= threat.capturedSqMask[0];
                        enemyThreatMask[1] |= threat.capturedSqMask[1];

                        // Mark 1-hop jump capture lanes: if landing square is empty,
                        // any pod moving into (mx, my) will be jumped over and captured!
                        for (int d = 0; d < DIR_MAX; ++d) {
                            OctiDir dir = static_cast<OctiDir>(d);
                            if (p.prongAt(dir) != NO_PRONG) {
                                int dx = dirDeltaX(dir);
                                int dy = dirDeltaY(dir);
                                int mx = edgeless ? (((x + dx) % w + w) % w) : (x + dx);
                                int my = edgeless ? (((y + dy) % h + h) % h) : (y + dy);
                                int lx = edgeless ? (((x + 2 * dx) % w + w) % w) : (x + 2 * dx);
                                int ly = edgeless ? (((y + 2 * dy) % h + h) % h) : (y + 2 * dy);
                                if (board.isValidCoord(mx, my) && board.isValidCoord(lx, ly)) {
                                    const OctiSquare &landSq = board.squareAt(lx, ly);
                                    if (landSq.isEmpty()) {
                                        int midIdx = my * 9 + mx;
                                        int midWord = (midIdx >> 6) & 1;
                                        enemyThreatMask[midWord] |= (1ULL << (midIdx & 63));
                                    }
                                }
                            }
                        }
                    }
                }
            }
        }
    }

    CoalitionPhaseContext turnPhase = analyzeCoalitionPhase(board, turn, profile);
    int baseThreatScalePct = turnPhase.baseThreatScalePct;
    OctiPlayer sampleEnemy =
        (turn == PLAYER_A || turn == PLAYER_C) ? PLAYER_B : PLAYER_A;
    int enemyBasesNeeded = analyzeCoalitionPhase(board, sampleEnemy, profile).basesNeeded;

    std::uint64_t killer0 = 0ULL;
    std::uint64_t killer1 = 0ULL;
    bool applyKillers = false;
    bool applyHistory = false;
    if constexpr (!std::is_same<ThreadStatePtr, std::nullptr_t>::value) {
        if (threadState != nullptr) {
            if (profile.useKillers && ply >= 0 && ply < MAX_SEARCH_PLY) {
                applyKillers = true;
                killer0 = threadState->killers[ply][0];
                killer1 = threadState->killers[ply][1];
            }
            if (profile.useHistory &&
                static_cast<int>(turn) >= 0 &&
                static_cast<int>(turn) < 5) {
                applyHistory = true;
            }
        }
    }

    std::vector<std::pair<int, std::size_t>> scored;
    scored.reserve(moves.size());
    for (std::size_t i = 0; i < moves.size(); ++i) {
        int s = scoreMoveHeuristic(
            board, moves[i], turn, targets, profile, enemyThreatMask,
            baseThreatScalePct, enemyBasesNeeded);
        const std::uint64_t mKey = (ttBestMoveKey != 0ULL || applyKillers || applyHistory)
            ? moves[i].structuralKey()
            : 0ULL;
        if (ttBestMoveKey != 0ULL && mKey == ttBestMoveKey) {
            s += 200000;
        } else if constexpr (!std::is_same<ThreadStatePtr, std::nullptr_t>::value) {
            if ((applyKillers || applyHistory) && mKey != 0ULL &&
                !isTacticalMoveForSearch(board, mode, turn, moves[i], fix4P)) {
                if (applyKillers && mKey == killer0) {
                    s += 12000;
                    ++threadState->diag.killerHits;
                } else if (applyKillers && mKey == killer1) {
                    s += 10500;
                    ++threadState->diag.killerHits;
                }
                if (applyHistory) {
                    std::int32_t hv = threadState->history[static_cast<int>(turn)][historyBucketForMoveKey(mKey)];
                    if (hv > 0) {
                        s += std::min(6000, static_cast<int>(hv) * 8);
                    }
                }
            }
        }
        scored.push_back({s, i});
    }

    if (this->hasCustomMoveOrdering() && board.getGame() != nullptr) {
        this->adjustMoveOrderScores(
            board, *board.getGame(), turn, ply, inQuiesce, moves, scored);
    }

    std::stable_sort(scored.begin(), scored.end(),
                     [](const auto &a, const auto &b) {
                         return a.first > b.first;
                     });

    std::size_t limit = std::min(moves.size(), maxBranch);
    std::vector<OctiMove> result;
    result.reserve(limit);
    if (moves.size() <= limit) {
        for (std::size_t i = 0; i < limit; ++i) {
            result.push_back(std::move(moves[scored[i].second]));
        }
        return result;
    }

    // Two-tier prelude diversity selection: prevent a single superprong prelude
    // from exhausting maxBranch with dozens of redundant +prong or quiet 2..4-prelude
    // continuations before other distinct captures, steps, or root moves are tried.
    using FirstPreludeKey = std::tuple<int, int, int, int, bool>;
    std::map<FirstPreludeKey, int> quietProngCountByPrelude;
    std::map<FirstPreludeKey, int> quietStepCountByPrelude;
    std::map<FirstPreludeKey, int> multiPreludeQuietCount;
    std::vector<std::size_t> deferredIndices;

    for (std::size_t i = 0; i < scored.size() && result.size() < limit; ++i) {
        std::size_t mIdx = scored[i].second;
        const OctiMove &m = moves[mIdx];
        const auto &mOps = m.getOps();
        std::size_t bonusCount = 0;
        while (bonusCount < mOps.size() && mOps[bonusCount].isSuperProngBonusMove) {
            ++bonusCount;
        }
        const std::uint64_t mKey = (ttBestMoveKey != 0ULL || applyKillers)
            ? m.structuralKey()
            : 0ULL;
        const bool isPriorityKey =
            (ttBestMoveKey != 0ULL && mKey == ttBestMoveKey) ||
            (applyKillers && mKey != 0ULL && (mKey == killer0 || mKey == killer1));
        if (bonusCount == 0 || mOps.size() <= bonusCount || isPriorityKey) {
            result.push_back(m);
            continue;
        }

        const OctiMoveOp &op0 = mOps[0];
        int end0X = op0.hops.empty() ? op0.x0 : op0.hops.back().x;
        int end0Y = op0.hops.empty() ? op0.y0 : op0.hops.back().y;
        bool op0Captures = false;
        for (const auto &h : op0.hops) {
            if (h.capture) {
                op0Captures = true;
                break;
            }
        }
        FirstPreludeKey pKey(op0.x0, op0.y0, end0X, end0Y, op0Captures);

        bool followupTactical = false;
        for (std::size_t k = 1; k < mOps.size(); ++k) {
            for (const auto &h : mOps[k].hops) {
                if (h.capture) {
                    followupTactical = true;
                    break;
                }
            }
            if (!mOps[k].hops.empty()) {
                const OctiHop &lh = mOps[k].hops.back();
                const OctiSquare &dSq = board.squareAt(lh.x, lh.y);
                if (isActiveEnemyHomeSquareFor(board, dSq.getType(), mode, turn, fix4P) &&
                    !dSq.isCapturedByTeamOf(turn)) {
                    followupTactical = true;
                }
            }
        }

        if (!followupTactical || bonusCount > 0) {
            const DeclinedEnemyCaptureSummary dec = analyzeDeclinedEnemyCaptures(
                board, mode, turn, edgeless, w, h, m, fix4P);
            if (dec.declinedEnemyCaps > dec.exemptDeclinedEnemyCaps &&
                !(dec.entersEnemyBase && dec.totalEnemyJumpHops <= 1)) {
                followupTactical = false;
            } else if (dec.exemptDeclinedEnemyCaps > 0) {
                followupTactical = true;
            }
        }

        if (followupTactical) {
            result.push_back(m);
            continue;
        }

        const OctiMoveOp &regOp = mOps.back();
        if (bonusCount >= 2) {
            if (multiPreludeQuietCount[pKey] < 2) {
                multiPreludeQuietCount[pKey]++;
                result.push_back(m);
            } else {
                deferredIndices.push_back(mIdx);
            }
        } else if (regOp.hops.empty()) {
            if (quietProngCountByPrelude[pKey] < 2) {
                quietProngCountByPrelude[pKey]++;
                result.push_back(m);
            } else {
                deferredIndices.push_back(mIdx);
            }
        } else {
            if (quietStepCountByPrelude[pKey] < 3) {
                quietStepCountByPrelude[pKey]++;
                result.push_back(m);
            } else {
                deferredIndices.push_back(mIdx);
            }
        }
    }

    for (std::size_t mIdx : deferredIndices) {
        if (result.size() >= limit) {
            break;
        }
        result.push_back(moves[mIdx]);
    }
    return result;
}

// ---------------------------------------------------------------------------
// Construction & Difficulty Levels
// ---------------------------------------------------------------------------

OctiBotEngine::OctiBotEngine(BotDifficulty difficulty, std::uint64_t rngSeed)
    : _difficulty(difficulty)
    , _profile(defaultProfileForDifficulty(difficulty))
    , _timeBudgetMs(_profile.timeBudgetMs)
    , _customTimeBudget(false)
    , _rngState(rngSeed ? rngSeed : 0x5EED2026ULL)
    , _ttSizeLog2(clampTtSizeLog2(_profile.ttSizeLog2))
    , _ttMask((std::size_t{1} << _ttSizeLog2) - 1)
    , _tt(std::size_t{1} << _ttSizeLog2)
    , _lastDiagnostics()
    , _leafEvaluator(nullptr)
{
}

OctiBotEngine::OctiBotEngine(const OctiBotEngine &other)
    : _difficulty(other._difficulty)
    , _profile(other._profile)
    , _timeBudgetMs(other._timeBudgetMs)
    , _customTimeBudget(other._customTimeBudget)
    , _rngState(other._rngState)
    , _ttSizeLog2(other._ttSizeLog2)
    , _ttMask(other._ttMask)
    , _tt(other._tt)
    , _lastSearchRootTeam(other._lastSearchRootTeam)
    , _ttClearGen(other._ttClearGen)
    , _lastDiagnostics(other._lastDiagnostics)
    , _leafEvaluator(other._leafEvaluator)
    , _stopSearch(false)
    , _liveDepthReached(other._liveDepthReached.load(std::memory_order_relaxed))
    , _liveNodesVisited(other._liveNodesVisited.load(std::memory_order_relaxed))
    , _liveBestScore(other._liveBestScore.load(std::memory_order_relaxed))
{
}

OctiBotEngine &OctiBotEngine::operator=(const OctiBotEngine &other)
{
    if (this != &other) {
        _difficulty = other._difficulty;
        _profile = other._profile;
        _timeBudgetMs = other._timeBudgetMs;
        _customTimeBudget = other._customTimeBudget;
        _rngState = other._rngState;
        _ttSizeLog2 = other._ttSizeLog2;
        _ttMask = other._ttMask;
        _tt = other._tt;
        _lastSearchRootTeam = other._lastSearchRootTeam;
        _ttClearGen = other._ttClearGen;
        _lastDiagnostics = other._lastDiagnostics;
        _leafEvaluator = other._leafEvaluator;
        _stopSearch.store(false, std::memory_order_relaxed);
        _liveDepthReached.store(other._liveDepthReached.load(std::memory_order_relaxed), std::memory_order_relaxed);
        _liveNodesVisited.store(other._liveNodesVisited.load(std::memory_order_relaxed), std::memory_order_relaxed);
        _liveBestScore.store(other._liveBestScore.load(std::memory_order_relaxed), std::memory_order_relaxed);
    }
    return *this;
}

OctiBotEngine::~OctiBotEngine() = default;

void OctiBotEngine::resetSearchState(std::uint64_t rngSeed)
{
    _rngState = rngSeed ? rngSeed : 0x5EED2026ULL;
    _ttSizeLog2 = clampTtSizeLog2(_profile.ttSizeLog2);
    _ttMask = (std::size_t{1} << _ttSizeLog2) - 1;
    _tt.assign(std::size_t{1} << _ttSizeLog2, TranspositionEntry{});
    _lastSearchRootTeam = -1;
    ++_ttClearGen;
    _lastDiagnostics = BotSearchDiagnostics();
    _stopSearch.store(false, std::memory_order_relaxed);
    _liveDepthReached.store(0, std::memory_order_relaxed);
    _liveNodesVisited.store(0, std::memory_order_relaxed);
    _liveBestScore.store(0, std::memory_order_relaxed);
}

bool OctiBotEngine::isEnemyHomeSquareFor(OctiSquareType sqType,
                                         OctiGameMode mode,
                                         OctiPlayer p)
{
    return octi::isEnemyHomeSquareFor(sqType, mode, p);
}

bool OctiBotEngine::isAlliedHomeSquareFor(OctiSquareType sqType,
                                          OctiGameMode mode,
                                          OctiPlayer p)
{
    return octi::isAlliedHomeSquareFor(sqType, mode, p);
}

bool OctiBotEngine::squareHasAllyOf(const OctiSquare &sq,
                                    OctiGameMode mode,
                                    OctiPlayer player)
{
    return octi::squareHasAllyOf(sq, mode, player);
}

int OctiBotEngine::torusDist(int a, int b, int dim, bool edgeless)
{
    return octi::torusDist(a, b, dim, edgeless);
}

int OctiBotEngine::chebyshevDist(int x1, int y1, int x2, int y2,
                                 int w, int h, bool edgeless)
{
    return octi::chebyshevDist(x1, y1, x2, y2, w, h, edgeless);
}

int OctiBotEngine::minChebyshevToTargets(
    int x, int y,
    const std::vector<std::pair<int, int>> &targets,
    int w, int h, bool edgeless)
{
    return octi::minChebyshevToTargets(x, y, targets, w, h, edgeless);
}

std::vector<std::pair<int, int>> OctiBotEngine::targetEnemyBases(
    const OctiBoard &board, OctiPlayer p, bool fixFourPlayerCoalitionEval)
{
    return octi::targetEnemyBases(board, p, fixFourPlayerCoalitionEval);
}

bool OctiBotEngine::isDistOneBaseThreatProngTarget(const OctiBoard &board,
                                                   OctiGameMode mode,
                                                   OctiPlayer turn,
                                                   bool edgeless,
                                                   int w,
                                                   int h,
                                                   int x0,
                                                   int y0,
                                                   OctiDir dir,
                                                   bool fixFourPlayerCoalitionEval)
{
    return octi::isDistOneBaseThreatProngTarget(
        board, mode, turn, edgeless, w, h, x0, y0, dir, fixFourPlayerCoalitionEval);
}

bool OctiBotEngine::isTacticalMoveForSearch(const OctiBoard &board,
                                            OctiGameMode mode,
                                            OctiPlayer turn,
                                            const OctiMove &mv,
                                            bool fixFourPlayerCoalitionEval)
{
    return octi::isTacticalMoveForSearch(
        board, mode, turn, mv, fixFourPlayerCoalitionEval);
}

OctiBotEngine::CoalitionPhaseContext OctiBotEngine::analyzeCoalitionPhase(
    const OctiBoard &board,
    OctiPlayer side,
    const BotTuningProfile &profile)
{
    auto raw = octi::analyzeCoalitionPhase(board, side, profile);
    CoalitionPhaseContext ctx;
    ctx.basesNeeded = raw.basesNeeded;
    ctx.availPods = raw.availPods;
    ctx.capturedPods = raw.capturedPods;
    ctx.feasible = raw.feasible;
    ctx.baseThreatScalePct = raw.baseThreatScalePct;
    return ctx;
}

void OctiBotEngine::generateSearchMoves(const OctiGame &game,
                                        OctiPlayer turn,
                                        int ply,
                                        std::vector<OctiMove> &outMoves) const
{
    (void)turn;
    (void)ply;
    game.generateLegalMoves(outMoves);
}

void OctiBotEngine::appendExtraQuiesceMoves(
    const OctiBoard &board,
    const OctiGame &game,
    OctiGameMode mode,
    OctiPlayer turn,
    int qDepth,
    std::vector<OctiMove> &tacticalMoves) const
{
    if (!_profile.qsearchIncludeBaseThreatProngs || qDepth != 0 ||
        game.getFreeProngs(turn) <= 0) {
        return;
    }
    int w = board.getBoardWidth();
    int h = board.getBoardHeight();
    bool edgeless = game.useEdgelessBoard();
    OctiPodType turnPodType = playerToPodType(turn);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const OctiSquare &sq = board.squareAt(x, y);
            if (sq.getNumPods() == 0) {
                continue;
            }
            std::uint32_t seenConfigs[7];
            int numSeen = 0;
            for (int i = 0; i < sq.getNumPods(); ++i) {
                const OctiPod &pod = sq.getPodAt(i);
                if (pod.getType() != turnPodType) {
                    continue;
                }
                std::uint32_t cfg = pod.rawConfig() & 0xFFFFu;
                bool dup = false;
                for (int s = 0; s < numSeen; ++s) {
                    if (seenConfigs[s] == cfg) {
                        dup = true;
                        break;
                    }
                }
                if (dup) {
                    continue;
                }
                if (numSeen < 7) {
                    seenConfigs[numSeen++] = cfg;
                }
                for (int d = 0; d < DIR_MAX; ++d) {
                    OctiDir dir = static_cast<OctiDir>(d);
                    if (pod.prongAt(dir) != NO_PRONG) {
                        continue;
                    }
                    if (!isDistOneBaseThreatProngTarget(
                            board, mode, turn, edgeless, w, h, x, y, dir,
                            _profile.fixFourPlayerCoalitionEval)) {
                        continue;
                    }
                    OctiMoveOp op;
                    op.x0 = x;
                    op.y0 = y;
                    op.pod = pod;
                    op.addProngDir = dir;
                    op.superProng = false;
                    tacticalMoves.push_back(
                        OctiMove::fromValidatedSingleOp(std::move(op)));
                }
            }
        }
    }
}

void OctiBotEngine::adjustMoveOrderScores(
    const OctiBoard &board,
    const OctiGame &game,
    OctiPlayer turn,
    int ply,
    bool inQuiesce,
    const std::vector<OctiMove> &moves,
    std::vector<std::pair<int, std::size_t>> &scored) const
{
    (void)board;
    (void)game;
    (void)turn;
    (void)ply;
    (void)inQuiesce;
    (void)moves;
    (void)scored;
}

void OctiBotEngine::adjustEvalBreakdown(const OctiBoard &board,
                                        OctiPlayer perspective,
                                        const EvalPhaseSummary &summary,
                                        OctiEvalBreakdown &bd) const
{
    (void)board;
    (void)perspective;
    (void)summary;
    (void)bd;
}

int OctiBotEngine::adjustLmrReduction(const OctiBoard &board,
                                      OctiGameMode mode,
                                      OctiPlayer turn,
                                      int depth,
                                      int ply,
                                      std::size_t mvIdx,
                                      const OctiMove &mv,
                                      bool mvIsTactical,
                                      bool mvIsKiller,
                                      int defaultReduction) const
{
    (void)board;
    (void)mode;
    (void)turn;
    (void)depth;
    (void)ply;
    (void)mvIdx;
    (void)mv;
    (void)mvIsTactical;
    (void)mvIsKiller;
    return defaultReduction;
}

int OctiBotEngine::effectiveMaxSearchThreads(int requestedThreads,
                                             unsigned int hwConcurrency) const
{
    return std::min(requestedThreads,
                    std::max(1, static_cast<int>(hwConcurrency > 0 ? hwConcurrency : 2)));
}

std::unique_ptr<OctiBotEngine::SearchThreadAffinityScope>
OctiBotEngine::enterSearchThreadAffinity(int threadIdx,
                                         int totalThreads) const
{
    (void)threadIdx;
    (void)totalThreads;
    return nullptr;
}

void OctiBotEngine::ensureTranspositionTableSize()
{
    int clampedLog2 = clampTtSizeLog2(_profile.ttSizeLog2);
    std::size_t desiredSize = (std::size_t{1} << clampedLog2);
    if (_tt.size() != desiredSize || _ttSizeLog2 != clampedLog2) {
        _tt.assign(desiredSize, TranspositionEntry{});
        _ttSizeLog2 = clampedLog2;
        _ttMask = desiredSize - 1;
        _lastSearchRootTeam = -1;
        ++_ttClearGen;
    }
}

void OctiBotEngine::clearTranspositionTable()
{
    ensureTranspositionTableSize();
    if (!_tt.empty()) {
        _tt.assign(_tt.size(), TranspositionEntry{});
    }
    _lastSearchRootTeam = -1;
    ++_ttClearGen;
}

std::size_t OctiBotEngine::transpositionTablePopulatedCount() const noexcept
{
    std::size_t count = 0;
    for (const auto &e : _tt) {
        if (e.key != 0ULL) {
            ++count;
        }
    }
    return count;
}

std::uint64_t OctiBotEngine::lookupTranspositionBestMoveKey(const OctiBoard &board) const
{
    if (_tt.empty()) {
        return 0ULL;
    }
    std::uint64_t hashKey = computePositionHash(board);
    const OctiGame *g = board.getGame();
    if (g) {
        const int npp = g->getNoProgressPlies();
        const int drawLimit = g->getNoProgressDrawLimit();
        if (drawLimit > 0 && npp >= std::max(1, drawLimit / 2)) {
            hashKey ^= static_cast<std::uint64_t>(npp) *
                       0x9E3779B97F4A7C15ULL;
        }
        const int maxPlies = g->getMaxPliesPerGame();
        if (maxPlies > 0) {
            const int curPly = g->getTotalPlies();
            if (curPly + 20 >= maxPlies) {
                hashKey ^= static_cast<std::uint64_t>(curPly) *
                           0xBF58476D1CE4E5B9ULL;
            }
        }
    }
    std::size_t ttIdx = hashKey & _ttMask;
    std::unique_lock<std::mutex> lock(
        g_ttMutexes[ttIdx & (TT_MUTEX_COUNT - 1)].mtx, std::defer_lock);
    if (_profile.lazySmpThreads > 1) {
        lock.lock();
    }
    const TranspositionEntry &ttEntry = _tt[ttIdx];
    if (ttEntry.key == hashKey && ttEntry.depth > -128) {
        return ttEntry.bestMoveKey;
    }
    return 0ULL;
}

void OctiBotEngine::setDifficulty(BotDifficulty d)
{
    const int oldContempt = _profile.contemptCp;
    _difficulty = d;
    int oldBudget = _timeBudgetMs;
    bool wasCustom = _customTimeBudget;
    _profile = defaultProfileForDifficulty(d);
    if (wasCustom) {
        _timeBudgetMs = oldBudget;
        _profile.timeBudgetMs = oldBudget;
        _customTimeBudget = true;
    } else {
        _timeBudgetMs = _profile.timeBudgetMs;
    }
    ensureTranspositionTableSize();
    if (_profile.contemptCp != oldContempt) {
        clearTranspositionTable();
    }
}

BotDifficulty OctiBotEngine::difficulty() const
{
    return _difficulty;
}

void OctiBotEngine::setTuningProfile(const BotTuningProfile &profile)
{
    const int oldContempt = _profile.contemptCp;
    _profile = profile;
    _profile.contemptCp = std::clamp(_profile.contemptCp, -500, 500);
    _timeBudgetMs = _profile.timeBudgetMs;
    ensureTranspositionTableSize();
    if (_profile.contemptCp != oldContempt) {
        clearTranspositionTable();
    }
}

const BotTuningProfile &OctiBotEngine::tuningProfile() const
{
    return _profile;
}

void OctiBotEngine::setLeafEvaluator(const OctiLeafEvaluator *evaluator)
{
    _leafEvaluator = evaluator;
}

const OctiLeafEvaluator *OctiBotEngine::leafEvaluator() const
{
    return _leafEvaluator;
}

BotTuningProfile OctiBotEngine::defaultProfileForDifficulty(BotDifficulty difficulty)
{
    BotTuningProfile p;
    switch (difficulty) {
    case BotDifficulty::CASUAL:
        p.timeBudgetMs = 5000;
        p.maxSearchDepth = 3;
        p.useOpeningBook = false;
        p.maxQuiesceDepth = 0;
        p.quiesceBranchCap = 0;
        p.rootBranchCap = 24;
        p.treeBranchCap = 16;
        p.lazySmpThreads = 1;
        p.compositeMoveMaxPly = -1;
        p.rootScoreJitter = 160;
        p.bookSelectionWindow = 160;
        p.closestPodDistWeight = 280;
        p.secondClosestPodDistWeight = 0;
        p.oneStepBaseThreatBonus = 7500;
        p.oneJumpBaseThreatBonus = 10000;
        p.twoPlyBaseThreatWeight = 0;
        p.firstArmedPodBonus = 500;
        p.secondArmedPodBonus = 400;
        p.thirdArmedPodBonus = 200;
        p.singlePodMonopolyPenalty = 300;
        p.leapfrogBatteryWeight = 200;
        p.leapfrogForwardBonus = 150;
        p.jumpReachableSquareWeight = 60;
        p.jumpReachStepWeight = 150;
        p.hangingPodBasePenalty = 1200;
        p.hangingProngWeight = 180;
        p.ofkProngSeizureWeight = 320;
        p.opponentTurnHangingPct = 100;
        p.soleArmedPodDangerPenalty = 1000;
        p.moveOrderBlunderPenalty = 2000;
        break;
    case BotDifficulty::TACTICAL:
        p.timeBudgetMs = 10000;
        p.maxSearchDepth = 64;
        p.maxQuiesceDepth = 2;
        p.quiesceBranchCap = 6;
        p.rootBranchCap = 40;
        p.treeBranchCap = 24;
        p.lazySmpThreads = 2;
        p.compositeMoveMaxPly = 1;
        p.rootScoreJitter = 20;
        p.bookSelectionWindow = 25;
        p.closestPodDistWeight = 320;
        p.secondClosestPodDistWeight = 150;
        p.oneStepBaseThreatBonus = 8500;
        p.oneJumpBaseThreatBonus = 12000;
        p.twoPlyBaseThreatWeight = 2400;
        p.firstArmedPodBonus = 600;
        p.secondArmedPodBonus = 1100;
        p.thirdArmedPodBonus = 600;
        p.singlePodMonopolyPenalty = 1000;
        p.leapfrogBatteryWeight = 550;
        p.leapfrogForwardBonus = 400;
        p.jumpReachableSquareWeight = 130;
        p.jumpReachStepWeight = 450;
        p.hangingPodBasePenalty = 1400;
        p.hangingProngWeight = 220;
        p.ofkProngSeizureWeight = 450;
        p.opponentTurnHangingPct = 125;
        p.soleArmedPodDangerPenalty = 3500;
        p.moveOrderBlunderPenalty = 7000;
        break;
    case BotDifficulty::EXPERT:
        p.timeBudgetMs = 40000;
        p.maxSearchDepth = 64;
        p.maxQuiesceDepth = 5;
        p.quiesceBranchCap = 12;
        p.rootBranchCap = 64;
        p.treeBranchCap = 36;
        p.lazySmpThreads = 4;
        p.compositeMoveMaxPly = 2;
        p.rootScoreJitter = 0;
        p.bookSelectionWindow = 25;
        p.closestPodDistWeight = 350;
        p.secondClosestPodDistWeight = 220;
        p.oneStepBaseThreatBonus = 9500;
        p.oneJumpBaseThreatBonus = 14000;
        p.twoPlyBaseThreatWeight = 4200;
        p.firstArmedPodBonus = 700;
        p.secondArmedPodBonus = 1500;
        p.thirdArmedPodBonus = 900;
        p.singlePodMonopolyPenalty = 1400;
        p.leapfrogBatteryWeight = 800;
        p.leapfrogForwardBonus = 600;
        p.jumpReachableSquareWeight = 180;
        p.jumpReachStepWeight = 650;
        p.hangingPodBasePenalty = 1600;
        p.hangingProngWeight = 260;
        p.ofkProngSeizureWeight = 550;
        p.opponentTurnHangingPct = 140;
        p.soleArmedPodDangerPenalty = 6000;
        p.moveOrderBlunderPenalty = 11000;
        break;
    case BotDifficulty::GRANDMASTER:
        p.timeBudgetMs = 60000;
        p.maxSearchDepth = 64;
        p.maxQuiesceDepth = 6;
        p.quiesceBranchCap = 14;
        p.rootBranchCap = 72;
        p.treeBranchCap = 40;
        p.lazySmpThreads = 4;
        p.compositeMoveMaxPly = 3;
        p.rootScoreJitter = 0;
        p.bookSelectionWindow = 25;
        p.closestPodDistWeight = 350;
        p.secondClosestPodDistWeight = 220;
        p.oneStepBaseThreatBonus = 9500;
        p.oneJumpBaseThreatBonus = 14000;
        p.twoPlyBaseThreatWeight = 4200;
        p.firstArmedPodBonus = 700;
        p.secondArmedPodBonus = 1500;
        p.thirdArmedPodBonus = 900;
        p.singlePodMonopolyPenalty = 1400;
        p.leapfrogBatteryWeight = 800;
        p.leapfrogForwardBonus = 600;
        p.jumpReachableSquareWeight = 180;
        p.jumpReachStepWeight = 650;
        p.hangingPodBasePenalty = 1600;
        p.hangingProngWeight = 260;
        p.ofkProngSeizureWeight = 550;
        p.opponentTurnHangingPct = 140;
        p.soleArmedPodDangerPenalty = 6000;
        p.moveOrderBlunderPenalty = 11000;
        break;
    case BotDifficulty::MASTER:
    default:
        p.timeBudgetMs = 20000;
        p.maxSearchDepth = 64;
        p.maxQuiesceDepth = 4;
        p.quiesceBranchCap = 10;
        p.rootBranchCap = 56;
        p.treeBranchCap = 32;
        p.lazySmpThreads = 4;
        p.compositeMoveMaxPly = 2;
        p.rootScoreJitter = 0;
        p.bookSelectionWindow = 25;
        p.closestPodDistWeight = 350;
        p.secondClosestPodDistWeight = 220;
        p.oneStepBaseThreatBonus = 9500;
        p.oneJumpBaseThreatBonus = 14000;
        p.twoPlyBaseThreatWeight = 4200;
        p.firstArmedPodBonus = 700;
        p.secondArmedPodBonus = 1500;
        p.thirdArmedPodBonus = 900;
        p.singlePodMonopolyPenalty = 1400;
        p.leapfrogBatteryWeight = 800;
        p.leapfrogForwardBonus = 600;
        p.jumpReachableSquareWeight = 180;
        p.jumpReachStepWeight = 650;
        p.hangingPodBasePenalty = 1600;
        p.hangingProngWeight = 260;
        p.ofkProngSeizureWeight = 550;
        p.opponentTurnHangingPct = 140;
        p.soleArmedPodDangerPenalty = 6000;
        p.moveOrderBlunderPenalty = 11000;
        break;
    }
    return p;
}

void OctiBotEngine::setTimeBudgetMs(int maxTimeMs)
{
    _timeBudgetMs = std::max(10, maxTimeMs);
    _profile.timeBudgetMs = _timeBudgetMs;
    _customTimeBudget = true;
}

int OctiBotEngine::timeBudgetMs() const
{
    return _timeBudgetMs;
}

int OctiBotEngine::liveDepthReached() const
{
    return _liveDepthReached.load(std::memory_order_relaxed);
}

std::uint64_t OctiBotEngine::liveNodesVisited() const
{
    return _liveNodesVisited.load(std::memory_order_relaxed);
}

int OctiBotEngine::liveBestScore() const
{
    return _liveBestScore.load(std::memory_order_relaxed);
}

int OctiBotEngine::defaultBudgetForDifficulty(BotDifficulty d)
{
    return defaultProfileForDifficulty(d).timeBudgetMs;
}

int OctiBotEngine::maxDepthForDifficulty(BotDifficulty d)
{
    return defaultProfileForDifficulty(d).maxSearchDepth;
}

int OctiBotEngine::rootCapForDifficulty(BotDifficulty d)
{
    return defaultProfileForDifficulty(d).rootBranchCap;
}

int OctiBotEngine::branchCapForDifficulty(BotDifficulty d)
{
    return defaultProfileForDifficulty(d).treeBranchCap;
}

std::uint64_t OctiBotEngine::nextRandom()
{
    std::uint64_t x = _rngState;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    _rngState = x;
    return x;
}

// ---------------------------------------------------------------------------
// Fast Deterministic 64-bit Zobrist Hashing (Zero Heap Allocations)
// ---------------------------------------------------------------------------

namespace {

OctiDir mirrorDirHorizontal(OctiDir d)
{
    switch (d) {
    case DIR_N:  return DIR_N;
    case DIR_NE: return DIR_NW;
    case DIR_E:  return DIR_W;
    case DIR_SE: return DIR_SW;
    case DIR_S:  return DIR_S;
    case DIR_SW: return DIR_SE;
    case DIR_W:  return DIR_E;
    case DIR_NW: return DIR_NE;
    default:     return DIR_UNDEF;
    }
}

std::uint64_t computePositionHashInternal(const OctiBoard &board,
                                          bool mirrorHorizontal,
                                          bool exclude4PBases = false)
{
    std::uint64_t h = 0;
    const OctiGame *game = board.getGame();
    if (!game) {
        return h;
    }

    int w = board.getBoardWidth();
    int hgt = board.getBoardHeight();
    OctiGameMode mode = board.getGameMode();
    h ^= g_zobrist.mode[static_cast<int>(mode) % 4];
    h ^= g_zobrist.turn[static_cast<int>(game->getTurn()) % 5];
    if (!exclude4PBases || mode != GAME_MODE_4) {
        int btw = std::min(4, std::max(0, game->getBasesToWin()));
        h ^= g_zobrist.basesToWin[btw];
    }
    h ^= g_zobrist.edgeless[game->useEdgelessBoard() ? 1 : 0];
    h ^= g_zobrist.superProngs[game->useSuperProngs() ? 1 : 0];

    for (int y = 0; y < hgt; ++y) {
        for (int x = 0; x < w; ++x) {
            int effX = mirrorHorizontal ? ((w - 1) - x) : x;
            int sqIdx = y * 9 + effX;
            if (sqIdx < 0 || sqIdx >= 81) {
                continue;
            }
            const OctiSquare &sq = board.squareAt(x, y);
            if (sq.isCaptured()) {
                for (int pl = 1; pl <= 4; ++pl) {
                    if (sq.isCapturedBy(static_cast<OctiPlayer>(pl))) {
                        h ^= g_zobrist.baseCaptured[sqIdx][pl];
                        break;
                    }
                }
            }
            int numPods = std::min(7, sq.getNumPods());
            for (int p = 0; p < numPods; ++p) {
                const OctiPod &pod = sq.getPodAt(p);
                int pType = static_cast<int>(pod.getType()) - 1;
                if (pType >= 0 && pType < 4) {
                    h ^= g_zobrist.piece[sqIdx][p][pType];
                }
                for (int d = 0; d < 8; ++d) {
                    OctiDir srcDir = static_cast<OctiDir>(d);
                    OctiDir effDir = mirrorHorizontal
                        ? mirrorDirHorizontal(srcDir)
                        : srcDir;
                    OctiProngType pt = pod.prongAt(srcDir);
                    int ptIdx = static_cast<int>(pt);
                    int dIdx = static_cast<int>(effDir);
                    if (ptIdx >= 0 && ptIdx < 3 && dIdx >= 0 && dIdx < 8) {
                        h ^= g_zobrist.prong[sqIdx][p][dIdx][ptIdx];
                    }
                }
            }
        }
    }

    int numPlayers = (mode == GAME_MODE_4) ? 4 : 2;
    for (int pl = 1; pl <= numPlayers; ++pl) {
        OctiPlayer p = static_cast<OctiPlayer>(pl);
        int fp = std::min(7, std::max(0, game->getFreePods(p)));
        int cp = std::min(7, std::max(0, game->getCapturedPods(p)));
        int fpr = std::min(50, std::max(0, game->getFreeProngs(p)));
        int fspr = std::min(8, std::max(0, game->getFreeSuperProngs(p)));
        h ^= g_zobrist.freePods[pl][fp];
        h ^= g_zobrist.capturedPods[pl][cp];
        h ^= g_zobrist.freeProngs[pl][fpr];
        h ^= g_zobrist.freeSuperProngs[pl][fspr];
    }

    return h;
}

} // namespace

std::uint64_t OctiBotEngine::computePositionHashStatic(const OctiBoard &board)
{
    return computePositionHashInternal(board, false);
}

std::uint64_t OctiBotEngine::toggleTurnHashStatic(std::uint64_t hash,
                                                  OctiPlayer fromTurn,
                                                  OctiPlayer toTurn) noexcept
{
    int fIdx = static_cast<int>(fromTurn) % 5;
    int tIdx = static_cast<int>(toTurn) % 5;
    if (fIdx < 0) fIdx = 0;
    if (tIdx < 0) tIdx = 0;
    return hash ^ g_zobrist.turn[fIdx] ^ g_zobrist.turn[tIdx];
}

std::uint64_t OctiBotEngine::computePositionHash(const OctiBoard &board) const
{
    return computePositionHashStatic(board);
}

std::uint64_t OctiBotEngine::computeCanonicalOpeningHash(const OctiBoard &board,
                                                         bool *outMirrored)
{
    std::uint64_t hDirect = computePositionHashInternal(board, false, true);
    if (board.getGameMode() == GAME_MODE_4) {
        if (outMirrored) {
            *outMirrored = false;
        }
        return hDirect;
    }

    std::uint64_t hMirror = computePositionHashInternal(board, true, true);
    if (hMirror < hDirect) {
        if (outMirrored) {
            *outMirrored = true;
        }
        return hMirror;
    }
    if (outMirrored) {
        *outMirrored = false;
    }
    return hDirect;
}

std::string OctiBotEngine::mirrorMoveNotation(const std::string &moveNotation,
                                              int boardWidth)
{
    if (boardWidth < 1 || boardWidth > 9) {
        return "";
    }
    try {
        OctiMove parsed(moveNotation);
        if (parsed.isEmpty()) {
            return "";
        }
        std::vector<OctiMoveOp> mirroredOps = parsed.getOps();
        for (auto &op : mirroredOps) {
            int mx0 = (boardWidth - 1) - op.x0;
            if (mx0 < 0 || mx0 >= boardWidth) {
                return "";
            }
            op.x0 = mx0;

            OctiPod mirroredPod(op.pod.getType());
            for (int d = 0; d < 8; ++d) {
                OctiDir dir = static_cast<OctiDir>(d);
                OctiProngType pt = op.pod.prongAt(dir);
                if (pt != NO_PRONG) {
                    mirroredPod.addProng(mirrorDirHorizontal(dir),
                                         pt == SUPER_PRONG);
                }
            }
            op.pod = mirroredPod;

            if (op.addProngDir != DIR_UNDEF) {
                op.addProngDir = mirrorDirHorizontal(op.addProngDir);
            }
            for (auto &h : op.hops) {
                int mhx = (boardWidth - 1) - h.x;
                if (mhx < 0 || mhx >= boardWidth) {
                    return "";
                }
                h.x = mhx;
            }
        }
        OctiMove mirroredMove(mirroredOps);
        return mirroredMove.asString();
    } catch (...) {
        return "";
    }
}

bool OctiBotEngine::probeOpeningBookTable(const OctiBoard &board,
                                          const OpeningBookEntry *entries,
                                          std::size_t entryCount,
                                          const BotTuningProfile &profile,
                                          std::uint64_t &rngState,
                                          std::string &outMove,
                                          int *outScore,
                                          int *outDepth)
{
    outMove.clear();
    if (!profile.useOpeningBook || !entries || entryCount == 0) {
        return false;
    }

    const OctiGame *srcGame = board.getGame();
    if (!srcGame || !srcGame->isGameStarted() || srcGame->isGameOver() ||
        srcGame->getTurn() == PLAYER_UNDEF) {
        return false;
    }
    const int bookNpp = srcGame->getNoProgressPlies();
    const int bookDrawLimit = srcGame->getNoProgressDrawLimit();
    const int bookMaxPlies = srcGame->getMaxPliesPerGame();
    if ((bookDrawLimit > 0 &&
         bookNpp >= std::min(16, std::max(1, bookDrawLimit / 2))) ||
        (bookMaxPlies > 0 &&
         srcGame->getTotalPlies() + 20 >= bookMaxPlies)) {
        return false;
    }

    bool mirrored = false;
    std::uint64_t key = computeCanonicalOpeningHash(board, &mirrored);

    std::size_t lo = 0;
    std::size_t hi = entryCount;
    const OpeningBookEntry *found = nullptr;
    while (lo < hi) {
        std::size_t mid = lo + (hi - lo) / 2;
        if (entries[mid].canonicalKey < key) {
            lo = mid + 1;
        } else if (entries[mid].canonicalKey > key) {
            hi = mid;
        } else {
            found = &entries[mid];
            break;
        }
    }

    if (!found || found->numCandidates == 0) {
        return false;
    }

    std::vector<OctiMove> legalMoves = srcGame->generateLegalMoves();
    if (legalMoves.empty()) {
        return false;
    }

    int w = board.getBoardWidth();
    int maxCands = std::min<int>(3, found->numCandidates);

    struct ValidCand {
        std::string moveStr;
        int score;
    };
    std::vector<ValidCand> validCands;
    validCands.reserve(static_cast<std::size_t>(maxCands));

    for (int i = 0; i < maxCands; ++i) {
        const char *rawMove = found->candidates[i].move;
        if (!rawMove || rawMove[0] == '\0') {
            continue;
        }
        std::string candMoveStr = mirrored
            ? mirrorMoveNotation(rawMove, w)
            : std::string(rawMove);
        if (candMoveStr.empty()) {
            continue;
        }
        try {
            OctiMove parsed(candMoveStr);
            std::string canonicalStr = parsed.asString();
            bool isLegal = false;
            for (const auto &lm : legalMoves) {
                if (lm == parsed || lm.asString() == canonicalStr) {
                    isLegal = true;
                    candMoveStr = lm.asString();
                    break;
                }
            }
            if (!isLegal && parsed.getOps().size() > 1 &&
                board.getGameMode() != GAME_MODE_OFK) {
                try {
                    OctiBoard testBoard;
                    testBoard.suppressBoardUpdateNotification(true);
                    testBoard.fromPositionString(board.toPositionString());
                    if (testBoard.getGame()) {
                        OctiGame *testGame = testBoard.getGame();
                        testGame->setNoProgressPlies(srcGame->getNoProgressPlies());
                        testGame->setNoProgressDrawLimit(srcGame->getNoProgressDrawLimit());
                        testGame->setMaxPliesPerGame(srcGame->getMaxPliesPerGame());
                        testGame->setBasePlyCount(srcGame->getTotalPlies());
                        testGame->setSearchMode(true);
                        testGame->move(parsed);
                        isLegal = true;
                        candMoveStr = canonicalStr;
                    }
                } catch (...) {
                    isLegal = false;
                }
            }
            if (isLegal) {
                validCands.push_back(
                    {candMoveStr, static_cast<int>(found->candidates[i].score)});
            }
        } catch (...) {
            continue;
        }
    }

    if (validCands.empty()) {
        return false;
    }

    int bestScore = validCands[0].score;
    int window = (profile.bookSelectionWindow > 0) ? profile.bookSelectionWindow : 0;
    std::size_t eligibleCount = 1;
    if (window > 0) {
        for (std::size_t i = 1; i < validCands.size(); ++i) {
            if (validCands[i].score >= bestScore - window) {
                ++eligibleCount;
            }
        }
    }

    std::size_t chosenIdx = 0;
    if (eligibleCount > 1 && window > 0) {
        std::uint64_t x = rngState ? rngState : 0x5EED2026ULL;
        x ^= x << 13;
        x ^= x >> 7;
        x ^= x << 17;
        rngState = x;
        chosenIdx = static_cast<std::size_t>(x % eligibleCount);
    }

    outMove = validCands[chosenIdx].moveStr;
    if (outScore) {
        *outScore = validCands[chosenIdx].score;
    }
    if (outDepth) {
        *outDepth = static_cast<int>(found->depth);
    }
    return true;
}

bool OctiBotEngine::probeOpeningBook(const OctiBoard &board,
                                     std::string &outMove,
                                     int *outScore,
                                     int *outDepth)
{
    return probeOpeningBookTable(board,
                                 g_openingBookEntries,
                                 g_openingBookEntryCount,
                                 _profile,
                                 _rngState,
                                 outMove,
                                 outScore,
                                 outDepth);
}

// ---------------------------------------------------------------------------
// Hybrid 2001 + 2026 Evaluation Function
// ---------------------------------------------------------------------------

OctiEvalBreakdown OctiBotEngine::evaluatePositionBreakdown(
    const OctiBoard &board,
    OctiPlayer perspective,
    const BotTuningProfile *profile)
{
    if (profile) {
        return evaluatePositionBreakdown(board, perspective, *profile);
    }
    return evaluatePositionBreakdown(
        board, perspective, defaultProfileForDifficulty(BotDifficulty::MASTER));
}

OctiEvalBreakdown OctiBotEngine::evaluatePositionBreakdown(
    const OctiGame &game,
    OctiPlayer perspective,
    const BotTuningProfile &profile)
{
    const OctiBoard *board = game.getBoard();
    if (!board) {
        return OctiEvalBreakdown();
    }
    return evaluatePositionBreakdown(*board, perspective, profile);
}

OctiEvalBreakdown OctiBotEngine::evaluatePositionBreakdown(
    const OctiGame &game,
    OctiPlayer perspective,
    const BotTuningProfile *profile)
{
    const OctiBoard *board = game.getBoard();
    if (!board) {
        return OctiEvalBreakdown();
    }
    return evaluatePositionBreakdown(*board, perspective, profile);
}

int OctiBotEngine::evaluatePosition(const OctiBoard &board,
                                    OctiPlayer perspective)
{
    return evaluatePosition(board, perspective, defaultProfileForDifficulty(BotDifficulty::MASTER));
}

int OctiBotEngine::evaluatePosition(const OctiGame &game,
                                    OctiPlayer perspective,
                                    const BotTuningProfile &profile)
{
    const OctiBoard *board = game.getBoard();
    if (!board) {
        return 0;
    }
    return evaluatePosition(*board, perspective, profile);
}

int OctiBotEngine::evaluatePosition(const OctiGame &game,
                                    OctiPlayer perspective)
{
    const OctiBoard *board = game.getBoard();
    if (!board) {
        return 0;
    }
    return evaluatePosition(*board, perspective);
}

int OctiBotEngine::evaluatePosition(const OctiBoard &board,
                                    OctiPlayer perspective,
                                    const BotTuningProfile &profile)
{
    return evaluatePositionBreakdown(board, perspective, profile).totalScore;
}

OctiEvalBreakdown OctiBotEngine::evaluateBoardBreakdown(
    const OctiBoard &board,
    OctiPlayer perspective) const
{
    return evaluatePositionBreakdownImpl(board, perspective, _profile, this);
}

OctiEvalBreakdown OctiBotEngine::evaluateBoardBreakdown(
    const OctiBoard &board,
    OctiPlayer perspective,
    const BotTuningProfile &profile) const
{
    return evaluatePositionBreakdownImpl(board, perspective, profile, this);
}

OctiEvalBreakdown OctiBotEngine::evaluateBoardBreakdown(
    const OctiGame &game,
    OctiPlayer perspective) const
{
    const OctiBoard *board = game.getBoard();
    if (!board) {
        return OctiEvalBreakdown();
    }
    return evaluatePositionBreakdownImpl(*board, perspective, _profile, this);
}

OctiEvalBreakdown OctiBotEngine::evaluateBoardBreakdown(
    const OctiGame &game,
    OctiPlayer perspective,
    const BotTuningProfile &profile) const
{
    const OctiBoard *board = game.getBoard();
    if (!board) {
        return OctiEvalBreakdown();
    }
    return evaluatePositionBreakdownImpl(*board, perspective, profile, this);
}

int OctiBotEngine::evaluateBoard(const OctiBoard &board,
                                 OctiPlayer perspective) const
{
    return evaluateBoard(board, perspective, _profile);
}

int OctiBotEngine::evaluateBoard(const OctiBoard &board,
                                 OctiPlayer perspective,
                                 const BotTuningProfile &profile) const
{
    return evaluatePositionBreakdownImpl(board, perspective, profile, this).totalScore;
}

int OctiBotEngine::evaluateBoard(const OctiGame &game,
                                 OctiPlayer perspective) const
{
    const OctiBoard *board = game.getBoard();
    if (!board) {
        return 0;
    }
    return evaluateBoard(*board, perspective);
}

int OctiBotEngine::evaluateBoard(const OctiGame &game,
                                 OctiPlayer perspective,
                                 const BotTuningProfile &profile) const
{
    const OctiBoard *board = game.getBoard();
    if (!board) {
        return 0;
    }
    return evaluateBoard(*board, perspective, profile);
}

OctiEvalBreakdown OctiBotEngine::evaluatePositionBreakdown(
    const OctiBoard &board,
    OctiPlayer perspective,
    const BotTuningProfile &profile)
{
    return evaluatePositionBreakdownImpl(board, perspective, profile, nullptr);
}

OctiEvalBreakdown OctiBotEngine::evaluatePositionBreakdownImpl(
    const OctiBoard &board,
    OctiPlayer perspective,
    const BotTuningProfile &profile,
    const OctiBotEngine *engine)
{
    OctiEvalBreakdown bd;
    const OctiGame *game = board.getGame();
    if (!game || perspective == PLAYER_UNDEF) {
        return bd;
    }

    OctiGameMode mode = board.getGameMode();
    if (game->isGameOver()) {
        OctiPlayer w = game->getWinner();
        if (w != PLAYER_UNDEF) {
            bd.terminalScore = areAlliedPlayers(mode, w, perspective) ? WIN_SCORE : -WIN_SCORE;
            bd.totalScore = bd.terminalScore;
        }
        return bd;
    }

    int w = board.getBoardWidth();
    int h = board.getBoardHeight();
    bool edgeless = game->useEdgelessBoard();
    const bool fix4P = profile.fixFourPlayerCoalitionEval;

    std::vector<std::pair<int, int>> allyTargets = targetEnemyBases(board, perspective, fix4P);
    OctiPlayer sampleEnemy = (perspective == PLAYER_A || perspective == PLAYER_C)
        ? PLAYER_B : PLAYER_A;
    std::vector<std::pair<int, int>> enemyTargets = targetEnemyBases(board, sampleEnemy, fix4P);
    const bool hasActiveAllyTargets =
        !(mode == GAME_MODE_4 && fix4P) || hasAnyActiveEnemySeat4P(board, perspective);
    const bool hasActiveEnemyTargets =
        !(mode == GAME_MODE_4 && fix4P) || hasAnyActiveEnemySeat4P(board, sampleEnemy);

    int totalAllyPodsOnBoard = 0;
    int totalEnemyPodsOnBoard = 0;
    int allyArmedPods = 0;
    int enemyArmedPods = 0;
    int allyUnarmedHomePods = 0;
    int enemyUnarmedHomePods = 0;

    int playerBoardPods[5] = {0};
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const OctiSquare &sq = board.squareAt(x, y);
            int numPods = sq.getNumPods();
            if (numPods > 0) {
                OctiPlayer sqOwner = podTypeToPlayer(sq.getPodAt(0).getType());
                playerBoardPods[static_cast<int>(sqOwner)] += numPods;
            }
        }
    }

    CoalitionPhaseContext allyPhase = analyzeCoalitionPhase(board, perspective, profile);
    CoalitionPhaseContext enemyPhase = analyzeCoalitionPhase(board, sampleEnemy, profile);

    int allyBaseThreatScalePct = allyPhase.baseThreatScalePct;
    int enemyBaseThreatScalePct = enemyPhase.baseThreatScalePct;
    bool allyBaseWinFeasible = allyPhase.feasible;
    bool enemyBaseWinFeasible = enemyPhase.feasible;
    int allyCapturedPods = allyPhase.capturedPods;
    int enemyCapturedPods = enemyPhase.capturedPods;

    std::vector<std::pair<int, int>> allyPodCoords;
    std::vector<std::pair<int, int>> enemyPodCoords;
    std::uint64_t allyJumpThreatMask[2] = {0ULL, 0ULL};
    std::uint64_t enemyJumpThreatMask[2] = {0ULL, 0ULL};
    std::uint64_t allyImmobilizedMask[2] = {0ULL, 0ULL};
    std::uint64_t enemyImmobilizedMask[2] = {0ULL, 0ULL};

    int allyOneStepBaseThreatRaw = 0;
    int enemyOneStepBaseThreatRaw = 0;
    int allyOneJumpBaseThreatRaw = 0;
    int enemyOneJumpBaseThreatRaw = 0;
    int allyTwoPlyBaseThreatRaw = 0;
    int enemyTwoPlyBaseThreatRaw = 0;
    int allyOneStepCount = 0;
    int allyOneJumpCount = 0;
    int enemyOneStepCount = 0;
    int enemyOneJumpCount = 0;
    int allyTwoPlyCount = 0;
    int enemyTwoPlyCount = 0;

    int podZeroVal = profile.podZeroProngVal;
    int podOneVal = (mode == GAME_MODE_OFK)
        ? static_cast<int>((static_cast<std::int64_t>(profile.podOneProngVal) * profile.ofkPodValScalePct) / 100)
        : profile.podOneProngVal;
    int podTwoVal = (mode == GAME_MODE_OFK)
        ? static_cast<int>((static_cast<std::int64_t>(profile.podTwoProngVal) * profile.ofkPodValScalePct) / 100)
        : profile.podTwoProngVal;
    int podThreePlusVal = (mode == GAME_MODE_OFK)
        ? static_cast<int>((static_cast<std::int64_t>(profile.podThreePlusProngVal) * profile.ofkPodValScalePct) / 100)
        : profile.podThreePlusProngVal;

    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const OctiSquare &sq = board.squareAt(x, y);
            OctiSquareType sqType = sq.getType();

            if (isActiveEnemyHomeSquareFor(board, sqType, mode, perspective, fix4P)) {
                if (sq.isCapturedByTeamOf(perspective)) {
                    int effScale = (allyPhase.basesNeeded <= 1)
                        ? 100
                        : ((allyPhase.basesNeeded == 2)
                               ? std::max(profile.multiBaseTwoNeededScaleFloorPct, allyBaseThreatScalePct)
                               : std::max(profile.multiBaseThreeNeededScaleFloorPct, allyBaseThreatScalePct));
                    int baseBonus = static_cast<int>(
                        (static_cast<std::int64_t>(profile.capturedEnemyBaseBonus) * effScale) / 100);
                    bd.capturedEnemyBases += baseBonus;
                }
            } else if (isActiveAlliedHomeSquareFor(board, sqType, mode, perspective, fix4P)) {
                if (sq.isCaptured() && !sq.isCapturedByTeamOf(perspective)) {
                    int effScale = (enemyPhase.basesNeeded <= 1)
                        ? 100
                        : ((enemyPhase.basesNeeded == 2)
                               ? std::max(profile.multiBaseTwoNeededScaleFloorPct, enemyBaseThreatScalePct)
                               : std::max(profile.multiBaseThreeNeededScaleFloorPct, enemyBaseThreatScalePct));
                    int basePen = static_cast<int>(
                        (static_cast<std::int64_t>(profile.lostAlliedBasePenalty) * effScale) / 100);
                    bd.lostAlliedBases -= basePen;
                }
            } else if (sqType == NEUTRAL_OCTI_SQUARE) {
                if (sq.isCapturedByTeamOf(perspective)) {
                    bd.neutralOctiSquares += profile.neutralOctiSquareBonus;
                } else if (sq.isCaptured()) {
                    bd.neutralOctiSquares -= profile.neutralOctiSquareBonus;
                }
            }

            int numPods = sq.getNumPods();
            if (numPods > 0) {
                OctiPlayer sqOwner = podTypeToPlayer(sq.getPodAt(0).getType());
                bool sqAlly = areAlliedPlayers(mode, sqOwner, perspective);
                if (sqAlly) {
                    totalAllyPodsOnBoard += numPods;
                } else {
                    totalEnemyPodsOnBoard += numPods;
                }

                bool onCapturedEnemyBase =
                    isActiveEnemyHomeSquareFor(board, sqType, mode, sqOwner, fix4P) &&
                    sq.isCapturedByTeamOf(sqOwner);
                bool onAlliedHome = isAlliedHomeSquareFor(sqType, mode, sqOwner);
                int unarmedCount = 0;
                for (int i = 0; i < numPods; ++i) {
                    const OctiPod &p = sq.getPodAt(i);
                    if (p.getNumProngs() == 0) {
                        ++unarmedCount;
                    }
                    if (onAlliedHome && p.getNumProngs() == 0) {
                        if (sqAlly) {
                            ++allyUnarmedHomePods;
                        } else {
                            ++enemyUnarmedHomePods;
                        }
                    }
                }

                if (numPods > 1 && !onCapturedEnemyBase) {
                    int armedCount = numPods - unarmedCount;
                    int excessStackedPods = profile.fixStackAndHomeEvalMirage
                        ? std::max(0, numPods - (armedCount >= 2 ? 2 : 1))
                        : (numPods - 1);
                    int stackPen = excessStackedPods * 2800 + unarmedCount * 950;
                    bd.stackAndCapturedBaseHolding += sqAlly ? -stackPen : stackPen;
                } else if (onCapturedEnemyBase) {
                    int capBasePen = 0;
                    if (unarmedCount >= 1) {
                        // First unarmed pod holds the base (1800 pen if solo holder, 2800 if stacked with armed pod)
                        capBasePen += (numPods == 1) ? 1800 : 2800;
                        // Every additional unarmed pod beyond the first is a wasted liberation turn (> 3800 capturedPodPen)
                        if (unarmedCount > 1) {
                            capBasePen += (unarmedCount - 1) * 4800;
                        }
                    }
                    if (numPods >= 2) {
                        capBasePen += (numPods - 1) * 2200;
                    }
                    if (numPods > 2) {
                        capBasePen += (numPods - 2) * 4500;
                    }
                    bd.stackAndCapturedBaseHolding += sqAlly ? -capBasePen : capBasePen;
                }
            }

            for (int i = 0; i < numPods; ++i) {
                const OctiPod &pod = sq.getPodAt(i);
                OctiPlayer owner = podTypeToPlayer(pod.getType());
                bool isAlly = areAlliedPlayers(mode, owner, perspective);
                const int sign = isAlly ? 1 : -1;
                const auto &targets = isAlly ? allyTargets : enemyTargets;
                int numProngs = pod.getNumProngs();

                if (numProngs > 0) {
                    if (isAlly) {
                        allyPodCoords.push_back({x, y});
                        ++allyArmedPods;
                    } else {
                        enemyPodCoords.push_back({x, y});
                        ++enemyArmedPods;
                    }
                }

                int dist = minChebyshevToTargets(x, y, targets, w, h, edgeless);
                bool onCapturedEnemyBase =
                    isActiveEnemyHomeSquareFor(board, sqType, mode, owner, fix4P) &&
                    sq.isCapturedByTeamOf(owner);
                const bool ownerHasActiveTargets =
                    isAlly ? hasActiveAllyTargets : hasActiveEnemyTargets;

                int scalePct = isAlly ? allyBaseThreatScalePct : enemyBaseThreatScalePct;
                int advanceScalePct = (isAlly ? allyBaseWinFeasible : enemyBaseWinFeasible)
                    ? std::max(scalePct, 65)
                    : scalePct;
                if (numProngs == 0 && !onCapturedEnemyBase && sqType != NEUTRAL_OCTI_SQUARE) {
                    bd.podMaterial += sign * podZeroVal;
                } else if (numProngs == 1) {
                    int distBonus = (std::max(0, (10 - dist)) * 110 * advanceScalePct) / 100;
                    bd.podMaterial += sign * podOneVal;
                    bd.podAdvanceDistance += sign * distBonus;
                    if (!isAlliedHomeSquareFor(sqType, mode, owner) && dist <= 4 && dist >= 2) {
                        bd.loneOneProngRush -= sign * profile.loneOneProngRushPenalty;
                    }
                } else if (numProngs == 2) {
                    int distBonus = (std::max(0, (10 - dist)) * 180 * advanceScalePct) / 100;
                    bd.podMaterial += sign * podTwoVal;
                    bd.podAdvanceDistance += sign * distBonus;
                } else {
                    int distBonus = (std::max(0, (10 - dist)) * 210 * advanceScalePct) / 100;
                    bd.podMaterial += sign * podThreePlusVal;
                    bd.podAdvanceDistance += sign * distBonus;
                }

                bool hasOrth = false;
                bool hasDiag = false;
                bool hasOneStepBaseThreat = false;
                bool hasOneJumpBaseThreat = false;
                bool hasForwardProng = false;
                int legalMoveDirs = 0;

                for (int d = 0; d < DIR_MAX; ++d) {
                    OctiDir dir = static_cast<OctiDir>(d);
                    OctiProngType pt = pod.prongAt(dir);
                    if (pt == NO_PRONG) {
                        continue;
                    }
                    bd.prongMaterial += sign * ((pt == SUPER_PRONG) ? profile.superProngVal : profile.normalProngVal);
                    if (isOrthogonalDir(dir)) hasOrth = true;
                    if (isDiagonalDir(dir)) hasDiag = true;

                    bd.prongDirectionality += sign * prongDirectionBonusAt(
                        board, mode, owner, x, y, targets, w, h, edgeless,
                        dir, 380, 260, 120, fix4P);

                    int nx = edgeless ? (((x + dirDeltaX(dir)) % w + w) % w) : (x + dirDeltaX(dir));
                    int ny = edgeless ? (((y + dirDeltaY(dir)) % h + h) % h) : (y + dirDeltaY(dir));
                    int jx = edgeless ? (((x + 2 * dirDeltaX(dir)) % w + w) % w) : (x + 2 * dirDeltaX(dir));
                    int jy = edgeless ? (((y + 2 * dirDeltaY(dir)) % h + h) % h) : (y + 2 * dirDeltaY(dir));

                    bool canStep = false;
                    bool canJump = false;

                    if (board.isValidCoord(nx, ny)) {
                        const OctiSquare &nsq = board.squareAt(nx, ny);
                        canStep = nsq.canEnterByStep(owner);
                        if (!nsq.isEmpty() && board.isValidCoord(jx, jy)) {
                            const OctiSquare &destSq = board.squareAt(jx, jy);
                            if (destSq.isEmpty()) {
                                canJump = true;
                            }
                        }

                        if (canStep || canJump) {
                            ++legalMoveDirs;
                        }

                        int ndist = minChebyshevToTargets(nx, ny, targets, w, h, edgeless);
                        if (ndist < dist && (canStep || canJump)) {
                            bd.prongDirectionality += sign * 140;
                        }
                        bool canStepBase = nsq.canEnterByStep(owner);
                        if (ownerHasActiveTargets && ndist == 0 && canStepBase) {
                            hasOneStepBaseThreat = true;
                        }
                        // Leapfrog battery detection (forward only)
                        if (squareHasAllyOf(nsq, mode, owner)) {
                            if (board.isValidCoord(jx, jy)) {
                                const OctiSquare &destSq = board.squareAt(jx, jy);
                                bool canJumpBase = destSq.isEmpty();
                                if (canJumpBase) {
                                    int jdist = minChebyshevToTargets(jx, jy, targets, w, h, edgeless);
                                    if (jdist < dist) {
                                        bd.leapfrogBattery += sign * (profile.leapfrogBatteryWeight + profile.leapfrogForwardBonus);
                                    }
                                }
                            }
                        }
                    }

                    int ndist = minChebyshevToTargets(nx, ny, targets, w, h, edgeless);
                    bool isForward = (ndist < dist);
                    if (!isForward && mode != GAME_MODE_4) {
                        if ((owner == PLAYER_A && (dir == DIR_N || dir == DIR_NE || dir == DIR_NW)) ||
                            (owner == PLAYER_B && (dir == DIR_S || dir == DIR_SE || dir == DIR_SW))) {
                            isForward = true;
                        }
                    }
                    if (isForward) {
                        hasForwardProng = true;
                    }

                    if (board.isValidCoord(nx, ny) && board.isValidCoord(jx, jy)) {
                        const OctiSquare &midSq = board.squareAt(nx, ny);
                        const OctiSquare &destSq = board.squareAt(jx, jy);
                        if (!midSq.isEmpty() && destSq.isEmpty()) {
                            int jdist = minChebyshevToTargets(jx, jy, targets, w, h, edgeless);
                            if (ownerHasActiveTargets && jdist == 0) {
                                hasOneJumpBaseThreat = true;
                            }
                        }
                    }
                }

                if (isAlliedHomeSquareFor(sqType, mode, owner) && numProngs >= 2 && !hasForwardProng) {
                    bd.structuralPositional -= sign * 900;
                }

                if (mode == GAME_MODE_2 && !edgeless) {
                    if ((owner == PLAYER_A && y < 2) || (owner == PLAYER_B && y > 6)) {
                        bd.structuralPositional -= sign * profile.nonEdgelessBackRankPenalty2P;
                    }
                }

                if (numProngs > 0 && !onCapturedEnemyBase && legalMoveDirs == 0) {
                    bd.structuralPositional -= sign * 900;
                    int sqBit = y * 9 + x;
                    int wordIdx = (sqBit >> 6) & 1;
                    if (isAlly) {
                        allyImmobilizedMask[wordIdx] |= (1ULL << (sqBit & 63));
                    } else {
                        enemyImmobilizedMask[wordIdx] |= (1ULL << (sqBit & 63));
                    }
                }

                if (hasOneStepBaseThreat) {
                    int stepBonus = (profile.oneStepBaseThreatBonus * scalePct) / 100;
                    if (isAlly) {
                        allyOneStepBaseThreatRaw += stepBonus;
                        ++allyOneStepCount;
                    } else {
                        enemyOneStepBaseThreatRaw += stepBonus;
                        ++enemyOneStepCount;
                    }
                }
                if (hasOneJumpBaseThreat) {
                    int jumpBonus = (profile.oneJumpBaseThreatBonus * scalePct) / 100;
                    if (isAlly) {
                        allyOneJumpBaseThreatRaw += jumpBonus;
                        ++allyOneJumpCount;
                    } else {
                        enemyOneJumpBaseThreatRaw += jumpBonus;
                        ++enemyOneJumpCount;
                    }
                }

                // 2-ply base threat check
                if (ownerHasActiveTargets && dist == 1 && profile.twoPlyBaseThreatWeight > 0) {
                    int twoPlyBonus = (profile.twoPlyBaseThreatWeight * scalePct) / 100;
                    if (isAlly) {
                        allyTwoPlyBaseThreatRaw += twoPlyBonus;
                        ++allyTwoPlyCount;
                    } else {
                        enemyTwoPlyBaseThreatRaw += twoPlyBonus;
                        ++enemyTwoPlyCount;
                    }
                }

                if (hasOrth && hasDiag && (!isAlliedHomeSquareFor(sqType, mode, owner) || numProngs < 2 || hasForwardProng)) {
                    bd.orthDiagVersatility += sign * profile.orthDiagVersatilityBonus;
                } else if (numProngs >= 2 && hasDiag && !hasOrth) {
                    bd.orthDiagVersatility -= sign * profile.diagOnlyParityPenalty;
                }

                JumpMobilityThreat threat;
                if (numProngs > 0) {
                    threat = evaluatePodJumpThreat(board, x, y, pod, targets);
                    bd.jumpReachability += sign * (threat.reachableSquares * profile.jumpReachableSquareWeight);
                    bd.jumpCaptureThreats += sign * (threat.capturablePods * profile.jumpCapturablePodWeight +
                                                     threat.capturableProngs * profile.jumpCapturableProngWeight);
                    if (threat.minJumpDistToTargets < dist) {
                        bd.jumpReachability += sign * (((dist - threat.minJumpDistToTargets) * profile.jumpReachStepWeight * advanceScalePct) / 100);
                    }
                    if (isAlly) {
                        allyJumpThreatMask[0] |= threat.capturedSqMask[0];
                        allyJumpThreatMask[1] |= threat.capturedSqMask[1];
                    } else {
                        enemyJumpThreatMask[0] |= threat.capturedSqMask[0];
                        enemyJumpThreatMask[1] |= threat.capturedSqMask[1];
                    }
                }
            }
        }
    }

    int emptyEnemyBaseOffense1BBonus = 0;
    if (profile.emptyAlliedBasePenalty1B > 0 && mode != GAME_MODE_OFK) {
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const OctiSquare &sq = board.squareAt(x, y);
                if (sq.isCaptured() || sq.getNumPods() > 0) {
                    continue;
                }
                OctiSquareType sqType = sq.getType();
                if (enemyPhase.basesNeeded == 1 &&
                    isActiveAlliedHomeSquareFor(board, sqType, mode, perspective, fix4P)) {
                    int dEnemy = 999;
                    for (const auto &ep : enemyPodCoords) {
                        int d = chebyshevDist(ep.first, ep.second, x, y, w, h, edgeless);
                        if (d < dEnemy) {
                            dEnemy = d;
                        }
                    }
                    int urgencyPct = (dEnemy <= 2)
                        ? profile.emptyAlliedBase1BCloseUrgencyPct
                        : ((dEnemy == 3) ? profile.emptyAlliedBase1BMidUrgencyPct : 100);
                    bd.lostAlliedBases -= static_cast<int>(
                        (static_cast<std::int64_t>(profile.emptyAlliedBasePenalty1B) * urgencyPct) / 100);
                } else if (allyPhase.basesNeeded == 1 &&
                           isActiveEnemyHomeSquareFor(board, sqType, mode, perspective, fix4P)) {
                    int dAlly = 999;
                    for (const auto &ap : allyPodCoords) {
                        int d = chebyshevDist(ap.first, ap.second, x, y, w, h, edgeless);
                        if (d < dAlly) {
                            dAlly = d;
                        }
                    }
                    int urgencyPct = (dAlly <= 2)
                        ? profile.emptyAlliedBase1BCloseUrgencyPct
                        : ((dAlly == 3) ? profile.emptyAlliedBase1BMidUrgencyPct : 100);
                    emptyEnemyBaseOffense1BBonus += static_cast<int>(
                        (static_cast<std::int64_t>(profile.emptyAlliedBasePenalty1B) * urgencyPct) / 100);
                }
            }
        }
    }

    int contestedScalePct = std::clamp(profile.contestedEnemyBaseThreatScalePct, 0, 100);
    bool enemyContests = (enemyOneStepBaseThreatRaw > 0 ||
                          enemyOneJumpBaseThreatRaw > 0 ||
                          enemyTwoPlyBaseThreatRaw > 0 ||
                          bd.lostAlliedBases < 0 ||
                          enemyJumpThreatMask[0] != 0ULL ||
                          enemyJumpThreatMask[1] != 0ULL);
    if (contestedScalePct != 100 && enemyContests) {
        allyOneStepBaseThreatRaw = (allyOneStepBaseThreatRaw * contestedScalePct) / 100;
        allyOneJumpBaseThreatRaw = (allyOneJumpBaseThreatRaw * contestedScalePct) / 100;
        allyTwoPlyBaseThreatRaw = (allyTwoPlyBaseThreatRaw * contestedScalePct) / 100;
    }
    bd.oneStepBaseThreat = allyOneStepBaseThreatRaw - enemyOneStepBaseThreatRaw;
    bd.oneJumpBaseThreat = allyOneJumpBaseThreatRaw - enemyOneJumpBaseThreatRaw;
    bd.twoPlyBaseThreat = allyTwoPlyBaseThreatRaw - enemyTwoPlyBaseThreatRaw + emptyEnemyBaseOffense1BBonus;

    // Army Development Bonuses (Armed Pods)
    if (allyArmedPods >= 1) bd.armyDevelopment += profile.firstArmedPodBonus;
    if (allyArmedPods >= 2) bd.armyDevelopment += profile.secondArmedPodBonus;
    if (allyArmedPods >= 3) bd.armyDevelopment += profile.thirdArmedPodBonus;

    if (enemyArmedPods >= 1) bd.armyDevelopment -= profile.firstArmedPodBonus;
    if (enemyArmedPods >= 2) bd.armyDevelopment -= profile.secondArmedPodBonus;
    if (enemyArmedPods >= 3) bd.armyDevelopment -= profile.thirdArmedPodBonus;

    int effMonopolyWeight = (mode == GAME_MODE_OFK && profile.ofkSinglePodMonopolyPenalty >= 0)
        ? profile.ofkSinglePodMonopolyPenalty
        : profile.singlePodMonopolyPenalty;

    // Single-Pod Monopoly, Heavy-Pod Threat & Back-Rank Prong-Hoarding Penalty
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const OctiSquare &sq = board.squareAt(x, y);
            for (int i = 0; i < sq.getNumPods(); ++i) {
                const OctiPod &pod = sq.getPodAt(i);
                int prongs = pod.getNumProngs();
                if (prongs > 2) {
                    OctiPlayer podOwner = podTypeToPlayer(pod.getType());
                    bool isAlly = areAlliedPlayers(mode, podOwner, perspective);
                    int unarmedHome = isAlly ? allyUnarmedHomePods : enemyUnarmedHomePods;
                    int armedPods = isAlly ? allyArmedPods : enemyArmedPods;

                    bool triggerMonopoly = profile.fixStackAndHomeEvalMirage
                        ? ((armedPods <= 1) &&
                           ((unarmedHome >= 2) ||
                            (prongs > 3 && (unarmedHome + game->getFreePods(podOwner)) >= 2)))
                        : ((unarmedHome >= 2) ||
                           (prongs > 3 && armedPods <= 1 && (unarmedHome + game->getFreePods(podOwner)) >= 2));
                    if (triggerMonopoly) {
                        int monPen = (prongs - 2) * effMonopolyWeight;
                        bd.singlePodMonopoly += isAlly ? -monPen : monPen;
                    }

                    if (!isAlly && prongs >= 4 && profile.enemyHeavyPodThreatPenalty != 0) {
                        bd.heavyPodThreat -= (prongs - 3) * profile.enemyHeavyPodThreatPenalty;
                    }

                    const bool relax4POverArm =
                        (mode == GAME_MODE_4 && fix4P && game->getFreeProngs(podOwner) >= 8);
                    if (relax4POverArm) {
                        if (prongs >= 6) {
                            int overArmPen = (prongs - 5) * 650 + (prongs >= 7 ? (prongs - 6) * 900 : 0);
                            bd.overArmAndBackRank += isAlly ? -overArmPen : overArmPen;
                        }
                    } else if (prongs >= 5) {
                        int overArmPen = (prongs - 4) * 650 + (prongs >= 6 ? (prongs - 5) * 900 : 0);
                        bd.overArmAndBackRank += isAlly ? -overArmPen : overArmPen;
                    }

                    if (prongs > 3) {
                        const auto &targets = isAlly ? allyTargets : enemyTargets;
                        int d = minChebyshevToTargets(x, y, targets, w, h, edgeless);
                        if (d >= 4 && armedPods >= 3) {
                            int backRankPen = (prongs - 3) * 320;
                            bd.overArmAndBackRank += isAlly ? -backRankPen : backRankPen;
                        }
                    }
                }
            }
        }
    }

    // Hanging-Pod Vulnerability Penalty
    bool opponentTurnNext = (game->getTurn() != perspective);
    for (int y = 0; y < h; ++y) {
        for (int x = 0; x < w; ++x) {
            const OctiSquare &sq = board.squareAt(x, y);
            int numPods = sq.getNumPods();
            if (numPods == 0) {
                continue;
            }
            int sqBit = y * 9 + x;
            int wordIdx = (sqBit >> 6) & 1;
            std::uint64_t bitMask = 1ULL << (sqBit & 63);
            OctiPlayer sqOwner = podTypeToPlayer(sq.getPodAt(0).getType());
            bool sqAlly = areAlliedPlayers(mode, sqOwner, perspective);

            int prongsOnSq = 0;
            for (int i = 0; i < numPods; ++i) {
                prongsOnSq += sq.getPodAt(i).getNumProngs();
            }

            int prongWeight = (mode == GAME_MODE_OFK)
                ? profile.ofkProngSeizureWeight
                : profile.hangingProngWeight;

            bool inJumpThreat = ((sqAlly ? enemyJumpThreatMask[wordIdx] : allyJumpThreatMask[wordIdx]) & bitMask) != 0ULL;
            bool isImmobilized = ((sqAlly ? allyImmobilizedMask[wordIdx] : enemyImmobilizedMask[wordIdx]) & bitMask) != 0ULL;
            bool isAdjacentThreat = isImmobilized && isSquareThreatenedByEnemyProng(board, x, y, mode, sqOwner);

            if (sqAlly && (inJumpThreat || isAdjacentThreat)) {
                int vulnPen = numPods * profile.hangingPodBasePenalty + prongsOnSq * prongWeight;
                if (isImmobilized) {
                    vulnPen += 1500;
                }
                if (opponentTurnNext) {
                    vulnPen = (vulnPen * profile.opponentTurnHangingPct) / 100;
                }
                if (prongsOnSq > 0 && allyArmedPods == 1) {
                    vulnPen += profile.soleArmedPodDangerPenalty;
                }
                if (numPods >= totalAllyPodsOnBoard) {
                    vulnPen += profile.wipeoutDangerPenalty;
                } else if (mode == GAME_MODE_4 && numPods >= playerBoardPods[static_cast<int>(sqOwner)] && game->getFreePods(sqOwner) == 0) {
                    if (fix4P && game->isPlayerEliminated(partnerOf4P(sqOwner))) {
                        vulnPen += profile.wipeoutDangerPenalty;
                    } else {
                        vulnPen += static_cast<int>(
                            (static_cast<std::int64_t>(profile.wipeoutDangerPenalty) *
                             profile.fourPlayerWipeoutDangerPct) / 100);
                    }
                }
                bd.hangingVulnerability -= vulnPen;
            } else if (!sqAlly && (inJumpThreat || isAdjacentThreat)) {
                int vulnPen = numPods * profile.hangingPodBasePenalty + prongsOnSq * prongWeight;
                if (isImmobilized) {
                    vulnPen += 1500;
                }
                if (!opponentTurnNext) {
                    vulnPen = (vulnPen * profile.opponentTurnHangingPct) / 100;
                }
                if (prongsOnSq > 0 && enemyArmedPods == 1) {
                    vulnPen += profile.soleArmedPodDangerPenalty;
                }
                if (numPods >= totalEnemyPodsOnBoard) {
                    vulnPen += profile.wipeoutDangerPenalty;
                } else if (mode == GAME_MODE_4 && numPods >= playerBoardPods[static_cast<int>(sqOwner)] && game->getFreePods(sqOwner) == 0) {
                    if (fix4P && game->isPlayerEliminated(partnerOf4P(sqOwner))) {
                        vulnPen += profile.wipeoutDangerPenalty;
                    } else {
                        vulnPen += static_cast<int>(
                            (static_cast<std::int64_t>(profile.wipeoutDangerPenalty) *
                             profile.fourPlayerWipeoutDangerPct) / 100);
                    }
                }
                bd.hangingVulnerability += vulnPen;
            }
        }
    }

    if (totalAllyPodsOnBoard == 0) {
        bd.hangingVulnerability -= (profile.wipeoutDangerPenalty + profile.soleArmedPodDangerPenalty);
    }
    if (totalEnemyPodsOnBoard == 0) {
        bd.hangingVulnerability += (profile.wipeoutDangerPenalty + profile.soleArmedPodDangerPenalty);
    }

    // 2001 Multi-Base Minimum Chebyshev Distance: closest (d_min1) and second-closest (d_min2)
    int allyDistScalePct = (allyBaseWinFeasible ? 100 : (allyCapturedPods > 0 ? 40 : 15));
    int enemyDistScalePct = (enemyBaseWinFeasible ? 100 : (enemyCapturedPods > 0 ? 40 : 15));

    allyDistScalePct = (allyDistScalePct * allyBaseThreatScalePct) / 100;
    enemyDistScalePct = (enemyDistScalePct * enemyBaseThreatScalePct) / 100;

    int allyClosestPodDistWeight = (profile.closestPodDistWeight * allyDistScalePct) / 100;
    int allySecondClosestPodDistWeight = (profile.secondClosestPodDistWeight * allyDistScalePct) / 100;
    int enemyClosestPodDistWeight = (profile.closestPodDistWeight * enemyDistScalePct) / 100;
    int enemySecondClosestPodDistWeight = (profile.secondClosestPodDistWeight * enemyDistScalePct) / 100;

    if (hasActiveAllyTargets && !allyTargets.empty()) {
        for (const auto &tb : allyTargets) {
            const OctiSquare &tsq = board.squareAt(tb.first, tb.second);
            if (!tsq.isCapturedByTeamOf(perspective)) {
                int d_min1 = 999;
                int d_min2 = 999;
                for (const auto &ap : allyPodCoords) {
                    int d = chebyshevDist(ap.first, ap.second, tb.first, tb.second, w, h, edgeless);
                    if (d < d_min1) {
                        d_min2 = d_min1;
                        d_min1 = d;
                    } else if (d < d_min2) {
                        d_min2 = d;
                    }
                }
                if (d_min1 < 999) {
                    bd.closestBaseDistance += std::max(0, 10 - d_min1) * allyClosestPodDistWeight;
                }
                if (d_min2 < 999 && allySecondClosestPodDistWeight > 0) {
                    bd.closestBaseDistance += std::max(0, 10 - d_min2) * allySecondClosestPodDistWeight;
                }
            }
        }
    }

    if (hasActiveEnemyTargets && !enemyTargets.empty()) {
        for (const auto &tb : enemyTargets) {
            const OctiSquare &tsq = board.squareAt(tb.first, tb.second);
            if (!tsq.isCapturedByTeamOf(sampleEnemy)) {
                int d_min1 = 999;
                int d_min2 = 999;
                for (const auto &ep : enemyPodCoords) {
                    int d = chebyshevDist(ep.first, ep.second, tb.first, tb.second, w, h, edgeless);
                    if (d < d_min1) {
                        d_min2 = d_min1;
                        d_min1 = d;
                    } else if (d < d_min2) {
                        d_min2 = d;
                    }
                }
                if (d_min1 < 999) {
                    bd.closestBaseDistance -= std::max(0, 10 - d_min1) * enemyClosestPodDistWeight;
                }
                if (d_min2 < 999 && enemySecondClosestPodDistWeight > 0) {
                    bd.closestBaseDistance -= std::max(0, 10 - d_min2) * enemySecondClosestPodDistWeight;
                }
            }
        }
    }

    // Reserves and material bonuses
    int numPlayers = (mode == GAME_MODE_4) ? 4 : 2;
    for (int pIdx = 1; pIdx <= numPlayers; ++pIdx) {
        OctiPlayer p = static_cast<OctiPlayer>(pIdx);
        bool isAlly = areAlliedPlayers(mode, p, perspective);
        const int sign = isAlly ? 1 : -1;
        const bool isElim4P = (mode == GAME_MODE_4 && game->isPlayerEliminated(p));
        const bool skipElimReserves = (isElim4P && fix4P);
        int freePods = skipElimReserves ? 0 : game->getFreePods(p);
        int freeProngs = skipElimReserves ? 0 : game->getFreeProngs(p);
        int freeSuperProngs = skipElimReserves ? 0 : game->getFreeSuperProngs(p);
        int capturedPodPen = (mode == GAME_MODE_OFK) ? profile.ofkCapturedPodPenalty : profile.capturedPodPenalty;
        int freeProngVal = (mode == GAME_MODE_OFK) ? profile.ofkReserveFreeProngVal : profile.reserveFreeProngVal;
        int resMat = freePods * profile.reserveFreePodVal
                   - game->getCapturedPods(p) * capturedPodPen
                   + freeProngs * freeProngVal
                   + freeSuperProngs * profile.reserveFreeSuperProngVal;
        if (isElim4P) {
            resMat -= profile.fourPlayerEliminatedPenalty;
        }
        bd.reserveAndCapturedMaterial += sign * resMat;

        if (mode == GAME_MODE_4 && !isElim4P && freePods > 0) {
            static const int kHomeXY[5][2] = {
                {-1, -1}, {2, 2}, {2, 6}, {6, 6}, {6, 2}
            };
            OctiPlayer partner = partnerOf4P(p);
            int hx = kHomeXY[pIdx][0];
            int hy = kHomeXY[pIdx][1];
            if (board.isValidCoord(hx, hy) && board.squareAt(hx, hy).isOccupiedBy(partner)) {
                int partnerHomeBlockPenalty = (playerBoardPods[pIdx] > 0)
                    ? profile.fourPlayerPartnerHomeBlockPenalty
                    : profile.fourPlayerPartnerHomeBlockZeroPodsPenalty;
                bd.structuralPositional -= sign * partnerHomeBlockPenalty;
            }
        }

        if (!skipElimReserves) {
            if (profile.fixStackAndHomeEvalMirage) {
                int unarmedHome = isAlly ? allyUnarmedHomePods : enemyUnarmedHomePods;
                if (mode != GAME_MODE_OFK && freePods >= 2 && unarmedHome >= 2 &&
                    freeProngs >= 8) {
                    bd.undeployedAndUnarmedHomePenalty -= sign * (freePods * 900);
                }
            } else if (mode != GAME_MODE_OFK && freePods < 4 &&
                       (isAlly ? (allyUnarmedHomePods >= 2 && totalAllyPodsOnBoard >= 2)
                               : (enemyUnarmedHomePods >= 2 && totalEnemyPodsOnBoard >= 2)) &&
                       freeProngs >= 6) {
                bd.undeployedAndUnarmedHomePenalty -= sign * ((4 - freePods) * 1500);
            }
            if (mode != GAME_MODE_OFK &&
                (isAlly ? (allyUnarmedHomePods >= 1 && totalAllyPodsOnBoard >= 2)
                        : (enemyUnarmedHomePods >= 1 && totalEnemyPodsOnBoard >= 2)) &&
                freeProngs >= 6) {
                int unarmedHome = isAlly ? allyUnarmedHomePods : enemyUnarmedHomePods;
                bd.undeployedAndUnarmedHomePenalty -= sign * (unarmedHome * profile.unarmedHomePodPenalty);
            }
            if (board.canLiberate(p) && game->getCapturedPods(p) > 0) {
                bd.liberationBonus += sign * profile.canLiberateBonus;
            }
        }
    }

    if (engine != nullptr) {
        EvalPhaseSummary summary;
        summary.allyPhase = allyPhase;
        summary.enemyPhase = enemyPhase;
        summary.allyTargets = std::move(allyTargets);
        summary.enemyTargets = std::move(enemyTargets);
        summary.allyPodCoords = std::move(allyPodCoords);
        summary.enemyPodCoords = std::move(enemyPodCoords);
        if (mode != GAME_MODE_OFK) {
            for (int y = 0; y < h; ++y) {
                for (int x = 0; x < w; ++x) {
                    const OctiSquare &sq = board.squareAt(x, y);
                    if (sq.isCaptured() || sq.getNumPods() > 0) {
                        continue;
                    }
                    OctiSquareType sqType = sq.getType();
                    if (isActiveAlliedHomeSquareFor(board, sqType, mode, perspective, fix4P)) {
                        summary.emptyUncapturedAlliedBases.push_back({x, y});
                    } else if (isActiveEnemyHomeSquareFor(board, sqType, mode, perspective, fix4P)) {
                        summary.emptyUncapturedEnemyBases.push_back({x, y});
                    }
                }
            }
        }
        summary.allyOneStepCount = allyOneStepCount;
        summary.allyOneJumpCount = allyOneJumpCount;
        summary.enemyOneStepCount = enemyOneStepCount;
        summary.enemyOneJumpCount = enemyOneJumpCount;
        summary.allyTwoPlyCount = allyTwoPlyCount;
        summary.enemyTwoPlyCount = enemyTwoPlyCount;
        summary.totalAllyPodsOnBoard = totalAllyPodsOnBoard;
        summary.totalEnemyPodsOnBoard = totalEnemyPodsOnBoard;
        summary.allyArmedPods = allyArmedPods;
        summary.enemyArmedPods = enemyArmedPods;
        summary.enemyEmptyBaseDanger = (bd.lostAlliedBases < 0);
        summary.enemyContests = enemyContests;
        summary.allyJumpThreatMask[0] = allyJumpThreatMask[0];
        summary.allyJumpThreatMask[1] = allyJumpThreatMask[1];
        summary.enemyJumpThreatMask[0] = enemyJumpThreatMask[0];
        summary.enemyJumpThreatMask[1] = enemyJumpThreatMask[1];
        engine->adjustEvalBreakdown(board, perspective, summary, bd);
    }

    bd.totalScore = bd.sumTerms();
    return bd;
}

// ---------------------------------------------------------------------------
// Quiescence Search with Stand-Pat & Tactical Capture/Base Chains
// ---------------------------------------------------------------------------

namespace {

inline void recordBatchNodeVisit(std::uint64_t nodesVisited,
                                 std::atomic<std::uint64_t> &liveNodes)
{
    if (nodesVisited == 1ULL) {
        liveNodes.fetch_add(1ULL, std::memory_order_relaxed);
    } else if ((nodesVisited & 4095ULL) == 0ULL) {
        liveNodes.fetch_add((nodesVisited == 4096ULL) ? 4095ULL : 4096ULL,
                            std::memory_order_relaxed);
    }
}

inline std::uint64_t unbatchedNodeRemainder(std::uint64_t nodesVisited)
{
    if (nodesVisited == 0ULL) {
        return 0ULL;
    }
    if (nodesVisited < 4096ULL) {
        return nodesVisited - 1ULL;
    }
    return nodesVisited & 4095ULL;
}

class ScopedPlyHook
{
public:
    ScopedPlyHook(const OctiLeafEvaluator *evaluator,
                  OctiGame *game,
                  const OctiGameSnapshot *snap,
                  int restoredPly) noexcept
        : _evaluator(evaluator)
        , _game(game)
        , _snap(snap)
        , _nullHash(nullptr)
        , _restoredPly(restoredPly)
        , _boardMutated(false)
        , _hookPushed(false)
    {
    }

    ScopedPlyHook(const OctiLeafEvaluator *evaluator,
                  OctiGame *game,
                  std::uint64_t *nullHash,
                  int restoredPly) noexcept
        : _evaluator(evaluator)
        , _game(game)
        , _snap(nullptr)
        , _nullHash(nullHash)
        , _restoredPly(restoredPly)
        , _boardMutated(true)
        , _hookPushed(false)
    {
    }

    ScopedPlyHook(const ScopedPlyHook &) = delete;
    ScopedPlyHook &operator=(const ScopedPlyHook &) = delete;

    ~ScopedPlyHook()
    {
        pop();
    }

    void beforeMove(const OctiBoard &boardBefore, const OctiMove &move)
    {
        if (_evaluator != nullptr) {
            _evaluator->onBeforeMove(boardBefore, move, _restoredPly);
        }
        _hookPushed = true;
        _boardMutated = true;
    }

    void afterPushNullMove(const OctiBoard &boardAfter, int childPly)
    {
        if (_evaluator != nullptr) {
            _evaluator->onPushNullMove(boardAfter, childPly);
        }
        _hookPushed = true;
    }

    void pop()
    {
        if (_boardMutated) {
            _boardMutated = false;
            if (_game != nullptr) {
                if (_snap != nullptr) {
                    _game->restoreSnapshot(*_snap);
                } else if (_nullHash != nullptr) {
                    _game->unmakeNullMove(_nullHash);
                }
            }
        }
        if (_hookPushed) {
            _hookPushed = false;
            if (_evaluator != nullptr) {
                _evaluator->onPopPly(_restoredPly);
            }
        }
    }

private:
    const OctiLeafEvaluator *_evaluator;
    OctiGame *_game;
    const OctiGameSnapshot *_snap;
    std::uint64_t *_nullHash;
    int _restoredPly;
    bool _boardMutated;
    bool _hookPushed;
};

} // namespace

namespace {

inline int clampDrawContemptCp(int rawCp) noexcept
{
    return std::clamp(rawCp, -500, 500);
}

inline int rootTeamIndexForPlayer(OctiGameMode mode, OctiPlayer p) noexcept
{
    if (p == PLAYER_A) {
        return 0;
    }
    if (p == PLAYER_B) {
        return 1;
    }
    if (mode == GAME_MODE_4) {
        if (p == PLAYER_C) {
            return 0;
        }
        if (p == PLAYER_D) {
            return 1;
        }
    }
    return -1;
}

inline int drawTerminalScore(OctiGameMode mode,
                             OctiPlayer rootTurn,
                             OctiPlayer perspective,
                             int contemptCp) noexcept
{
    if (contemptCp == 0 || rootTurn == PLAYER_UNDEF || perspective == PLAYER_UNDEF) {
        return 0;
    }
    const int clamped = clampDrawContemptCp(contemptCp);
    return areAlliedPlayers(mode, perspective, rootTurn) ? -clamped : clamped;
}

} // namespace

int OctiBotEngine::quiesce(OctiBoard &scratchBoard,
                           int qDepth,
                           int ply,
                           int alpha,
                           int beta,
                           OctiPlayer currentPerspective,
                           std::uint64_t &nodesVisited,
                           long &deadlineMs,
                           bool &timedOut,
                           SearchThreadState &state)
{
    ++nodesVisited;
    recordBatchNodeVisit(nodesVisited, _liveNodesVisited);
    if ((nodesVisited & 63ULL) == 0ULL) {
        if (_stopSearch.load(std::memory_order_relaxed) ||
            isDeadlineExpired(deadlineMs, state.sharedDeadlineMs)) {
            timedOut = true;
            return evaluateLeafOrHeuristic(scratchBoard, currentPerspective, ply);
        }
    }

    OctiGame *game = scratchBoard.getGame();
    OctiGameMode mode = scratchBoard.getGameMode();
    if (game->isGameOver()) {
        OctiPlayer w = game->getWinner();
        if (w == PLAYER_UNDEF) {
            return drawTerminalScore(
                mode, state.rootTurn, currentPerspective, state.contemptCp);
        }
        return areAlliedPlayers(mode, w, currentPerspective)
            ? (WIN_SCORE - ply)
            : (-WIN_SCORE + ply);
    }

    const bool useQsearchTt = _profile.qsearchUseTt;
    const bool useTtLock = (_profile.lazySmpThreads > 1);
    const int qTtDepth = std::max(-120, -qDepth);
    std::uint64_t hashKey = 0ULL;
    std::size_t ttIdx = 0;
    std::uint64_t ttMoveKey = 0ULL;
    int origAlpha = alpha;

    auto storeQuiesceTt = [&](int storeDepth, int val, std::int8_t flag, std::uint64_t bestKey) {
        std::unique_lock<std::mutex> lock(
            g_ttMutexes[ttIdx & (TT_MUTEX_COUNT - 1)].mtx, std::defer_lock);
        if (useTtLock) {
            lock.lock();
        }
        TranspositionEntry &ttEntry = _tt[ttIdx];
        if (ttEntry.key == 0 || storeDepth >= static_cast<int>(ttEntry.depth)) {
            const bool sameKey = (ttEntry.key == hashKey);
            ttEntry.key = hashKey;
            ttEntry.depth = static_cast<std::int16_t>(storeDepth);
            int storeScore = val;
            if (storeScore >= WIN_SCORE - 1000) {
                storeScore += ply;
            } else if (storeScore <= -WIN_SCORE + 1000) {
                storeScore -= ply;
            }
            ttEntry.score = storeScore;
            if (bestKey != 0ULL) {
                ttEntry.bestMoveKey = bestKey;
            } else if (!sameKey) {
                ttEntry.bestMoveKey = 0ULL;
            }
            ttEntry.flag = flag;
        }
    };

    if (useQsearchTt) {
        ++state.diag.qsearchTtProbes;
        hashKey = computePositionHash(scratchBoard);
        const int qNpp = game->getNoProgressPlies();
        const int qDrawLimit = game->getNoProgressDrawLimit();
        if (qDrawLimit > 0 &&
            (qNpp + _profile.maxQuiesceDepth >= qDrawLimit ||
             qNpp >= std::max(1, qDrawLimit / 2))) {
            hashKey ^= static_cast<std::uint64_t>(qNpp) * 0x9E3779B97F4A7C15ULL;
        }
        const int qMaxPlies = game->getMaxPliesPerGame();
        if (qMaxPlies > 0) {
            const int qCurPly = game->getTotalPlies();
            if (qCurPly + _profile.maxQuiesceDepth >= qMaxPlies ||
                qCurPly + 20 >= qMaxPlies) {
                hashKey ^= static_cast<std::uint64_t>(qCurPly) * 0xBF58476D1CE4E5B9ULL;
            }
        }
        ttIdx = hashKey & _ttMask;
        std::unique_lock<std::mutex> lock(
            g_ttMutexes[ttIdx & (TT_MUTEX_COUNT - 1)].mtx, std::defer_lock);
        if (useTtLock) {
            lock.lock();
        }
        const TranspositionEntry &ttEntry = _tt[ttIdx];
        if (ttEntry.key == hashKey && ttEntry.depth > -128) {
            ttMoveKey = ttEntry.bestMoveKey;
            if (ttEntry.depth >= qTtDepth) {
                int ttScore = ttEntry.score;
                if (ttScore >= WIN_SCORE - 1000) {
                    ttScore -= ply;
                } else if (ttScore <= -WIN_SCORE + 1000) {
                    ttScore += ply;
                }
                if (ttEntry.flag == 0) {
                    ++state.diag.qsearchTtHits;
                    return ttScore;
                }
                if (ttEntry.flag == 1 && ttScore >= beta) {
                    ++state.diag.qsearchTtHits;
                    return ttScore;
                }
                if (ttEntry.flag == 2 && ttScore <= alpha) {
                    ++state.diag.qsearchTtHits;
                    return ttScore;
                }
            }
        }
    }

    int standPat = evaluateLeafOrHeuristic(scratchBoard, currentPerspective, ply);
    if (standPat >= beta) {
        if (useQsearchTt) {
            storeQuiesceTt(0, standPat, 1, 0ULL);
        }
        return beta;
    }
    if (standPat > alpha) {
        alpha = standPat;
    }

    if (qDepth >= _profile.maxQuiesceDepth) {
        return standPat;
    }

    OctiPlayer turn = game->getTurn();
    std::vector<OctiMove> tacticalMoves;
    game->generateTacticalMoves(tacticalMoves);
    if (mode == GAME_MODE_4 && _profile.fixFourPlayerCoalitionEval) {
        tacticalMoves.erase(
            std::remove_if(tacticalMoves.begin(), tacticalMoves.end(),
                           [&](const OctiMove &mv) {
                               return !octi::isTacticalMoveForSearch(
                                   scratchBoard, mode, turn, mv, true);
                           }),
            tacticalMoves.end());
    }
    this->appendExtraQuiesceMoves(
        scratchBoard, *game, mode, turn, qDepth, tacticalMoves);
    if (tacticalMoves.empty()) {
        if (useQsearchTt) {
            storeQuiesceTt(0, standPat, (standPat > origAlpha) ? 0 : 2, 0ULL);
        }
        return standPat;
    }

    std::size_t qCap = (_profile.quiesceBranchCap > 0)
        ? static_cast<std::size_t>(_profile.quiesceBranchCap)
        : tacticalMoves.size();
    std::vector<OctiMove> ordered = orderAndCapMoves(
        scratchBoard, tacticalMoves, turn, ttMoveKey, qCap, _profile, false,
        static_cast<SearchThreadState *>(nullptr), ply, true);

    int bestVal = standPat;
    std::uint64_t bestMoveKey = 0ULL;
    OctiGameSnapshot snap = game->captureSnapshot();

    for (const auto &mv : ordered) {
        ScopedPlyHook plyHook(_leafEvaluator, game, &snap, ply);
        try {
            plyHook.beforeMove(scratchBoard, mv);
            game->move(mv);
        } catch (...) {
            continue;
        }

        int val = 0;
        if (game->isGameOver()) {
            OctiPlayer w = game->getWinner();
            val = (w == PLAYER_UNDEF)
                ? drawTerminalScore(mode, state.rootTurn, turn, state.contemptCp)
                : (areAlliedPlayers(mode, w, turn)
                    ? (WIN_SCORE - (ply + 1))
                    : (-WIN_SCORE + (ply + 1)));
        } else {
            OctiPlayer nextTurn = game->getTurn();
            bool sameTeamNext = areAlliedPlayers(mode, turn, nextTurn);
            if (sameTeamNext) {
                val = quiesce(scratchBoard, qDepth + 1, ply + 1,
                              alpha, beta, turn, nodesVisited, deadlineMs,
                              timedOut, state);
            } else {
                OctiPlayer oppPerspective = (nextTurn != PLAYER_UNDEF) ? nextTurn :
                    ((turn == PLAYER_A || turn == PLAYER_C) ? PLAYER_B : PLAYER_A);
                val = -quiesce(scratchBoard, qDepth + 1, ply + 1,
                               -beta, -alpha, oppPerspective, nodesVisited,
                               deadlineMs, timedOut, state);
            }
        }

        plyHook.pop();

        if (timedOut) {
            break;
        }

        if (val > bestVal) {
            bestVal = val;
            bestMoveKey = mv.structuralKey();
        }
        if (val >= beta) {
            if (useQsearchTt) {
                storeQuiesceTt(qTtDepth, val, 1, bestMoveKey);
            }
            return beta;
        }
        if (val > alpha) {
            alpha = val;
        }
    }

    if (useQsearchTt && !timedOut) {
        storeQuiesceTt(qTtDepth, alpha, (alpha > origAlpha) ? 0 : 2, bestMoveKey);
    }

    return alpha;
}

// ---------------------------------------------------------------------------
// Negamax Search with Transposition Table
// ---------------------------------------------------------------------------

int OctiBotEngine::negamax(OctiBoard &scratchBoard,
                           int depth,
                           int ply,
                           int alpha,
                           int beta,
                           OctiPlayer currentPerspective,
                           std::uint64_t &nodesVisited,
                           long &deadlineMs,
                           bool &timedOut,
                           SearchThreadState &state,
                           bool allowNullMove)
{
    ++nodesVisited;
    recordBatchNodeVisit(nodesVisited, _liveNodesVisited);
    if ((nodesVisited & 63ULL) == 0ULL) {
        if (_stopSearch.load(std::memory_order_relaxed) ||
            isDeadlineExpired(deadlineMs, state.sharedDeadlineMs)) {
            timedOut = true;
            return evaluateLeafOrHeuristic(scratchBoard, currentPerspective, ply);
        }
    }

    OctiGame *game = scratchBoard.getGame();
    OctiGameMode mode = scratchBoard.getGameMode();
    if (game->isGameOver()) {
        OctiPlayer w = game->getWinner();
        if (w == PLAYER_UNDEF) {
            return drawTerminalScore(
                mode, state.rootTurn, currentPerspective, state.contemptCp);
        }
        return areAlliedPlayers(mode, w, currentPerspective)
            ? (WIN_SCORE - ply)
            : (-WIN_SCORE + ply);
    }

    if (depth <= 0) {
        if (_profile.maxQuiesceDepth > 0) {
            return quiesce(scratchBoard, 0, ply, alpha, beta, currentPerspective,
                           nodesVisited, deadlineMs, timedOut, state);
        }
        return evaluateLeafOrHeuristic(scratchBoard, currentPerspective, ply);
    }

    const bool useTtLock = (_profile.lazySmpThreads > 1);
    const bool useShallowTtMove = (_profile.usePvs ||
                                   _profile.useKillers ||
                                   _profile.useHistory ||
                                   _profile.lmrMinDepth > 0);
    std::uint64_t hashKey = computePositionHash(scratchBoard);
    const int npp = game->getNoProgressPlies();
    const int drawLimit = game->getNoProgressDrawLimit();
    const int maxPlies = game->getMaxPliesPerGame();
    const int curPly = (maxPlies > 0) ? game->getTotalPlies() : 0;
    std::uint64_t ttKey = hashKey;
    if (drawLimit > 0 &&
        (npp + depth >= drawLimit || npp >= std::max(1, drawLimit / 2))) {
        ttKey ^= static_cast<std::uint64_t>(npp) * 0x9E3779B97F4A7C15ULL;
    }
    if (maxPlies > 0 &&
        (curPly + depth >= maxPlies || curPly + 20 >= maxPlies)) {
        ttKey ^= static_cast<std::uint64_t>(curPly) * 0xBF58476D1CE4E5B9ULL;
    }
    std::size_t ttIdx = ttKey & _ttMask;
    std::uint64_t ttMoveKey = 0ULL;
    {
        std::unique_lock<std::mutex> lock(
            g_ttMutexes[ttIdx & (TT_MUTEX_COUNT - 1)].mtx, std::defer_lock);
        if (useTtLock) {
            lock.lock();
        }
        const TranspositionEntry &ttEntry = _tt[ttIdx];
        if (ttEntry.key == ttKey && ttEntry.depth > -128) {
            if (useShallowTtMove) {
                ttMoveKey = ttEntry.bestMoveKey;
            }
            if (ttEntry.depth >= depth) {
                int ttScore = ttEntry.score;
                if (ttScore >= WIN_SCORE - 1000) {
                    ttScore -= ply;
                } else if (ttScore <= -WIN_SCORE + 1000) {
                    ttScore += ply;
                }

                if (ttEntry.flag == 0) {
                    return ttScore;
                }
                if (ttEntry.flag == 1 && ttScore > alpha) {
                    alpha = ttScore;
                } else if (ttEntry.flag == 2 && ttScore < beta) {
                    beta = ttScore;
                }
                if (alpha >= beta) {
                    return ttScore;
                }
                ttMoveKey = ttEntry.bestMoveKey;
            }
        }
    }

    OctiPlayer turn = game->getTurn();
    const bool isOpenPvWindow = (_profile.usePvs && beta > alpha + 1) ||
                                (alpha > -INF_SCORE + 1 && beta > alpha + 1);

    // Null-Move Pruning (search-mode only, disabled in GAME_MODE_4, low-pod endgames, and near draw horizons)
    const int nmpR = std::max(1, _profile.nullMoveReduction);
    const bool nmpSafeR7 =
        (drawLimit == 0) ||
        (npp < drawLimit / 2 && npp + depth + nmpR + 1 < drawLimit);
    const bool nmpSafeMaxPlies =
        (maxPlies == 0) ||
        (curPly + depth + nmpR + 1 < maxPlies);
    if (allowNullMove &&
        _profile.nullMoveMinDepth > 0 &&
        mode != GAME_MODE_4 &&
        ply > 0 &&
        depth >= _profile.nullMoveMinDepth &&
        nmpSafeR7 &&
        nmpSafeMaxPlies &&
        !isOpenPvWindow &&
        beta < WIN_SCORE - 2000 &&
        beta > -WIN_SCORE + 2000) {
        bool canNullMoveMaterial = (game->getFreePods(turn) > 0);
        if (!canNullMoveMaterial) {
            int armedPods = 0;
            int bw = scratchBoard.getBoardWidth();
            int bh = scratchBoard.getBoardHeight();
            OctiPodType turnPodType = playerToPodType(turn);
            for (int y = 0; y < bh && armedPods < 2; ++y) {
                for (int x = 0; x < bw; ++x) {
                    const OctiSquare &sq = scratchBoard.squareAt(x, y);
                    for (int pi = 0; pi < sq.getNumPods(); ++pi) {
                        const OctiPod &pod = sq.getPodAt(pi);
                        if (pod.getType() == turnPodType && pod.getNumProngs() > 0) {
                            if (++armedPods >= 2) {
                                break;
                            }
                        }
                    }
                    if (armedPods >= 2) {
                        break;
                    }
                }
            }
            canNullMoveMaterial = (armedPods >= 2);
        }

        if (canNullMoveMaterial) {
            int staticEval = evaluateLeafOrHeuristic(
                scratchBoard, currentPerspective, ply);
            if (staticEval >= beta) {
                int r = std::max(1, _profile.nullMoveReduction);
                int nullDepth = std::max(0, depth - 1 - r);
                std::uint64_t nullHash = hashKey;
                if (game->makeNullMove(&nullHash)) {
                    ScopedPlyHook nullHook(_leafEvaluator, game, &nullHash, ply);
                    nullHook.afterPushNullMove(scratchBoard, ply + 1);
                    ++state.diag.nullMoveTries;
                    OctiPlayer oppTurn = game->getTurn();
                    int nullVal = -negamax(scratchBoard, nullDepth, ply + 1,
                                           -beta, -beta + 1, oppTurn,
                                           nodesVisited, deadlineMs, timedOut,
                                           state, false);
                    nullHook.pop();
                    if (timedOut) {
                        return staticEval;
                    }
                    if (nullVal >= beta) {
                        ++state.diag.nullMoveVerifications;
                        int verifyVal = negamax(scratchBoard, nullDepth, ply,
                                                beta - 1, beta, currentPerspective,
                                                nodesVisited, deadlineMs, timedOut,
                                                state, false);
                        if (timedOut) {
                            return staticEval;
                        }
                        if (verifyVal >= beta) {
                            ++state.diag.nullMoveCutoffs;
                            return beta;
                        }
                    }
                }
            }
        }
    }

    std::vector<OctiMove> rawMoves;
    this->generateSearchMoves(*game, turn, ply, rawMoves);
    if (rawMoves.empty()) {
        return evaluateLeafOrHeuristic(scratchBoard, currentPerspective, ply);
    }

    const bool inBaseThreat =
        isInImmediateBaseThreat(scratchBoard, turn, _profile.fixFourPlayerCoalitionEval);
    std::size_t maxBranch = (inBaseThreat || _profile.treeBranchCap <= 0)
        ? std::numeric_limits<std::size_t>::max()
        : static_cast<std::size_t>(_profile.treeBranchCap);
    std::vector<OctiMove> ordered = orderAndCapMoves(
        scratchBoard, rawMoves, turn, ttMoveKey, maxBranch, _profile,
        (ply <= _profile.compositeMoveMaxPly && depth >= 2),
        (_profile.useKillers || _profile.useHistory) ? &state : static_cast<SearchThreadState *>(nullptr),
        ply, false);
    const bool wasBranchCapped =
        !inBaseThreat &&
        (_profile.treeBranchCap > 0) &&
        (ordered.size() >= maxBranch) &&
        (rawMoves.size() > ordered.size());

    int origAlpha = alpha;
    int bestVal = -INF_SCORE;
    std::size_t bestIdx = 0;
    OctiGameSnapshot snap = game->captureSnapshot();

    const std::uint64_t killer0 = (_profile.useKillers && ply >= 0 && ply < MAX_SEARCH_PLY)
        ? state.killers[ply][0]
        : 0ULL;
    const std::uint64_t killer1 = (_profile.useKillers && ply >= 0 && ply < MAX_SEARCH_PLY)
        ? state.killers[ply][1]
        : 0ULL;
    const bool lmrEnabled = (_profile.lmrMinDepth > 0 &&
                             _profile.lmrMinMoveIndex > 0 &&
                             depth >= _profile.lmrMinDepth &&
                             (depth - 1) >= 2);
    const bool needMoveClass = (_profile.useKillers || _profile.useHistory || lmrEnabled);

    bool mateEscapeExpanded = false;
    for (std::size_t mvIdx = 0; ; ++mvIdx) {
        if (mvIdx >= ordered.size()) {
            if (!mateEscapeExpanded &&
                wasBranchCapped &&
                !timedOut &&
                alpha < beta &&
                bestVal <= -WIN_SCORE + 2000) {
                mateEscapeExpanded = true;
                const std::size_t prevCount = ordered.size();
                std::vector<OctiMove> fullOrdered = orderAndCapMoves(
                    scratchBoard, rawMoves, turn, ttMoveKey,
                    std::numeric_limits<std::size_t>::max(), _profile,
                    false,
                    (_profile.useKillers || _profile.useHistory)
                        ? &state
                        : static_cast<SearchThreadState *>(nullptr),
                    ply, false);
                for (auto &extraMv : fullOrdered) {
                    bool already = false;
                    for (std::size_t k = 0; k < prevCount; ++k) {
                        if (ordered[k] == extraMv) {
                            already = true;
                            break;
                        }
                    }
                    if (!already) {
                        ordered.push_back(std::move(extraMv));
                    }
                }
            }
            if (mvIdx >= ordered.size()) {
                break;
            }
        }
        const OctiMove &mv = ordered[mvIdx];
        const bool mvIsTactical = needMoveClass
            ? isTacticalMoveForSearch(
                  scratchBoard, mode, turn, mv, _profile.fixFourPlayerCoalitionEval)
            : false;
        const std::uint64_t mvKey = (lmrEnabled || (_profile.useKillers && !mvIsTactical) || (_profile.useHistory && !mvIsTactical))
            ? mv.structuralKey()
            : 0ULL;
        const bool mvIsKiller = (_profile.useKillers && mvKey != 0ULL &&
                                 (mvKey == killer0 || mvKey == killer1));

        ScopedPlyHook plyHook(_leafEvaluator, game, &snap, ply);
        try {
            plyHook.beforeMove(scratchBoard, mv);
            game->move(mv);
        } catch (...) {
            continue;
        }

        int val = 0;
        if (game->isGameOver()) {
            OctiPlayer w = game->getWinner();
            val = (w == PLAYER_UNDEF)
                ? drawTerminalScore(mode, state.rootTurn, turn, state.contemptCp)
                : (areAlliedPlayers(mode, w, turn)
                    ? (WIN_SCORE - (ply + 1))
                    : (-WIN_SCORE + (ply + 1)));
        } else {
            OctiPlayer nextTurn = game->getTurn();
            bool sameTeamNext = areAlliedPlayers(mode, turn, nextTurn);
            int childDepth = depth - 1;
            if (sameTeamNext) {
                if (_profile.usePvs && mvIdx > 0 && beta > alpha + 1) {
                    val = negamax(scratchBoard, childDepth, ply + 1,
                                  alpha, alpha + 1, turn, nodesVisited,
                                  deadlineMs, timedOut, state, true);
                    if (!timedOut && val > alpha) {
                        ++state.diag.pvsReSearches;
                        val = negamax(scratchBoard, childDepth, ply + 1,
                                      alpha, beta, turn, nodesVisited,
                                      deadlineMs, timedOut, state, true);
                    }
                } else {
                    val = negamax(scratchBoard, childDepth, ply + 1,
                                  alpha, beta, turn, nodesVisited,
                                  deadlineMs, timedOut, state, true);
                }
            } else {
                OctiPlayer oppPerspective = (nextTurn != PLAYER_UNDEF) ? nextTurn :
                    ((turn == PLAYER_A || turn == PLAYER_C) ? PLAYER_B : PLAYER_A);

                int lmrRed = 0;
                if (lmrEnabled &&
                    !mateEscapeExpanded &&
                    std::abs(alpha) < WIN_SCORE - 2000 &&
                    mvIdx >= static_cast<std::size_t>(_profile.lmrMinMoveIndex) &&
                    (ttMoveKey == 0ULL || mvKey != ttMoveKey) &&
                    !mvIsTactical &&
                    !mvIsKiller) {
                    lmrRed = 1;
                    if (depth >= _profile.lmrMinDepth + 2 &&
                        mvIdx >= static_cast<std::size_t>(_profile.lmrMinMoveIndex) * 3) {
                        lmrRed = 2;
                    }
                    lmrRed = std::min(lmrRed, childDepth - 1);
                }

                if (lmrRed > 0) {
                    lmrRed = this->adjustLmrReduction(
                        scratchBoard, mode, turn, depth, ply, mvIdx, mv,
                        mvIsTactical, mvIsKiller, lmrRed);
                    lmrRed = std::clamp(lmrRed, 0, childDepth - 1);
                }

                if (lmrRed > 0) {
                    ++state.diag.lmrReductions;
                    val = -negamax(scratchBoard, childDepth - lmrRed, ply + 1,
                                   -(alpha + 1), -alpha, oppPerspective,
                                   nodesVisited, deadlineMs, timedOut, state, true);
                    if (!timedOut && val > alpha) {
                        ++state.diag.lmrReSearches;
                        if (_profile.usePvs && mvIdx > 0 && beta > alpha + 1) {
                            val = -negamax(scratchBoard, childDepth, ply + 1,
                                           -(alpha + 1), -alpha, oppPerspective,
                                           nodesVisited, deadlineMs, timedOut, state, true);
                            if (!timedOut && val > alpha) {
                                ++state.diag.pvsReSearches;
                                val = -negamax(scratchBoard, childDepth, ply + 1,
                                               -beta, -alpha, oppPerspective,
                                               nodesVisited, deadlineMs, timedOut, state, true);
                            }
                        } else {
                            val = -negamax(scratchBoard, childDepth, ply + 1,
                                           -beta, -alpha, oppPerspective,
                                           nodesVisited, deadlineMs, timedOut, state, true);
                        }
                    }
                } else if (_profile.usePvs && mvIdx > 0 && beta > alpha + 1) {
                    val = -negamax(scratchBoard, childDepth, ply + 1,
                                   -(alpha + 1), -alpha, oppPerspective,
                                   nodesVisited, deadlineMs, timedOut, state, true);
                    if (!timedOut && val > alpha) {
                        ++state.diag.pvsReSearches;
                        val = -negamax(scratchBoard, childDepth, ply + 1,
                                       -beta, -alpha, oppPerspective,
                                       nodesVisited, deadlineMs, timedOut, state, true);
                    }
                } else {
                    val = -negamax(scratchBoard, childDepth, ply + 1,
                                   -beta, -alpha, oppPerspective,
                                   nodesVisited, deadlineMs, timedOut, state, true);
                }
            }
        }

        plyHook.pop();

        if (timedOut) {
            break;
        }

        if (val > bestVal) {
            bestVal = val;
            bestIdx = mvIdx;
        }
        if (val > alpha) {
            alpha = val;
        }
        if (alpha >= beta) {
            if (!mvIsTactical && mvKey != 0ULL) {
                if (_profile.useKillers && ply >= 0 && ply < MAX_SEARCH_PLY) {
                    if (state.killers[ply][0] != mvKey) {
                        state.killers[ply][1] = state.killers[ply][0];
                        state.killers[ply][0] = mvKey;
                        ++state.diag.killerUpdates;
                    }
                }
                if (_profile.useHistory) {
                    int pSlot = static_cast<int>(turn);
                    if (pSlot >= 0 && pSlot < 5) {
                        int bonus = std::min(depth * depth, 400);
                        std::int32_t &hEntry =
                            state.history[pSlot][historyBucketForMoveKey(mvKey)];
                        hEntry += bonus - (hEntry * bonus) / MAX_HISTORY_VAL;
                        ++state.diag.historyUpdates;
                    }
                }
            }
            break;
        }
    }

    if (!timedOut && bestVal > -INF_SCORE) {
        const std::uint64_t bestMoveKey = ordered[bestIdx].structuralKey();
        std::unique_lock<std::mutex> lock(
            g_ttMutexes[ttIdx & (TT_MUTEX_COUNT - 1)].mtx, std::defer_lock);
        if (useTtLock) {
            lock.lock();
        }
        TranspositionEntry &ttEntry = _tt[ttIdx];
        if (ttEntry.key == 0 || depth >= static_cast<int>(ttEntry.depth) - 1) {
            const bool preserveExistingMove =
                useShallowTtMove &&
                bestVal <= origAlpha &&
                ttEntry.key == ttKey &&
                ttEntry.bestMoveKey != 0ULL;
            ttEntry.key = ttKey;
            ttEntry.depth = static_cast<std::int16_t>(depth);
            int storeScore = bestVal;
            if (storeScore >= WIN_SCORE - 1000) {
                storeScore += ply;
            } else if (storeScore <= -WIN_SCORE + 1000) {
                storeScore -= ply;
            }
            ttEntry.score = storeScore;
            if (!preserveExistingMove) {
                ttEntry.bestMoveKey = bestMoveKey;
            }
            if (bestVal <= origAlpha) {
                ttEntry.flag = 2;
            } else if (bestVal >= beta) {
                ttEntry.flag = 1;
            } else {
                ttEntry.flag = 0;
            }
        }
    }

    return bestVal;
}

// ---------------------------------------------------------------------------
// chooseMove with Multi-Core Lazy SMP
// ---------------------------------------------------------------------------

std::string OctiBotEngine::chooseMove(const OctiBoard &board,
                                      BotSearchStats *outStats,
                                      SearchIterationCallback iterCb)
{
    ensureTranspositionTableSize();
    _lastDiagnostics = BotSearchDiagnostics();
    _liveDepthReached.store(0, std::memory_order_relaxed);
    _liveNodesVisited.store(0, std::memory_order_relaxed);
    _liveBestScore.store(0, std::memory_order_relaxed);

    if (outStats) {
        *outStats = BotSearchStats();
    }

    const OctiGame *srcGame = board.getGame();
    if (!srcGame || !srcGame->isGameStarted() || srcGame->isGameOver() ||
        srcGame->getTurn() == PLAYER_UNDEF) {
        return "";
    }

    long startMs = steadyClockMs();
    long deadlineMs = startMs + _timeBudgetMs;

    const std::string rootFen = board.toPositionString();
    const int rootNoProgressPlies = srcGame->getNoProgressPlies();
    const int rootNoProgressDrawLimit = srcGame->getNoProgressDrawLimit();
    const int rootMaxPliesPerGame = srcGame->getMaxPliesPerGame();
    const int rootBasePlyCount = srcGame->getTotalPlies();
    OctiBoard scratchBoard;
    scratchBoard.suppressBoardUpdateNotification(true);
    scratchBoard.fromPositionString(rootFen);
    OctiGame *game = scratchBoard.getGame();
    if (!game) {
        return "";
    }
    game->setNoProgressPlies(rootNoProgressPlies);
    game->setNoProgressDrawLimit(rootNoProgressDrawLimit);
    game->setMaxPliesPerGame(rootMaxPliesPerGame);
    game->setBasePlyCount(rootBasePlyCount);
    game->setSearchMode(true);

    std::vector<OctiMove> legalMoves = game->generateLegalMoves();
    if (legalMoves.empty()) {
        return "";
    }

    OctiPlayer rootTurn = game->getTurn();
    OctiGameMode mode = scratchBoard.getGameMode();
    std::uint64_t nodesVisited = 0;

    // 1. Check for immediate 1-ply victory across ALL legal moves first
    OctiGameSnapshot rootSnap = game->captureSnapshot();
    for (const auto &mv : legalMoves) {
        ++nodesVisited;
        recordBatchNodeVisit(nodesVisited, _liveNodesVisited);
        try {
            game->move(mv);
            if (game->isGameOver() &&
                areAlliedPlayers(mode, game->getWinner(), rootTurn)) {
                game->restoreSnapshot(rootSnap);
                _liveNodesVisited.fetch_add(unbatchedNodeRemainder(nodesVisited),
                                            std::memory_order_relaxed);
                std::uint64_t totalNodes =
                    _liveNodesVisited.load(std::memory_order_relaxed);
                _liveDepthReached.store(1, std::memory_order_relaxed);
                _liveBestScore.store(WIN_SCORE, std::memory_order_relaxed);
                if (outStats) {
                    outStats->depthReached = 1;
                    outStats->nodesVisited = totalNodes;
                    outStats->bestScore = WIN_SCORE;
                    outStats->elapsedMs = std::max(0L, steadyClockMs() - startMs);
                }
                return mv.asString();
            }
        } catch (...) {
        }
        game->restoreSnapshot(rootSnap);
    }

    // 1b. Immediate return when strictly one legal move exists (avoids wasting
    //     full thinking budget or spawning Lazy SMP threads on forced turns).
    if (legalMoves.size() == 1u) {
        _liveNodesVisited.fetch_add(unbatchedNodeRemainder(nodesVisited),
                                    std::memory_order_relaxed);
        std::uint64_t totalNodes =
            _liveNodesVisited.load(std::memory_order_relaxed);
        _liveDepthReached.store(1, std::memory_order_relaxed);
        _liveBestScore.store(0, std::memory_order_relaxed);
        if (outStats) {
            outStats->depthReached = 1;
            outStats->nodesVisited = totalNodes;
            outStats->bestScore = 0;
            outStats->elapsedMs = std::max(0L, steadyClockMs() - startMs);
        }
        return legalMoves[0].asString();
    }

    // 2. Probe precomputed Zobrist opening playbook if enabled
    if (_profile.useOpeningBook) {
        std::string bookMove;
        int bookScore = 0;
        int bookDepth = 0;
        if (probeOpeningBook(scratchBoard, bookMove, &bookScore, &bookDepth)) {
            _liveDepthReached.store(bookDepth, std::memory_order_relaxed);
            _liveNodesVisited.store(1, std::memory_order_relaxed);
            _liveBestScore.store(bookScore, std::memory_order_relaxed);
            if (outStats) {
                outStats->depthReached = bookDepth;
                outStats->nodesVisited = 1;
                outStats->bestScore = bookScore;
                outStats->elapsedMs = std::max(0L, steadyClockMs() - startMs);
            }
            return bookMove;
        }
    }

    std::vector<OctiMove> searchMoves;
    this->generateSearchMoves(*game, rootTurn, 0, searchMoves);
    if (searchMoves.empty()) {
        searchMoves = legalMoves;
    }

    const bool rootInBaseThreat =
        isInImmediateBaseThreat(scratchBoard, rootTurn, _profile.fixFourPlayerCoalitionEval);
    std::size_t rootCap = (rootInBaseThreat || _profile.rootBranchCap <= 0)
        ? std::numeric_limits<std::size_t>::max()
        : static_cast<std::size_t>(_profile.rootBranchCap);
    std::vector<OctiMove> rootCandidates = orderAndCapMoves(
        scratchBoard, searchMoves, rootTurn, 0ULL, rootCap, _profile,
        (_profile.compositeMoveMaxPly >= 0),
        static_cast<SearchThreadState *>(nullptr), 0, false);
    bool rootExpandedAllMoves = rootInBaseThreat ||
                                (_profile.rootBranchCap <= 0) ||
                                (rootCandidates.size() < rootCap) ||
                                (searchMoves.size() <= rootCandidates.size());
    auto expandRootCandidatesIfMate = [&](std::vector<OctiMove> &cands) -> bool {
        if (rootExpandedAllMoves) {
            return false;
        }
        rootExpandedAllMoves = true;
        std::vector<OctiMove> fullRoot = orderAndCapMoves(
            scratchBoard, searchMoves, rootTurn, 0ULL,
            std::numeric_limits<std::size_t>::max(), _profile,
            false, static_cast<SearchThreadState *>(nullptr), 0, false);
        const std::size_t prevCount = cands.size();
        for (auto &extraMv : fullRoot) {
            bool already = false;
            for (std::size_t k = 0; k < prevCount; ++k) {
                if (cands[k] == extraMv) {
                    already = true;
                    break;
                }
            }
            if (!already) {
                cands.push_back(std::move(extraMv));
            }
        }
        return cands.size() > prevCount;
    };

    std::string bestMoveStr = rootCandidates[0].asString();
    int bestScore = -INF_SCORE;
    int maxTargetDepth = _profile.maxSearchDepth;
    int completedDepth = 0;

    const int effContemptCp = clampDrawContemptCp(_profile.contemptCp);
    const int rootTeam = rootTeamIndexForPlayer(mode, rootTurn);
    if (effContemptCp != 0 && _lastSearchRootTeam >= 0 && rootTeam >= 0 &&
        _lastSearchRootTeam != rootTeam) {
        clearTranspositionTable();
    }
    _lastSearchRootTeam = rootTeam;

    std::atomic<long> sharedDeadlineMs{deadlineMs};
    std::unique_ptr<SearchThreadState> mainState = std::make_unique<SearchThreadState>();
    mainState->sharedDeadlineMs = &sharedDeadlineMs;
    mainState->rootTurn = rootTurn;
    mainState->contemptCp = effContemptCp;
    std::vector<std::unique_ptr<SearchThreadState>> helperStates;

    // Lazy SMP: spawn helper threads if budget >= 500ms and lazySmpThreads > 1
    _stopSearch.store(false, std::memory_order_relaxed);
    std::unique_ptr<SearchThreadAffinityScope> mainAffinityGuard;
    std::vector<std::thread> helpers;

    if (_timeBudgetMs >= 500 && _profile.lazySmpThreads > 1) {
        unsigned int hw = std::thread::hardware_concurrency();
        int numThreads = effectiveMaxSearchThreads(_profile.lazySmpThreads, hw);
        if (numThreads > 1) {
            helperStates.reserve(static_cast<std::size_t>(numThreads - 1));
            for (int t = 1; t < numThreads; ++t) {
                auto hs = std::make_unique<SearchThreadState>();
                hs->sharedDeadlineMs = &sharedDeadlineMs;
                hs->rootTurn = rootTurn;
                hs->contemptCp = effContemptCp;
                helperStates.push_back(std::move(hs));
            }
            const std::vector<OctiMove> initialCandidates = rootCandidates;
            const bool diversifyHelpers = _profile.lazySmpDiversifyHelpers;

            for (int t = 1; t < numThreads; ++t) {
                SearchThreadState *hState = helperStates[static_cast<std::size_t>(t - 1)].get();
                if (!diversifyHelpers) {
                    int depthOffset = (t % 2 == 1) ? 1 : 2;
                    helpers.emplace_back([this, rootFen, rootNoProgressPlies,
                                          rootNoProgressDrawLimit, rootMaxPliesPerGame,
                                          rootBasePlyCount, deadlineMs, depthOffset,
                                          t, numThreads, maxTargetDepth, rootTurn, hState]() {
                        auto helperAffinityGuard = enterSearchThreadAffinity(t, numThreads);
                        OctiBoard threadBoard;
                        threadBoard.suppressBoardUpdateNotification(true);
                        threadBoard.fromPositionString(rootFen);
                        OctiGame *tGame = threadBoard.getGame();
                        if (!tGame) return;
                        tGame->setNoProgressPlies(rootNoProgressPlies);
                        tGame->setNoProgressDrawLimit(rootNoProgressDrawLimit);
                        tGame->setMaxPliesPerGame(rootMaxPliesPerGame);
                        tGame->setBasePlyCount(rootBasePlyCount);
                        tGame->setSearchMode(true);
                        if (_leafEvaluator != nullptr) {
                            _leafEvaluator->onSearchRoot(threadBoard);
                        }
                        std::uint64_t tNodes = 0;
                        long localDeadlineMs = deadlineMs;

                        for (int d = 1 + depthOffset;
                             d <= maxTargetDepth && !_stopSearch.load(std::memory_order_relaxed);
                             ++d) {
                            if (isDeadlineExpired(localDeadlineMs, hState->sharedDeadlineMs) ||
                                _stopSearch.load(std::memory_order_relaxed)) {
                                break;
                            }
                            bool tTimedOut = false;
                            negamax(threadBoard, d, 0, -INF_SCORE, INF_SCORE,
                                    rootTurn, tNodes, localDeadlineMs, tTimedOut, *hState, true);
                            if (tTimedOut || isDeadlineExpired(localDeadlineMs, hState->sharedDeadlineMs)) break;
                        }
                        _liveNodesVisited.fetch_add(unbatchedNodeRemainder(tNodes),
                                                    std::memory_order_relaxed);
                    });
                } else {
                    helpers.emplace_back([this, rootFen, rootNoProgressPlies,
                                          rootNoProgressDrawLimit, rootMaxPliesPerGame,
                                          rootBasePlyCount, initialCandidates, deadlineMs,
                                          t, numThreads, maxTargetDepth, rootTurn, mode, hState]() {
                        auto helperAffinityGuard = enterSearchThreadAffinity(t, numThreads);
                        OctiBoard threadBoard;
                        threadBoard.suppressBoardUpdateNotification(true);
                        threadBoard.fromPositionString(rootFen);
                        OctiGame *tGame = threadBoard.getGame();
                        if (!tGame || initialCandidates.empty()) return;
                        tGame->setNoProgressPlies(rootNoProgressPlies);
                        tGame->setNoProgressDrawLimit(rootNoProgressDrawLimit);
                        tGame->setMaxPliesPerGame(rootMaxPliesPerGame);
                        tGame->setBasePlyCount(rootBasePlyCount);
                        tGame->setSearchMode(true);
                        if (_leafEvaluator != nullptr) {
                            _leafEvaluator->onSearchRoot(threadBoard);
                        }
                        OctiGameSnapshot tRootSnap = tGame->captureSnapshot();
                        std::uint64_t tNodes = 0;
                        long localDeadlineMs = deadlineMs;

                        int startD = std::min(maxTargetDepth, 1 + ((t - 1) % 4));
                        for (int d = startD;
                             d <= maxTargetDepth && !_stopSearch.load(std::memory_order_relaxed);
                             ++d) {
                            if (isDeadlineExpired(localDeadlineMs, hState->sharedDeadlineMs) ||
                                _stopSearch.load(std::memory_order_relaxed)) {
                                break;
                            }
                            int tAlpha = -INF_SCORE;
                            int tBeta = INF_SCORE;
                            bool tTimedOut = false;
                            for (std::size_t s = 0;
                                 s < initialCandidates.size() &&
                                 !_stopSearch.load(std::memory_order_relaxed);
                                 ++s) {
                                if (isDeadlineExpired(localDeadlineMs, hState->sharedDeadlineMs)) {
                                    tTimedOut = true;
                                    break;
                                }
                                const OctiMove &mv =
                                    initialCandidates[(static_cast<std::size_t>(t) + s) %
                                                      initialCandidates.size()];
                                ScopedPlyHook rootPlyHook(_leafEvaluator, tGame, &tRootSnap, 0);
                                try {
                                    rootPlyHook.beforeMove(threadBoard, mv);
                                    tGame->move(mv);
                                } catch (...) {
                                    continue;
                                }

                                int score = 0;
                                if (tGame->isGameOver()) {
                                    OctiPlayer w = tGame->getWinner();
                                    score = (w == PLAYER_UNDEF)
                                        ? drawTerminalScore(
                                              mode, rootTurn, rootTurn, hState->contemptCp)
                                        : (areAlliedPlayers(mode, w, rootTurn)
                                            ? (WIN_SCORE - 1)
                                            : (-WIN_SCORE + 1));
                                } else {
                                    OctiPlayer nextTurn = tGame->getTurn();
                                    bool sameTeamNext = areAlliedPlayers(mode, rootTurn, nextTurn);
                                    if (sameTeamNext) {
                                        if (_profile.usePvs && s > 0 &&
                                            tAlpha > -INF_SCORE && tBeta > tAlpha + 1) {
                                            score = negamax(threadBoard, d - 1, 1,
                                                            tAlpha, tAlpha + 1, rootTurn,
                                                            tNodes, localDeadlineMs, tTimedOut, *hState, true);
                                            if (!tTimedOut && score > tAlpha) {
                                                ++hState->diag.pvsReSearches;
                                                score = negamax(threadBoard, d - 1, 1,
                                                                tAlpha, tBeta, rootTurn,
                                                                tNodes, localDeadlineMs, tTimedOut, *hState, true);
                                            }
                                        } else {
                                            score = negamax(threadBoard, d - 1, 1,
                                                            tAlpha, tBeta, rootTurn,
                                                            tNodes, localDeadlineMs, tTimedOut, *hState, true);
                                        }
                                    } else {
                                        OctiPlayer oppPerspective = (nextTurn != PLAYER_UNDEF) ? nextTurn :
                                            ((rootTurn == PLAYER_A || rootTurn == PLAYER_C) ? PLAYER_B : PLAYER_A);
                                        if (_profile.usePvs && s > 0 &&
                                            tAlpha > -INF_SCORE && tBeta > tAlpha + 1) {
                                            score = -negamax(threadBoard, d - 1, 1,
                                                             -(tAlpha + 1), -tAlpha, oppPerspective,
                                                             tNodes, localDeadlineMs, tTimedOut, *hState, true);
                                            if (!tTimedOut && score > tAlpha) {
                                                ++hState->diag.pvsReSearches;
                                                score = -negamax(threadBoard, d - 1, 1,
                                                                 -tBeta, -tAlpha, oppPerspective,
                                                                 tNodes, localDeadlineMs, tTimedOut, *hState, true);
                                            }
                                        } else {
                                            score = -negamax(threadBoard, d - 1, 1,
                                                             -tBeta, -tAlpha, oppPerspective,
                                                             tNodes, localDeadlineMs, tTimedOut, *hState, true);
                                        }
                                    }
                                }

                                rootPlyHook.pop();
                                if (tTimedOut) break;
                                if (score > tAlpha) {
                                    tAlpha = score;
                                }
                            }
                            if (tTimedOut || isDeadlineExpired(localDeadlineMs, hState->sharedDeadlineMs)) break;
                        }
                        _liveNodesVisited.fetch_add(unbatchedNodeRemainder(tNodes),
                                                    std::memory_order_relaxed);
                    });
                }
            }
            mainAffinityGuard = enterSearchThreadAffinity(0, numThreads);
        }
    }

    auto searchSingleRootMove = [&](const OctiMove &mv,
                                    int d,
                                    std::size_t mvIdx,
                                    int alpha,
                                    int beta,
                                    bool &timedOut,
                                    int &outScore) -> bool {
        ScopedPlyHook rootPlyHook(_leafEvaluator, game, &rootSnap, 0);
        try {
            rootPlyHook.beforeMove(scratchBoard, mv);
            game->move(mv);
        } catch (...) {
            return false;
        }

        int score = 0;
        if (game->isGameOver()) {
            OctiPlayer w = game->getWinner();
            score = (w == PLAYER_UNDEF)
                ? drawTerminalScore(mode, rootTurn, rootTurn, effContemptCp)
                : (areAlliedPlayers(mode, w, rootTurn)
                    ? (WIN_SCORE - 1)
                    : (-WIN_SCORE + 1));
        } else {
            OctiPlayer nextTurn = game->getTurn();
            bool sameTeamNext = areAlliedPlayers(mode, rootTurn, nextTurn);
            const bool rootNullWin = (_profile.usePvs &&
                                      _profile.rootScoreJitter == 0 &&
                                      mvIdx > 0 &&
                                      alpha > -INF_SCORE &&
                                      beta > alpha + 1);
            if (sameTeamNext) {
                if (rootNullWin) {
                    score = negamax(scratchBoard, d - 1, 1,
                                    alpha, alpha + 1, rootTurn, nodesVisited,
                                    deadlineMs, timedOut, *mainState, true);
                    if (!timedOut && score > alpha) {
                        ++mainState->diag.pvsReSearches;
                        score = negamax(scratchBoard, d - 1, 1,
                                        alpha, beta, rootTurn, nodesVisited,
                                        deadlineMs, timedOut, *mainState, true);
                    }
                } else {
                    score = negamax(scratchBoard, d - 1, 1,
                                    alpha, beta, rootTurn, nodesVisited,
                                    deadlineMs, timedOut, *mainState, true);
                }
            } else {
                OctiPlayer oppPerspective = (nextTurn != PLAYER_UNDEF) ? nextTurn :
                    ((rootTurn == PLAYER_A || rootTurn == PLAYER_C) ? PLAYER_B : PLAYER_A);
                if (rootNullWin) {
                    score = -negamax(scratchBoard, d - 1, 1,
                                     -(alpha + 1), -alpha, oppPerspective, nodesVisited,
                                     deadlineMs, timedOut, *mainState, true);
                    if (!timedOut && score > alpha) {
                        ++mainState->diag.pvsReSearches;
                        score = -negamax(scratchBoard, d - 1, 1,
                                         -beta, -alpha, oppPerspective, nodesVisited,
                                         deadlineMs, timedOut, *mainState, true);
                    }
                } else {
                    score = -negamax(scratchBoard, d - 1, 1,
                                     -beta, -alpha, oppPerspective, nodesVisited,
                                     deadlineMs, timedOut, *mainState, true);
                }
            }
        }

        rootPlyHook.pop();
        outScore = score;
        return true;
    };

    if (_leafEvaluator != nullptr) {
        _leafEvaluator->onSearchRoot(scratchBoard);
    }

    std::string prevBestMoveStr;
    int prevBestScore = -INF_SCORE;
    int stableBestDepths = 0;

    for (int d = 1; d <= maxTargetDepth; ++d) {
        const long iterStartMs = steadyClockMs();
        bool timedOut = false;
        std::string iterBestMove = bestMoveStr;
        int iterBestScore = -INF_SCORE;

        const bool useAspiration = (d >= 2 &&
                                    _profile.aspirationWindowCp > 0 &&
                                    _profile.rootScoreJitter == 0 &&
                                    bestScore > -WIN_SCORE + 2000 &&
                                    bestScore < WIN_SCORE - 2000);

        if (!useAspiration) {
            int alpha = -INF_SCORE;
            int beta = INF_SCORE;
            for (std::size_t mvIdx = 0; ; ++mvIdx) {
                if (mvIdx >= rootCandidates.size()) {
                    if (!timedOut && iterBestScore <= -WIN_SCORE + 2000) {
                        (void)expandRootCandidatesIfMate(rootCandidates);
                    }
                    if (mvIdx >= rootCandidates.size()) {
                        break;
                    }
                }
                const OctiMove &mv = rootCandidates[mvIdx];
                int score = 0;
                if (!searchSingleRootMove(mv, d, mvIdx, alpha, beta, timedOut, score)) {
                    continue;
                }
                if (timedOut) {
                    break;
                }
                if (score > alpha) {
                    if (_profile.rootScoreJitter > 0 && std::abs(score) < WIN_SCORE / 2) {
                        int half = _profile.rootScoreJitter;
                        int jitter = static_cast<int>(nextRandom() % (2 * half + 1)) - half;
                        score += jitter;
                    }
                    iterBestScore = score;
                    iterBestMove = mv.asString();
                    alpha = score;
                }
            }
        } else {
            int delta = _profile.aspirationWindowCp;
            int aspAlpha = std::max(-INF_SCORE, bestScore - delta);
            int aspBeta = std::min(INF_SCORE, bestScore + delta);
            int widenCount = 0;
            std::vector<OctiMove> aspCandidates = rootCandidates;

            while (true) {
                int alpha = aspAlpha;
                int beta = aspBeta;
                std::string passBestMove = aspCandidates[0].asString();
                int passBestScore = -INF_SCORE;
                std::size_t passBestIdx = 0;

                for (std::size_t mvIdx = 0; ; ++mvIdx) {
                    if (mvIdx >= aspCandidates.size()) {
                        if (!timedOut &&
                            alpha < beta &&
                            aspAlpha <= -WIN_SCORE + 2000 &&
                            passBestScore <= -WIN_SCORE + 2000) {
                            (void)expandRootCandidatesIfMate(aspCandidates);
                        }
                        if (mvIdx >= aspCandidates.size()) {
                            break;
                        }
                    }
                    const OctiMove &mv = aspCandidates[mvIdx];
                    int score = 0;
                    if (!searchSingleRootMove(mv, d, mvIdx, alpha, beta, timedOut, score)) {
                        continue;
                    }
                    if (timedOut) {
                        break;
                    }
                    if (score > passBestScore) {
                        passBestScore = score;
                        passBestMove = mv.asString();
                        passBestIdx = mvIdx;
                    }
                    if (score > alpha) {
                        alpha = score;
                    }
                    if (alpha >= beta) {
                        break;
                    }
                }

                if (timedOut) {
                    break;
                }

                if (passBestScore <= aspAlpha && aspAlpha > -INF_SCORE) {
                    ++mainState->diag.aspirationFailLows;
                    ++mainState->diag.aspirationReSearches;
                    ++widenCount;
                    if (widenCount >= 3 || aspAlpha - delta <= -WIN_SCORE) {
                        aspAlpha = -INF_SCORE;
                    } else {
                        aspAlpha = std::max(-INF_SCORE, aspAlpha - delta);
                        delta *= 2;
                    }
                    continue;
                }

                if (passBestScore >= aspBeta && aspBeta < INF_SCORE) {
                    if (passBestIdx > 0 && passBestIdx < aspCandidates.size()) {
                        std::rotate(aspCandidates.begin(),
                                    aspCandidates.begin() + static_cast<std::ptrdiff_t>(passBestIdx),
                                    aspCandidates.begin() + static_cast<std::ptrdiff_t>(passBestIdx) + 1);
                    }
                    ++mainState->diag.aspirationFailHighs;
                    ++mainState->diag.aspirationReSearches;
                    ++widenCount;
                    if (widenCount >= 3 || aspBeta + delta >= WIN_SCORE) {
                        aspBeta = INF_SCORE;
                    } else {
                        aspBeta = std::min(INF_SCORE, aspBeta + delta);
                        delta *= 2;
                    }
                    continue;
                }

                iterBestScore = passBestScore;
                iterBestMove = passBestMove;
                rootCandidates = std::move(aspCandidates);
                break;
            }
        }

        bool hitTimedSoftStop = false;
        if (!timedOut || d == 1) {
            const bool hadPrevCompleted = (completedDepth >= 1 && !prevBestMoveStr.empty());
            const int priorCompletedBestScore = prevBestScore;
            bestMoveStr = iterBestMove;
            bestScore = iterBestScore;
            completedDepth = d;
            _liveDepthReached.store(completedDepth, std::memory_order_relaxed);
            _liveBestScore.store(bestScore, std::memory_order_relaxed);
            if (outStats) {
                outStats->depthReached = completedDepth;
                outStats->nodesVisited =
                    _liveNodesVisited.load(std::memory_order_relaxed) +
                    unbatchedNodeRemainder(nodesVisited);
                outStats->bestScore = bestScore;
                outStats->elapsedMs = std::max(0L, steadyClockMs() - startMs);
            }
            std::uint64_t bestRootKey = OctiMove(bestMoveStr).structuralKey();
            auto it = std::find_if(rootCandidates.begin(), rootCandidates.end(),
                                   [&](const OctiMove &m) {
                                       return m.structuralKey() == bestRootKey;
                                   });
            if (it != rootCandidates.end() && it != rootCandidates.begin()) {
                std::rotate(rootCandidates.begin(), it, it + 1);
            }

            if (!timedOut) {
                const bool pvChanged =
                    (hadPrevCompleted && bestMoveStr != prevBestMoveStr);
                if (hadPrevCompleted && !pvChanged) {
                    ++stableBestDepths;
                } else {
                    stableBestDepths = 1;
                }
                prevBestMoveStr = bestMoveStr;
                prevBestScore = bestScore;

                if (iterCb) {
                    const long nowAfterIterMs = steadyClockMs();
                    const std::uint64_t totalNodesNow =
                        _liveNodesVisited.load(std::memory_order_relaxed) +
                        unbatchedNodeRemainder(nodesVisited);
                    SearchIterationProgress progress;
                    progress.depth = completedDepth;
                    progress.nodes = totalNodesNow;
                    progress.bestScore = bestScore;
                    progress.bestMove = bestMoveStr;
                    progress.bestMoveKey = bestRootKey;
                    progress.elapsedMs =
                        std::max<std::int64_t>(0, nowAfterIterMs - startMs);
                    progress.iterElapsedMs =
                        std::max<std::int64_t>(0, nowAfterIterMs - iterStartMs);
                    progress.currentBudgetMs =
                        (deadlineMs < std::numeric_limits<long>::max())
                            ? std::max<std::int64_t>(0, deadlineMs - startMs)
                            : static_cast<std::int64_t>(_timeBudgetMs);
                    progress.isMateScore = (std::abs(bestScore) >= WIN_SCORE - 2000);
                    progress.isLosingMate = (bestScore <= -WIN_SCORE + 2000);
                    progress.pvChanged = pvChanged;
                    progress.top2GapRatio = -1.0f;

                    const SearchClockAction action = iterCb(progress);
                    if (action.decision == SearchClockDecision::STOP_NOW) {
                        hitTimedSoftStop = true;
                        if (outStats) {
                            outStats->stoppedBySoftStop = true;
                        }
                    } else if (action.decision == SearchClockDecision::EXTEND_BUDGET) {
                        const std::int64_t activeBudgetNow =
                            (deadlineMs < std::numeric_limits<long>::max())
                                ? std::max<std::int64_t>(0, deadlineMs - startMs)
                                : static_cast<std::int64_t>(_timeBudgetMs);
                        if (action.newBudgetMs > activeBudgetNow) {
                            const std::int64_t maxDelta = static_cast<std::int64_t>(
                                std::numeric_limits<long>::max() - startMs);
                            const long newDeadlineMs = startMs + static_cast<long>(
                                std::min<std::int64_t>(action.newBudgetMs, maxDelta));
                            deadlineMs = newDeadlineMs;
                            sharedDeadlineMs.store(newDeadlineMs,
                                                   std::memory_order_relaxed);
                            if (outStats) {
                                ++outStats->clockExtensionCount;
                                outStats->extendedBudgetMs = action.newBudgetMs;
                            }
                        }
                    }
                } else if (_profile.timedSoftStop &&
                           _timeBudgetMs > 0 &&
                           deadlineMs < std::numeric_limits<long>::max() &&
                           completedDepth >= 4 &&
                           bestScore > -WIN_SCORE + 2000 &&
                           (!hadPrevCompleted || bestScore >= priorCompletedBestScore - 150)) {
                    const long nowAfterIterMs = steadyClockMs();
                    const std::int64_t elapsedMs = std::max<std::int64_t>(0, nowAfterIterMs - startMs);
                    const std::int64_t lastIterElapsedMs = std::max<std::int64_t>(0, nowAfterIterMs - iterStartMs);
                    const std::int64_t remainingMs =
                        (deadlineMs < std::numeric_limits<long>::max())
                            ? std::max<std::int64_t>(0, deadlineMs - nowAfterIterMs)
                            : std::numeric_limits<std::int64_t>::max();
                    const std::int64_t budgetMs64 = std::max<std::int64_t>(1, _timeBudgetMs);
                    const bool nextIterUnlikely =
                        (lastIterElapsedMs >= 50) &&
                        (remainingMs < lastIterElapsedMs * 2 ||
                         (elapsedMs >= (budgetMs64 * 60) / 100 && stableBestDepths >= 2));
                    const bool stableEasyMove =
                        (completedDepth >= 7) &&
                        (stableBestDepths >= 4) &&
                        (elapsedMs >= std::max<std::int64_t>(500, (budgetMs64 * 40) / 100));
                    if (nextIterUnlikely || stableEasyMove) {
                        hitTimedSoftStop = true;
                        if (outStats) {
                            outStats->stoppedBySoftStop = true;
                        }
                    }
                }
            }
        }

        if (timedOut ||
            hitTimedSoftStop ||
            (deadlineMs < std::numeric_limits<long>::max() &&
             steadyClockMs() >= deadlineMs) ||
            std::abs(bestScore) >= WIN_SCORE - 100) {
            break;
        }
    }

    _stopSearch.store(true, std::memory_order_relaxed);
    for (auto &hTh : helpers) {
        if (hTh.joinable()) {
            hTh.join();
        }
    }

    accumulateSearchDiagnostics(_lastDiagnostics, mainState->diag);
    for (const auto &hs : helperStates) {
        if (hs) {
            accumulateSearchDiagnostics(_lastDiagnostics, hs->diag);
        }
    }

    _liveNodesVisited.fetch_add(unbatchedNodeRemainder(nodesVisited),
                                std::memory_order_relaxed);
    std::uint64_t totalNodes =
        _liveNodesVisited.load(std::memory_order_relaxed);

    _liveDepthReached.store(std::max(1, completedDepth), std::memory_order_relaxed);
    _liveBestScore.store(bestScore, std::memory_order_relaxed);

    if (outStats) {
        outStats->depthReached = std::max(1, completedDepth);
        outStats->nodesVisited = totalNodes;
        outStats->bestScore = bestScore;
        outStats->elapsedMs = std::max(0L, steadyClockMs() - startMs);
    }

    return bestMoveStr;
}

std::vector<BookMoveScore> OctiBotEngine::searchTopMovesForBook(
    const OctiBoard &board,
    int searchDepth,
    int timeBudgetMs,
    std::size_t topK,
    BotSearchStats *outStats)
{
    ensureTranspositionTableSize();
    _lastDiagnostics = BotSearchDiagnostics();
    _liveDepthReached.store(0, std::memory_order_relaxed);
    _liveNodesVisited.store(0, std::memory_order_relaxed);
    _liveBestScore.store(0, std::memory_order_relaxed);

    if (outStats) {
        *outStats = BotSearchStats();
    }

    if (topK == 0) {
        return {};
    }

    const OctiGame *srcGame = board.getGame();
    if (!srcGame || !srcGame->isGameStarted() || srcGame->isGameOver() ||
        srcGame->getTurn() == PLAYER_UNDEF) {
        return {};
    }

    BotTuningProfile savedProfile = _profile;
    int savedBudget = _timeBudgetMs;
    bool savedCustom = _customTimeBudget;

    struct ProfileRestorer {
        OctiBotEngine *self;
        BotTuningProfile prof;
        int budget;
        bool custom;
        ~ProfileRestorer() {
            self->_profile = prof;
            self->_timeBudgetMs = budget;
            self->_customTimeBudget = custom;
            self->ensureTranspositionTableSize();
        }
    } restorer{this, savedProfile, savedBudget, savedCustom};

    int maxTargetDepth = std::max(1, searchDepth);
    int effBudgetMs = (timeBudgetMs > 0) ? std::max(10, timeBudgetMs) : 0;
    _profile.useOpeningBook = false;
    _profile.rootScoreJitter = 0;
    _profile.bookSelectionWindow = 0;
    _profile.maxSearchDepth = maxTargetDepth;
    _profile.timeBudgetMs = effBudgetMs;
    _timeBudgetMs = effBudgetMs;

    long startMs = steadyClockMs();
    long deadlineMs = (timeBudgetMs > 0)
        ? (startMs + effBudgetMs)
        : std::numeric_limits<long>::max();

    const std::string rootFen = board.toPositionString();
    const int rootNoProgressPlies = srcGame->getNoProgressPlies();
    const int rootNoProgressDrawLimit = srcGame->getNoProgressDrawLimit();
    const int rootMaxPliesPerGame = srcGame->getMaxPliesPerGame();
    const int rootBasePlyCount = srcGame->getTotalPlies();
    OctiBoard scratchBoard;
    scratchBoard.suppressBoardUpdateNotification(true);
    scratchBoard.fromPositionString(rootFen);
    OctiGame *game = scratchBoard.getGame();
    if (!game) {
        return {};
    }
    game->setNoProgressPlies(rootNoProgressPlies);
    game->setNoProgressDrawLimit(rootNoProgressDrawLimit);
    game->setMaxPliesPerGame(rootMaxPliesPerGame);
    game->setBasePlyCount(rootBasePlyCount);
    game->setSearchMode(true);

    OctiPlayer rootTurn = game->getTurn();
    std::vector<OctiMove> legalMoves;
    this->generateSearchMoves(*game, rootTurn, 0, legalMoves);
    if (legalMoves.empty()) {
        legalMoves = game->generateLegalMoves();
    }
    if (legalMoves.empty()) {
        return {};
    }

    OctiGameMode mode = scratchBoard.getGameMode();
    std::uint64_t nodesVisited = 0;

    std::size_t rootCap = (_profile.rootBranchCap > 0)
        ? std::max<std::size_t>(topK, static_cast<std::size_t>(_profile.rootBranchCap))
        : std::numeric_limits<std::size_t>::max();
    std::vector<OctiMove> rootCandidates = orderAndCapMoves(
        scratchBoard, legalMoves, rootTurn, 0ULL, rootCap, _profile,
        (_profile.compositeMoveMaxPly >= 0),
        static_cast<SearchThreadState *>(nullptr), 0, false);
    if (rootCandidates.empty()) {
        return {};
    }

    OctiGameSnapshot rootSnap = game->captureSnapshot();

    std::vector<BookMoveScore> bestResults;
    std::size_t targetCount = std::min(topK, rootCandidates.size());
    bestResults.reserve(targetCount);
    for (std::size_t i = 0; i < targetCount; ++i) {
        bestResults.push_back({rootCandidates[i].asString(), 0});
    }

    int completedDepth = 0;
    int bestScore = -INF_SCORE;
    const int effContemptCp = clampDrawContemptCp(_profile.contemptCp);
    const int rootTeam = rootTeamIndexForPlayer(mode, rootTurn);
    if (effContemptCp != 0 && _lastSearchRootTeam >= 0 && rootTeam >= 0 &&
        _lastSearchRootTeam != rootTeam) {
        clearTranspositionTable();
    }
    _lastSearchRootTeam = rootTeam;

    std::unique_ptr<SearchThreadState> mainState = std::make_unique<SearchThreadState>();
    mainState->rootTurn = rootTurn;
    mainState->contemptCp = effContemptCp;
    std::vector<std::unique_ptr<SearchThreadState>> helperStates;

    _stopSearch.store(false, std::memory_order_relaxed);
    std::unique_ptr<SearchThreadAffinityScope> mainAffinityGuard;
    std::vector<std::thread> helpers;

    if ((timeBudgetMs <= 0 || effBudgetMs >= 200) && _profile.lazySmpThreads > 1) {
        unsigned int hw = std::thread::hardware_concurrency();
        int numThreads = effectiveMaxSearchThreads(_profile.lazySmpThreads, hw);
        if (numThreads > 1) {
            helperStates.reserve(static_cast<std::size_t>(numThreads - 1));
            for (int t = 1; t < numThreads; ++t) {
                auto hs = std::make_unique<SearchThreadState>();
                hs->rootTurn = rootTurn;
                hs->contemptCp = effContemptCp;
                helperStates.push_back(std::move(hs));
            }
            const std::vector<OctiMove> initialCandidates = rootCandidates;
            const bool diversifyHelpers = _profile.lazySmpDiversifyHelpers;
            for (int t = 1; t < numThreads; ++t) {
                SearchThreadState *hState = helperStates[static_cast<std::size_t>(t - 1)].get();
                helpers.emplace_back([this, rootFen, rootNoProgressPlies,
                                      rootNoProgressDrawLimit, rootMaxPliesPerGame,
                                      rootBasePlyCount, initialCandidates, deadlineMs,
                                      t, numThreads, maxTargetDepth, rootTurn, mode,
                                      diversifyHelpers, hState]() {
                    auto helperAffinityGuard = enterSearchThreadAffinity(t, numThreads);
                    OctiBoard threadBoard;
                    threadBoard.suppressBoardUpdateNotification(true);
                    threadBoard.fromPositionString(rootFen);
                    OctiGame *tGame = threadBoard.getGame();
                    if (!tGame) return;
                    tGame->setNoProgressPlies(rootNoProgressPlies);
                    tGame->setNoProgressDrawLimit(rootNoProgressDrawLimit);
                    tGame->setMaxPliesPerGame(rootMaxPliesPerGame);
                    tGame->setBasePlyCount(rootBasePlyCount);
                    tGame->setSearchMode(true);
                    if (_leafEvaluator != nullptr) {
                        _leafEvaluator->onSearchRoot(threadBoard);
                    }
                    OctiGameSnapshot tRootSnap = tGame->captureSnapshot();
                    std::uint64_t tNodes = 0;
                    long localDeadlineMs = deadlineMs;

                    int startD = diversifyHelpers
                        ? std::min(maxTargetDepth, 1 + ((t - 1) % 4))
                        : std::min(maxTargetDepth, 2 + ((t - 1) % 2));
                    for (int d = startD;
                         d <= maxTargetDepth &&
                         !_stopSearch.load(std::memory_order_relaxed);
                         ++d) {
                        for (std::size_t s = 0;
                             s < initialCandidates.size() &&
                             !_stopSearch.load(std::memory_order_relaxed);
                             ++s) {
                            if (localDeadlineMs < std::numeric_limits<long>::max() &&
                                steadyClockMs() >= localDeadlineMs) {
                                break;
                            }
                            const OctiMove &mv =
                                initialCandidates[(static_cast<std::size_t>(t) + s) %
                                                  initialCandidates.size()];
                            ScopedPlyHook rootPlyHook(_leafEvaluator, tGame, &tRootSnap, 0);
                            try {
                                rootPlyHook.beforeMove(threadBoard, mv);
                                tGame->move(mv);
                            } catch (...) {
                                continue;
                            }
                            bool tTimedOut = false;
                            if (!tGame->isGameOver() && (d > 1 || diversifyHelpers)) {
                                OctiPlayer nextTurn = tGame->getTurn();
                                bool sameTeamNext =
                                    areAlliedPlayers(mode, rootTurn, nextTurn);
                                OctiPlayer persp = sameTeamNext
                                    ? rootTurn
                                    : ((nextTurn != PLAYER_UNDEF)
                                           ? nextTurn
                                           : ((rootTurn == PLAYER_A ||
                                               rootTurn == PLAYER_C)
                                                  ? PLAYER_B
                                                  : PLAYER_A));
                                negamax(threadBoard, d - 1, 1, -INF_SCORE, INF_SCORE,
                                        persp, tNodes, localDeadlineMs, tTimedOut,
                                        *hState, true);
                            }
                            rootPlyHook.pop();
                            if (tTimedOut) break;
                        }
                    }
                    _liveNodesVisited.fetch_add(unbatchedNodeRemainder(tNodes),
                                                std::memory_order_relaxed);
                });
            }
            mainAffinityGuard = enterSearchThreadAffinity(0, numThreads);
        }
    }

    if (_leafEvaluator != nullptr) {
        _leafEvaluator->onSearchRoot(scratchBoard);
    }

    for (int d = 1; d <= maxTargetDepth; ++d) {
        bool timedOut = false;
        int kthAlpha = -INF_SCORE;
        int beta = INF_SCORE;

        struct ScoredCand {
            OctiMove move;
            std::string moveStr;
            int score;
        };
        std::vector<ScoredCand> iterScored;
        iterScored.reserve(rootCandidates.size());
        std::vector<int> topScoresSoFar;
        topScoresSoFar.reserve(targetCount + 1);

        for (const auto &mv : rootCandidates) {
            ScopedPlyHook rootPlyHook(_leafEvaluator, game, &rootSnap, 0);
            try {
                rootPlyHook.beforeMove(scratchBoard, mv);
                game->move(mv);
            } catch (...) {
                continue;
            }

            int score = 0;
            if (game->isGameOver()) {
                OctiPlayer w = game->getWinner();
                score = (w == PLAYER_UNDEF)
                    ? drawTerminalScore(mode, rootTurn, rootTurn, effContemptCp)
                    : (areAlliedPlayers(mode, w, rootTurn)
                        ? (WIN_SCORE - 1)
                        : (-WIN_SCORE + 1));
            } else {
                OctiPlayer nextTurn = game->getTurn();
                bool sameTeamNext = areAlliedPlayers(mode, rootTurn, nextTurn);
                bool useNullWindow = (d >= 3 &&
                                      topScoresSoFar.size() == targetCount &&
                                      kthAlpha > -INF_SCORE / 2 &&
                                      kthAlpha < INF_SCORE / 2);
                if (sameTeamNext) {
                    if (useNullWindow) {
                        score = negamax(scratchBoard, d - 1, 1,
                                        kthAlpha, kthAlpha + 1, rootTurn,
                                        nodesVisited, deadlineMs, timedOut,
                                        *mainState, true);
                        if (!timedOut && score > kthAlpha) {
                            score = negamax(scratchBoard, d - 1, 1,
                                            kthAlpha, beta, rootTurn,
                                            nodesVisited, deadlineMs, timedOut,
                                            *mainState, true);
                        }
                    } else {
                        score = negamax(scratchBoard, d - 1, 1,
                                        kthAlpha, beta, rootTurn, nodesVisited,
                                        deadlineMs, timedOut,
                                        *mainState, true);
                    }
                } else {
                    OctiPlayer oppPerspective = (nextTurn != PLAYER_UNDEF) ? nextTurn :
                        ((rootTurn == PLAYER_A || rootTurn == PLAYER_C) ? PLAYER_B : PLAYER_A);
                    if (useNullWindow) {
                        score = -negamax(scratchBoard, d - 1, 1,
                                         -(kthAlpha + 1), -kthAlpha, oppPerspective,
                                         nodesVisited, deadlineMs, timedOut,
                                         *mainState, true);
                        if (!timedOut && score > kthAlpha) {
                            score = -negamax(scratchBoard, d - 1, 1,
                                             -beta, -kthAlpha, oppPerspective,
                                             nodesVisited, deadlineMs, timedOut,
                                             *mainState, true);
                        }
                    } else {
                        score = -negamax(scratchBoard, d - 1, 1,
                                         -beta, -kthAlpha, oppPerspective,
                                         nodesVisited, deadlineMs, timedOut,
                                         *mainState, true);
                    }
                }
            }

            rootPlyHook.pop();

            if (timedOut) {
                break;
            }

            iterScored.push_back({mv, mv.asString(), score});

            auto insIt = std::lower_bound(topScoresSoFar.begin(), topScoresSoFar.end(),
                                          score, std::greater<int>());
            topScoresSoFar.insert(insIt, score);
            if (topScoresSoFar.size() > targetCount) {
                topScoresSoFar.resize(targetCount);
            }
            if (topScoresSoFar.size() == targetCount) {
                kthAlpha = topScoresSoFar.back();
            }
        }

        if ((!timedOut || d == 1) && !iterScored.empty()) {
            std::stable_sort(iterScored.begin(), iterScored.end(),
                             [](const ScoredCand &a, const ScoredCand &b) {
                                 return a.score > b.score;
                             });

            rootCandidates.clear();
            for (const auto &sc : iterScored) {
                rootCandidates.push_back(sc.move);
            }

            bestResults.clear();
            std::size_t count = std::min(targetCount, iterScored.size());
            for (std::size_t i = 0; i < count; ++i) {
                bestResults.push_back({iterScored[i].moveStr,
                                       static_cast<std::int32_t>(iterScored[i].score)});
            }

            bestScore = iterScored[0].score;
            completedDepth = d;
            _liveDepthReached.store(completedDepth, std::memory_order_relaxed);
            _liveBestScore.store(bestScore, std::memory_order_relaxed);
            if (outStats) {
                outStats->depthReached = completedDepth;
                outStats->nodesVisited =
                    _liveNodesVisited.load(std::memory_order_relaxed) +
                    unbatchedNodeRemainder(nodesVisited);
                outStats->bestScore = bestScore;
                outStats->elapsedMs = std::max(0L, steadyClockMs() - startMs);
            }
        }

        if (timedOut ||
            (deadlineMs < std::numeric_limits<long>::max() &&
             steadyClockMs() >= deadlineMs) ||
            std::abs(bestScore) >= WIN_SCORE - 100) {
            break;
        }
    }

    _stopSearch.store(true, std::memory_order_relaxed);
    for (auto &hTh : helpers) {
        if (hTh.joinable()) {
            hTh.join();
        }
    }

    accumulateSearchDiagnostics(_lastDiagnostics, mainState->diag);
    for (const auto &hs : helperStates) {
        if (hs) {
            accumulateSearchDiagnostics(_lastDiagnostics, hs->diag);
        }
    }

    _liveNodesVisited.fetch_add(unbatchedNodeRemainder(nodesVisited),
                                std::memory_order_relaxed);
    std::uint64_t totalNodes =
        _liveNodesVisited.load(std::memory_order_relaxed);

    _liveDepthReached.store(std::max(1, completedDepth), std::memory_order_relaxed);
    _liveBestScore.store(bestScore, std::memory_order_relaxed);

    if (outStats) {
        outStats->depthReached = std::max(1, completedDepth);
        outStats->nodesVisited = totalNodes;
        outStats->bestScore = bestScore;
        outStats->elapsedMs = std::max(0L, steadyClockMs() - startMs);
    }

    return bestResults;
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
