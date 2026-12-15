/*
 * OctiBotClock.hxx
 *
 * Copyright (C) 2026, Charles Chiou
 */

#ifndef OCTIBOT_CLOCK_HXX
#define OCTIBOT_CLOCK_HXX

#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include "OctiBotConfig.hxx"
#include "OctiBotEngine.hxx"
#include "OctiNetworkClient.hxx"

namespace octi {

// Resolved soft move-budget ceiling used for the -1 "uncapped" max-effort
// sentinel (10 hours). computeClockManagedMoveBudget() still bounds the
// allocation by the bank/increment pacing formula, hardClockCeilingMs and
// clock_safety_margin_ms, so this value never reaches a search directly.
inline constexpr int kMaxSafeTimedBudgetMs = 36000000;

// Selects when timed games run at max effort (tournament move cap and no
// casual timed soft-stop):
//   Auto   - official tournament/exhibition rooms or bot-to-bot games (default)
//   Always - every timed game
//   Never  - never (casual caps everywhere)
// Untimed games are never max-effort. Room governance (tournament/exhibition
// acceptance, filter exemptions, linger, chat suppression) stays keyed on
// (GameViewData::isTournamentRoom || GameViewData::isExhibitionRoom).
enum class TimedMaxEffortMode {
    Auto = 0,
    Always = 1,
    Never = 2
};

// Canonical lowercase config token ("auto", "always", "never"); unknown
// enumerator values map to "auto".
const char *timedMaxEffortModeToString(TimedMaxEffortMode mode) noexcept;

// Trims surrounding whitespace and matches "auto" / "always" / "never"
// case-insensitively. Returns false (leaving outMode unchanged) for any
// other input, including empty strings.
bool parseTimedMaxEffortMode(const std::string &raw,
                             TimedMaxEffortMode &outMode) noexcept;

// tournament_timed_time_budget_max_ms normalization:
//   -1 -> -1 (uncapped max-effort sentinel)
//   >0 -> explicit ms cap
//    0 or < -1 -> 0 (inherit timed_time_budget_max_ms)
inline int normalizeTournamentTimedBudgetMaxMs(int rawMs) noexcept
{
    if (rawMs == -1) {
        return -1;
    }
    return (rawMs > 0) ? rawMs : 0;
}

struct TimedClockBudgetPolicy {
    bool timedAutoPace = true;
    bool timedVariantAware = true;
    bool timedSoftStop = true;
    TimedMaxEffortMode timedMaxEffortMode = TimedMaxEffortMode::Auto;
    int timedTimeBudgetMinMs = 250;
    int timedTimeBudgetMaxMs = 60000;
    int tournamentTimedTimeBudgetMaxMs = 0; // 0 = inherit, -1 = uncapped, >0 = explicit ms
    int clockSafetyMarginMs = 1500;
    int timedOpeningTaperMaxPly = 20;
    int timedOpeningTaperPct = 25;
    int timedMidgameHorizonMoves = 24;
    int timedEndgameHorizonMoves = 16;
    int timedEndgameMinPly = 64;
    int timedIncrementWeightPct = 75;
    int timedMaxBankFractionPct = 40;
    int timedEmergencyFloorMs = 200;
    int timedNoIncHorizonScalePct = 135;
};

// True iff the game has >= 2 occupied seats and every occupied seat is a
// robot (isRobot, or a non-blank robotUuid). A seat is occupied when it has
// a non-blank handle other than "(empty)", a non-blank playerUuid or
// robotUuid, or isRobot set. Eliminated seats still count.
bool isBotToBotGame(const GameViewData &game) noexcept;

// False for untimed games; otherwise resolved from policy.timedMaxEffortMode
// (Auto: game.isTournamentRoom || game.isExhibitionRoom || isBotToBotGame(game)).
bool isMaxEffortTimedGame(const TimedClockBudgetPolicy &policy,
                          const GameViewData &game) noexcept;

// Soft move-budget ceiling. In max-effort games a tournament cap of -1
// resolves to kMaxSafeTimedBudgetMs and a cap > 0 is used as-is; any other
// value inherits timedTimeBudgetMaxMs. The bool overload keeps existing
// callers that pass game.isTournamentRoom source-compatible.
inline int effectiveTimedTimeBudgetMaxMs(const TimedClockBudgetPolicy &policy,
                                         bool isMaxEffort) noexcept
{
    if (isMaxEffort) {
        if (policy.tournamentTimedTimeBudgetMaxMs == -1) {
            return kMaxSafeTimedBudgetMs;
        }
        if (policy.tournamentTimedTimeBudgetMaxMs > 0) {
            return policy.tournamentTimedTimeBudgetMaxMs;
        }
    }
    return policy.timedTimeBudgetMaxMs;
}

inline int effectiveTimedTimeBudgetMaxMs(const TimedClockBudgetPolicy &policy,
                                         const GameViewData &game) noexcept
{
    return effectiveTimedTimeBudgetMaxMs(
        policy, isMaxEffortTimedGame(policy, game));
}

// Timed soft-stop is active only in timed games, when enabled, and never in
// max-effort games (adaptive in-place extensions are unaffected).
inline bool effectiveTimedSoftStop(const TimedClockBudgetPolicy &policy,
                                   const GameViewData &game) noexcept
{
    return game.timeControlEnabled &&
           policy.timedSoftStop &&
           !isMaxEffortTimedGame(policy, game);
}

struct ResolvedVariantClockParams {
    int openingMaxPly = 20;
    int openingPct = 25;
    int midHorizon = 24;
    int endMinPly = 64;
    int endHorizon = 16;
};

ResolvedVariantClockParams resolveVariantTimedClockParams(
    const TimedClockBudgetPolicy &policy,
    const GameViewData &game);

struct TimedMoveBudgetBreakdown {
    int allocatedBudgetMs = 1500;
    int hardClockCeilingMs = 1500;
    std::int64_t usableClockMs = 0;
    int horizonMoves = 24;
    bool usedDynamicClock = false;
    bool clampedByMin = false;
    bool clampedByMax = false;
    bool clampedBySafetyCeiling = false;
    bool inEmergencyTimeTrouble = false;
};

void applyConfigToTimedClockPolicy(const OctiBotConfigStore &config,
                                   TimedClockBudgetPolicy &policy);

void serializeTimedClockPolicyToMap(const TimedClockBudgetPolicy &policy,
                                    std::map<std::string, std::string> &out);

TimedMoveBudgetBreakdown computeClockManagedMoveBudget(
    const TimedClockBudgetPolicy &policy,
    int configuredUntimedBudgetMs,
    const GameViewData &game,
    std::int64_t remainingClockMs,
    int currentPly = 0,
    int extraEngineStopOverheadMs = 0);

inline int computeClockManagedMoveBudgetMs(
    const TimedClockBudgetPolicy &policy,
    int configuredUntimedBudgetMs,
    const GameViewData &game,
    std::int64_t remainingClockMs,
    int currentPly = 0,
    int extraEngineStopOverheadMs = 0)
{
    return computeClockManagedMoveBudget(
        policy, configuredUntimedBudgetMs, game, remainingClockMs,
        currentPly, extraEngineStopOverheadMs).allocatedBudgetMs;
}

std::int64_t computeEffectiveRemainingClockMs(
    const GameViewData &game,
    int mySeat,
    std::int64_t snapshotFetchedAtMs,
    std::int64_t nowAtTurnStartMs);

struct TurnClockAdvisorConfig {
    TimedClockBudgetPolicy policy;
    GameViewData game;
    std::int64_t remainingClockMs = 0;
    int currentPly = 0;
    int baseBudgetMs = 1500;
    int hardClockCeilingMs = 1500;
    int maxExtraBudgetMs = 0;            // Pre-validated extra budget ceiling (0 = no extension)
    int swingThresholdCp = 8000;         // Engine-native swing threshold (2500 NNUE, 8000 AB)
    int dropGuardCp = 150;               // Score drop blocking soft-stop (max(150, swing/12))
    int openingStableMaxDeltaCp = 400;   // Max |score - prevScore| to allow opening fast-exit
    bool allowSoftStop = true;
    bool allowInPlaceExtension = false;
    int maxInPlaceExtensions = 1;
    std::function<bool(std::int64_t elapsedMs, int baseMs, int &outGrantedExtraMs)>
        tryGrantExtension;               // Optional callback checking ScopedLongThinkSlot & caps
};

class OctiBotTurnClockAdvisor {
public:
    explicit OctiBotTurnClockAdvisor(TurnClockAdvisorConfig config);

    SearchClockAction evaluateIteration(const SearchIterationProgress &p);

    const TurnClockAdvisorConfig &config() const noexcept { return _cfg; }
    const ResolvedVariantClockParams &resolvedVariantParams() const noexcept { return _resolved; }
    std::int64_t activeBudgetMs() const noexcept { return _activeBudgetMs; }
    int extensionsUsed() const noexcept { return _extensionsUsed; }
    int stableBestDepths() const noexcept { return _stableBestDepths; }
    double observedEbf() const noexcept { return _observedEbf; }

private:
    TurnClockAdvisorConfig _cfg;
    ResolvedVariantClockParams _resolved;
    std::int64_t _activeBudgetMs = 0;
    int _extensionsUsed = 0;
    bool _hasPrev = false;
    int _prevBestScore = 0;
    std::string _prevBestMove;
    std::uint64_t _prevBestMoveKey = 0;
    std::int64_t _prevIterElapsedMs = 0;
    int _stableBestDepths = 0;
    double _observedEbf = 3.0;
};

} // namespace octi

#endif /* OCTIBOT_CLOCK_HXX */

/*
 * Local variables:
 * mode: C++
 * c-file-style: "BSD"
 * c-basic-offset: 4
 * tab-width: 4
 * indent-tabs-mode: nil
 * End:
 */
