/*
 * OctiBotAgent.hxx
 *
 * Copyright (C) 2026, Charles Chiou
 */

#ifndef OCTIBOT_AGENT_HXX
#define OCTIBOT_AGENT_HXX

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "OctiBoard.hxx"
#include "OctiBotClock.hxx"
#include "OctiBotConfig.hxx"
#include "OctiBotEngine.hxx"
#include "OctiDefs.hxx"
#include "OctiNetworkClient.hxx"

namespace octi {

struct OctiVariantSpec {
    std::string mode = "2P"; // Canonical e.g. "2P", "4P", "4P2", "OFK"
    int bases = 3;           // 1 or 3 (OFK normalized to 1)
    bool superProngs = false;
    bool edgeless = false;

    bool isTwoPrincipals() const noexcept {
        return mode == "4P2" || mode == "4p2";
    }

    static OctiVariantSpec fromCode(const std::string &code) {
        OctiVariantSpec spec;
        OctiGameMode pm = GAME_MODE_2;
        int pb = 3;
        bool psp = false;
        bool ped = false;
        bool ptp = false;
        if (parseOctiVariantCode(code, pm, pb, psp, ped, ptp)) {
            spec.mode = (pm == GAME_MODE_4)
                            ? (ptp ? "4P2" : "4P")
                            : ((pm == GAME_MODE_OFK) ? "OFK" : "2P");
            spec.bases = pb;
            spec.superProngs = psp;
            spec.edgeless = ped;
        } else {
            spec.mode = code;
        }
        return spec;
    }

    static OctiVariantSpec fromTable(const TableSummaryInfo &t) {
        if (!t.variant.empty() && isValidOctiVariantCode(t.variant)) {
            return fromCode(t.variantCode());
        }
        OctiVariantSpec spec;
        if (t.twoPrincipals &&
            (t.mode == "4P" || t.mode == "4p" || t.mode == "4" ||
             t.mode == "4P2" || t.mode == "4p2")) {
            spec.mode = "4P2";
        } else {
            spec.mode = t.mode;
        }
        spec.bases = (spec.mode == "OFK") ? 1 : t.bases;
        spec.superProngs = (spec.mode == "OFK") ? false : t.superProngs;
        spec.edgeless = (spec.mode == "OFK") ? false : t.edgeless;
        return spec;
    }

    static OctiVariantSpec fromGameView(const GameViewData &gv) {
        if (!gv.variant.empty() && isValidOctiVariantCode(gv.variant)) {
            return fromCode(gv.variantCode());
        }
        OctiVariantSpec spec;
        if (gv.twoPrincipals &&
            (gv.mode == "4P" || gv.mode == "4p" || gv.mode == "4" ||
             gv.mode == "4P2" || gv.mode == "4p2")) {
            spec.mode = "4P2";
        } else {
            spec.mode = gv.mode;
        }
        spec.bases = (spec.mode == "OFK") ? 1 : gv.bases;
        spec.superProngs = (spec.mode == "OFK") ? false : gv.superProngs;
        spec.edgeless = (spec.mode == "OFK") ? false : gv.edgeless;
        return spec;
    }

    static OctiVariantSpec fromHostRequest(const CreateTableRequest &req) {
        if (!req.variant.empty() && isValidOctiVariantCode(req.variant)) {
            return fromCode(req.variantCode());
        }
        OctiVariantSpec spec;
        if (req.twoPrincipals &&
            (req.mode == "4P" || req.mode == "4p" || req.mode == "4" ||
             req.mode == "4P2" || req.mode == "4p2")) {
            spec.mode = "4P2";
        } else {
            spec.mode = req.mode;
        }
        spec.bases = (spec.mode == "OFK") ? 1 : req.bases;
        spec.superProngs = (spec.mode == "OFK") ? false : req.superProngs;
        spec.edgeless = (spec.mode == "OFK") ? false : req.edgeless;
        return spec;
    }

    static OctiVariantSpec fromMatchmaking(const MatchmakingRequest &req) {
        if (!req.variant.empty() && isValidOctiVariantCode(req.variant)) {
            return fromCode(req.variantCode());
        }
        OctiVariantSpec spec;
        if (req.twoPrincipals &&
            (req.mode == "4P" || req.mode == "4p" || req.mode == "4" ||
             req.mode == "4P2" || req.mode == "4p2")) {
            spec.mode = "4P2";
        } else {
            spec.mode = req.mode;
        }
        spec.bases = (spec.mode == "OFK") ? 1 : req.bases;
        spec.superProngs = (spec.mode == "OFK") ? false : req.superProngs;
        spec.edgeless = (spec.mode == "OFK") ? false : req.edgeless;
        return spec;
    }
};

inline std::string formatVariantLabel(const OctiVariantSpec &spec) {
    return octiVariantCodeFromModeStr(
        spec.mode, spec.bases, spec.superProngs, spec.edgeless,
        spec.isTwoPrincipals());
}

struct BotIdentity {
    std::string robotUuid;
    std::string handle;       // Registered Robot Name (e.g. "stock")
    std::string description;  // Registered Robot Description
    std::string ownerUuid;
    std::string ownerHandle;
    std::string activeRoomId; // Non-empty if resuming an active room on connect
    int gamesPlayed = 0;
    int wins = 0;
    int losses = 0;
    int draws = 0;
};

struct BotMatchContext {
    std::string roomId;
    std::string variantCode;
    std::string opponentHandle;
    std::string opponentUuid;
    bool opponentIsRobot = false;
    int selfVariantElo = 1200;
    int opponentVariantElo = 1200;
    int eloDiff = 0;
    bool headToHeadAvailable = false;
    HeadToHeadData h2h;
    bool rated = true;
    bool isTournamentRoom = false;
    bool isExhibitionRoom = false;
    int serverMaxPliesForVariant = OCTI_ROBOT_MAX_PLIES_2P_3B;
    int serverMinResignPlies = OCTI_MIN_RATED_RESIGN_PLIES_CASUAL;
    int recentRatedPairGames24h = 0;
    int pairCap = OCTI_ARENA_RATED_PAIR_CAP_24H;
};

struct BotMoveTelemetry {
    int depthReached = 0;
    std::int64_t nodesVisited = 0;
    int evalScore = 0;
    std::int64_t elapsedMs = 0;
    bool present = false;
    bool adaptiveExtended = false;
    bool hitAdaptiveMaxBudget = false;
    std::int64_t adaptiveMaxBudgetMs = 0;
    bool stoppedBySoftStop = false;
};

struct BotResourceRequirements {
    int cpuThreads = 1;                  // Concurrent CPU search/worker threads during computeMove()
    bool usesGpu = false;                // True when GPU/NPU execution provider is active
    int gpuStreams = 0;                  // Concurrent GPU compute streams required (0 or 1)
    std::uint64_t staticRamMiB = 0;      // Persistent per-agent RAM (TT, weights, NN cache, worker boards)
    std::uint64_t scratchRamMiB = 0;     // Per-search active CPU scratch RAM
    std::uint64_t staticVramMiB = 0;     // Persistent GPU VRAM (ORT session + loaded weights)
    std::uint64_t scratchVramMiB = 0;    // Active GPU inference workspace + batch tensors
    std::string backendLabel;            // e.g. "alpha_beta(cpu:4T)"
};

class OctiBotAgent {
public:
    virtual ~OctiBotAgent() = default;

    virtual void onConfigure(const OctiBotConfigStore &config) { (void) config; }
    virtual void onConnected(const BotIdentity &identity) { (void) identity; }
    virtual void onLobbyChat(const LobbyChatEntry &msg,
                             std::string &outReply) {
        (void) msg;
        (void) outReply;
    }
    virtual void onGameStarted(const GameViewData &game,
                               int mySeat,
                               std::string &outGreetingChat) {
        (void) game;
        (void) mySeat;
        (void) outGreetingChat;
    }
    virtual void onMatchContext(const GameViewData &game,
                                int mySeat,
                                const BotMatchContext &ctx) {
        (void) game;
        (void) mySeat;
        (void) ctx;
    }
    virtual std::string computeMove(const OctiBoard &board,
                                    const GameViewData &game,
                                    int mySeat,
                                    std::int64_t remainingClockMs,
                                    BotMoveTelemetry *outTelemetry = nullptr) = 0;
    virtual bool onProposal(const GameProposalInfo &proposal,
                            const GameViewData &game) {
        (void) proposal;
        (void) game;
        return true;
    }
    virtual void onGameChat(const std::string &senderHandle,
                            const std::string &text,
                            std::string &outReply) {
        (void) senderHandle;
        (void) text;
        (void) outReply;
    }
    virtual void onGameOver(const GameViewData &game, int mySeat) {
        (void) game;
        (void) mySeat;
    }
    virtual bool supportsVariant(const OctiVariantSpec &spec,
                                 std::string &outUnsupportedReason) const {
        (void) spec;
        outUnsupportedReason.clear();
        return true;
    }
    virtual BotResourceRequirements resourceRequirements() const {
        BotResourceRequirements req;
        req.cpuThreads = 1;
        req.staticRamMiB = 16;
        req.scratchRamMiB = 8;
        req.backendLabel = "generic";
        return req;
    }
    virtual void setSearchAffinityPlan(std::size_t slotOffset, bool allowPinning) {
        (void) slotOffset;
        (void) allowPinning;
    }
    virtual void setTurnSearchProgressCallback(SearchIterationCallback cb) {
        (void) cb;
    }
    virtual std::string versionString() const { return ""; }
};

class StockAlphaBetaAgent : public OctiBotAgent {
public:
    using ProgressCallback = std::function<void(int depth, std::uint64_t nodes, int score)>;

    StockAlphaBetaAgent() = default;
    explicit StockAlphaBetaAgent(const OctiBotConfigStore &config);

    void onConfigure(const OctiBotConfigStore &config) override;
    void onGameStarted(const GameViewData &game,
                       int mySeat,
                       std::string &outGreetingChat) override;
    void onMatchContext(const GameViewData &game,
                        int mySeat,
                        const BotMatchContext &ctx) override;
    void onGameOver(const GameViewData &game, int mySeat) override;
    BotResourceRequirements resourceRequirements() const override;
    std::string computeMove(const OctiBoard &board,
                            const GameViewData &game,
                            int mySeat,
                            std::int64_t remainingClockMs,
                            BotMoveTelemetry *outTelemetry = nullptr) override;
    void setTurnSearchProgressCallback(SearchIterationCallback cb) override {
        _turnProgressCallback = std::move(cb);
    }

    OctiBotEngine &engine() { return ensureEngine(); }
    const BotTuningProfile &profile() const { return _profile; }
    const TimedClockBudgetPolicy &timedClockPolicy() const { return _timedClockPolicy; }
    void setProgressCallback(ProgressCallback cb) { _progressCallback = std::move(cb); }
    int staticContemptCp() const noexcept {
        return _staticContemptCp.load(std::memory_order_acquire);
    }
    int effectiveContemptCp() const noexcept {
        return _effectiveContemptCp.load(std::memory_order_acquire);
    }
    bool dynamicContemptEnabled() const noexcept {
        return _dynamicContempt.load(std::memory_order_acquire);
    }
    static int computeDynamicContemptCp(const BotMatchContext &ctx,
                                        int baseContemptCp = 0) noexcept;

protected:
    virtual std::unique_ptr<OctiBotEngine> createEngine() const;
    OctiBotEngine &ensureEngine();
    OctiBotEngine *existingEngine() noexcept { return _engine.get(); }
    const OctiBotEngine *existingEngine() const noexcept { return _engine.get(); }
    BotTuningProfile &mutableProfile() { return _profile; }
    TimedClockBudgetPolicy &mutableTimedClockPolicy() { return _timedClockPolicy; }
    void resetEffectiveContemptToStatic();
    void setEffectiveMatchContemptCp(int contemptCp);

private:
    mutable std::mutex _configMutex;
    mutable std::mutex _engineMutex;
    std::unique_ptr<OctiBotEngine> _engine;
    BotTuningProfile _profile;
    TimedClockBudgetPolicy _timedClockPolicy;
    std::atomic<int> _staticContemptCp{0};
    std::atomic<int> _effectiveContemptCp{0};
    std::atomic<int> _appliedEngineContemptCp{0};
    std::atomic<bool> _dynamicContempt{false};
    std::atomic<bool> _pendingTtClear{false};
    int _verbosity = 2;
    ProgressCallback _progressCallback;
    SearchIterationCallback _turnProgressCallback;
};

class OctiBotAgentRegistry {
public:
    using AgentFactory = std::function<std::unique_ptr<OctiBotAgent>(const OctiBotConfigStore &)>;

    static OctiBotAgentRegistry &instance();

    void registerAgent(const std::string &algorithmName, AgentFactory factory);
    bool unregisterAgent(const std::string &algorithmName);
    bool hasAgent(const std::string &algorithmName) const;
    std::unique_ptr<OctiBotAgent> createAgent(const std::string &algorithmName,
                                              const OctiBotConfigStore &config) const;
    std::vector<std::string> registeredAlgorithms() const;

private:
    OctiBotAgentRegistry();
    mutable std::mutex _mutex;
    std::map<std::string, AgentFactory> _factories;
};

} // namespace octi

#endif /* OCTIBOT_AGENT_HXX */

/*
 * Local variables:
 * mode: C++
 * c-file-style: "BSD"
 * c-basic-offset: 4
 * tab-width: 4
 * indent-tabs-mode: nil
 * End:
 */
