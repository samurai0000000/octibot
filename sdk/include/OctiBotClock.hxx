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

struct TimedClockBudgetPolicy {
    bool timedAutoPace = true;
    bool timedVariantAware = true;
    bool timedSoftStop = true;
    int timedTimeBudgetMinMs = 250;
    int timedTimeBudgetMaxMs = 60000;
    int tournamentTimedTimeBudgetMaxMs = 0; // 0 = inherit timedTimeBudgetMaxMs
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

inline int effectiveTimedTimeBudgetMaxMs(const TimedClockBudgetPolicy &policy,
                                         bool isTournamentRoom) noexcept
{
    return (isTournamentRoom && policy.tournamentTimedTimeBudgetMaxMs > 0)
        ? policy.tournamentTimedTimeBudgetMaxMs
        : policy.timedTimeBudgetMaxMs;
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
