/*
 * Copyright (C) 2026, Charles Chiou
 */

#include <rapidcheck.h>
#include <nlohmann/json.hpp>
#include <httplib.h>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#include <algorithm>
#include <chrono>
#include <climits>
#include <cstring>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <type_traits>
#include <vector>

#include <CppUTest/CommandLineTestRunner.h>
#include <CppUTest/TestHarness.h>

#include "AccountStore.hxx"
#include "GameRoomManager.hxx"
#include "OctiBoard.hxx"
#include "OctiBotAgent.hxx"
#include "OctiBotConfig.hxx"
#include "OctiBotEngine.hxx"
#include "OctiBotMatchSpec.hxx"
#include "OctiBotPolicy.hxx"
#include "OctiBotRunner.hxx"
#include "OctiCore.hxx"
#include "OctiDefs.hxx"
#include "OctiHttpServer.hxx"
#include "OidcVerifier.hxx"
#include "Version.hxx"

using namespace octi;

namespace {

struct TestServerEnv {
    std::string dir;
    std::string dbPath;
    AccountStore store;
    OidcVerifier verifier;
    std::unique_ptr<GameRoomManager> rooms;
    std::unique_ptr<OctiHttpServer> server;
    int port = 0;

    TestServerEnv() {
        char tmpl[] = "/tmp/octibot_test_XXXXXX";
        if (::mkdtemp(tmpl) == nullptr) {
            return;
        }
        dir = tmpl;
        dbPath = dir + "/test.db";

        std::string err;
        if (!store.openOrCreate(dbPath, err)) {
            return;
        }

        rooms = std::make_unique<GameRoomManager>(store);

        HttpServerConfig cfg;
        cfg.bindAddress = "127.0.0.1";
        cfg.port = 0;
        cfg.tickIntervalMs = 25;
        cfg.ssePollMs = 15;
        cfg.sseHeartbeatMs = 200;
        cfg.sseSessionRecheckMs = 100;
        cfg.enforceActorPollFloors = false;

        server = std::make_unique<OctiHttpServer>(store, verifier, *rooms, cfg);
        if (server->start(err)) {
            port = server->port();
        }
    }

    ~TestServerEnv() {
        if (server) server->stop();
        server.reset();
        rooms.reset();
        store.close();
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

} // namespace

// ============================================================================
// 1. OctiBotConfigStore Tests
// ============================================================================

TEST_GROUP(OctiBotConfigStoreTest) {
};

TEST(OctiBotConfigStoreTest, NominalParseAndInheritance) {
    const std::string conf = R"(
# Global defaults
server_host = 127.0.0.1
server_port = 8080
server_use_ssl = false
table_behavior = auto
publish_move_telemetry = false
custom_float = 42.5

[stock]
algorithm = alpha_beta
time_budget_ms = 1500
max_search_depth = 6

[bot_fast]
robot_name = tactician
algorithm = alpha_beta
time_budget_ms = 500
max_search_depth = 4

[bot_deep]
algorithm = alpha_beta
time_budget_ms = 4000
max_search_depth = 8
captured_enemy_base_bonus = 32000
)";

    OctiBotConfigStore store;
    std::string err;
    CHECK_TRUE(store.parseString(conf, err));

    CHECK_EQUAL("127.0.0.1", store.getString("server_host"));
    CHECK_EQUAL(8080, store.getInt("server_port"));
    CHECK_FALSE(store.getBool("server_use_ssl"));
    CHECK_EQUAL(42.5, store.getDouble("custom_float"));

    auto profiles = store.profileNames();
    CHECK_EQUAL(3, profiles.size());

    // Resolve stock profile
    auto stockProf = store.resolveProfile("stock");
    CHECK_EQUAL("stock", stockProf.getString("robot_name"));
    CHECK_EQUAL(1500, stockProf.getInt("time_budget_ms"));
    CHECK_EQUAL(6, stockProf.getInt("max_search_depth"));
    CHECK_EQUAL("127.0.0.1", stockProf.getString("server_host")); // Inherited

    // Resolve bot_fast profile
    auto fastProf = store.resolveProfile("bot_fast");
    CHECK_EQUAL("tactician", fastProf.getString("robot_name"));
    CHECK_EQUAL(500, fastProf.getInt("time_budget_ms"));
    CHECK_EQUAL(4, fastProf.getInt("max_search_depth"));

    // Resolve bot_deep profile
    auto deepProf = store.resolveProfile("bot_deep");
    CHECK_EQUAL("bot_deep", deepProf.getString("robot_name"));
    CHECK_EQUAL(4000, deepProf.getInt("time_budget_ms"));
    CHECK_EQUAL(32000, deepProf.getInt("captured_enemy_base_bonus"));
}

TEST(OctiBotConfigStoreTest, VerbosityLevelParsingAndDefault) {
    OctiBotConfigStore store;
    CHECK_EQUAL(3, store.getVerbosityLevel());
    CHECK_EQUAL(3, store.getVerbosityLevel(3));

    CHECK_EQUAL(3, OctiBotConfigStore::parseVerbosityLevel("verbose"));
    CHECK_EQUAL(3, OctiBotConfigStore::parseVerbosityLevel("debug"));
    CHECK_EQUAL(3, OctiBotConfigStore::parseVerbosityLevel("trace"));
    CHECK_EQUAL(3, OctiBotConfigStore::parseVerbosityLevel("max"));
    CHECK_EQUAL(3, OctiBotConfigStore::parseVerbosityLevel("3"));
    CHECK_EQUAL(3, OctiBotConfigStore::parseVerbosityLevel("VERBOSE"));

    CHECK_EQUAL(2, OctiBotConfigStore::parseVerbosityLevel("info"));
    CHECK_EQUAL(2, OctiBotConfigStore::parseVerbosityLevel("normal"));
    CHECK_EQUAL(2, OctiBotConfigStore::parseVerbosityLevel("2"));

    CHECK_EQUAL(1, OctiBotConfigStore::parseVerbosityLevel("error"));
    CHECK_EQUAL(1, OctiBotConfigStore::parseVerbosityLevel("warn"));
    CHECK_EQUAL(1, OctiBotConfigStore::parseVerbosityLevel("1"));

    CHECK_EQUAL(0, OctiBotConfigStore::parseVerbosityLevel("quiet"));
    CHECK_EQUAL(0, OctiBotConfigStore::parseVerbosityLevel("silent"));
    CHECK_EQUAL(0, OctiBotConfigStore::parseVerbosityLevel("none"));
    CHECK_EQUAL(0, OctiBotConfigStore::parseVerbosityLevel("0"));
    CHECK_EQUAL(0, OctiBotConfigStore::parseVerbosityLevel("false"));

    store.set("verbosity", "quiet");
    CHECK_EQUAL(0, store.getVerbosityLevel());
    store.set("verbosity", "info");
    CHECK_EQUAL(2, store.getVerbosityLevel());
    store.set("verbosity", "error");
    CHECK_EQUAL(1, store.getVerbosityLevel());
    store.set("verbosity", "verbose");
    CHECK_EQUAL(3, store.getVerbosityLevel());
}

TEST(OctiBotConfigStoreTest, RunnerVerbosityAndLogging) {
    OctiBotConfigStore config;
    config.set("verbosity", "verbose");
    auto agent = std::make_unique<StockAlphaBetaAgent>(config);
    OctiBotRunner runner(std::move(agent), config);
    CHECK_EQUAL(3, runner.verbosity());
    runner.setVerbosity(0);
    CHECK_EQUAL(0, runner.verbosity());
}

TEST(OctiBotConfigStoreTest, ApplyTuningProfileMapping) {
    const std::string conf = R"(
time_budget_ms = 2500
max_search_depth = 7
max_quiesce_depth = 3
quiesce_branch_cap = 5
root_branch_cap = 40
tree_branch_cap = 30
lazy_smp_threads = 4
composite_move_max_ply = 2
composite_tactical_only_min_ply = 3
qsearch_include_base_threat_prongs = true
root_score_jitter = 10
book_selection_window = 35
use_opening_book = false
use_pvs = true
aspiration_window_cp = 150
use_killers = true
use_history = true
lmr_min_depth = 3
lmr_min_move_index = 4
null_move_min_depth = 3
null_move_reduction = 3
qsearch_use_tt = true
tt_size_log2 = 20
lazy_smp_diversify_helpers = true
captured_enemy_base_bonus = 30000
lost_allied_base_penalty = 35000
neutral_octi_square_bonus = 4500
closest_pod_dist_weight = 350
second_closest_pod_dist_weight = 160
one_step_base_threat_bonus = 9000
one_jump_base_threat_bonus = 13000
two_ply_base_threat_weight = 2600
contested_enemy_base_threat_scale_pct = 65
empty_allied_base_penalty_1b = 4100
pod_zero_prong_val = 330
pod_one_prong_val = 1400
pod_two_prong_val = 2200
pod_three_plus_prong_val = 2900
normal_prong_val = 400
super_prong_val = 600
orth_diag_versatility_bonus = 580
diag_only_parity_penalty = 360
first_armed_pod_bonus = 650
second_armed_pod_bonus = 1150
third_armed_pod_bonus = 750
single_pod_monopoly_penalty = 1100
ofk_single_pod_monopoly_penalty = 250
lone_one_prong_rush_penalty = 600
enemy_heavy_pod_threat_penalty = 520
unarmed_home_pod_penalty = 850
can_liberate_bonus = 500
reserve_free_pod_val = 470
captured_pod_penalty = 3900
reserve_free_prong_val = 150
fix_stack_and_home_eval_mirage = true
leapfrog_battery_weight = 580
leapfrog_forward_bonus = 420
jump_reachable_square_weight = 140
jump_reach_step_weight = 480
jump_capturable_pod_weight = 650
jump_capturable_prong_weight = 130
hanging_pod_base_penalty = 1500
hanging_prong_weight = 240
ofk_prong_seizure_weight = 480
opponent_turn_hanging_pct = 130
sole_armed_pod_danger_penalty = 3600
wipeout_danger_penalty = 16000
move_order_capture_bonus = 17000
move_order_base_entry_bonus = 62000
move_order_leapfrog_bonus = 1300
move_order_blunder_penalty = 7500
)";

    OctiBotConfigStore store;
    std::string err;
    CHECK_TRUE(store.parseString(conf, err));

    BotTuningProfile profile;
    applyConfigToTuningProfile(store, profile);

    CHECK_EQUAL(2500, profile.timeBudgetMs);
    CHECK_EQUAL(7, profile.maxSearchDepth);
    CHECK_EQUAL(3, profile.maxQuiesceDepth);
    CHECK_EQUAL(5, profile.quiesceBranchCap);
    CHECK_EQUAL(40, profile.rootBranchCap);
    CHECK_EQUAL(30, profile.treeBranchCap);
    CHECK_EQUAL(4, profile.lazySmpThreads);
    CHECK_EQUAL(2, profile.compositeMoveMaxPly);
    CHECK_EQUAL(3, profile.compositeTacticalOnlyMinPly);
    CHECK_TRUE(profile.qsearchIncludeBaseThreatProngs);
    CHECK_EQUAL(10, profile.rootScoreJitter);
    CHECK_EQUAL(35, profile.bookSelectionWindow);
    CHECK_FALSE(profile.useOpeningBook);
    CHECK_TRUE(profile.usePvs);
    CHECK_EQUAL(150, profile.aspirationWindowCp);
    CHECK_TRUE(profile.useKillers);
    CHECK_TRUE(profile.useHistory);
    CHECK_EQUAL(3, profile.lmrMinDepth);
    CHECK_EQUAL(4, profile.lmrMinMoveIndex);
    CHECK_EQUAL(3, profile.nullMoveMinDepth);
    CHECK_EQUAL(3, profile.nullMoveReduction);
    CHECK_TRUE(profile.qsearchUseTt);
    CHECK_EQUAL(20, profile.ttSizeLog2);
    CHECK_TRUE(profile.lazySmpDiversifyHelpers);
    CHECK_EQUAL(30000, profile.capturedEnemyBaseBonus);
    CHECK_EQUAL(35000, profile.lostAlliedBasePenalty);
    CHECK_EQUAL(4500, profile.neutralOctiSquareBonus);
    CHECK_EQUAL(350, profile.closestPodDistWeight);
    CHECK_EQUAL(160, profile.secondClosestPodDistWeight);
    CHECK_EQUAL(9000, profile.oneStepBaseThreatBonus);
    CHECK_EQUAL(13000, profile.oneJumpBaseThreatBonus);
    CHECK_EQUAL(2600, profile.twoPlyBaseThreatWeight);
    CHECK_EQUAL(65, profile.contestedEnemyBaseThreatScalePct);
    CHECK_EQUAL(4100, profile.emptyAlliedBasePenalty1B);
    CHECK_EQUAL(330, profile.podZeroProngVal);
    CHECK_EQUAL(1400, profile.podOneProngVal);
    CHECK_EQUAL(2200, profile.podTwoProngVal);
    CHECK_EQUAL(2900, profile.podThreePlusProngVal);
    CHECK_EQUAL(400, profile.normalProngVal);
    CHECK_EQUAL(600, profile.superProngVal);
    CHECK_EQUAL(580, profile.orthDiagVersatilityBonus);
    CHECK_EQUAL(360, profile.diagOnlyParityPenalty);
    CHECK_EQUAL(650, profile.firstArmedPodBonus);
    CHECK_EQUAL(1150, profile.secondArmedPodBonus);
    CHECK_EQUAL(750, profile.thirdArmedPodBonus);
    CHECK_EQUAL(1100, profile.singlePodMonopolyPenalty);
    CHECK_EQUAL(250, profile.ofkSinglePodMonopolyPenalty);
    CHECK_EQUAL(600, profile.loneOneProngRushPenalty);
    CHECK_EQUAL(520, profile.enemyHeavyPodThreatPenalty);
    CHECK_EQUAL(850, profile.unarmedHomePodPenalty);
    CHECK_EQUAL(500, profile.canLiberateBonus);
    CHECK_EQUAL(470, profile.reserveFreePodVal);
    CHECK_EQUAL(3900, profile.capturedPodPenalty);
    CHECK_EQUAL(150, profile.reserveFreeProngVal);
    CHECK_TRUE(profile.fixStackAndHomeEvalMirage);
    CHECK_EQUAL(580, profile.leapfrogBatteryWeight);
    CHECK_EQUAL(420, profile.leapfrogForwardBonus);
    CHECK_EQUAL(140, profile.jumpReachableSquareWeight);
    CHECK_EQUAL(480, profile.jumpReachStepWeight);
    CHECK_EQUAL(650, profile.jumpCapturablePodWeight);
    CHECK_EQUAL(130, profile.jumpCapturableProngWeight);
    CHECK_EQUAL(1500, profile.hangingPodBasePenalty);
    CHECK_EQUAL(240, profile.hangingProngWeight);
    CHECK_EQUAL(480, profile.ofkProngSeizureWeight);
    CHECK_EQUAL(130, profile.opponentTurnHangingPct);
    CHECK_EQUAL(3600, profile.soleArmedPodDangerPenalty);
    CHECK_EQUAL(16000, profile.wipeoutDangerPenalty);
    CHECK_EQUAL(17000, profile.moveOrderCaptureBonus);
    CHECK_EQUAL(62000, profile.moveOrderBaseEntryBonus);
    CHECK_EQUAL(1300, profile.moveOrderLeapfrogBonus);
    CHECK_EQUAL(7500, profile.moveOrderBlunderPenalty);
}

TEST(OctiBotConfigStoreTest, TacticalAndEvalBugFixFlagsRoundTripAndDefaults) {
    // 1. Empty store preserves upstream default-off values
    OctiBotConfigStore emptyStore;
    BotTuningProfile defProf;
    applyConfigToTuningProfile(emptyStore, defProf);
    CHECK_EQUAL(1, defProf.compositeMoveMaxPly);
    CHECK_EQUAL(0, defProf.compositeTacticalOnlyMinPly);
    CHECK_FALSE(defProf.qsearchIncludeBaseThreatProngs);
    CHECK_FALSE(defProf.fixStackAndHomeEvalMirage);
    CHECK_TRUE(defProf.fixFourPlayerCoalitionEval);
    CHECK_EQUAL(0, defProf.emptyAlliedBasePenalty1B);

    auto defAgent = std::make_unique<StockAlphaBetaAgent>(emptyStore);
    OctiBotRunner defRunner(std::move(defAgent), emptyStore);
    const auto defEff = defRunner.buildEffectiveConfigMap();
    CHECK_EQUAL("0", defEff.at("composite_tactical_only_min_ply"));
    CHECK_EQUAL("false", defEff.at("qsearch_include_base_threat_prongs"));
    CHECK_EQUAL("false", defEff.at("fix_stack_and_home_eval_mirage"));
    CHECK_TRUE(defEff.count("fix_4p_coalition_eval") > 0);
    CHECK_EQUAL("true", defEff.at("fix_4p_coalition_eval"));
    CHECK_EQUAL("0", defEff.at("empty_allied_base_penalty_1b"));

    // 2. Round-trip profile resolution + effectiveDefaults export
    const std::string conf = R"(
composite_move_max_ply = 4
composite_tactical_only_min_ply = 2
qsearch_include_base_threat_prongs = true
fix_stack_and_home_eval_mirage = true
fix_4p_coalition_eval = false
empty_allied_base_penalty_1b = 3800

[one_base_bot]
empty_allied_base_penalty_1b = 4500
)";
    OctiBotConfigStore store;
    std::string err;
    CHECK_TRUE(store.parseString(conf, err));

    auto resolved = store.resolveProfile("one_base_bot");
    BotTuningProfile prof;
    applyConfigToTuningProfile(resolved, prof);
    CHECK_EQUAL(4, prof.compositeMoveMaxPly);
    CHECK_EQUAL(2, prof.compositeTacticalOnlyMinPly);
    CHECK_TRUE(prof.qsearchIncludeBaseThreatProngs);
    CHECK_TRUE(prof.fixStackAndHomeEvalMirage);
    CHECK_FALSE(prof.fixFourPlayerCoalitionEval);
    CHECK_EQUAL(4500, prof.emptyAlliedBasePenalty1B);

    auto agent = std::make_unique<StockAlphaBetaAgent>(resolved);
    OctiBotRunner runner(std::move(agent), resolved);
    const auto eff = runner.buildEffectiveConfigMap();
    CHECK_EQUAL("2", eff.at("composite_tactical_only_min_ply"));
    CHECK_EQUAL("true", eff.at("qsearch_include_base_threat_prongs"));
    CHECK_EQUAL("true", eff.at("fix_stack_and_home_eval_mirage"));
    CHECK_TRUE(eff.count("fix_4p_coalition_eval") > 0);
    CHECK_EQUAL("false", eff.at("fix_4p_coalition_eval"));
    CHECK_EQUAL("4500", eff.at("empty_allied_base_penalty_1b"));
}

TEST(OctiBotConfigStoreTest, FourPlayerCoalitionEvalConfigAndStockAgentMoveChoice) {
    // 1. Default true, explicit false override, and malformed boolean token fallback
    {
        OctiBotConfigStore store;
        BotTuningProfile prof;
        applyConfigToTuningProfile(store, prof);
        CHECK_TRUE(prof.fixFourPlayerCoalitionEval);

        std::map<std::string, std::string> exported;
        serializeTuningProfileToMap(prof, exported);
        CHECK_TRUE(exported.count("fix_4p_coalition_eval") > 0);
        CHECK_EQUAL("true", exported.at("fix_4p_coalition_eval"));

        store.set("fix_4p_coalition_eval", "false");
        applyConfigToTuningProfile(store, prof);
        CHECK_FALSE(prof.fixFourPlayerCoalitionEval);
        exported.clear();
        serializeTuningProfileToMap(prof, exported);
        CHECK_EQUAL("false", exported.at("fix_4p_coalition_eval"));

        // Malformed boolean token falls back cleanly to the profile's existing/default value
        BotTuningProfile defaultTrueProf;
        store.set("fix_4p_coalition_eval", "not_a_boolean_token");
        applyConfigToTuningProfile(store, defaultTrueProf);
        CHECK_TRUE(defaultTrueProf.fixFourPlayerCoalitionEval);

        BotTuningProfile presetFalseProf;
        presetFalseProf.fixFourPlayerCoalitionEval = false;
        applyConfigToTuningProfile(store, presetFalseProf);
        CHECK_FALSE(presetFalseProf.fixFourPlayerCoalitionEval);
    }

    // 2. applyConfigUpdates boolean key recognition (equivalent bool tokens vs flip vs malformed)
    {
        OctiBotConfigStore store;
        std::string err;
        CHECK_TRUE(store.parseString(
            "server_host = 127.0.0.1\n"
            "[bot4p]\n"
            "robot_name = bot4p\n",
            err));
        OctiBotConfigStore resolved = store.resolveProfile("bot4p");
        CHECK_FALSE(resolved.hasProfileKey("bot4p", "fix_4p_coalition_eval"));

        auto agentUPtr = std::make_unique<StockAlphaBetaAgent>(resolved);
        StockAlphaBetaAgent *agentPtr = agentUPtr.get();
        OctiBotRunner runner(std::move(agentUPtr), resolved);
        CHECK_TRUE(agentPtr->profile().fixFourPlayerCoalitionEval);

        // Equivalent boolean token "1" matches effective default "true" -> does not bloat [bot4p]
        CHECK_TRUE(runner.applyConfigUpdates({{"fix_4p_coalition_eval", "1"}}, false, err));
        CHECK_FALSE(runner.config().hasProfileKey("bot4p", "fix_4p_coalition_eval"));
        CHECK_TRUE(agentPtr->profile().fixFourPlayerCoalitionEval);

        // Explicit "false" changes effective boolean value -> recorded on [bot4p] and reconfigures agent
        CHECK_TRUE(runner.applyConfigUpdates({{"fix_4p_coalition_eval", "false"}}, false, err));
        CHECK_TRUE(runner.config().hasProfileKey("bot4p", "fix_4p_coalition_eval"));
        CHECK_FALSE(agentPtr->profile().fixFourPlayerCoalitionEval);
        CHECK_FALSE(agentPtr->engine().tuningProfile().fixFourPlayerCoalitionEval);

        // Equivalent false token "0" matches current effective "false" -> keeps false
        CHECK_TRUE(runner.applyConfigUpdates({{"fix_4p_coalition_eval", "0"}}, false, err));
        CHECK_FALSE(agentPtr->profile().fixFourPlayerCoalitionEval);

        // Malformed token is not equal to "false" in parseStrictBoolToken and falls back cleanly
        CHECK_TRUE(runner.applyConfigUpdates({{"fix_4p_coalition_eval", "malformed_bool"}}, false, err));
        CHECK_FALSE(agentPtr->profile().fixFourPlayerCoalitionEval);

        // Flip back to "true"
        CHECK_TRUE(runner.applyConfigUpdates({{"fix_4p_coalition_eval", "true"}}, false, err));
        CHECK_TRUE(agentPtr->profile().fixFourPlayerCoalitionEval);
        CHECK_TRUE(agentPtr->engine().tuningProfile().fixFourPlayerCoalitionEval);
    }

    // 3. SDK StockAlphaBetaAgent 4P post-elimination move choice on g-20261125-3866 Ply 44 FEN
    //    + fix_4p_coalition_eval = false fallback
    {
        const std::string ply44Fen =
            "4:3:0:0:P:B:-:9:2,2,7,0:2,0,16,0:1,2,11,0:2,2,8,0:B84bdef,B35e,B37,C77fh,C77";
        const std::string deadBase33Fen =
            "4:3:0:0:P:C:-:9:2,2,7,0:1,0,16,0:0,2,10,0:2,2,8,0:B33e,B37,C77fh,C77";

        OctiBotConfigStore cfgOn;
        cfgOn.set("use_opening_book", "false");
        cfgOn.set("root_score_jitter", "0");
        cfgOn.set("lazy_smp_threads", "1");
        cfgOn.set("max_search_depth", "6");
        cfgOn.set("time_budget_ms", "5000");
        cfgOn.set("verbosity", "0");

        StockAlphaBetaAgent agentOn(cfgOn);
        CHECK_TRUE(agentOn.profile().fixFourPlayerCoalitionEval);

        OctiBoard board4p(GAME_MODE_4);
        board4p.fromPositionString(ply44Fen);
        GameViewData gv4p;
        gv4p.mode = "4P";
        gv4p.bases = 3;
        gv4p.timeControlEnabled = false;

        BotMoveTelemetry telemOn;
        std::string chosenOn = agentOn.computeMove(board4p, gv4p, 2, 0, &telemOn);
        CHECK_FALSE(chosenOn.empty());
        CHECK_TRUE(telemOn.present);
        CHECK_TRUE(chosenOn != "35e-34");
        CHECK_TRUE(chosenOn != "34e-33");
        CHECK_TRUE(chosenOn != "36e-35");
        CHECK_TRUE(chosenOn != "37");
        CHECK_TRUE(chosenOn != "37+e");
        const bool attacksLiveC =
            (chosenOn.rfind("84bdef", 0) == 0) ||
            (chosenOn == "37+c" || chosenOn == "37+b" || chosenOn == "37+d") ||
            (chosenOn == "35e+b" || chosenOn == "35e+c");
        CHECK_TRUE(attacksLiveC);

        OctiBoard bDead33(GAME_MODE_4);
        bDead33.fromPositionString(deadBase33Fen);
        OctiEvalBreakdown bdOn33 =
            OctiBotEngine::evaluatePositionBreakdown(bDead33, PLAYER_B, agentOn.profile());
        CHECK_EQUAL(0, bdOn33.capturedEnemyBases);

        // Fallback when fix_4p_coalition_eval = false restores legacy dead-base evaluation
        OctiBotConfigStore cfgOff = cfgOn;
        cfgOff.set("fix_4p_coalition_eval", "false");
        StockAlphaBetaAgent agentOff(cfgOff);
        CHECK_FALSE(agentOff.profile().fixFourPlayerCoalitionEval);
        OctiEvalBreakdown bdOff33 =
            OctiBotEngine::evaluatePositionBreakdown(bDead33, PLAYER_B, agentOff.profile());
        CHECK_TRUE(bdOff33.capturedEnemyBases > 0);
    }

    // 4. 0-cp non-4P invariance (2P_3B) between fix_4p_coalition_eval = true and false
    {
        const std::string fen2p3b =
            "2:3:0:0:P:A:-:0:3,1,16,0:2,1,14,0:A33ab,A55ace,A73a,B37ef,B56def,B77e";
        OctiBoard b2p(GAME_MODE_2);
        b2p.fromPositionString(fen2p3b);

        OctiBotConfigStore cfg2pOn;
        cfg2pOn.set("fix_4p_coalition_eval", "true");
        cfg2pOn.set("use_opening_book", "false");
        cfg2pOn.set("root_score_jitter", "0");
        cfg2pOn.set("lazy_smp_threads", "1");
        cfg2pOn.set("max_search_depth", "3");
        cfg2pOn.set("time_budget_ms", "2000");
        cfg2pOn.set("verbosity", "0");

        OctiBotConfigStore cfg2pOff = cfg2pOn;
        cfg2pOff.set("fix_4p_coalition_eval", "false");

        StockAlphaBetaAgent agent2pOn(cfg2pOn);
        StockAlphaBetaAgent agent2pOff(cfg2pOff);
        CHECK_TRUE(agent2pOn.profile().fixFourPlayerCoalitionEval);
        CHECK_FALSE(agent2pOff.profile().fixFourPlayerCoalitionEval);

        for (OctiPlayer side : {PLAYER_A, PLAYER_B}) {
            OctiEvalBreakdown bdOn =
                OctiBotEngine::evaluatePositionBreakdown(b2p, side, agent2pOn.profile());
            OctiEvalBreakdown bdOff =
                OctiBotEngine::evaluatePositionBreakdown(b2p, side, agent2pOff.profile());
            CHECK_EQUAL(bdOff.totalScore, bdOn.totalScore);
            CHECK_EQUAL(bdOff.sumTerms(), bdOn.sumTerms());
        }

        GameViewData gv2p;
        gv2p.mode = "2P";
        gv2p.bases = 3;
        gv2p.timeControlEnabled = false;
        BotMoveTelemetry tOn, tOff;
        std::string mvOn = agent2pOn.computeMove(b2p, gv2p, 1, 0, &tOn);
        std::string mvOff = agent2pOff.computeMove(b2p, gv2p, 1, 0, &tOff);
        CHECK_EQUAL(mvOff, mvOn);
        CHECK_EQUAL(tOff.evalScore, tOn.evalScore);
        CHECK_EQUAL(tOff.nodesVisited, tOn.nodesVisited);
    }
}

TEST(OctiBotConfigStoreTest, TokenPoolAndResolution) {
    const std::string conf = R"(
bot_token = auto
bot_token_stock = octi_bot_1111111111111111111111111111111111111111111111111111111111111111
bot_token_fast = octi_bot_2222222222222222222222222222222222222222222222222222222222222222
)";

    OctiBotConfigStore store;
    std::string err;
    CHECK_TRUE(store.parseString(conf, err));

    auto pool = store.tokenPool();
    CHECK_EQUAL(2, pool.size());
    CHECK_EQUAL("fast", pool[0].first);
    CHECK_EQUAL("stock", pool[1].first);

    CHECK_EQUAL("octi_bot_1111111111111111111111111111111111111111111111111111111111111111",
                store.resolveTokenForRobot("stock"));
    CHECK_EQUAL("octi_bot_2222222222222222222222222222222222222222222222222222222222222222",
                store.resolveTokenForRobot("fast"));
    CHECK_EQUAL("", store.resolveTokenForRobot("unknown"));
}

TEST(OctiBotConfigStoreTest, FileSaveAndPermissions) {
    char tmpl[] = "/tmp/octibot_cfg_test_XXXXXX";
    char *dir = ::mkdtemp(tmpl);
    CHECK_TRUE(dir != nullptr);

    std::string cfgPath = std::string(dir) + "/test.conf";
    OctiBotConfigStore store;
    store.set("key1", "val1");
    store.set("key2", "val2");

    std::string err;
    CHECK_TRUE(store.saveFile(cfgPath, err));

    struct stat st;
    CHECK_EQUAL(0, ::stat(cfgPath.c_str(), &st));
    CHECK_EQUAL(0600, st.st_mode & 0777);

    OctiBotConfigStore loaded;
    CHECK_TRUE(loaded.loadFile(cfgPath, err));
    CHECK_EQUAL("val1", loaded.getString("key1"));
    CHECK_EQUAL("val2", loaded.getString("key2"));

    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
}

TEST(OctiBotConfigStoreTest, BoundaryAndMalformedSyntax) {
    OctiBotConfigStore store;
    std::string err;

    CHECK_TRUE(store.parseString("", err));
    CHECK_EQUAL(0, store.keys().size());

    CHECK_TRUE(store.parseString("# Comment 1\n; Comment 2\n", err));
    CHECK_EQUAL(0, store.keys().size());

    const std::string quoted = "greeting = \"Hello = World; # Test\"\npath = 'C:\\foo\\bar'";
    CHECK_TRUE(store.parseString(quoted, err));
    CHECK_EQUAL("Hello = World; # Test", store.getString("greeting"));
    CHECK_EQUAL("C:\\foo\\bar", store.getString("path"));

    CHECK_FALSE(store.parseString("invalid_line_without_equals", err));
    CHECK_TRUE(err.find("Missing '='") != std::string::npos);

    CHECK_FALSE(store.parseString("bad = \"unterminated", err));
    CHECK_TRUE(err.find("Unterminated quote") != std::string::npos);

    CHECK_FALSE(store.parseString("[unclosed_section", err));
    CHECK_TRUE(err.find("missing ']'") != std::string::npos);

    store.set("bad_int", "not_a_number");
    CHECK_EQUAL(42, store.getInt("bad_int", 42));
    store.set("bad_double", "invalid_double");
    CHECK_EQUAL(3.14, store.getDouble("bad_double", 3.14));
}

TEST(OctiBotConfigStoreTest, RapidCheckConfigRoundTrip) {
    bool passed = rc::check("OctiBotConfig key-value round-trip invariance", []() {
        int count = *rc::gen::inRange(1, 10);
        OctiBotConfigStore store;
        std::map<std::string, std::string> expected;

        for (int i = 0; i < count; ++i) {
            std::string k = "key_" + std::to_string(i);
            std::string v = "val_" + std::to_string(*rc::gen::inRange(0, 1000));
            store.set(k, v);
            expected[k] = v;
        }

        std::string err;
        char tmpl[] = "/tmp/octibot_rc_XXXXXX";
        char *dir = ::mkdtemp(tmpl);
        RC_ASSERT(dir != nullptr);
        std::string path = std::string(dir) + "/rc.conf";

        RC_ASSERT(store.saveFile(path, err));

        OctiBotConfigStore loaded;
        RC_ASSERT(loaded.loadFile(path, err));

        for (const auto &kv : expected) {
            RC_ASSERT(loaded.getString(kv.first) == kv.second);
        }

        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    });
    CHECK_TRUE(passed);
}

// ============================================================================
// 2. OctiBotPolicyEngine Tests
// ============================================================================

TEST_GROUP(OctiBotPolicyTest) {
};

TEST(OctiBotPolicyTest, TableCompatibilityFilters) {
    OctiBotConfigStore config;
    config.set("accept_modes", "2P, OFK");
    config.set("accept_bases", "3");
    config.set("accept_super_prongs", "false");
    config.set("accept_edgeless", "false");
    config.set("accept_time_control", "any");

    OctiBotPolicyEngine policy(config);

    TableSummaryInfo validTable;
    validTable.mode = "2P";
    validTable.bases = 3;
    validTable.superProngs = false;
    validTable.edgeless = false;
    validTable.allowRobots = true;
    validTable.phase = "WAITING_FOR_PLAYERS";
    validTable.seatsTotal = 2;
    validTable.seatsFilled = 1;

    CHECK_TRUE(policy.isTableCompatible(validTable, "test_owner", "stock"));

    TableSummaryInfo noRobots = validTable;
    noRobots.allowRobots = false;
    CHECK_FALSE(policy.isTableCompatible(noRobots, "test_owner", "stock"));

    TableSummaryInfo mode4p = validTable;
    mode4p.mode = "4P";
    CHECK_FALSE(policy.isTableCompatible(mode4p, "test_owner", "stock"));

    TableSummaryInfo bases1 = validTable;
    bases1.bases = 1;
    CHECK_FALSE(policy.isTableCompatible(bases1, "test_owner", "stock"));

    TableSummaryInfo superP = validTable;
    superP.superProngs = true;
    CHECK_FALSE(policy.isTableCompatible(superP, "test_owner", "stock"));
}

TEST(OctiBotPolicyTest, FriendAndBanListGovernance) {
    OctiBotConfigStore config;
    config.set("friend_list", "alice, bob");
    config.set("ban_list", "troll, griefer");

    OctiBotPolicyEngine policy(config);
    CHECK_TRUE(policy.isFriend("Alice"));
    CHECK_TRUE(policy.isFriend("bob"));
    CHECK_FALSE(policy.isFriend("charlie"));

    CHECK_TRUE(policy.isBanned("Troll"));
    CHECK_TRUE(policy.isBanned("griefer"));
    CHECK_FALSE(policy.isBanned("test_owner"));

    policy.addFriend("charlie");
    CHECK_TRUE(policy.isFriend("charlie"));
    policy.removeFriend("alice");
    CHECK_FALSE(policy.isFriend("alice"));

    policy.addBan("bad_actor");
    CHECK_TRUE(policy.isBanned("bad_actor"));
    policy.removeBan("troll");
    CHECK_FALSE(policy.isBanned("troll"));
}

TEST(OctiBotPolicyTest, TableRankingPriorities) {
    OctiBotConfigStore config;
    config.set("friend_list", "alice");
    OctiBotPolicyEngine policy(config);

    TableSummaryInfo t1;
    t1.roomId = "t1";
    t1.hostHandle = "stranger";
    t1.seatsTotal = 2;
    t1.seatsFilled = 0;
    t1.phase = "WAITING_FOR_PLAYERS";

    TableSummaryInfo t2;
    t2.roomId = "t2";
    t2.hostHandle = "alice";
    t2.seatsTotal = 2;
    t2.seatsFilled = 1;
    t2.phase = "WAITING_FOR_PLAYERS";

    TableSummaryInfo t3;
    t3.roomId = "t3";
    t3.hostHandle = "test_owner";
    t3.seatsTotal = 2;
    t3.seatsFilled = 1;
    t3.phase = "WAITING_FOR_PLAYERS";

    std::vector<TableSummaryInfo> tables = {t1, t2, t3};
    auto ranked = policy.rankCompatibleTables(tables, "test_owner", "stock");

    CHECK_EQUAL(3, ranked.size());
    CHECK_EQUAL("t3", ranked[0].roomId);
    CHECK_EQUAL("t2", ranked[1].roomId);
    CHECK_EQUAL("t1", ranked[2].roomId);
}

TEST(OctiBotPolicyTest, ProposalAcceptanceDecisions) {
    OctiBotConfigStore config;
    config.set("accept_draw_eval_threshold", "-1500");
    config.set("accept_undo", "friends_only");
    config.set("friend_list", "friend1");

    OctiBotPolicyEngine policy(config);

    GameProposalInfo drawProp;
    drawProp.type = "DRAW_OFFER";
    CHECK_FALSE(policy.shouldAcceptProposal(drawProp, "opp", 0, 0));
    CHECK_TRUE(policy.shouldAcceptProposal(drawProp, "opp", -2000, 0));

    GameProposalInfo undoProp;
    undoProp.type = "UNDO_REQUEST";
    CHECK_FALSE(policy.shouldAcceptProposal(undoProp, "stranger", 0, 0));
    CHECK_TRUE(policy.shouldAcceptProposal(undoProp, "friend1", 0, 0));
}

// ============================================================================
// 3. OctiBotConversationEngine Tests
// ============================================================================

TEST_GROUP(OctiBotIntegrationLoopbackTest) {
    std::unique_ptr<TestServerEnv> env;

    void setup() {
        env = std::make_unique<TestServerEnv>();
    }

    void teardown() {
        env.reset();
    }
};

TEST(OctiBotIntegrationLoopbackTest, FullGameAndHumanEloInvariant) {
    VerifiedClaims claims;
    claims.provider = "google";
    claims.sub = "sub-owner1";
    claims.name = "test_owner";
    claims.email = "test_owner@example.com";
    auto loginRes = env->store.loginWithSso(claims, "test-agent");
    int64_t ownerId = loginRes.profile.playerId;
    CHECK_TRUE(ownerId > 0);
    env->store.setPlayerMaxRobots(ownerId, kMaxRobotsPerPlayer);

    auto r1 = env->store.createRobot(ownerId, "stock", "Stock Bot");
    auto r2 = env->store.createRobot(ownerId, "bot_fast", "Fast Bot");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(r1.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(r2.status));

    OctiBotConfigStore config;
    config.set("server_host", "127.0.0.1");
    config.set("server_port", std::to_string(env->port));
    config.set("table_behavior", "auto");
    config.set("min_move_think_ms", "0");

    config.set("bot_token_stock", r1.rawToken);
    config.set("bot_token_bot_fast", r2.rawToken);

    OctiBotConfigStore stockConf = config.resolveProfile("stock");
    stockConf.set("table_behavior", "host_only");
    stockConf.set("bot_token", r1.rawToken);

    OctiBotConfigStore fastConf = config.resolveProfile("bot_fast");
    fastConf.set("table_behavior", "join_only");
    fastConf.set("bot_token", r2.rawToken);

    auto stockAgent = std::make_unique<StockAlphaBetaAgent>(stockConf);
    auto stockRunner = std::make_unique<OctiBotRunner>(std::move(stockAgent), stockConf);

    auto fastAgent = std::make_unique<StockAlphaBetaAgent>(fastConf);
    auto fastRunner = std::make_unique<OctiBotRunner>(std::move(fastAgent), fastConf);

    std::string err;
    CHECK_TRUE(stockRunner->connectAndAuthenticate(err));
    CHECK_TRUE(fastRunner->connectAndAuthenticate(err));

    stockRunner->start();
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    fastRunner->start();

    int timeoutLoops = 50;
    while (timeoutLoops-- > 0) {
        if (!stockRunner->currentRoomId().empty() &&
            stockRunner->currentPhase() == "IN_PROGRESS") {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK_EQUAL("IN_PROGRESS", stockRunner->currentPhase());

    std::this_thread::sleep_for(std::chrono::milliseconds(1000));

    stockRunner->stop();
    fastRunner->stop();

    PlayerProfile ownerProf;
    CHECK_TRUE(env->store.getProfile(ownerId, ownerProf));
    CHECK_EQUAL(1200, ownerProf.elo2p);
}

TEST(OctiBotIntegrationLoopbackTest, SupersedingTokenTakeoverAndActiveResume) {
    VerifiedClaims claims;
    claims.provider = "google";
    claims.sub = "sub-owner2";
    claims.name = "test_owner2";
    claims.email = "test_owner2@example.com";
    auto loginRes = env->store.loginWithSso(claims, "test-agent");
    int64_t ownerId = loginRes.profile.playerId;

    auto r1 = env->store.createRobot(ownerId, "takeover_bot", "Takeover Bot");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(r1.status));

    OctiBotConfigStore conf;
    conf.set("server_host", "127.0.0.1");
    conf.set("server_port", std::to_string(env->port));
    conf.set("bot_token", r1.rawToken);
    conf.set("table_behavior", "host_only");

    auto agent1 = std::make_unique<StockAlphaBetaAgent>(conf);
    auto runner1 = std::make_unique<OctiBotRunner>(std::move(agent1), conf);

    std::string err;
    CHECK_TRUE(runner1->connectAndAuthenticate(err));
    runner1->start();

    for (int i = 0; i < 30; ++i) {
        if (!runner1->currentRoomId().empty()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    std::string roomId = runner1->currentRoomId();
    CHECK_FALSE(roomId.empty());

    // By default (allow_supersede = false), a second runner is blocked from kicking runner1
    auto blockedAgent = std::make_unique<StockAlphaBetaAgent>(conf);
    auto blockedRunner = std::make_unique<OctiBotRunner>(std::move(blockedAgent), conf);
    CHECK_FALSE(blockedRunner->connectAndAuthenticate(err));
    CHECK_FALSE(runner1->isSuperseded());

    // Explicit allow_supersede = true permits superseding takeover and active room resume
    conf.set("allow_supersede", "true");
    auto agent2 = std::make_unique<StockAlphaBetaAgent>(conf);
    auto runner2 = std::make_unique<OctiBotRunner>(std::move(agent2), conf);
    CHECK_TRUE(runner2->connectAndAuthenticate(err));

    CHECK_EQUAL(roomId, runner2->identity().activeRoomId);

    for (int i = 0; i < 30; ++i) {
        if (runner1->isSuperseded()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK_TRUE(runner1->isSuperseded());

    runner1->stop();
    runner2->stop();
}

TEST(OctiBotIntegrationLoopbackTest, PoliteHostSeatingWaitForHumanAndRandom) {
    // 1. Unit checks on OctiBotPolicyEngine::buildHostTableRequest() and isTableCompatible()
    {
        OctiBotConfigStore cfgDefault;
        OctiBotPolicyEngine polDefault(cfgDefault);
        CHECK_EQUAL(0, polDefault.buildHostTableRequest().seat);

        OctiBotConfigStore cfgSeat1;
        cfgSeat1.set("host_seat", "A");
        OctiBotPolicyEngine polSeat1(cfgSeat1);
        CHECK_EQUAL(1, polSeat1.buildHostTableRequest().seat);

        OctiBotConfigStore cfgSeat2;
        cfgSeat2.set("host_seat", "B");
        OctiBotPolicyEngine polSeat2(cfgSeat2);
        CHECK_EQUAL(2, polSeat2.buildHostTableRequest().seat);

        OctiBotConfigStore cfgRand;
        cfgRand.set("host_seat", "random");
        OctiBotPolicyEngine polRand(cfgRand);
        bool saw1 = false, saw2 = false;
        for (int i = 0; i < 40; ++i) {
            int s = polRand.buildHostTableRequest().seat;
            CHECK_TRUE(s == 1 || s == 2);
            if (s == 1) saw1 = true;
            if (s == 2) saw2 = true;
        }
        CHECK_TRUE(saw1 && saw2);

        TableSummaryInfo ownUnseatedTable;
        ownUnseatedTable.roomId = "room-own";
        ownUnseatedTable.phase = "WAITING_FOR_PLAYERS";
        ownUnseatedTable.mode = "2P";
        ownUnseatedTable.bases = 3;
        ownUnseatedTable.seatsTotal = 2;
        ownUnseatedTable.seatsFilled = 0;
        ownUnseatedTable.allowRobots = true;
        ownUnseatedTable.hostHandle = "polite_bot";
        CHECK_FALSE(polDefault.isTableCompatible(ownUnseatedTable, "test_owner", "polite_bot"));
    }

    // 2. Loopback test: Bot hosts with seat=0 (wait_for_human), human picks Seat 2 (B) -> bot takes Seat 1 (A)
    VerifiedClaims claims;
    claims.provider = "google";
    claims.sub = "sub-polite-owner";
    claims.name = "polite_owner";
    claims.email = "polite@selfso.com";
    auto loginRes = env->store.loginWithSso(claims, "test-agent");
    int64_t humanId = loginRes.profile.playerId;
    CHECK_TRUE(humanId > 0);

    auto rBot = env->store.createRobot(humanId, "polite_bot", "Polite Host Bot");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rBot.status));

    OctiBotConfigStore conf;
    conf.set("server_host", "127.0.0.1");
    conf.set("server_port", std::to_string(env->port));
    conf.set("bot_token", rBot.rawToken);
    conf.set("table_behavior", "host_only");
    conf.set("host_seat", "wait_for_human");
    conf.set("min_move_think_ms", "0");

    auto agent = std::make_unique<StockAlphaBetaAgent>(conf);
    auto runner = std::make_unique<OctiBotRunner>(std::move(agent), conf);

    std::string err;
    CHECK_TRUE(runner->connectAndAuthenticate(err));
    runner->start();

    for (int i = 0; i < 40; ++i) {
        if (!runner->currentRoomId().empty()) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    std::string roomId = runner->currentRoomId();
    CHECK_FALSE(roomId.empty());
    CHECK_EQUAL(0, runner->currentSeat());

    // Human explicitly sits in Seat 2 (Player B); bot should automatically sit in Seat 1 (Player A)
    RoomResult rRes = env->rooms->joinTable(roomId, humanId, 2, "");
    CHECK_EQUAL(static_cast<int>(RoomCode::OK), static_cast<int>(rRes.code));
    CHECK_EQUAL(2, rRes.seat);
    CHECK_FALSE(rRes.gameStarted);

    for (int i = 0; i < 50; ++i) {
        if (runner->currentPhase() == "IN_PROGRESS" && runner->currentSeat() == 1) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
    CHECK_EQUAL("IN_PROGRESS", runner->currentPhase());
    CHECK_EQUAL(1, runner->currentSeat());

    runner->stop();
}

namespace {

#if !defined(__linux__)
static double getProcessCpuTimeMs() {
#if defined(_WIN32)
    FILETIME createTime{}, exitTime{}, kernelTime{}, userTime{};
    if (GetProcessTimes(GetCurrentProcess(), &createTime, &exitTime, &kernelTime, &userTime)) {
        ULARGE_INTEGER k{}, u{};
        k.LowPart = kernelTime.dwLowDateTime;
        k.HighPart = kernelTime.dwHighDateTime;
        u.LowPart = userTime.dwLowDateTime;
        u.HighPart = userTime.dwHighDateTime;
        return static_cast<double>(k.QuadPart + u.QuadPart) / 10000.0;
    }
    return 0.0;
#else
    struct timespec ts{};
    if (::clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts) == 0) {
        return static_cast<double>(ts.tv_sec) * 1000.0 +
               static_cast<double>(ts.tv_nsec) / 1000000.0;
    }
    return 0.0;
#endif
}
#endif

struct LoopbackCountingProxy {
    int targetPort = 0;
    int listenFd = -1;
    int port = 0;
    std::atomic<bool> running{false};
    std::atomic<int> restPollCount{0};
    std::atomic<int> acceptedConnCount{0};
    std::atomic<std::int64_t> clientBytesSent{0};
    std::mutex fdsMutex;
    std::vector<int> activeFds;
    std::set<int> proxyTids;
    std::thread acceptThread;
    std::vector<std::thread> workerThreads;

    explicit LoopbackCountingProxy(int upstreamPort) : targetPort(upstreamPort) {
        listenFd = ::socket(AF_INET, SOCK_STREAM, 0);
        int opt = 1;
        ::setsockopt(listenFd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
        sockaddr_in addr{};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        addr.sin_port = 0;
        if (::bind(listenFd, reinterpret_cast<sockaddr *>(&addr), sizeof(addr)) == 0 &&
            ::listen(listenFd, 32) == 0) {
            socklen_t len = sizeof(addr);
            if (::getsockname(listenFd, reinterpret_cast<sockaddr *>(&addr), &len) == 0) {
                port = ntohs(addr.sin_port);
                running.store(true);
                acceptThread = std::thread([this]() {
                    {
                        std::lock_guard<std::mutex> lock(fdsMutex);
                        proxyTids.insert( static_cast<int>(::gettid()) );
                    }
                    acceptLoop();
                });
            }
        }
    }

    ~LoopbackCountingProxy() {
        stop();
    }

    bool isProxyTid(int tid) {
        std::lock_guard<std::mutex> lock(fdsMutex);
        return proxyTids.count(tid) > 0;
    }

    void acceptLoop() {
        while (running.load()) {
            sockaddr_in cliAddr{};
            socklen_t cliLen = sizeof(cliAddr);
            int clientFd = ::accept(listenFd, reinterpret_cast<sockaddr *>(&cliAddr), &cliLen);
            if (clientFd < 0) {
                break;
            }
            acceptedConnCount.fetch_add(1);
            int upstreamFd = ::socket(AF_INET, SOCK_STREAM, 0);
            sockaddr_in upAddr{};
            upAddr.sin_family = AF_INET;
            upAddr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            upAddr.sin_port = htons(static_cast<uint16_t>(targetPort));
            if (::connect(upstreamFd, reinterpret_cast<sockaddr *>(&upAddr), sizeof(upAddr)) < 0) {
                ::close(clientFd);
                ::close(upstreamFd);
                continue;
            }

            std::lock_guard<std::mutex> lock(fdsMutex);
            if (!running.load()) {
                ::close(clientFd);
                ::close(upstreamFd);
                break;
            }
            activeFds.push_back(clientFd);
            activeFds.push_back(upstreamFd);

            workerThreads.emplace_back([this, clientFd, upstreamFd]() {
                {
                    std::lock_guard<std::mutex> tlock(fdsMutex);
                    proxyTids.insert(static_cast<int>(::gettid()));
                }
                char buf[4096];
                while (running.load()) {
                    ssize_t n = ::recv(clientFd, buf, sizeof(buf), 0);
                    if (n <= 0) break;
                    clientBytesSent.fetch_add(static_cast<std::int64_t>(n));
                    std::string chunk(buf, static_cast<std::size_t>(n));
                    std::size_t pos = 0;
                    while ((pos = chunk.find("GET /api/v1/", pos)) != std::string::npos) {
                        std::size_t lineEnd = chunk.find("\r\n", pos);
                        std::string reqLine = (lineEnd == std::string::npos)
                            ? chunk.substr(pos)
                            : chunk.substr(pos, lineEnd - pos);
                        if (reqLine.find("events?stream=1") == std::string::npos &&
                            (reqLine.find("GET /api/v1/games/") == 0 ||
                             reqLine.find("GET /api/v1/tables") == 0 ||
                             reqLine.find("GET /api/v1/lobby/state") == 0 ||
                             reqLine.find("GET /api/v1/health") == 0)) {
                            restPollCount.fetch_add(1);
                        }
                        pos += 12;
                    }
                    ssize_t sent = 0;
                    while (sent < n) {
                        ssize_t w = ::send(upstreamFd, buf + sent, static_cast<std::size_t>(n - sent), MSG_NOSIGNAL);
                        if (w <= 0) break;
                        sent += w;
                    }
                    if (sent < n) break;
                }
                ::shutdown(upstreamFd, SHUT_RDWR);
                ::shutdown(clientFd, SHUT_RDWR);
            });
            workerThreads.emplace_back([this, clientFd, upstreamFd]() {
                {
                    std::lock_guard<std::mutex> tlock(fdsMutex);
                    proxyTids.insert(static_cast<int>(::gettid()));
                }
                char buf[4096];
                while (running.load()) {
                    ssize_t n = ::recv(upstreamFd, buf, sizeof(buf), 0);
                    if (n <= 0) break;
                    ssize_t sent = 0;
                    while (sent < n) {
                        ssize_t w = ::send(clientFd, buf + sent, static_cast<std::size_t>(n - sent), MSG_NOSIGNAL);
                        if (w <= 0) break;
                        sent += w;
                    }
                    if (sent < n) break;
                }
                ::shutdown(clientFd, SHUT_RDWR);
                ::shutdown(upstreamFd, SHUT_RDWR);
            });
        }
    }

    void stop() {
        if (!running.exchange(false)) {
            return;
        }
        if (listenFd >= 0) {
            ::shutdown(listenFd, SHUT_RDWR);
            ::close(listenFd);
            listenFd = -1;
        }
        {
            std::lock_guard<std::mutex> lock(fdsMutex);
            for (int fd : activeFds) {
                ::shutdown(fd, SHUT_RDWR);
            }
        }
        if (acceptThread.joinable()) {
            acceptThread.join();
        }
        std::vector<std::thread> threadsToJoin;
        std::vector<int> fdsToClose;
        {
            std::lock_guard<std::mutex> lock(fdsMutex);
            threadsToJoin.swap(workerThreads);
            fdsToClose.swap(activeFds);
        }
        for (auto &t : threadsToJoin) {
            if (t.joinable()) {
                t.join();
            }
        }
        for (int fd : fdsToClose) {
            ::close(fd);
        }
    }
};

static std::set<int> snapshotCurrentProcessTids() {
    std::set<int> tids;
#if defined(__linux__)
    std::error_code ec;
    for (const auto &entry : std::filesystem::directory_iterator("/proc/self/task", ec)) {
        if (ec) break;
        std::string name = entry.path().filename().string();
        int tid = std::atoi(name.c_str());
        if (tid > 0) {
            tids.insert(tid);
        }
    }
#endif
    return tids;
}

static double getBotThreadsCpuTimeMs(const std::set<int> &excludedBaselineTids,
                                     LoopbackCountingProxy &proxy,
                                     int *outMeasuredThreads = nullptr) {
    int count = 0;
    double totalMs = 0.0;
#if defined(__linux__)
    std::error_code ec;
    for (const auto &entry : std::filesystem::directory_iterator("/proc/self/task", ec)) {
        if (ec) break;
        std::string name = entry.path().filename().string();
        int tid = std::atoi(name.c_str());
        if (tid <= 0 || excludedBaselineTids.count(tid) > 0 || proxy.isProxyTid(tid)) {
            continue;
        }
        clockid_t cid = static_cast<clockid_t>((~static_cast<std::uint32_t>(tid) << 3) | 6u);
        struct timespec ts{};
        if (::clock_gettime(cid, &ts) == 0) {
            ++count;
            totalMs += static_cast<double>(ts.tv_sec) * 1000.0 +
                       static_cast<double>(ts.tv_nsec) / 1000000.0;
        }
    }
#else
    (void) excludedBaselineTids;
    (void) proxy;
    count = 5;
    totalMs = getProcessCpuTimeMs();
#endif
    if (outMeasuredThreads) {
        *outMeasuredThreads = count;
    }
    return totalMs;
}

} // namespace

TEST(OctiBotIntegrationLoopbackTest, SeatedWaitingBotZeroIdleRestPollingAndInstantSseWakeup) {
    VerifiedClaims claims;
    claims.provider = "google";
    claims.sub = "sub-event-driven-owner";
    claims.name = "event_owner";
    claims.email = "event_owner@selfso.com";
    auto loginRes = env->store.loginWithSso(claims, "test-agent");
    int64_t humanId = loginRes.profile.playerId;
    CHECK_TRUE(humanId > 0);
    env->store.setPlayerMaxRobots(humanId, kMaxRobotsPerPlayer);

    auto rBot = env->store.createRobot(humanId, "idle_zero_bot", "Idle Zero Poll Bot");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rBot.status));

    auto rLobby = env->store.createRobot(humanId, "idle_lobby_bot", "Idle Lobby-Only Bot");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rLobby.status));

    LoopbackCountingProxy proxy(env->port);
    CHECK_TRUE(proxy.port > 0);
    std::set<int> baselineTids = snapshotCurrentProcessTids();

    OctiBotConfigStore conf;
    conf.set("server_host", "127.0.0.1");
    conf.set("server_port", std::to_string(proxy.port));
    conf.set("bot_token", rBot.rawToken);
    conf.set("table_behavior", "host_only");
    conf.set("host_seat", "A");
    conf.set("min_move_think_ms", "0");

    auto agent = std::make_unique<StockAlphaBetaAgent>(conf);
    auto runner = std::make_unique<OctiBotRunner>(std::move(agent), conf);

    OctiBotConfigStore lobbyConf;
    lobbyConf.set("server_host", "127.0.0.1");
    lobbyConf.set("server_port", std::to_string(proxy.port));
    lobbyConf.set("bot_token", rLobby.rawToken);
    lobbyConf.set("lobby_only", "true");
    lobbyConf.set("table_behavior", "lobby_only");

    auto lobbyAgent = std::make_unique<StockAlphaBetaAgent>(lobbyConf);
    auto lobbyRunner = std::make_unique<OctiBotRunner>(std::move(lobbyAgent), lobbyConf);
    CHECK_TRUE(lobbyRunner->isLobbyOnly());

    std::string err;
    CHECK_TRUE(runner->connectAndAuthenticate(err));
    CHECK_TRUE(lobbyRunner->connectAndAuthenticate(err));
    runner->start();
    lobbyRunner->start();

    for (int i = 0; i < 60; ++i) {
        if (!runner->currentRoomId().empty() &&
            runner->currentPhase() == "WAITING_FOR_PLAYERS" &&
            runner->networkClient().isLobbyEventStreamActive() &&
            runner->networkClient().isGameEventStreamActive() &&
            lobbyRunner->networkClient().isLobbyEventStreamActive()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    std::string roomId = runner->currentRoomId();
    CHECK_FALSE(roomId.empty());
    CHECK_EQUAL("WAITING_FOR_PLAYERS", runner->currentPhase());
    CHECK_TRUE(runner->networkClient().isLobbyEventStreamActive());
    CHECK_TRUE(runner->networkClient().isGameEventStreamActive());
    CHECK_TRUE(lobbyRunner->networkClient().isLobbyEventStreamActive());

    // Allow initial table-host SSE event and first GameView fetch to settle
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    proxy.restPollCount.store(0);
    proxy.acceptedConnCount.store(0);
    proxy.clientBytesSent.store(0);

    // 1. Nominal Idle Network & CPU Regression Check:
    //    Over a 1,500 ms idle window with both a seated WAITING_FOR_PLAYERS bot and a lobby_only bot:
    //    - 0 REST polls, 0 new TCP accepts, 0 client-to-server bytes sent
    //    - All 5 bot threads (2 runner loops + 3 SSE client streams) consume < 10 ms CPU combined (< 0.67% of 1 core)
    int measuredBotThreadsBefore = 0;
    int measuredBotThreadsAfter = 0;
    double botCpuBeforeMs = getBotThreadsCpuTimeMs(baselineTids, proxy, &measuredBotThreadsBefore);
    std::this_thread::sleep_for(std::chrono::milliseconds(1500));
    double idleBotCpuDeltaMs = getBotThreadsCpuTimeMs(baselineTids, proxy, &measuredBotThreadsAfter) - botCpuBeforeMs;

    CHECK_EQUAL(0, proxy.restPollCount.load());
    CHECK_EQUAL(0, proxy.acceptedConnCount.load());
    CHECK_EQUAL(0, static_cast<int>(proxy.clientBytesSent.load()));
    CHECK_TRUE(measuredBotThreadsBefore >= 5);
    CHECK_TRUE(measuredBotThreadsAfter >= 5);
    DOUBLES_EQUAL(0.0, idleBotCpuDeltaMs, 10.0);

    // 2. Boundary: MCP waitForEvent() remains isolated from internal runner wakeups and does not trigger REST polls
    proxy.restPollCount.store(0);
    runner->notifyEvent("MCP_EXTERNAL_PING");
    std::string mcpReason;
    CHECK_TRUE(runner->waitForEvent(50, mcpReason));
    CHECK_EQUAL("MCP_EXTERNAL_PING", mcpReason);
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    CHECK_EQUAL(0, proxy.restPollCount.load());

    // 3. Nominal SSE wakeup: human joins Seat 2 -> runner wakes via SSE and transitions to IN_PROGRESS in < 100 ms
    auto tJoin0 = std::chrono::steady_clock::now();
    RoomResult rRes = env->rooms->joinTable(roomId, humanId, 2, "");
    CHECK_EQUAL(static_cast<int>(RoomCode::OK), static_cast<int>(rRes.code));
    CHECK_TRUE(rRes.gameStarted);

    for (int i = 0; i < 100; ++i) {
        if (runner->currentPhase() == "IN_PROGRESS") {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    auto wakeElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - tJoin0).count();
    CHECK_EQUAL("IN_PROGRESS", runner->currentPhase());
    CHECK_TRUE(wakeElapsedMs < 100);

    // 4. Fault injection: superseding robot token emits SSE closed(ROBOT_TOKEN_SUPERSEDED) and immediately halts runner
    OctiNetworkClient takeoverClient;
    takeoverClient.setEndpoint("127.0.0.1", env->port);
    takeoverClient.setBotToken(rBot.rawToken);
    auto tkRes = takeoverClient.connectRobot(false);
    CHECK_TRUE(tkRes.ok);

    for (int i = 0; i < 60; ++i) {
        if (runner->isSuperseded()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK_TRUE(runner->isSuperseded());

    lobbyRunner->stop();
    runner->stop();
    takeoverClient.disconnectRobot();
    proxy.stop();
}

namespace {

class CustomGreetingOnStartAgent : public StockAlphaBetaAgent {
public:
    using StockAlphaBetaAgent::StockAlphaBetaAgent;

    std::atomic<int> startCalls{0};
    std::atomic<int> lastSeat{0};
    std::mutex mu;
    std::string lastRoomId;
    std::string greetingText = "Custom agent ready to play!";

    void onGameStarted(const GameViewData &game,
                       int mySeat,
                       std::string &outGreetingChat) override {
        ++startCalls;
        lastSeat.store(mySeat);
        {
            std::lock_guard<std::mutex> lock(mu);
            lastRoomId = game.roomId;
        }
        outGreetingChat = greetingText;
    }
};

} // namespace

TEST(OctiBotIntegrationLoopbackTest, OnGameStartedCallbackPostsGreetingOnceAndNotOnReconnect) {
    VerifiedClaims ownerClaims;
    ownerClaims.provider = "google";
    ownerClaims.sub = "sub-ongamestart-owner";
    ownerClaims.name = "owner_start";
    ownerClaims.email = "owner_start@example.com";
    auto ownerLogin = env->store.loginWithSso(ownerClaims, "test-agent");
    CHECK_TRUE(ownerLogin.profile.playerId > 0);

    auto botRec = env->store.createRobot(ownerLogin.profile.playerId, "starter_greet_bot", "Starter Greet Bot");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(botRec.status));

    OctiNetworkClient humanClient;
    humanClient.setEndpoint("127.0.0.1", env->port);
    humanClient.setSessionToken(ownerLogin.sessionToken);

    CreateTableRequest req;
    req.mode = "2P";
    req.bases = 3;
    req.allowRobots = true;
    req.seat = 1; // Human moves first (ply 0)
    auto created = humanClient.createTable(req);
    CHECK_TRUE(created.ok);
    const std::string roomId = created.data.roomId;
    CHECK_FALSE(roomId.empty());

    OctiBotConfigStore cfg;
    cfg.set("server_host", "127.0.0.1");
    cfg.set("server_port", std::to_string(env->port));
    cfg.set("robot_name", "starter_greet_bot");
    cfg.set("bot_token", botRec.rawToken);
    cfg.set("table_behavior", "idle");
    cfg.set("allow_supersede", "true");
    cfg.set("verbosity", "0");
    cfg.set("max_search_depth", "2");
    cfg.set("time_budget_ms", "100");
    cfg.set("announce_move_search_chat", "false");

    auto agent1UPtr = std::make_unique<CustomGreetingOnStartAgent>(cfg);
    CustomGreetingOnStartAgent *agent1 = agent1UPtr.get();
    OctiBotRunner runner1(std::move(agent1UPtr), cfg);
    std::string err;
    CHECK_TRUE_TEXT(runner1.connectAndAuthenticate(err), err.c_str());
    runner1.start();

    int seat = 0;
    CHECK_TRUE_TEXT(runner1.joinRoomById(roomId, 2, seat, err), err.c_str());
    CHECK_EQUAL(2, seat);

    auto countChatOccurrences = [&](const std::string &needle) -> int {
        auto evs = humanClient.pollGameEvents(roomId, 0, 200);
        if (!evs.ok) {
            return 0;
        }
        int cnt = 0;
        for (const auto &ev : evs.data) {
            if (ev.event == "CHAT" || ev.event == "BOARD_CHAT") {
                try {
                    auto j = nlohmann::json::parse(ev.dataJson);
                    if (j.value("handle", "") == "starter_greet_bot" &&
                        j.value("text", "").find(needle) != std::string::npos) {
                        ++cnt;
                    }
                } catch (...) {}
            }
        }
        return cnt;
    };

    for (int i = 0; i < 100; ++i) {
        if (agent1->startCalls.load() >= 1 && countChatOccurrences("Custom agent ready to play!") >= 1) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK_EQUAL(1, agent1->startCalls.load());
    CHECK_EQUAL(2, agent1->lastSeat.load());
    {
        std::lock_guard<std::mutex> lock(agent1->mu);
        CHECK_EQUAL(roomId, agent1->lastRoomId);
    }
    CHECK_EQUAL(1, countChatOccurrences("Custom agent ready to play!"));
    // Base fallback greeting must not double-post when agent supplied its own greeting
    CHECK_EQUAL(0, countChatOccurrences("Good luck and have fun!"));

    // Human makes ply 1 so the room is mid-game, then runner1 stops and runner2 reconnects
    auto gv = humanClient.fetchGameView(roomId);
    CHECK_TRUE(gv.ok);
    OctiBoard b(GAME_MODE_2, false, false, GAME_BASES_3);
    b.fromPositionString(gv.data.fen);
    auto moves = b.getGame()->generateLegalMoves();
    CHECK_FALSE(moves.empty());
    CHECK_TRUE(humanClient.submitMove(roomId, moves.front().asString()).ok);

    // Wait briefly for runner1 to process move/respond, then stop runner1 and reconnect runner2
    for (int i = 0; i < 60; ++i) {
        auto gvCheck = humanClient.fetchGameView(roomId);
        if (gvCheck.ok && gvCheck.data.plyCount >= 2) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    runner1.stop();

    auto agent2UPtr = std::make_unique<CustomGreetingOnStartAgent>(cfg);
    CustomGreetingOnStartAgent *agent2 = agent2UPtr.get();
    OctiBotRunner runner2(std::move(agent2UPtr), cfg);
    CHECK_TRUE_TEXT(runner2.connectAndAuthenticate(err), err.c_str());
    CHECK_EQUAL(roomId, runner2.currentRoomId());
    runner2.start();

    for (int i = 0; i < 80; ++i) {
        if (agent2->startCalls.load() >= 1) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    // New runner initializes its agent via onGameStarted, but does NOT emit a duplicate greeting mid-game
    CHECK_EQUAL(1, agent2->startCalls.load());
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    CHECK_EQUAL(1, countChatOccurrences("Custom agent ready to play!"));

    runner2.stop();
}

// ============================================================================
// 6. OctiBotLogBuffer Tests
// ============================================================================

TEST_GROUP(OctiBotLogBufferTest) {
};

TEST(OctiBotLogBufferTest, RingBufferCapacityAndEviction) {
    OctiBotConfigStore config;
    auto agent = std::make_unique<StockAlphaBetaAgent>(config);
    OctiBotRunner runner(std::move(agent), config);

    for (int i = 1; i <= 5100; ++i) {
        runner.appendStdoutLine("Log line " + std::to_string(i), false);
    }

    uint64_t oldest = 0;
    uint64_t latest = 0;
    auto allLogs = runner.getLogsAfter(0, &oldest, &latest);
    CHECK_EQUAL(5000, allLogs.size());
    CHECK_EQUAL(102, oldest);
    CHECK_EQUAL(5101, latest);
    CHECK_EQUAL("Log line 101", allLogs.front().line);
    CHECK_EQUAL("Log line 5100", allLogs.back().line);

    auto recentLogs = runner.getLogsAfter(5091, &oldest, &latest);
    CHECK_EQUAL(10, recentLogs.size());
    CHECK_EQUAL(5092, recentLogs.front().seq);
    CHECK_EQUAL(5101, recentLogs.back().seq);
}

// ============================================================================
// 7. OctiBotMoveTelemetry Tests
// ============================================================================

TEST_GROUP(OctiBotMoveTelemetryTest) {
};

TEST(OctiBotMoveTelemetryTest, AnnounceMoveSearchChatFlagAndHistoryCap) {
    OctiBotConfigStore config;
    CHECK_TRUE(config.getBool("announce_move_search_chat", true));

    auto agent = std::make_unique<StockAlphaBetaAgent>(config);
    OctiBotRunner runner(std::move(agent), config);
    CHECK_TRUE(runner.announceMoveSearchChat());

    std::map<std::string, std::string> updates;
    updates["announce_move_search_chat"] = "false";
    std::string err;
    CHECK_TRUE(runner.applyConfigUpdates(updates, false, err));
    CHECK_FALSE(runner.announceMoveSearchChat());

    for (int i = 1; i <= 60; ++i) {
        BotMoveTelemetry telem;
        telem.depthReached = 4;
        telem.nodesVisited = 100 * i;
        telem.evalScore = 10;
        telem.elapsedMs = 50;
        telem.present = true;
        runner.recordMoveHistory(i, "move" + std::to_string(i), telem);
    }

    auto history = runner.getMoveHistory();
    CHECK_EQUAL(50, history.size());
    CHECK_EQUAL(11, history.front().ply);
    CHECK_EQUAL(60, history.back().ply);
}

// ============================================================================
// 8. OctiBotConfigHotReload Tests
// ============================================================================

TEST_GROUP(OctiBotConfigHotReloadTest) {
};

TEST(OctiBotConfigHotReloadTest, LockedKeysRejectionAndHotReload) {
    OctiBotConfigStore config;
    auto agent = std::make_unique<StockAlphaBetaAgent>(config);
    OctiBotRunner runner(std::move(agent), config);

    std::map<std::string, std::string> badUpdates;
    badUpdates["server_host"] = "evil.com";
    std::string err;
    CHECK_FALSE(runner.applyConfigUpdates(badUpdates, false, err));
    CHECK_TRUE(err.find("server_host") != std::string::npos);

    badUpdates.clear();
    badUpdates["bot_token"] = "stolen";
    CHECK_FALSE(runner.applyConfigUpdates(badUpdates, false, err));

    std::map<std::string, std::string> validUpdates;
    validUpdates["verbosity"] = "1";
    validUpdates["table_behavior"] = "auto";
    validUpdates["publish_move_telemetry"] = "true";
    CHECK_TRUE(runner.applyConfigUpdates(validUpdates, false, err));
    CHECK_EQUAL(1, runner.verbosity());
    CHECK_TRUE(runner.publishMoveTelemetry());
}


namespace {
class TestMutableProfileAgent : public StockAlphaBetaAgent {
public:
    using StockAlphaBetaAgent::StockAlphaBetaAgent;

    int overrideMaxDepth = 2;
    int overrideTimeBudgetMs = 350;

    std::string computeMove(const OctiBoard &board,
                            const GameViewData &game,
                            int mySeat,
                            std::int64_t remainingClockMs,
                            BotMoveTelemetry *outTelemetry = nullptr) override {
        mutableProfile().maxSearchDepth = overrideMaxDepth;
        mutableProfile().timeBudgetMs = overrideTimeBudgetMs;
        return StockAlphaBetaAgent::computeMove(board, game, mySeat, remainingClockMs, outTelemetry);
    }
};

} // namespace

TEST_GROUP(OctiBotSdkExtensionHooks) {
};

TEST(OctiBotSdkExtensionHooks, H3StockAlphaBetaMutableProfileOverride) {
    OctiBotConfigStore cfg;
    cfg.set("max_search_depth", "6");
    cfg.set("time_budget_ms", "5000");
    cfg.set("use_opening_book", "false");

    TestMutableProfileAgent agent(cfg);
    CHECK_EQUAL(6, agent.profile().maxSearchDepth);
    CHECK_EQUAL(5000, agent.profile().timeBudgetMs);

    agent.overrideMaxDepth = 2;
    agent.overrideTimeBudgetMs = 350;

    OctiBoard board(GAME_MODE_2);
    board.getGame()->start(PLAYER_A);
    GameViewData game;
    game.mode = "2P";
    game.bases = 3;
    game.timeControlEnabled = false;

    BotMoveTelemetry telem;
    std::string mv = agent.computeMove(board, game, 1, 0, &telem);
    CHECK_FALSE(mv.empty());
    CHECK_EQUAL(2, agent.profile().maxSearchDepth);
    CHECK_EQUAL(350, agent.profile().timeBudgetMs);
    CHECK_EQUAL(2, agent.engine().tuningProfile().maxSearchDepth);
    CHECK_EQUAL(350, agent.engine().tuningProfile().timeBudgetMs);

    // Timed-game clock cap still clamps a larger mutableProfile().timeBudgetMs
    agent.overrideTimeBudgetMs = 10000;
    game.timeControlEnabled = true;
    game.incrementMs = 0;
    std::string timedMv = agent.computeMove(board, game, 1, 5000, &telem);
    CHECK_FALSE(timedMv.empty());
    CHECK_EQUAL(250, agent.engine().tuningProfile().timeBudgetMs);
}

// ============================================================================
// Envelope 4: OctiBotHostVariants Tests
// ============================================================================

TEST_GROUP(OctiBotHostVariants) {
};

TEST(OctiBotHostVariants, RoundRobinAll13VariantsAndWrapAround) {
    struct ExpectedVariant {
        const char *name;
        const char *mode;
        int bases;
        bool superProngs;
        bool edgeless;
    };
    static const ExpectedVariant kAll13[13] = {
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
        {"OFK",        "OFK", 1, false, false}
    };

    const std::string confText =
        "host_variants = 2P_3B, 2P_3B_SP, 2P_3B_ED, 2P_3B_SPED, "
        "2P_1B, 2P_1B_SP, 2P_1B_ED, 2P_1B_SPED, "
        "4P, 4P_SP, 4P_ED, 4P_SPED, OFK\n";

    OctiBotConfigStore cfg;
    std::string err;
    CHECK_TRUE_TEXT(cfg.parseString(confText, err), err.c_str());

    OctiBotPolicyEngine policy;
    CHECK_TRUE_TEXT(policy.configure(cfg, err), err.c_str());
    CHECK_EQUAL(13u, policy.hostVariants().size());

    // Two complete cycles (26 hosted tables) verify round-robin order and wrap-around
    for (int step = 0; step < 26; ++step) {
        const ExpectedVariant &exp = kAll13[step % 13];
        CreateTableRequest req = policy.buildHostTableRequest();
        CHECK_EQUAL(std::string(exp.mode), req.mode);
        CHECK_EQUAL(exp.bases, req.bases);
        CHECK_EQUAL(exp.superProngs, req.superProngs);
        CHECK_EQUAL(exp.edgeless, req.edgeless);
    }

    // Subset round-robin with 4P seat count check
    OctiBotConfigStore subCfg;
    CHECK_TRUE(subCfg.parseString("host_variants = 2P_1B_SPED, 4P_SP, OFK\nhost_seat = 3\n", err));
    OctiBotPolicyEngine subPolicy(subCfg);
    CHECK_EQUAL(3u, subPolicy.hostVariants().size());

    CreateTableRequest r0 = subPolicy.buildHostTableRequest();
    CHECK_EQUAL("2P", r0.mode);
    CHECK_EQUAL(1, r0.bases);
    CHECK_TRUE(r0.superProngs);
    CHECK_TRUE(r0.edgeless);

    CreateTableRequest r1 = subPolicy.buildHostTableRequest();
    CHECK_EQUAL("4P", r1.mode);
    CHECK_EQUAL(1, r1.bases);
    CHECK_TRUE(r1.superProngs);
    CHECK_FALSE(r1.edgeless);
    CHECK_EQUAL(3, r1.seat);

    CreateTableRequest r2 = subPolicy.buildHostTableRequest();
    CHECK_EQUAL("OFK", r2.mode);
    CHECK_EQUAL(1, r2.bases);
    CHECK_FALSE(r2.superProngs);
    CHECK_FALSE(r2.edgeless);

    CreateTableRequest r3 = subPolicy.buildHostTableRequest();
    CHECK_EQUAL("2P", r3.mode);
    CHECK_EQUAL(1, r3.bases);
    CHECK_TRUE(r3.superProngs);
    CHECK_TRUE(r3.edgeless);
}

TEST(OctiBotHostVariants, InvalidVariantNameRejectedAtLoad) {
    // 1. Rejected by OctiBotConfigStore::parseString (global key)
    {
        OctiBotConfigStore store;
        std::string err;
        CHECK_FALSE(store.parseString("host_variants = 2P_3B, INVALID_VARIANT\n", err));
        CHECK_TRUE(err.find("INVALID_VARIANT") != std::string::npos);
    }

    // 2. Rejected by OctiBotConfigStore::parseString (profile section)
    {
        OctiBotConfigStore store;
        std::string err;
        CHECK_FALSE(store.parseString("[stock]\nhost_variants = 4P_BOGUS\n", err));
        CHECK_TRUE(err.find("4P_BOGUS") != std::string::npos);
    }

    // 3. Rejected on OFK with flags (OFK has superprongs and edgeless forced off)
    {
        OctiBotConfigStore store;
        std::string err;
        CHECK_FALSE(store.parseString("host_variants = OFK_SP\n", err));
        CHECK_FALSE(err.empty());
    }

    // 4. Rejected on empty token in comma-separated list
    {
        OctiBotConfigStore store;
        std::string err;
        CHECK_FALSE(store.parseString("host_variants = 2P_3B, , OFK\n", err));
        CHECK_FALSE(err.empty());
    }

    // 5. Rejected by OctiBotConfigStore::loadFile
    {
        char tmpl[] = "/tmp/octibot_hv_bad_XXXXXX";
        char *dir = ::mkdtemp(tmpl);
        CHECK_TRUE(dir != nullptr);
        std::string path = std::string(dir) + "/bad.conf";
        {
            std::ofstream out(path);
            out << "host_variants = 2P_3B, 3P_INVALID\n";
        }
        OctiBotConfigStore store;
        std::string err;
        CHECK_FALSE(store.loadFile(path, err));
        CHECK_TRUE(err.find("3P_INVALID") != std::string::npos);
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }

    // 6. Rejected by OctiBotPolicyEngine::configure(config, err) and OctiBotRunner::applyConfigUpdates
    {
        OctiBotConfigStore cfg;
        cfg.set("host_variants", "UNKNOWN_MODE");
        OctiBotPolicyEngine policy;
        std::string err;
        CHECK_FALSE(policy.configure(cfg, err));
        CHECK_FALSE(err.empty());

        OctiBotConfigStore validCfg;
        auto agent = std::make_unique<StockAlphaBetaAgent>(validCfg);
        OctiBotRunner runner(std::move(agent), validCfg);
        std::map<std::string, std::string> badUpdates = {{"host_variants", "2P_3B, BAD_ONE"}};
        CHECK_FALSE(runner.applyConfigUpdates(badUpdates, false, err));
        CHECK_TRUE(err.find("BAD_ONE") != std::string::npos);
    }
}

TEST(OctiBotHostVariants, EmptyHostVariantsKeepsCurrentBehaviour) {
    OctiBotConfigStore cfg;
    std::string err;
    CHECK_TRUE(cfg.parseString(
        "host_variants = \n"
        "host_mode = 2P\n"
        "host_bases = 1\n"
        "host_super_prongs = true\n"
        "host_edgeless = true\n",
        err));

    OctiBotPolicyEngine policy;
    CHECK_TRUE(policy.configure(cfg, err));
    CHECK_TRUE(policy.hostVariants().empty());

    for (int i = 0; i < 5; ++i) {
        CreateTableRequest req = policy.buildHostTableRequest();
        CHECK_EQUAL("2P", req.mode);
        CHECK_EQUAL(1, req.bases);
        CHECK_TRUE(req.superProngs);
        CHECK_TRUE(req.edgeless);
    }

    // Default joining policy remains 'any' across all 13 variants
    static const struct {
        const char *mode;
        int bases;
        bool sp;
        bool ed;
    } kJoinVariants[13] = {
        {"2P", 3, false, false}, {"2P", 3, true, false}, {"2P", 3, false, true}, {"2P", 3, true, true},
        {"2P", 1, false, false}, {"2P", 1, true, false}, {"2P", 1, false, true}, {"2P", 1, true, true},
        {"4P", 1, false, false}, {"4P", 1, true, false}, {"4P", 1, false, true}, {"4P", 1, true, true},
        {"OFK", 1, false, false}
    };
    for (int i = 0; i < 13; ++i) {
        TableSummaryInfo t;
        t.roomId = "room_" + std::to_string(i);
        t.mode = kJoinVariants[i].mode;
        t.bases = kJoinVariants[i].bases;
        t.superProngs = kJoinVariants[i].sp;
        t.edgeless = kJoinVariants[i].ed;
        t.allowRobots = true;
        t.phase = "WAITING_FOR_PLAYERS";
        t.seatsTotal = (t.mode == "4P") ? 4 : 2;
        t.seatsFilled = 1;
        CHECK_TRUE(policy.isTableCompatible(t, "test_owner", "stock"));
    }
}

// ============================================================================
// Envelope 1: Multi-Runner MCP Routing, 13-Variant Matchmaking & Schema Tests
// ============================================================================


TEST_GROUP(OctiBotSupersededReclaimTest) {
    std::unique_ptr<TestServerEnv> env;

    void setup() {
        env = std::make_unique<TestServerEnv>();
    }

    void teardown() {
        env.reset();
    }
};

TEST(OctiBotSupersededReclaimTest, DefaultAllowSupersedeFalseProtectsActiveRunnerUntilExplicitTakeover) {
    VerifiedClaims claims;
    claims.provider = "google";
    claims.sub = "sub-no-supersede-owner";
    claims.name = "test_owner";
    claims.email = "test_owner@example.com";
    auto loginRes = env->store.loginWithSso(claims, "test-agent");
    int64_t ownerId = loginRes.profile.playerId;
    CHECK_TRUE(ownerId > 0);

    auto rBot = env->store.createRobot(ownerId, "protected-bot-1", "Protected Test Bot");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rBot.status));

    OctiBotConfigStore cfg1;
    cfg1.set("server_host", "127.0.0.1");
    cfg1.set("server_port", std::to_string(env->port));
    cfg1.set("robot_name", "protected-bot-1");
    cfg1.set("bot_token_protected-bot-1", rBot.rawToken);
    cfg1.set("table_behavior", "idle");
    cfg1.set("verbosity", "0");

    auto runner1 = std::make_unique<OctiBotRunner>(
        std::make_unique<StockAlphaBetaAgent>(cfg1), cfg1);
    const auto eff1 = runner1->buildEffectiveConfigMap();
    CHECK_TRUE(eff1.count("allow_supersede") > 0);
    CHECK_EQUAL("false", eff1.at("allow_supersede"));

    std::string err1;
    CHECK_TRUE_TEXT(runner1->connectAndAuthenticate(err1), err1.c_str());
    runner1->start();

    for (int i = 0; i < 80; ++i) {
        if (runner1->isRunning() &&
            !runner1->isSuperseded() &&
            runner1->networkClient().isLobbyEventStreamActive()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK_TRUE(runner1->isRunning());
    CHECK_FALSE(runner1->isSuperseded());
    CHECK_TRUE(runner1->networkClient().isLobbyEventStreamActive());

    // (a) Second runner with default config (allow_supersede omitted -> false) is blocked with 409 ROBOT_TOKEN_IN_USE
    OctiBotConfigStore cfg2Default = cfg1;
    auto runner2Default = std::make_unique<OctiBotRunner>(
        std::make_unique<StockAlphaBetaAgent>(cfg2Default), cfg2Default);
    std::string err2;
    CHECK_FALSE_TEXT(runner2Default->connectAndAuthenticate(err2),
                     "Expected second runner with default allow_supersede=false to fail connect when token is in use");
    CHECK_TRUE_TEXT(err2.find("ROBOT_TOKEN_IN_USE") != std::string::npos ||
                    err2.find("in use") != std::string::npos,
                    ("Expected ROBOT_TOKEN_IN_USE error, got: " + err2).c_str());

    // Explicit allow_supersede = false also blocks
    OctiBotConfigStore cfg2ExplicitFalse = cfg1;
    cfg2ExplicitFalse.set("allow_supersede", "false");
    auto runner2False = std::make_unique<OctiBotRunner>(
        std::make_unique<StockAlphaBetaAgent>(cfg2ExplicitFalse), cfg2ExplicitFalse);
    std::string err2False;
    CHECK_FALSE(runner2False->connectAndAuthenticate(err2False));

    // Verify runner1 was NOT kicked and remains active
    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    CHECK_TRUE(runner1->isRunning());
    CHECK_FALSE(runner1->isSuperseded());
    CHECK_TRUE(runner1->networkClient().isLobbyEventStreamActive());

    // (b) Explicit allow_supersede = true permits takeover and supersedes runner1
    OctiBotConfigStore cfg3Takeover = cfg1;
    cfg3Takeover.set("allow_supersede", "true");
    auto runner3 = std::make_unique<OctiBotRunner>(
        std::make_unique<StockAlphaBetaAgent>(cfg3Takeover), cfg3Takeover);
    const auto eff3 = runner3->buildEffectiveConfigMap();
    CHECK_TRUE(eff3.count("allow_supersede") > 0);
    CHECK_EQUAL("true", eff3.at("allow_supersede"));
    std::string err3;
    CHECK_TRUE_TEXT(runner3->connectAndAuthenticate(err3), err3.c_str());

    auto waitStart = std::chrono::steady_clock::now();
    while (std::chrono::duration_cast<std::chrono::milliseconds>(
               std::chrono::steady_clock::now() - waitStart).count() < 5000) {
        if (runner1->isSuperseded() && !runner1->isRunning()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK_TRUE(runner1->isSuperseded());
    CHECK_FALSE(runner1->isRunning());

    runner3->stop();
    runner1->stop();
}

TEST(OctiBotSupersededReclaimTest, RunFleetCliVersionHelpAndUnknownFlagsExitBeforeConfigOrConnect) {
    VerifiedClaims claims;
    claims.provider = "google";
    claims.sub = "sub-cli-guard-owner";
    claims.name = "test_owner";
    claims.email = "test_owner@example.com";
    auto loginRes = env->store.loginWithSso(claims, "test-agent");
    int64_t ownerId = loginRes.profile.playerId;
    CHECK_TRUE(ownerId > 0);

    auto rBot = env->store.createRobot(ownerId, "cli-guard-bot", "CLI Guard Bot");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rBot.status));

    OctiBotConfigStore activeCfg;
    activeCfg.set("server_host", "127.0.0.1");
    activeCfg.set("server_port", std::to_string(env->port));
    activeCfg.set("robot_name", "cli-guard-bot");
    activeCfg.set("bot_token", rBot.rawToken);
    activeCfg.set("table_behavior", "idle");
    activeCfg.set("verbosity", "0");

    auto activeRunner = std::make_unique<OctiBotRunner>(
        std::make_unique<StockAlphaBetaAgent>(activeCfg), activeCfg);
    std::string connErr;
    CHECK_TRUE_TEXT(activeRunner->connectAndAuthenticate(connErr), connErr.c_str());
    activeRunner->start();

    for (int i = 0; i < 80; ++i) {
        if (activeRunner->isRunning() && activeRunner->networkClient().isLobbyEventStreamActive()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK_TRUE(activeRunner->isRunning());
    CHECK_FALSE(activeRunner->isSuperseded());

    char tmpTmpl[] = "/tmp/octibot_cli_guard_XXXXXX";
    char *td = ::mkdtemp(tmpTmpl);
    CHECK_TRUE(td != nullptr);
    const std::string dirPath = td;
    const std::string activeConfPath = dirPath + "/active_bot.conf";
    const std::string brokenConfPath = dirPath + "/broken.conf";
    {
        std::ofstream f(activeConfPath);
        f << "server_host = 127.0.0.1\n"
          << "server_port = " << env->port << "\n"
          << "verbosity = 0\n"
          << "default_profile = cli-guard-bot\n"
          << "[cli-guard-bot]\n"
          << "robot_name = cli-guard-bot\n"
          << "bot_token = " << rBot.rawToken << "\n"
          << "table_behavior = idle\n";
    }
    {
        std::ofstream f(brokenConfPath);
        f << "[unterminated_section\nthis_is_invalid_syntax\n";
    }

    auto invokeCli = [](std::vector<std::string> args, std::string &outStdout, std::string &outStderr) -> int {
        std::vector<char *> argv;
        for (auto &s : args) {
            argv.push_back(&s[0]);
        }
        std::ostringstream capOut, capErr;
        std::streambuf *oldOut = std::cout.rdbuf(capOut.rdbuf());
        std::streambuf *oldErr = std::cerr.rdbuf(capErr.rdbuf());
        int rc = runFleetCli(static_cast<int>(argv.size()), argv.data());
        std::cout.rdbuf(oldOut);
        std::cerr.rdbuf(oldErr);
        outStdout = capOut.str();
        outStderr = capErr.str();
        return rc;
    };

    // 1. --version and -V exit 0 immediately before loading broken config or connecting
    std::string outStr, errStr;
    CHECK_EQUAL(0, invokeCli({"octibot", "--config", brokenConfPath, "--version"}, outStr, errStr));
    CHECK_TRUE(outStr.find("OCTIBOT v") != std::string::npos);
    CHECK_EQUAL("", errStr);

    CHECK_EQUAL(0, invokeCli({"octibot", "-V"}, outStr, errStr));
    CHECK_TRUE(outStr.find("OCTIBOT v") != std::string::npos);

    // 2. --help and -h exit 0 immediately before loading broken config or connecting
    CHECK_EQUAL(0, invokeCli({"octibot", "--config", brokenConfPath, "--help"}, outStr, errStr));
    CHECK_TRUE(outStr.find("Usage:") != std::string::npos);
    CHECK_TRUE(outStr.find("--supersede") != std::string::npos);
    CHECK_TRUE(outStr.find("--no-supersede") != std::string::npos);
    CHECK_TRUE(outStr.find("--version") != std::string::npos);
    CHECK_EQUAL("", errStr);

    CHECK_EQUAL(0, invokeCli({"octibot", "-h"}, outStr, errStr));
    CHECK_TRUE(outStr.find("Usage:") != std::string::npos);

    // 3. Unknown flags (--bogus-flag, -x) and missing option values exit != 0 before loading config or connecting
    CHECK_TRUE(invokeCli({"octibot", "--config", activeConfPath, "--bogus-flag"}, outStr, errStr) != 0);
    CHECK_TRUE(errStr.find("--bogus-flag") != std::string::npos);

    CHECK_TRUE(invokeCli({"octibot", "--config", brokenConfPath, "-x"}, outStr, errStr) != 0);
    CHECK_TRUE(errStr.find("-x") != std::string::npos);

    CHECK_TRUE(invokeCli({"octibot", "--profile"}, outStr, errStr) != 0);
    CHECK_TRUE(errStr.find("--profile") != std::string::npos);

    // 4. Running runFleetCli against activeConfPath with default (or --no-supersede) fails closed without kicking activeRunner
    CHECK_EQUAL(0, invokeCli({"octibot", "--config", activeConfPath, "--no-supersede"}, outStr, errStr));
    CHECK_TRUE(errStr.find("Failed to connect") != std::string::npos);
    CHECK_TRUE(activeRunner->isRunning());
    CHECK_FALSE(activeRunner->isSuperseded());
    CHECK_TRUE(activeRunner->networkClient().isLobbyEventStreamActive());

    activeRunner->stop();
    std::error_code ec;
    std::filesystem::remove_all(dirPath, ec);
}

// ============================================================================
// Envelope 1: Variant Tuning Params, Complete Config JSON/UI & Slim Profile Save
// ============================================================================

TEST_GROUP(OctiVariantParamsAndSlimProfileConfig) {
};

TEST(OctiVariantParamsAndSlimProfileConfig, HasProfileKeyAndSaveFilePosix0600Mode) {
    const std::string confText =
        "server_host = 127.0.0.1\n"
        "lazy_smp_threads = 4\n"
        "bot_token = octi_bot_9999999999999999999999999999999999999999999999999999999999999999\n"
        "\n"
        "[slim_bot]\n"
        "robot_name = slim_bot_handle\n"
        "host_mode = OFK\n"
        "\n"
        "[sibling_bot]\n"
        "robot_name = sibling_bot\n"
        "host_mode = 4P\n"
        "four_player_eliminated_penalty = 25000\n";

    OctiBotConfigStore store;
    std::string err;
    CHECK_TRUE_TEXT(store.parseString(confText, err), err.c_str());

    CHECK_TRUE(store.hasProfileKey("slim_bot", "robot_name"));
    CHECK_TRUE(store.hasProfileKey("slim_bot", "host_mode"));
    CHECK_FALSE(store.hasProfileKey("slim_bot", "lazy_smp_threads"));
    CHECK_FALSE(store.hasProfileKey("slim_bot", "four_player_eliminated_penalty"));
    CHECK_TRUE(store.hasProfileKey("sibling_bot", "four_player_eliminated_penalty"));
    CHECK_FALSE(store.hasProfileKey("missing_profile", "host_mode"));

    OctiBotConfigStore resolved = store.resolveProfile("slim_bot");
    CHECK_EQUAL("slim_bot", resolved.activeProfile());
    CHECK_EQUAL("slim_bot_handle", resolved.getString("robot_name"));
    CHECK_EQUAL(4, resolved.getInt("lazy_smp_threads", 0));
    CHECK_TRUE(resolved.hasProfileKey("slim_bot", "host_mode"));
    CHECK_FALSE(resolved.hasProfileKey("slim_bot", "lazy_smp_threads"));

#if !defined(_WIN32)
    char tmpTmpl[] = "/tmp/octibot_e1_perm_XXXXXX";
    char *td = ::mkdtemp(tmpTmpl);
    CHECK_TRUE(td != nullptr);
    const std::string dirPath = td;
    const std::string confPath = dirPath + "/octibot.conf";

    CHECK_TRUE_TEXT(store.saveFile(confPath, err), err.c_str());
    struct stat st{};
    CHECK_EQUAL(0, ::stat(confPath.c_str(), &st));
    CHECK_EQUAL(0600, static_cast<int>(st.st_mode & 0777));

    // Loosen file permissions to 0644, re-save, and verify saveFile restores 0600
    CHECK_EQUAL(0, ::chmod(confPath.c_str(), 0644));
    CHECK_EQUAL(0, ::stat(confPath.c_str(), &st));
    CHECK_EQUAL(0644, static_cast<int>(st.st_mode & 0777));

    CHECK_TRUE_TEXT(store.saveFile(confPath, err), err.c_str());
    CHECK_EQUAL(0, ::stat(confPath.c_str(), &st));
    CHECK_EQUAL(0600, static_cast<int>(st.st_mode & 0777));

    std::ifstream savedIn(confPath);
    std::stringstream savedBuf;
    savedBuf << savedIn.rdbuf();
    CHECK_TRUE(savedBuf.str().find("octi_bot_9999") == std::string::npos);

    ::unlink(confPath.c_str());
    ::rmdir(dirPath.c_str());
#endif
}


namespace {
class CustomSdkTestEngine : public OctiBotEngine {
public:
    explicit CustomSdkTestEngine(bool ctorFinishedFlag)
        : OctiBotEngine(BotDifficulty::TACTICAL, 0x5EED2026ULL)
        , createdAfterSubclassCtor(ctorFinishedFlag)
    {
    }

    bool createdAfterSubclassCtor = false;
    mutable int customSearchMovesCalls = 0;

protected:
    void generateSearchMoves(const OctiGame &game,
                             OctiPlayer turn,
                             int ply,
                             std::vector<OctiMove> &outMoves) const override
    {
        ++customSearchMovesCalls;
        OctiBotEngine::generateSearchMoves(game, turn, ply, outMoves);
    }
};

class CustomFactoryTestAgent : public StockAlphaBetaAgent {
public:
    explicit CustomFactoryTestAgent(const OctiBotConfigStore &config)
        : StockAlphaBetaAgent(config)
    {
        subclassCtorFinished = true;
    }

    bool subclassCtorFinished = false;
    mutable int createEngineCalls = 0;

protected:
    std::unique_ptr<OctiBotEngine> createEngine() const override
    {
        ++createEngineCalls;
        return std::make_unique<CustomSdkTestEngine>(subclassCtorFinished);
    }
};

} // namespace

TEST(OctiBotSdkExtensionHooks, CustomEngineSubclassFactoryInvokedByStockAlphaBetaAgent) {
    OctiBotConfigStore cfg;
    std::string err;
    CHECK_TRUE_TEXT(cfg.parseString(
        "max_search_depth = 2\n"
        "time_budget_ms = 200\n"
        "use_opening_book = false\n"
        "lazy_smp_threads = 1\n", err), err.c_str());

    CustomFactoryTestAgent agent(cfg);
    // Base constructor StockAlphaBetaAgent(config) calls onConfigure(config),
    // which MUST NOT call ensureEngine() before CustomFactoryTestAgent ctor finishes.
    CHECK_TRUE(agent.subclassCtorFinished);
    CHECK_EQUAL(0, agent.createEngineCalls);

    OctiBotEngine *engPtr = &agent.engine();
    CHECK_EQUAL(1, agent.createEngineCalls);
    auto *customEng = dynamic_cast<CustomSdkTestEngine *>(engPtr);
    CHECK_TRUE(customEng != nullptr);
    CHECK_TRUE(customEng->createdAfterSubclassCtor);
    CHECK_EQUAL(2, customEng->tuningProfile().maxSearchDepth);

    // Re-configuring must update the existing engine in-place without reallocating it
    OctiBotConfigStore cfg2;
    CHECK_TRUE_TEXT(cfg2.parseString(
        "max_search_depth = 3\n"
        "time_budget_ms = 250\n"
        "use_opening_book = false\n"
        "lazy_smp_threads = 1\n", err), err.c_str());
    agent.onConfigure(cfg2);
    CHECK_EQUAL(1, agent.createEngineCalls);
    CHECK_EQUAL(engPtr, &agent.engine());
    CHECK_EQUAL(3, customEng->tuningProfile().maxSearchDepth);

    OctiBoard board(GAME_MODE_2, false, false, GAME_BASES_1);
    board.getGame()->start(PLAYER_A);
    GameViewData gv;
    gv.roomId = "factory-test";
    BotMoveTelemetry tel;
    std::string mv = agent.computeMove(board, gv, 1, 0, &tel);
    CHECK_FALSE(mv.empty());
    CHECK_TRUE(customEng->customSearchMovesCalls > 0);
}

TEST(OctiBotSdkExtensionHooks, UnregisterAgentDisablesFallbackAndRestoresCleanly) {
    auto &reg = OctiBotAgentRegistry::instance();
    OctiBotConfigStore cfg;

    reg.registerAgent("temp_probe_algo", [](const OctiBotConfigStore &c) {
        return std::make_unique<StockAlphaBetaAgent>(c);
    });
    CHECK_TRUE(reg.hasAgent("temp_probe_algo"));
    CHECK_TRUE(reg.createAgent("temp_probe_algo", cfg) != nullptr);
    CHECK_TRUE(reg.unregisterAgent("temp_probe_algo"));
    CHECK_FALSE(reg.hasAgent("temp_probe_algo"));
    CHECK_FALSE(reg.unregisterAgent("temp_probe_algo"));

    {
        struct AlphaBetaRestoreGuard {
            ~AlphaBetaRestoreGuard() {
                OctiBotAgentRegistry::instance().registerAgent(
                    "alpha_beta", [](const OctiBotConfigStore &c) {
                        return std::make_unique<StockAlphaBetaAgent>(c);
                    });
            }
        } guard;
        CHECK_TRUE(reg.unregisterAgent("alpha_beta"));
        CHECK_FALSE(reg.hasAgent("alpha_beta"));
        CHECK_TRUE(reg.createAgent("unknown_algo_probe", cfg) == nullptr);
    }

    CHECK_TRUE(reg.hasAgent("alpha_beta"));
    CHECK_TRUE(reg.createAgent("unknown_algo_probe", cfg) != nullptr);
}

TEST(OctiBotSdkExtensionHooks, FleetRunnerShouldStartProfileAndNullRunnerGuard) {
    class ProbeFleetRunner : public OctiBotFleetRunner {
    public:
        bool returnNullRunner = false;

        bool probeShouldStart(const std::string &label,
                              const OctiBotConfigStore &resolvedConfig,
                              const std::string &algo,
                              const OctiBotAgent *agent) const {
            return shouldStartProfile(label, resolvedConfig, algo, agent);
        }

    protected:
        std::unique_ptr<OctiBotRunner> createRunner(
            std::unique_ptr<OctiBotAgent> agent,
            const OctiBotConfigStore &config,
            const std::string &customEndpoint) const override {
            if (returnNullRunner) {
                return nullptr;
            }
            return OctiBotFleetRunner::createRunner(std::move(agent), config, customEndpoint);
        }
    };

    ProbeFleetRunner fleet;
    OctiBotConfigStore normalCfg;
    normalCfg.set("algorithm", "alpha_beta");
    OctiBotConfigStore lobbyFlagCfg;
    lobbyFlagCfg.set("lobby_only", "true");
    OctiBotConfigStore lobbyBehCfg;
    lobbyBehCfg.set("table_behavior", " Lobby_Only ");

    auto agent = std::make_unique<StockAlphaBetaAgent>(normalCfg);
    CHECK_TRUE(fleet.probeShouldStart("p1", normalCfg, "alpha_beta", agent.get()));
    CHECK_TRUE(fleet.probeShouldStart("p2", lobbyFlagCfg, "alpha_beta", nullptr));
    CHECK_TRUE(fleet.probeShouldStart("p3", lobbyBehCfg, "alpha_beta", nullptr));
    CHECK_FALSE(fleet.probeShouldStart("p4", normalCfg, "alpha_beta", nullptr));

    fleet.returnNullRunner = true;
    OctiBotConfigStore multiCfg;
    std::string err;
    CHECK_TRUE_TEXT(multiCfg.parseString(
        "[stock]\n"
        "robot_name = stock\n"
        "algorithm = alpha_beta\n", err), err.c_str());
    CHECK_FALSE(fleet.startProfiles(multiCfg, {"stock"}, "http://127.0.0.1:1"));
    CHECK_TRUE(fleet.runners().empty());
}

TEST(OctiBotSdkExtensionHooks, ApplyMatchOverrideRejectsSelfTarget) {
    OctiBotConfigStore cfg;
    cfg.set("robot_name", "selfbot");
    cfg.set("algorithm", "alpha_beta");
    OctiBotRunner runner(std::make_unique<StockAlphaBetaAgent>(cfg), cfg, "http://127.0.0.1:1");

    for (const char *selfTarget : {"@selfbot", "selfbot", "alice, SELFBOT"}) {
        BotMatchOverride ov;
        ov.active = true;
        ov.targetPlayerHandle = selfTarget;
        std::string sum, err;
        CHECK_FALSE_TEXT(runner.applyMatchOverride(ov, sum, err), selfTarget);
        CHECK_TRUE_TEXT(err.find("Cannot target self") != std::string::npos, err.c_str());
        CHECK_FALSE(runner.matchOverride().active);
    }
}

// ============================================================================
// Envelope 1: Agent Variant Competency, Match Gating, Companion Decline & MCP
// ============================================================================

namespace {

class NonCartesian2P3BAnd4PAgent : public StockAlphaBetaAgent {
public:
    using StockAlphaBetaAgent::StockAlphaBetaAgent;

    std::atomic<bool> allow2P3B{true};
    std::atomic<bool> allow4P{true};
    std::atomic<int> computeCalls{0};

    bool supportsVariant(const OctiVariantSpec &spec,
                         std::string &outUnsupportedReason) const override {
        const std::string label = formatVariantLabel(spec);
        if (!spec.superProngs && !spec.edgeless) {
            if (spec.mode == "2P" && spec.bases == 3 && allow2P3B.load()) {
                outUnsupportedReason.clear();
                return true;
            }
            if (spec.mode == "4P" && allow4P.load()) {
                outUnsupportedReason.clear();
                return true;
            }
        }
        outUnsupportedReason = "I have not yet been trained to play " + label + ".";
        return false;
    }

    std::string computeMove(const OctiBoard &board,
                            const GameViewData &game,
                            int mySeat,
                            std::int64_t remainingClockMs,
                            BotMoveTelemetry *outTelemetry = nullptr) override {
        ++computeCalls;
        OctiVariantSpec spec = OctiVariantSpec::fromGameView(game);
        std::string reason;
        if (!supportsVariant(spec, reason)) {
            if (outTelemetry) {
                *outTelemetry = BotMoveTelemetry{};
            }
            return "";
        }
        return StockAlphaBetaAgent::computeMove(board, game, mySeat, remainingClockMs, outTelemetry);
    }
};

class EmptyMoveSpinTestAgent : public StockAlphaBetaAgent {
public:
    using StockAlphaBetaAgent::StockAlphaBetaAgent;

    std::atomic<int> computeCalls{0};

    std::string computeMove(const OctiBoard &board,
                            const GameViewData &game,
                            int mySeat,
                            std::int64_t remainingClockMs,
                            BotMoveTelemetry *outTelemetry = nullptr) override {
        (void) board;
        (void) game;
        (void) mySeat;
        (void) remainingClockMs;
        ++computeCalls;
        if (outTelemetry) {
            *outTelemetry = BotMoveTelemetry{};
        }
        return "";
    }
};

static LoginResult loginTestHuman(TestServerEnv &env,
                                  const std::string &sub,
                                  const std::string &handle) {
    VerifiedClaims claims;
    claims.provider = "google";
    claims.sub = sub;
    claims.name = handle;
    claims.email = handle + "@selfso.com";
    auto res = env.store.loginWithSso(claims, "test-agent");
    if (res.profile.playerId > 0) {
        env.store.setPlayerMaxRobots(res.profile.playerId, kMaxRobotsPerPlayer);
    }
    return res;
}

static bool waitForGameChatMatching(OctiNetworkClient &client,
                                    const std::string &roomId,
                                    const std::string &fromHandle,
                                    const std::string &substring,
                                    std::string &outMatchedText,
                                    int timeoutMs = 2000) {
    int loops = std::max(1, timeoutMs / 25);
    for (int i = 0; i < loops; ++i) {
        auto evs = client.pollGameEvents(roomId, 0, 100);
        if (evs.ok) {
            for (const auto &ev : evs.data) {
                if (ev.event == "CHAT" || ev.event == "BOARD_CHAT") {
                    try {
                        auto j = nlohmann::json::parse(ev.dataJson);
                        std::string h = j.value("handle", "");
                        std::string txt = j.value("text", "");
                        if ((fromHandle.empty() || h == fromHandle) &&
                            txt.find(substring) != std::string::npos) {
                            outMatchedText = txt;
                            return true;
                        }
                    } catch (...) {}
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    return false;
}

} // namespace

TEST_GROUP(AgentVariantCompetency) {
    std::unique_ptr<TestServerEnv> env;

    void setup() {
        env = std::make_unique<TestServerEnv>();
        if (env && env->rooms) {
            RoomLimits lim;
            lim.lobbyChatBurst = 100;
            lim.boardChatBurst = 100;
            env->rooms->setLimits(lim);
        }
    }

    void teardown() {
        env.reset();
    }
};

TEST(AgentVariantCompetency, ForcedInProgressUnsupportedVariantAndEmptyComputeMoveResignAndLeaveWithoutSpinning) {
    auto ownerLogin = loginTestHuman(*env, "sub-avc-spin-owner", "test_owner");
    auto aliceLogin = loginTestHuman(*env, "sub-avc-spin-alice", "alice");

    OctiNetworkClient aliceClient;
    aliceClient.setEndpoint("127.0.0.1", env->port);
    aliceClient.setSessionToken(aliceLogin.sessionToken);

    // 1. computeMove("") anti-spin test: must resign & leave after 1 call, NEVER spin every 250ms
    auto rSpin = env->store.createRobot(ownerLogin.profile.playerId, "bot-empty-move", "Empty Move Test Bot");
    OctiBotConfigStore spinCfg;
    spinCfg.set("server_host", "127.0.0.1");
    spinCfg.set("server_port", std::to_string(env->port));
    spinCfg.set("robot_name", "bot-empty-move");
    spinCfg.set("bot_token", rSpin.rawToken);
    spinCfg.set("table_behavior", "idle");
    spinCfg.set("verbosity", "0");

    auto spinAgentUPtr = std::make_unique<EmptyMoveSpinTestAgent>(spinCfg);
    EmptyMoveSpinTestAgent *spinAgent = spinAgentUPtr.get();
    OctiBotRunner spinRunner(std::move(spinAgentUPtr), spinCfg);
    std::string err;
    CHECK_TRUE(spinRunner.connectAndAuthenticate(err));
    spinRunner.start();

    CreateTableRequest req2p3b;
    req2p3b.mode = "2P";
    req2p3b.bases = 3;
    req2p3b.allowRobots = true;
    req2p3b.seat = 2; // Alice takes Seat 2 so bot gets Seat 1 and moves immediately on ply 0
    std::string spinRoomId = aliceClient.createTable(req2p3b).data.roomId;
    CHECK_FALSE(spinRoomId.empty());

    int joinedSeat = 0;
    CHECK_TRUE(spinRunner.joinRoomById(spinRoomId, 1, joinedSeat, err));
    CHECK_EQUAL(1, joinedSeat);

    for (int i = 0; i < 40; ++i) {
        if (spinAgent->computeCalls.load() >= 1 && spinRunner.currentRoomId().empty()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    // Hold an extra 350ms to catch any 250ms spin-loop regression
    std::this_thread::sleep_for(std::chrono::milliseconds(350));

    CHECK_EQUAL_TEXT(1, spinAgent->computeCalls.load(),
                     "computeMove returning '' must trigger immediate resign+leave after 1 call without spinning");
    CHECK_EQUAL_TEXT("", spinRunner.currentRoomId(),
                     "Runner must leave room after computeMove('')");
    CHECK_EQUAL("IDLE", spinRunner.currentPhase());
    CHECK_FALSE(spinRunner.matchOverride().active);

    auto gvSpin = aliceClient.fetchGameView(spinRoomId);
    CHECK_TRUE(gvSpin.ok);
    CHECK_TRUE_TEXT(gvSpin.data.phase == "FINISHED" || gvSpin.data.phase == "GAME_OVER",
                    ("Expected resigned game to be FINISHED, got " + gvSpin.data.phase).c_str());
    std::string spinChat;
    CHECK_TRUE_TEXT(
        waitForGameChatMatching(aliceClient, spinRoomId, "bot-empty-move", "Sorry,", spinChat, 500),
        "Expected game-chat explanation before resigning on computeMove('')");
    spinRunner.stop();

    // 2. Session-recovered forced IN_PROGRESS unsupported OFK room resigns immediately with 0 computeMove calls
    auto rForced = env->store.createRobot(ownerLogin.profile.playerId, "bot-forced-ofk", "Forced OFK Bot");
    OctiNetworkClient rawBotClient;
    rawBotClient.setEndpoint("127.0.0.1", env->port);
    rawBotClient.setBotToken(rForced.rawToken);
    CHECK_TRUE(rawBotClient.connectRobot(false).ok);

    CreateTableRequest ofkReq;
    ofkReq.mode = "OFK";
    ofkReq.bases = 1;
    ofkReq.allowRobots = true;
    ofkReq.seat = 2;
    std::string forcedOfkRoom = aliceClient.createTable(ofkReq).data.roomId;
    CHECK_TRUE(rawBotClient.joinTable(forcedOfkRoom, 1).ok);
    rawBotClient.disconnectRobot();

    OctiBotConfigStore forcedCfg = spinCfg;
    forcedCfg.set("robot_name", "bot-forced-ofk");
    forcedCfg.set("bot_token", rForced.rawToken);
    auto forcedAgentUPtr = std::make_unique<NonCartesian2P3BAnd4PAgent>(forcedCfg);
    forcedAgentUPtr->allow4P.store(false);
    NonCartesian2P3BAnd4PAgent *forcedAgent = forcedAgentUPtr.get();
    OctiBotRunner forcedRunner(std::move(forcedAgentUPtr), forcedCfg);
    CHECK_TRUE(forcedRunner.connectAndAuthenticate(err));
    CHECK_EQUAL(forcedOfkRoom, forcedRunner.currentRoomId());
    forcedRunner.start();

    for (int i = 0; i < 60 && !forcedRunner.currentRoomId().empty(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK_EQUAL_TEXT("", forcedRunner.currentRoomId(),
                     "Forced IN_PROGRESS unsupported room must be resigned and left immediately");
    CHECK_EQUAL_TEXT(0, forcedAgent->computeCalls.load(),
                     "Unsupported IN_PROGRESS room must resign before calling computeMove");
    std::string forcedChat;
    CHECK_TRUE(waitForGameChatMatching(aliceClient, forcedOfkRoom, "bot-forced-ofk", "Sorry,", forcedChat, 500));
    forcedRunner.stop();
}

TEST_GROUP(OctiBotPly0AbortAndHonestLeaveTest) {
};

TEST(OctiBotPly0AbortAndHonestLeaveTest,
     FailClosedAgainstUnUpgradedServerReturning400UnknownActionOnAbort)
{
    httplib::Server stubSrv;
    std::atomic<int> getGameCalls{0};
    std::atomic<int> abortActionCalls{0};
    std::atomic<int> resignActionCalls{0};
    std::atomic<int> leaveTableCalls{0};
    std::atomic<int> purgeTableCalls{0};

    stubSrv.Get(R"(/api/v1/games/([^/]+))", [&](const httplib::Request &req, httplib::Response &res) {
        ++getGameCalls;
        nlohmann::json body = {
            {"ok", true},
            {"room_id", std::string(req.matches[1])},
            {"mode", "2P"},
            {"bases", 3},
            {"phase", "IN_PROGRESS"},
            {"ply_count", 0},
            {"turn_seat", 1},
            {"seats", nlohmann::json::array({
                {{"seat", 1}, {"handle", "test_owner"}, {"is_robot", false}, {"connected", true}},
                {{"seat", 2}, {"handle", "bot-alpha"}, {"is_robot", true}, {"connected", true}}
            })}
        };
        res.status = 200;
        res.set_content(body.dump(), "application/json");
    });

    stubSrv.Post(R"(/api/v1/games/([^/]+)/action)", [&](const httplib::Request &req, httplib::Response &res) {
        auto j = nlohmann::json::parse(req.body, nullptr, false);
        std::string act = j.is_object() ? j.value("action", "") : "";
        if (act == "abort") {
            ++abortActionCalls;
            res.status = 400;
            res.set_content(
                R"({"ok":false,"code":"INVALID_ARGUMENT","message":"unknown action"})",
                "application/json");
            return;
        }
        if (act == "resign") {
            ++resignActionCalls;
            res.status = 200;
            res.set_content(R"({"ok":true,"action":"resign","game_over":true})", "application/json");
            return;
        }
        res.status = 400;
        res.set_content(R"({"ok":false,"code":"INVALID_ARGUMENT","message":"unknown action"})", "application/json");
    });

    stubSrv.Post(R"(/api/v1/tables/([^/]+)/leave)", [&](const httplib::Request &, httplib::Response &res) {
        ++leaveTableCalls;
        res.status = 200;
        res.set_content(R"({"ok":true})", "application/json");
    });

    stubSrv.Delete(R"(/api/v1/tables/([^/]+))", [&](const httplib::Request &, httplib::Response &res) {
        ++purgeTableCalls;
        res.status = 200;
        res.set_content(R"({"ok":true})", "application/json");
    });

    const int stubPort = stubSrv.bind_to_any_port("127.0.0.1");
    CHECK_TRUE(stubPort > 0);
    std::thread srvThread([&]() { stubSrv.listen_after_bind(); });

    OctiBotConfigStore cfg;
    cfg.set("server_host", "127.0.0.1");
    cfg.set("server_port", std::to_string(stubPort));
    cfg.set("server_use_ssl", "false");
    cfg.set("bot_token", "octi_bot_legacy_stub_token");
    cfg.set("robot_name", "bot-alpha");
    cfg.set("table_behavior", "idle");

    OctiBotRunner runner(std::make_unique<StockAlphaBetaAgent>(cfg), cfg);
    runner.networkClient().setEndpoint("127.0.0.1", stubPort);
    runner.networkClient().setBotToken("octi_bot_legacy_stub_token");

    LeaveRoomResult res = runner.leaveRoomWithOptions(
        "g-legacy-srv", /*allowResign=*/false, /*preferPly0Abort=*/true);

    CHECK_FALSE(res.ok);
    CHECK_TRUE(res.refusedWouldResign);
    CHECK_FALSE(res.resigned);
    CHECK_FALSE(res.stoodUpPly0);
    CHECK_EQUAL(static_cast<int>(LeaveRoomMode::REFUSED_WOULD_RESIGN), static_cast<int>(res.mode));
    STRCMP_EQUAL("IN_PROGRESS", res.phase.c_str());
    CHECK_EQUAL(0, res.plyCount);

    CHECK_EQUAL(1, getGameCalls.load());
    CHECK_EQUAL(1, abortActionCalls.load());
    CHECK_EQUAL_TEXT(0, resignActionCalls.load(),
                     "Un-upgraded server 400 on abort MUST fail closed without calling resignGame()");
    CHECK_EQUAL_TEXT(0, leaveTableCalls.load(),
                     "Un-upgraded server 400 on abort MUST fail closed without calling leaveTable()");
    CHECK_EQUAL(0, purgeTableCalls.load());

    stubSrv.stop();
    if (srvThread.joinable()) {
        srvThread.join();
    }
}

// ============================================================================
// Envelope 2: Clock Management & Tournament SDK Qualification Tests
// ============================================================================

namespace {

class ClockProbeBotAgent : public StockAlphaBetaAgent {
public:
    using StockAlphaBetaAgent::StockAlphaBetaAgent;

    std::atomic<int> moveCalls{0};
    std::atomic<std::int64_t> lastRemainingClockMs{-999};
    std::atomic<std::int64_t> lastTurnElapsedMs{-999};
    std::atomic<bool> lastIsTournamentRoom{false};

    std::string computeMove(const OctiBoard &board,
                            const GameViewData &game,
                            int mySeat,
                            std::int64_t remainingClockMs,
                            BotMoveTelemetry *outTelemetry = nullptr) override {
        ++moveCalls;
        lastRemainingClockMs.store(remainingClockMs);
        lastTurnElapsedMs.store(game.turnElapsedMs);
        lastIsTournamentRoom.store(game.isTournamentRoom);
        return StockAlphaBetaAgent::computeMove(
            board, game, mySeat, remainingClockMs, outTelemetry);
    }
};

static int countRoomChatContaining(OctiNetworkClient &client,
                                   const std::string &roomId,
                                   const std::string &needle) {
    auto evs = client.pollGameEvents(roomId, 0, 500);
    if (!evs.ok) {
        return 0;
    }
    int count = 0;
    for (const auto &ev : evs.data) {
        if (ev.event == "CHAT" || ev.event == "BOARD_CHAT") {
            try {
                auto j = nlohmann::json::parse(ev.dataJson);
                std::string txt = j.value("text", "");
                if (txt.find(needle) != std::string::npos) {
                    ++count;
                }
            } catch (...) {}
        }
    }
    return count;
}

} // namespace

TEST_GROUP(OctiBotClockAndTournamentTest) {
    std::unique_ptr<TestServerEnv> env;

    void setup() {
        env = std::make_unique<TestServerEnv>();
        if (env && env->rooms) {
            RoomLimits lim;
            lim.lobbyChatBurst = 200;
            lim.boardChatBurst = 200;
            env->rooms->setLimits(lim);
        }
    }

    void teardown() {
        env.reset();
    }
};

TEST(OctiBotClockAndTournamentTest, UntimedPassthroughAndTimedHorizonScaling) {
    TimedClockBudgetPolicy pol;

    // 1. Untimed passthrough == configuredUntimedBudgetMs
    GameViewData untimedGame;
    untimedGame.timeControlEnabled = false;
    untimedGame.initialMs = 0;
    untimedGame.incrementMs = 0;
    for (int baseMs : {350, 1500, 20000, 45000}) {
        auto bd0 = computeClockManagedMoveBudget(pol, baseMs, untimedGame, 0, 0, 0);
        CHECK_EQUAL(baseMs, bd0.allocatedBudgetMs);
        CHECK_FALSE(bd0.usedDynamicClock);
        CHECK_FALSE(bd0.inEmergencyTimeTrouble);

        auto bdLarge = computeClockManagedMoveBudget(pol, baseMs, untimedGame, 600000, 20, 500);
        CHECK_EQUAL(baseMs, bdLarge.allocatedBudgetMs);
        CHECK_FALSE(bdLarge.usedDynamicClock);
    }

    // 2. Classical (900s + 15s), Rapid (180s + 20s), Blitz (90s + 0s) horizon scaling
    GameViewData classical;
    classical.timeControlEnabled = true;
    classical.initialMs = 900000;
    classical.incrementMs = 15000;

    GameViewData rapid;
    rapid.timeControlEnabled = true;
    rapid.initialMs = 180000;
    rapid.incrementMs = 20000;

    GameViewData blitz;
    blitz.timeControlEnabled = true;
    blitz.initialMs = 90000;
    blitz.incrementMs = 0;

    // Classical with timedAutoPace=true scales beyond small untimed 1500ms
    auto bdClassMid = computeClockManagedMoveBudget(pol, 1500, classical, 900000, 24, 0);
    CHECK_TRUE(bdClassMid.usedDynamicClock);
    CHECK_TRUE(bdClassMid.allocatedBudgetMs > 25000);
    CHECK_TRUE(bdClassMid.allocatedBudgetMs <= pol.timedTimeBudgetMaxMs);

    auto bdRapidMid = computeClockManagedMoveBudget(pol, 1500, rapid, 180000, 24, 0);
    auto bdBlitzMid = computeClockManagedMoveBudget(pol, 1500, blitz, 90000, 24, 0);
    CHECK_TRUE(bdBlitzMid.allocatedBudgetMs > 2000);
    CHECK_TRUE(bdBlitzMid.allocatedBudgetMs < bdRapidMid.allocatedBudgetMs);
    CHECK_TRUE(bdRapidMid.allocatedBudgetMs < bdClassMid.allocatedBudgetMs);

    // Opening (<20 ply quadratic ramp) < Midgame (20..63 ply, zero-inc horizon 32) < Endgame (>=64 ply, zero-inc horizon 21)
    GameViewData noIncTimed;
    noIncTimed.timeControlEnabled = true;
    noIncTimed.initialMs = 300000;
    noIncTimed.incrementMs = 0;
    auto bdOpen = computeClockManagedMoveBudget(pol, 1500, noIncTimed, 300000, 2, 0);
    auto bdMid = computeClockManagedMoveBudget(pol, 1500, noIncTimed, 300000, 24, 0);
    auto bdEnd = computeClockManagedMoveBudget(pol, 1500, noIncTimed, 300000, 68, 0);
    CHECK_EQUAL(32, bdOpen.horizonMoves);
    CHECK_EQUAL(32, bdMid.horizonMoves);
    CHECK_EQUAL(21, bdEnd.horizonMoves);
    CHECK_TRUE(bdOpen.allocatedBudgetMs < bdMid.allocatedBudgetMs);
    CHECK_TRUE(bdMid.allocatedBudgetMs < bdEnd.allocatedBudgetMs);

    // Increment games (incrementMs > 0) keep 24/16 horizon on 2P_3B and taper both bank + increment in opening
    GameViewData incTimed;
    incTimed.timeControlEnabled = true;
    incTimed.initialMs = 180000;
    incTimed.incrementMs = 20000;
    auto bdIncOpen = computeClockManagedMoveBudget(pol, 1500, incTimed, 180000, 2, 0);
    auto bdIncMid = computeClockManagedMoveBudget(pol, 1500, incTimed, 180000, 24, 0);
    auto bdIncEnd = computeClockManagedMoveBudget(pol, 1500, incTimed, 180000, 68, 0);
    CHECK_EQUAL(24, bdIncOpen.horizonMoves);
    CHECK_EQUAL(24, bdIncMid.horizonMoves);
    CHECK_EQUAL(16, bdIncEnd.horizonMoves);
    CHECK_TRUE(bdIncOpen.allocatedBudgetMs < 7000);
    CHECK_TRUE(bdIncOpen.allocatedBudgetMs < bdIncMid.allocatedBudgetMs);
    CHECK_TRUE(bdIncMid.allocatedBudgetMs < bdIncEnd.allocatedBudgetMs);

    // When timedAutoPace == false, soft upper bound uses configuredUntimedBudgetMs
    TimedClockBudgetPolicy manualPol = pol;
    manualPol.timedAutoPace = false;
    auto bdManual = computeClockManagedMoveBudget(manualPol, 4000, classical, 900000, 24, 0);
    CHECK_EQUAL(4000, bdManual.allocatedBudgetMs);
    CHECK_TRUE(bdManual.clampedByMax);

    // 3. StockAlphaBetaAgent config parsing & computeMove wiring
    OctiBotConfigStore cfg;
    cfg.set("time_budget_ms", "1500");
    cfg.set("max_search_depth", "1");
    cfg.set("use_opening_book", "false");
    cfg.set("timed_auto_pace", "true");
    cfg.set("timed_time_budget_min_ms", "300");
    cfg.set("timed_time_budget_max_ms", "12000");
    cfg.set("clock_safety_margin_ms", "1800");

    StockAlphaBetaAgent stockAgent(cfg);
    CHECK_TRUE(stockAgent.timedClockPolicy().timedAutoPace);
    CHECK_EQUAL(300, stockAgent.timedClockPolicy().timedTimeBudgetMinMs);
    CHECK_EQUAL(12000, stockAgent.timedClockPolicy().timedTimeBudgetMaxMs);
    CHECK_EQUAL(1800, stockAgent.timedClockPolicy().clockSafetyMarginMs);

    OctiBoard board(GAME_MODE_2);
    board.getGame()->start(PLAYER_A);
    classical.plyCount = 20;
    BotMoveTelemetry tel;
    std::string mv = stockAgent.computeMove(board, classical, 1, 900000, &tel);
    CHECK_FALSE(mv.empty());
    CHECK_EQUAL(12000, stockAgent.engine().tuningProfile().timeBudgetMs);
}

TEST(OctiBotClockAndTournamentTest, SuddenDeathSafetyCeilingEmergencyClampAndBounds) {
    TimedClockBudgetPolicy pol;
    pol.clockSafetyMarginMs = 1500;
    pol.timedEmergencyFloorMs = 200;
    pol.timedTimeBudgetMinMs = 250;
    pol.timedTimeBudgetMaxMs = 60000;

    GameViewData sdGame;
    sdGame.timeControlEnabled = true;
    sdGame.initialMs = 60000;
    sdGame.incrementMs = 0;

    // 1. Strict allocatedBudgetMs <= remainingClockMs - effectiveSafetyMs when above margin
    // With extraEngineStopOverheadMs = 500 -> effectiveSafetyMs = 2000
    auto bdJustAbove = computeClockManagedMoveBudget(pol, 5000, sdGame, 2180, 20, 500);
    CHECK_TRUE(bdJustAbove.usedDynamicClock);
    CHECK_FALSE(bdJustAbove.inEmergencyTimeTrouble);
    CHECK_EQUAL(180, bdJustAbove.usableClockMs);
    CHECK_TRUE(bdJustAbove.allocatedBudgetMs <= 180);
    CHECK_TRUE(bdJustAbove.clampedBySafetyCeiling);

    // 2. Sudden-death emergency clamp when remainingClockMs <= effectiveSafetyMs
    auto bdAtMargin = computeClockManagedMoveBudget(pol, 5000, sdGame, 1500, 20, 0);
    CHECK_TRUE(bdAtMargin.inEmergencyTimeTrouble);
    CHECK_EQUAL(0, bdAtMargin.usableClockMs);
    CHECK_EQUAL(200, bdAtMargin.allocatedBudgetMs);

    auto bdLow300 = computeClockManagedMoveBudget(pol, 5000, sdGame, 300, 20, 0);
    CHECK_TRUE(bdLow300.inEmergencyTimeTrouble);
    CHECK_EQUAL(100, bdLow300.allocatedBudgetMs);

    auto bdLow60 = computeClockManagedMoveBudget(pol, 5000, sdGame, 60, 20, 0);
    CHECK_TRUE(bdLow60.inEmergencyTimeTrouble);
    CHECK_EQUAL(50, bdLow60.allocatedBudgetMs);

    auto bdZero = computeClockManagedMoveBudget(pol, 5000, sdGame, 0, 20, 0);
    CHECK_TRUE(bdZero.inEmergencyTimeTrouble);
    CHECK_EQUAL(50, bdZero.allocatedBudgetMs);

    // 3. Soft [min, max] bounds when usable headroom permits
    auto bdSoftMin = computeClockManagedMoveBudget(pol, 5000, sdGame, 4000, 10, 0);
    CHECK_EQUAL(2500, bdSoftMin.usableClockMs);
    CHECK_EQUAL(250, bdSoftMin.allocatedBudgetMs);
    CHECK_TRUE(bdSoftMin.clampedByMin);

    GameViewData hugeClock = sdGame;
    hugeClock.incrementMs = 30000;
    auto bdSoftMax = computeClockManagedMoveBudget(pol, 5000, hugeClock, 3600000, 20, 0);
    CHECK_EQUAL(60000, bdSoftMax.allocatedBudgetMs);
    CHECK_TRUE(bdSoftMax.clampedByMax);
}

TEST(OctiBotClockAndTournamentTest, RapidCheckClockManagedBudgetInvariants) {
    bool passed = rc::check(
        "computeClockManagedMoveBudget satisfies untimed passthrough, safety margin, bounds, and monotonicity",
        []() {
            TimedClockBudgetPolicy pol;
            pol.timedAutoPace = *rc::gen::arbitrary<bool>();
            pol.timedTimeBudgetMinMs = *rc::gen::inRange(100, 2000);
            pol.timedTimeBudgetMaxMs = *rc::gen::inRange(pol.timedTimeBudgetMinMs, 90000);
            pol.clockSafetyMarginMs = *rc::gen::inRange(50, 5000);
            pol.timedEmergencyFloorMs = *rc::gen::inRange(50, 500);
            pol.timedMaxBankFractionPct = *rc::gen::inRange(15, 80);

            const int configuredBaseMs = *rc::gen::inRange(100, 60000);
            const int extraStopMs = *rc::gen::inRange(0, 2000);
            const int ply = *rc::gen::inRange(0, 100);
            const std::int64_t remMs =
                static_cast<std::int64_t>(*rc::gen::inRange(-500, 1200000));
            const std::int64_t deltaMs =
                static_cast<std::int64_t>(*rc::gen::inRange(0, 300000));

            GameViewData gv;
            gv.timeControlEnabled = *rc::gen::arbitrary<bool>();
            gv.initialMs = static_cast<std::int64_t>(*rc::gen::inRange(60000, 1200000));
            gv.incrementMs = static_cast<std::int64_t>(*rc::gen::inRange(0, 30000));
            gv.plyCount = ply;

            const auto bd = computeClockManagedMoveBudget(
                pol, configuredBaseMs, gv, remMs, ply, extraStopMs);

            if (!gv.timeControlEnabled) {
                RC_ASSERT(!bd.usedDynamicClock);
                RC_ASSERT(bd.allocatedBudgetMs == configuredBaseMs);
                return;
            }

            RC_ASSERT(bd.usedDynamicClock);
            const std::int64_t effSafetyMs =
                static_cast<std::int64_t>(std::max(pol.clockSafetyMarginMs, 50)) +
                static_cast<std::int64_t>(std::max(0, extraStopMs));

            if (remMs <= effSafetyMs) {
                RC_ASSERT(bd.inEmergencyTimeTrouble);
                RC_ASSERT(bd.usableClockMs == 0);
                RC_ASSERT(bd.allocatedBudgetMs >= 50);
                RC_ASSERT(bd.allocatedBudgetMs <= std::max(50, pol.timedEmergencyFloorMs));
            } else {
                const std::int64_t usable = remMs - effSafetyMs;
                RC_ASSERT(!bd.inEmergencyTimeTrouble);
                RC_ASSERT(bd.usableClockMs == usable);
                RC_ASSERT(static_cast<std::int64_t>(bd.allocatedBudgetMs) <= usable);

                const int effMin = pol.timedTimeBudgetMinMs;
                const int effMax = std::max(
                    effMin,
                    pol.timedAutoPace ? pol.timedTimeBudgetMaxMs : configuredBaseMs);
                RC_ASSERT(bd.allocatedBudgetMs <= effMax);
                if (bd.hardClockCeilingMs >= effMin) {
                    RC_ASSERT(bd.allocatedBudgetMs >= effMin);
                }

                // Monotonicity in usable clock above safety margin
                const auto bdMore = computeClockManagedMoveBudget(
                    pol, configuredBaseMs, gv, remMs + deltaMs, ply, extraStopMs);
                RC_ASSERT(bdMore.allocatedBudgetMs >= bd.allocatedBudgetMs);
            }
        });
    CHECK_TRUE(passed);
}

TEST(OctiBotClockAndTournamentTest, PolicyTournamentDefaultsExemptionsAndCasualHumansOnlyPreserved) {
    // 1. Default policy flags and effective config export
    OctiBotConfigStore defCfg;
    OctiBotPolicyEngine defPol(defCfg);
    CHECK_TRUE(defPol.acceptTournamentMatches());
    CHECK_EQUAL(2, defPol.tournamentPostGameLingerSec());
    CHECK_TRUE(defPol.tournamentSuppressCasualChat());

    OctiBotRunner defRunner(std::make_unique<StockAlphaBetaAgent>(defCfg), defCfg);
    const auto eff = defRunner.buildEffectiveConfigMap();
    auto effVal = [&](const std::string &k) -> std::string {
        auto it = eff.find(k);
        return (it != eff.end()) ? it->second : std::string("<missing>");
    };
    CHECK_EQUAL("true", effVal("accept_tournament_matches"));
    CHECK_EQUAL("2", effVal("tournament_post_game_linger_sec"));
    CHECK_EQUAL("true", effVal("tournament_suppress_casual_chat"));
    CHECK_EQUAL("true", effVal("timed_auto_pace"));
    CHECK_EQUAL("250", effVal("timed_time_budget_min_ms"));
    CHECK_EQUAL("60000", effVal("timed_time_budget_max_ms"));
    CHECK_EQUAL("0", effVal("tournament_timed_time_budget_max_ms"));
    CHECK_EQUAL("1500", effVal("clock_safety_margin_ms"));

    // 2. Strict casual filters: humans_only + friends_only + narrow untimed/slow time range
    OctiBotConfigStore strictCfg;
    strictCfg.set("opponent_filter", "humans_only");
    strictCfg.set("friends_only", "true");
    strictCfg.set("friend_list", "alice");
    strictCfg.set("accept_time_control", "untimed_only");
    strictCfg.set("min_initial_time_sec", "600");
    strictCfg.set("max_initial_time_sec", "900");
    strictCfg.set("min_increment_sec", "15");
    strictCfg.set("accept_takeback", "true");
    OctiBotPolicyEngine pol(strictCfg);

    TableSeatInfo robotSeat;
    robotSeat.seat = 1;
    robotSeat.handle = "other_bot";
    robotSeat.isRobot = true;

    TableSeatInfo strangerHumanSeat;
    strangerHumanSeat.seat = 1;
    strangerHumanSeat.handle = "bob_stranger";
    strangerHumanSeat.isRobot = false;

    TableSummaryInfo casualRobotTable;
    casualRobotTable.roomId = "casual-r1";
    casualRobotTable.phase = "WAITING_FOR_PLAYERS";
    casualRobotTable.mode = "2P";
    casualRobotTable.bases = 3;
    casualRobotTable.allowRobots = true;
    casualRobotTable.allowTakeback = false;
    casualRobotTable.timeControlEnabled = true;
    casualRobotTable.initialMs = 180000;
    casualRobotTable.incrementMs = 0;
    casualRobotTable.seatsTotal = 2;
    casualRobotTable.seatsFilled = 1;
    casualRobotTable.hostHandle = "other_bot";
    casualRobotTable.seats = {robotSeat};
    casualRobotTable.isTournamentRoom = false;

    // Casual robot-vs-robot table MUST still be rejected
    CHECK_FALSE(pol.isTableCompatible(casualRobotTable, "owner_h", "my_bot"));
    CHECK_TRUE(pol.shouldKickSeatedPlayer(robotSeat, "owner_h", false));
    CHECK_TRUE(pol.shouldKickSeatedPlayer(strangerHumanSeat, "owner_h", false));

    // Casual stranger timed table MUST still be rejected
    TableSummaryInfo casualStrangerTable = casualRobotTable;
    casualStrangerTable.roomId = "casual-h1";
    casualStrangerTable.hostHandle = "bob_stranger";
    casualStrangerTable.seats = {strangerHumanSeat};
    CHECK_FALSE(pol.isTableCompatible(casualStrangerTable, "owner_h", "my_bot"));

    // Tournament table with identical robot opponent & 180s+0s clock MUST bypass casual filters
    TableSummaryInfo tourneyRobotTable = casualRobotTable;
    tourneyRobotTable.roomId = "tourney-r1";
    tourneyRobotTable.isTournamentRoom = true;
    tourneyRobotTable.tournamentId = 7;
    tourneyRobotTable.tournamentSlug = "cup-001";
    CHECK_TRUE(pol.isTableCompatible(tourneyRobotTable, "owner_h", "my_bot"));
    CHECK_FALSE(pol.shouldKickSeatedPlayer(robotSeat, "owner_h", true));
    CHECK_FALSE(pol.shouldKickSeatedPlayer(strangerHumanSeat, "owner_h", true));

    // Tournament table ranks above compatible casual friend table
    TableSeatInfo friendSeat;
    friendSeat.seat = 1;
    friendSeat.handle = "alice";
    friendSeat.isRobot = false;
    TableSummaryInfo casualFriendTable;
    casualFriendTable.roomId = "casual-friend";
    casualFriendTable.phase = "WAITING_FOR_PLAYERS";
    casualFriendTable.mode = "2P";
    casualFriendTable.bases = 3;
    casualFriendTable.allowRobots = true;
    casualFriendTable.allowTakeback = true;
    casualFriendTable.timeControlEnabled = false;
    casualFriendTable.seatsTotal = 2;
    casualFriendTable.seatsFilled = 1;
    casualFriendTable.hostHandle = "alice";
    casualFriendTable.seats = {friendSeat};
    casualFriendTable.isTournamentRoom = false;
    CHECK_TRUE(pol.isTableCompatible(casualFriendTable, "owner_h", "my_bot"));

    auto ranked = pol.rankCompatibleTables(
        {casualFriendTable, tourneyRobotTable}, "owner_h", "my_bot");
    CHECK_EQUAL(2u, ranked.size());
    CHECK_EQUAL("tourney-r1", ranked[0].roomId);
    CHECK_EQUAL("casual-friend", ranked[1].roomId);

    // Explicit accept_tournament_matches = false opts out of tournament tables
    strictCfg.set("accept_tournament_matches", "false");
    pol.configure(strictCfg);
    CHECK_FALSE(pol.acceptTournamentMatches());
    CHECK_FALSE(pol.isTableCompatible(tourneyRobotTable, "owner_h", "my_bot"));
}

TEST(OctiBotClockAndTournamentTest, RunnerSnapshotAgeAndTurnElapsedClockAdjustmentWithoutDoubleCount) {
    // 1. Direct snapshot age + turnElapsedMs helper verification
    GameSeatInfo s1;
    s1.seat = 1;
    s1.handle = "clock_bot";
    s1.isRobot = true;
    s1.clockMs = 57000; // Server liveClockLocked already deducted 3000ms from 60000ms

    GameViewData gvDeducted;
    gvDeducted.phase = "IN_PROGRESS";
    gvDeducted.paused = false;
    gvDeducted.mode = "2P";
    gvDeducted.bases = 3;
    gvDeducted.plyCount = 0;
    gvDeducted.turnSeat = 1;
    gvDeducted.timeControlEnabled = true;
    gvDeducted.initialMs = 60000;
    gvDeducted.incrementMs = 5000;
    gvDeducted.turnElapsedMs = 3000;
    gvDeducted.seats = {s1};

    // 350ms elapsed locally since snapshot fetch -> 57000 - 350 = 56650 (NOT 53650!)
    CHECK_EQUAL(56650, computeEffectiveRemainingClockMs(gvDeducted, 1, 10000, 10350));

    // Un-decremented initial snapshot (clockMs == initialMs == 60000 with turnElapsedMs == 3000)
    GameViewData gvUndeducted = gvDeducted;
    gvUndeducted.seats[0].clockMs = 60000;
    CHECK_EQUAL(56650, computeEffectiveRemainingClockMs(gvUndeducted, 1, 10000, 10350));

    // Paused room does not deduct local elapsed time
    GameViewData gvPaused = gvDeducted;
    gvPaused.paused = true;
    CHECK_EQUAL(57000, computeEffectiveRemainingClockMs(gvPaused, 1, 10000, 12500));

    // 2. Live loopback runner verification with min_move_think_ms delay
    auto owner = loginTestHuman(*env, "sub-clk-snap-owner", "clk_owner");
    auto human = loginTestHuman(*env, "sub-clk-snap-human", "clk_human");
    auto rBot = env->store.createRobot(owner.profile.playerId, "clk_probe_bot", "Clock Probe Bot");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rBot.status));

    OctiNetworkClient humanClient;
    humanClient.setEndpoint("127.0.0.1", env->port);
    humanClient.setSessionToken(human.sessionToken);

    CreateTableRequest req;
    req.mode = "2P";
    req.bases = 3;
    req.allowRobots = true;
    req.timeControlEnabled = true;
    req.initialMs = 60000;
    req.incrementMs = 0;
    req.seat = 2; // Bot takes Seat 1 and moves on ply 0
    auto created = humanClient.createTable(req);
    CHECK_TRUE(created.ok);

    OctiBotConfigStore cfg;
    cfg.set("server_host", "127.0.0.1");
    cfg.set("server_port", std::to_string(env->port));
    cfg.set("robot_name", "clk_probe_bot");
    cfg.set("bot_token", rBot.rawToken);
    cfg.set("table_behavior", "idle");
    cfg.set("verbosity", "0");
    cfg.set("max_search_depth", "1");
    cfg.set("time_budget_ms", "100");
    cfg.set("min_move_think_ms", "220");
    cfg.set("announce_move_search_chat", "false");

    auto probeUPtr = std::make_unique<ClockProbeBotAgent>(cfg);
    ClockProbeBotAgent *probe = probeUPtr.get();
    OctiBotRunner runner(std::move(probeUPtr), cfg);
    std::string err;
    CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
    runner.start();

    int seat = 0;
    CHECK_TRUE_TEXT(runner.joinRoomById(created.data.roomId, 1, seat, err), err.c_str());
    for (int i = 0; i < 80 && probe->moveCalls.load() < 1; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    CHECK_TRUE(probe->moveCalls.load() >= 1);
    const std::int64_t seenRem = probe->lastRemainingClockMs.load();
    // min_move_think_ms = 220ms elapsed after GameView fetch, so remainingClockMs must be <= 59800ms
    // and >= 58000ms (proving local elapsed was subtracted without double-counting).
    CHECK_TRUE_TEXT(seenRem <= 59800 && seenRem >= 58000,
                    ("Unexpected remainingClockMs=" + std::to_string(seenRem)).c_str());
    CHECK_TRUE(probe->lastTurnElapsedMs.load() >= 200);

    runner.stop();
}

TEST(OctiBotClockAndTournamentTest,
     RunnerCasualHumansOnlyRejectsRobotWhileTournamentPreemptsPlaysSuppressesChatAndLeavesFast)
{
    auto owner = loginTestHuman(*env, "sub-tour-e2-owner", "tour_owner");
    auto r1 = env->store.createRobot(owner.profile.playerId, "tour_bot_1", "Tour Bot 1");
    auto r2 = env->store.createRobot(owner.profile.playerId, "tour_bot_2", "Tour Bot 2");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(r1.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(r2.status));

    const int64_t bot1ActorId = makeRobotActorId(r1.robot.robotId);
    const int64_t bot2ActorId = makeRobotActorId(r2.robot.robotId);

    OctiNetworkClient obsClient;
    obsClient.setEndpoint("127.0.0.1", env->port);
    obsClient.setSessionToken(owner.sessionToken);

    OctiBotConfigStore baseCfg;
    baseCfg.set("server_host", "127.0.0.1");
    baseCfg.set("server_port", std::to_string(env->port));
    baseCfg.set("opponent_filter", "humans_only");
    baseCfg.set("friends_only", "true");
    baseCfg.set("friend_list", "nobody_friend");
    baseCfg.set("verbosity", "0");
    baseCfg.set("max_search_depth", "1");
    baseCfg.set("time_budget_ms", "120");
    baseCfg.set("min_move_think_ms", "0");
    baseCfg.set("announce_move_search_chat", "false");
    baseCfg.set("post_game_linger_sec", "60");
    baseCfg.set("tournament_post_game_linger_sec", "1");
    baseCfg.set("tournament_suppress_casual_chat", "true");
    baseCfg.set("greeting_game_start", "CASUAL_UNTIMED_GREETING_MARKER");
    baseCfg.set("chat_game_over_win", "CASUAL_WIN_CHAT_MARKER");
    baseCfg.set("chat_game_over_loss", "CASUAL_LOSS_CHAT_MARKER");
    baseCfg.set("chat_goodbye", "CASUAL_GOODBYE_CHAT_MARKER");

    // 1. Verify casual IN_PROGRESS robot-vs-robot game (even with allowRobots=true) is rejected!
    {
        OctiNetworkClient raw1, raw2;
        raw1.setEndpoint("127.0.0.1", env->port);
        raw1.setBotToken(r1.rawToken);
        raw2.setEndpoint("127.0.0.1", env->port);
        raw2.setBotToken(r2.rawToken);
        CHECK_TRUE(raw1.connectRobot(false).ok);
        CHECK_TRUE(raw2.connectRobot(false).ok);

        CreateTableRequest casualReq;
        casualReq.mode = "2P";
        casualReq.bases = 3;
        casualReq.allowRobots = true; // Default casual allow_robots=true must NOT bypass humans_only!
        casualReq.seat = 1;
        auto createdCasual = raw1.createTable(casualReq);
        CHECK_TRUE(createdCasual.ok);
        CHECK_TRUE(raw2.joinTable(createdCasual.data.roomId, 2).ok);
        raw1.disconnectRobot();
        raw2.disconnectRobot();

        OctiBotConfigStore c1 = baseCfg;
        c1.set("robot_name", "tour_bot_1");
        c1.set("bot_token", r1.rawToken);
        c1.set("table_behavior", "idle");
        auto probe1UPtr = std::make_unique<ClockProbeBotAgent>(c1);
        ClockProbeBotAgent *probe1 = probe1UPtr.get();
        OctiBotRunner run1(std::move(probe1UPtr), c1);
        std::string err;
        CHECK_TRUE_TEXT(run1.connectAndAuthenticate(err), err.c_str());
        CHECK_EQUAL(createdCasual.data.roomId, run1.currentRoomId());
        run1.start();

        for (int i = 0; i < 60 && !run1.currentRoomId().empty(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        CHECK_EQUAL("", run1.currentRoomId());
        CHECK_EQUAL(0, probe1->moveCalls.load());
        auto gvCasual = obsClient.fetchGameView(createdCasual.data.roomId);
        CHECK_TRUE(gvCasual.ok);
        CHECK_TRUE(gvCasual.data.phase == "FINISHED" || gvCasual.data.phase == "GAME_OVER");
        run1.stop();

        // Clean up r2's active room reference
        CHECK_TRUE(raw2.connectRobot(false).ok);
        raw2.leaveTable(createdCasual.data.roomId);
        raw2.disconnectRobot();
    }

    // 2. Both bots host empty casual WAITING_FOR_PLAYERS rooms (unseated wait_for_human + seated Seat 1),
    //    then createTournamentRoom triggers preemption via MATCH_FOUND / poll!
    OctiBotConfigStore cfg1 = baseCfg;
    cfg1.set("robot_name", "tour_bot_1");
    cfg1.set("bot_token", r1.rawToken);
    cfg1.set("table_behavior", "host_only");
    cfg1.set("host_seat", "wait_for_human");

    OctiBotConfigStore cfg2 = baseCfg;
    cfg2.set("robot_name", "tour_bot_2");
    cfg2.set("bot_token", r2.rawToken);
    cfg2.set("table_behavior", "auto");
    cfg2.set("host_seat", "A");

    auto p1UPtr = std::make_unique<ClockProbeBotAgent>(cfg1);
    ClockProbeBotAgent *p1 = p1UPtr.get();
    auto p2UPtr = std::make_unique<ClockProbeBotAgent>(cfg2);
    ClockProbeBotAgent *p2 = p2UPtr.get();

    OctiBotRunner runner1(std::move(p1UPtr), cfg1);
    OctiBotRunner runner2(std::move(p2UPtr), cfg2);
    std::string err;
    CHECK_TRUE_TEXT(runner1.connectAndAuthenticate(err), err.c_str());
    CHECK_TRUE_TEXT(runner2.connectAndAuthenticate(err), err.c_str());
    runner1.start();
    runner2.start();

    for (int i = 0; i < 80; ++i) {
        if (!runner1.currentRoomId().empty() &&
            runner1.currentPhase() == "WAITING_FOR_PLAYERS" &&
            !runner2.currentRoomId().empty() &&
            runner2.currentPhase() == "WAITING_FOR_PLAYERS") {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    const std::string casualRoom1 = runner1.currentRoomId();
    const std::string casualRoom2 = runner2.currentRoomId();
    CHECK_FALSE(casualRoom1.empty());
    CHECK_FALSE(casualRoom2.empty());

    // Immediately (within < 2000ms of hosting!) spawn a TD tournament match pairing bot1 vs bot2
    GameTableConfig tCfg;
    tCfg.mode = GAME_MODE_2;
    tCfg.bases = GAME_BASES_3;
    tCfg.timeControl.enabled = true;
    tCfg.timeControl.initialMs = 180000;
    tCfg.timeControl.incrementMs = 5000;
    tCfg.isTournamentRoom = true;
    tCfg.tournamentId = 42;
    tCfg.tournamentSlug = "sdk-test-cup";
    tCfg.tournamentTitle = "SDK Test Cup";
    tCfg.tournamentRound = 1;
    tCfg.tournamentMatchId = "r1-m1";

    RoomResult tRes = env->rooms->createTournamentRoom(tCfg, bot1ActorId, bot2ActorId);
    CHECK_EQUAL(static_cast<int>(RoomCode::OK), static_cast<int>(tRes.code));
    const std::string tourneyRoomId = tRes.roomId;
    CHECK_FALSE(tourneyRoomId.empty());

    // Both bots must preempt their casual waiting rooms, adopt tourneyRoomId, and play moves!
    for (int i = 0; i < 100; ++i) {
        if (runner1.currentRoomId() == tourneyRoomId &&
            runner2.currentRoomId() == tourneyRoomId &&
            p1->moveCalls.load() >= 1 &&
            p2->moveCalls.load() >= 1) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    CHECK_EQUAL(tourneyRoomId, runner1.currentRoomId());
    CHECK_EQUAL(tourneyRoomId, runner2.currentRoomId());
    CHECK_TRUE(p1->moveCalls.load() >= 1);
    CHECK_TRUE(p2->moveCalls.load() >= 1);
    CHECK_TRUE(p1->lastIsTournamentRoom.load());
    CHECK_TRUE(p2->lastIsTournamentRoom.load());

    // Conclude the game via server resign on bot2 while both bots remain connected,
    // then verify fast tournament_post_game_linger_sec=1 exit and casual chat suppression!
    auto resignStart = std::chrono::steady_clock::now();
    CHECK_EQUAL(static_cast<int>(RoomCode::OK),
                static_cast<int>(env->rooms->resign(tourneyRoomId, bot2ActorId).code));

    bool bothLeftTourney = false;
    for (int i = 0; i < 120; ++i) {
        if (runner1.currentRoomId() != tourneyRoomId &&
            runner2.currentRoomId() != tourneyRoomId) {
            bothLeftTourney = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    const auto leaveElapsedMs = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - resignStart).count();
    CHECK_TRUE_TEXT(bothLeftTourney, "Expected both bots to leave tournament room after linger=1s");
    CHECK_TRUE_TEXT(leaveElapsedMs >= 800 && leaveElapsedMs < 3500,
                    ("Expected tournament leave around 1s, got " + std::to_string(leaveElapsedMs) + "ms").c_str());

    // Verify casual untimed greeting / game-over / goodbye messages were suppressed
    CHECK_EQUAL(0, countRoomChatContaining(obsClient, tourneyRoomId, "CASUAL_UNTIMED_GREETING_MARKER"));
    CHECK_EQUAL(0, countRoomChatContaining(obsClient, tourneyRoomId, "CASUAL_WIN_CHAT_MARKER"));
    CHECK_EQUAL(0, countRoomChatContaining(obsClient, tourneyRoomId, "CASUAL_LOSS_CHAT_MARKER"));
    CHECK_EQUAL(0, countRoomChatContaining(obsClient, tourneyRoomId, "CASUAL_GOODBYE_CHAT_MARKER"));

    runner1.stop();
    runner2.stop();
}

TEST(OctiBotClockAndTournamentTest, FriendlyVsTournamentTimedBudgetMaxSplitAndBoundaries) {
    OctiBotConfigStore cfg;
    cfg.set("time_budget_ms", "20000");
    cfg.set("timed_auto_pace", "true");
    cfg.set("timed_time_budget_min_ms", "250");
    cfg.set("timed_time_budget_max_ms", "20000");
    cfg.set("tournament_timed_time_budget_max_ms", "35000");
    cfg.set("clock_safety_margin_ms", "1500");

    TimedClockBudgetPolicy pol;
    CHECK_EQUAL(0, pol.tournamentTimedTimeBudgetMaxMs);
    CHECK_EQUAL(60000, effectiveTimedTimeBudgetMaxMs(pol, false));
    CHECK_EQUAL(60000, effectiveTimedTimeBudgetMaxMs(pol, true));
    applyConfigToTimedClockPolicy(cfg, pol);
    CHECK_EQUAL(20000, pol.timedTimeBudgetMaxMs);
    CHECK_EQUAL(35000, pol.tournamentTimedTimeBudgetMaxMs);
    CHECK_EQUAL(20000, effectiveTimedTimeBudgetMaxMs(pol, false));
    CHECK_EQUAL(35000, effectiveTimedTimeBudgetMaxMs(pol, true));

    std::map<std::string, std::string> serialized;
    serializeTimedClockPolicyToMap(pol, serialized);
    CHECK_EQUAL("20000", serialized["timed_time_budget_max_ms"]);
    CHECK_EQUAL("35000", serialized["tournament_timed_time_budget_max_ms"]);

    GameViewData friendly20m20s;
    friendly20m20s.mode = "2P";
    friendly20m20s.bases = 3;
    friendly20m20s.timeControlEnabled = true;
    friendly20m20s.initialMs = 1200000;
    friendly20m20s.incrementMs = 20000;
    friendly20m20s.isTournamentRoom = false;

    GameViewData tourney20m20s = friendly20m20s;
    tourney20m20s.isTournamentRoom = true;

    // 1. Nominal: 20m+20s friendly caps at 20000ms (with post-cap quadratic opening ramp < 20 plies),
    //    while tournament room automatically unlocks 35000ms (with post-cap quadratic opening ramp < 20 plies).
    auto bdFriendlyOpen0 = computeClockManagedMoveBudget(pol, 20000, friendly20m20s, 1200000, 0, 0);
    auto bdFriendlyOpen10 = computeClockManagedMoveBudget(pol, 20000, friendly20m20s, 1200000, 10, 0);
    auto bdFriendlyMid20 = computeClockManagedMoveBudget(pol, 20000, friendly20m20s, 1200000, 20, 0);
    CHECK_EQUAL(5000, bdFriendlyOpen0.allocatedBudgetMs);
    CHECK_EQUAL(8600, bdFriendlyOpen10.allocatedBudgetMs);
    CHECK_EQUAL(20000, bdFriendlyMid20.allocatedBudgetMs);
    CHECK_TRUE(bdFriendlyMid20.clampedByMax);

    auto bdTourneyOpen0 = computeClockManagedMoveBudget(pol, 20000, tourney20m20s, 1200000, 0, 0);
    auto bdTourneyOpen10 = computeClockManagedMoveBudget(pol, 20000, tourney20m20s, 1200000, 10, 0);
    auto bdTourneyMid20 = computeClockManagedMoveBudget(pol, 20000, tourney20m20s, 1200000, 20, 0);
    CHECK_EQUAL(8750, bdTourneyOpen0.allocatedBudgetMs);
    CHECK_EQUAL(15050, bdTourneyOpen10.allocatedBudgetMs);
    CHECK_EQUAL(35000, bdTourneyMid20.allocatedBudgetMs);
    CHECK_TRUE(bdTourneyMid20.clampedByMax);

    // 2. Boundary: tournament_timed_time_budget_max_ms = 0 inherits timed_time_budget_max_ms (20000ms)
    OctiBotConfigStore cfgInherit = cfg;
    cfgInherit.set("tournament_timed_time_budget_max_ms", "0");
    TimedClockBudgetPolicy polInherit;
    applyConfigToTimedClockPolicy(cfgInherit, polInherit);
    auto bdTourneyInherit = computeClockManagedMoveBudget(polInherit, 20000, tourney20m20s, 1200000, 20, 0);
    CHECK_EQUAL(20000, bdTourneyInherit.allocatedBudgetMs);

    // 3. Fault: negative value (-500) normalizes to 0 and inherits timed_time_budget_max_ms
    OctiBotConfigStore cfgNeg = cfg;
    cfgNeg.set("tournament_timed_time_budget_max_ms", "-500");
    TimedClockBudgetPolicy polNeg;
    applyConfigToTimedClockPolicy(cfgNeg, polNeg);
    std::map<std::string, std::string> serNeg;
    serializeTimedClockPolicyToMap(polNeg, serNeg);
    CHECK_EQUAL("0", serNeg["tournament_timed_time_budget_max_ms"]);
    auto bdTourneyNeg = computeClockManagedMoveBudget(polNeg, 20000, tourney20m20s, 1200000, 20, 0);
    CHECK_EQUAL(20000, bdTourneyNeg.allocatedBudgetMs);

    // 4. Boundary: timed_auto_pace = false still honors configuredUntimedBudgetMs in tournaments
    TimedClockBudgetPolicy polManual = pol;
    polManual.timedAutoPace = false;
    auto bdTourneyManual = computeClockManagedMoveBudget(polManual, 4000, tourney20m20s, 1200000, 20, 0);
    CHECK_EQUAL(4000, bdTourneyManual.allocatedBudgetMs);
    CHECK_TRUE(bdTourneyManual.clampedByMax);

    // 5. Boundary: low remaining clock in tournament rooms still obeys hardClockCeilingMs & clock_safety_margin_ms
    auto bdTourneyLowClock = computeClockManagedMoveBudget(pol, 20000, tourney20m20s, 2500, 20, 0);
    CHECK_EQUAL(1000, bdTourneyLowClock.usableClockMs);
    CHECK_EQUAL(400, bdTourneyLowClock.hardClockCeilingMs);
    CHECK_EQUAL(400, bdTourneyLowClock.allocatedBudgetMs);
    CHECK_TRUE(bdTourneyLowClock.clampedBySafetyCeiling);

    auto bdTourneyEmergency = computeClockManagedMoveBudget(pol, 20000, tourney20m20s, 1500, 20, 0);
    CHECK_TRUE(bdTourneyEmergency.inEmergencyTimeTrouble);
    CHECK_EQUAL(200, bdTourneyEmergency.allocatedBudgetMs);

    // 6. StockAlphaBetaAgent end-to-end friendly vs tournament budget selection
    cfg.set("max_search_depth", "1");
    cfg.set("use_opening_book", "false");
    StockAlphaBetaAgent stockAgent(cfg);
    OctiBoard board(GAME_MODE_2);
    board.getGame()->start(PLAYER_A);

    friendly20m20s.plyCount = 20;
    tourney20m20s.plyCount = 20;
    BotMoveTelemetry telFriendly, telTourney;
    CHECK_FALSE(stockAgent.computeMove(board, friendly20m20s, 1, 1200000, &telFriendly).empty());
    CHECK_EQUAL(20000, stockAgent.engine().tuningProfile().timeBudgetMs);
    CHECK_FALSE(stockAgent.computeMove(board, tourney20m20s, 1, 1200000, &telTourney).empty());
    CHECK_EQUAL(35000, stockAgent.engine().tuningProfile().timeBudgetMs);
}

namespace {

GameSeatInfo makeClockTestSeat(int seat,
                               const std::string &handle,
                               const std::string &playerUuid,
                               bool isRobot,
                               const std::string &robotUuid)
{
    GameSeatInfo s;
    s.seat = seat;
    s.handle = handle;
    s.playerUuid = playerUuid;
    s.isRobot = isRobot;
    s.robotUuid = robotUuid;
    return s;
}

GameViewData makeTimedClockTestGame(const std::string &mode,
                                    int bases,
                                    std::int64_t initialMs,
                                    std::int64_t incrementMs,
                                    bool isTournamentRoom,
                                    std::vector<GameSeatInfo> seats)
{
    GameViewData g;
    g.mode = mode;
    g.bases = bases;
    g.timeControlEnabled = true;
    g.initialMs = initialMs;
    g.incrementMs = incrementMs;
    g.isTournamentRoom = isTournamentRoom;
    g.seats = std::move(seats);
    return g;
}

} // namespace

TEST(OctiBotClockAndTournamentTest, AutoMaxEffortUnlocksBotToBotBudgetSentinelAndSoftStopSuppression) {
    OctiBotConfigStore cfg;
    cfg.set("time_budget_ms", "20000");
    cfg.set("timed_auto_pace", "true");
    cfg.set("timed_time_budget_min_ms", "250");
    cfg.set("timed_time_budget_max_ms", "20000");
    cfg.set("tournament_timed_time_budget_max_ms", "35000");
    cfg.set("clock_safety_margin_ms", "1500");
    cfg.set("timed_max_effort_mode", "auto");

    TimedClockBudgetPolicy pol;
    applyConfigToTimedClockPolicy(cfg, pol);

    const GameSeatInfo human1 = makeClockTestSeat(1, "alice", "p-alice", false, "");
    const GameSeatInfo alpha1 = makeClockTestSeat(1, "bot_alpha", "p-alpha", true, "r-alpha");
    const GameSeatInfo alpha2 = makeClockTestSeat(2, "bot_alpha", "p-alpha", true, "r-alpha");
    const GameSeatInfo beta2 = makeClockTestSeat(2, "bot_beta", "p-beta", true, "r-beta");
    const GameSeatInfo emptySeat2 = makeClockTestSeat(2, "", "", false, "");
    const GameSeatInfo placeholderSeat2 = makeClockTestSeat(2, " (empty) ", "", false, "");
    // Robots identified only by robotUuid (isRobot flag not set by the snapshot)
    const GameSeatInfo uuidOnlyBot1 = makeClockTestSeat(1, "bot_alpha", "p-alpha", false, " r-alpha ");
    const GameSeatInfo uuidOnlyBot2 = makeClockTestSeat(2, "bot_beta", "p-beta", false, "r-beta");

    const GameViewData casualHumanBot =
        makeTimedClockTestGame("2P", 3, 1200000, 20000, false, {human1, alpha2});
    const GameViewData casualBotBot =
        makeTimedClockTestGame("2P", 3, 1200000, 20000, false, {alpha1, beta2});
    const GameViewData tourneyHumanBot =
        makeTimedClockTestGame("2P", 3, 1200000, 20000, true, {human1, alpha2});
    const GameViewData casualNoSeats =
        makeTimedClockTestGame("2P", 3, 1200000, 20000, false, {});
    const GameViewData casualBotEmpty =
        makeTimedClockTestGame("2P", 3, 1200000, 20000, false, {alpha1, emptySeat2});
    const GameViewData casualBotPlaceholder =
        makeTimedClockTestGame("2P", 3, 1200000, 20000, false, {alpha1, placeholderSeat2});
    const GameViewData casualUuidOnlyBots =
        makeTimedClockTestGame("2P", 3, 1200000, 20000, false, {uuidOnlyBot1, uuidOnlyBot2});

    GameSeatInfo eliminatedBot3 = makeClockTestSeat(3, "bot_gamma", "p-gamma", true, "r-gamma");
    eliminatedBot3.eliminated = true;
    const GameSeatInfo delta4 = makeClockTestSeat(4, "bot_delta", "p-delta", true, "r-delta");
    const GameSeatInfo human4 = makeClockTestSeat(4, "bob", "p-bob", false, "");
    const GameViewData fourBots4P =
        makeTimedClockTestGame("4P", 3, 1200000, 20000, false, {alpha1, beta2, eliminatedBot3, delta4});
    const GameViewData threeBotsOneHuman4P =
        makeTimedClockTestGame("4P", 3, 1200000, 20000, false, {alpha1, beta2, eliminatedBot3, human4});

    // 1. Nominal: auto unlocks 35000ms in tournament rooms AND casual bot-to-bot rooms,
    //    while casual human-vs-bot stays on the 20000ms casual cap.
    CHECK_EQUAL(20000, computeClockManagedMoveBudget(pol, 20000, casualHumanBot, 1200000, 20, 0).allocatedBudgetMs);
    CHECK_EQUAL(35000, computeClockManagedMoveBudget(pol, 20000, casualBotBot, 1200000, 20, 0).allocatedBudgetMs);
    CHECK_EQUAL(35000, computeClockManagedMoveBudget(pol, 20000, tourneyHumanBot, 1200000, 20, 0).allocatedBudgetMs);
    CHECK_EQUAL(35000, computeClockManagedMoveBudget(pol, 20000, casualUuidOnlyBots, 1200000, 20, 0).allocatedBudgetMs);

    // 2. Boundary: empty seats, 1 bot + empty seat, 1 bot + "(empty)" placeholder stay casual
    CHECK_EQUAL(20000, computeClockManagedMoveBudget(pol, 20000, casualNoSeats, 1200000, 20, 0).allocatedBudgetMs);
    CHECK_EQUAL(20000, computeClockManagedMoveBudget(pol, 20000, casualBotEmpty, 1200000, 20, 0).allocatedBudgetMs);
    CHECK_EQUAL(20000, computeClockManagedMoveBudget(pol, 20000, casualBotPlaceholder, 1200000, 20, 0).allocatedBudgetMs);

    // 3. Boundary: 4P all-robot (including an eliminated robot) vs 3 robots + 1 human (ply 40 = 4P midgame)
    CHECK_EQUAL(35000, computeClockManagedMoveBudget(pol, 20000, fourBots4P, 1200000, 40, 0).allocatedBudgetMs);
    CHECK_EQUAL(20000, computeClockManagedMoveBudget(pol, 20000, threeBotsOneHuman4P, 1200000, 40, 0).allocatedBudgetMs);

    // 4. Boundary: untimed bot-to-bot passes the configured untimed budget through unchanged
    GameViewData untimedBotBot = casualBotBot;
    untimedBotBot.timeControlEnabled = false;
    const auto bdUntimed = computeClockManagedMoveBudget(pol, 20000, untimedBotBot, 0, 20, 0);
    CHECK_FALSE(bdUntimed.usedDynamicClock);
    CHECK_EQUAL(20000, bdUntimed.allocatedBudgetMs);

    // 5. -1 uncapped sentinel on 25m+0s: 2P_3B no-increment horizon = 24 * 135% = 32 moves,
    //    usable = 1500000 - 1500 = 1498500 -> 1498500 / 32 = 46828ms midgame (bank cap 599400ms).
    OctiBotConfigStore cfgUncapped = cfg;
    cfgUncapped.set("tournament_timed_time_budget_max_ms", "-1");
    TimedClockBudgetPolicy polUncapped;
    applyConfigToTimedClockPolicy(cfgUncapped, polUncapped);
    std::map<std::string, std::string> serUncapped;
    serializeTimedClockPolicyToMap(polUncapped, serUncapped);
    CHECK_EQUAL("-1", serUncapped["tournament_timed_time_budget_max_ms"]);

    const GameViewData botBot25m =
        makeTimedClockTestGame("2P", 3, 1500000, 0, false, {alpha1, beta2});
    const GameViewData humanBot25m =
        makeTimedClockTestGame("2P", 3, 1500000, 0, false, {human1, alpha2});
    const auto bdUncappedMid = computeClockManagedMoveBudget(polUncapped, 20000, botBot25m, 1500000, 20, 0);
    CHECK_EQUAL(32, bdUncappedMid.horizonMoves);
    CHECK_EQUAL(46828, bdUncappedMid.allocatedBudgetMs);
    CHECK_EQUAL(599400, bdUncappedMid.hardClockCeilingMs);
    CHECK_FALSE(bdUncappedMid.clampedByMax);
    CHECK_FALSE(bdUncappedMid.clampedBySafetyCeiling);
    // Quadratic opening ramp still applies on top of the uncapped target
    CHECK_EQUAL(11707, computeClockManagedMoveBudget(polUncapped, 20000, botBot25m, 1500000, 0, 0).allocatedBudgetMs);
    CHECK_EQUAL(20136, computeClockManagedMoveBudget(polUncapped, 20000, botBot25m, 1500000, 10, 0).allocatedBudgetMs);
    // Human opponents keep the 20000ms casual cap under the same -1 configuration
    CHECK_EQUAL(20000, computeClockManagedMoveBudget(polUncapped, 20000, humanBot25m, 1500000, 20, 0).allocatedBudgetMs);
    // Low clock: hardClockCeilingMs still bounds the uncapped sentinel
    const auto bdUncappedLow = computeClockManagedMoveBudget(polUncapped, 20000, botBot25m, 2000, 20, 0);
    CHECK_FALSE(bdUncappedLow.inEmergencyTimeTrouble);
    CHECK_EQUAL(500, bdUncappedLow.usableClockMs);
    CHECK_EQUAL(200, bdUncappedLow.hardClockCeilingMs);
    CHECK_EQUAL(200, bdUncappedLow.allocatedBudgetMs);
    CHECK_TRUE(bdUncappedLow.clampedBySafetyCeiling);
    const GameViewData botBot3m20s =
        makeTimedClockTestGame("2P", 3, 180000, 20000, false, {alpha1, beta2});
    const auto bdUncappedInc = computeClockManagedMoveBudget(polUncapped, 20000, botBot3m20s, 5000, 20, 0);
    CHECK_EQUAL(1400, bdUncappedInc.hardClockCeilingMs);
    CHECK_EQUAL(1400, bdUncappedInc.allocatedBudgetMs);
    CHECK_TRUE(bdUncappedInc.clampedBySafetyCeiling);

    // 6. Fault injection: -2, -500 and INT_MIN normalize to 0 (inherit 20000ms casual cap)
    const char *faultValues[] = {"-2", "-500", "-2147483648"};
    for (const char *raw : faultValues) {
        OctiBotConfigStore cfgFault = cfg;
        cfgFault.set("tournament_timed_time_budget_max_ms", raw);
        TimedClockBudgetPolicy polFault;
        applyConfigToTimedClockPolicy(cfgFault, polFault);
        CHECK_EQUAL_TEXT(0, polFault.tournamentTimedTimeBudgetMaxMs, raw);
        std::map<std::string, std::string> serFault;
        serializeTimedClockPolicyToMap(polFault, serFault);
        CHECK_EQUAL_TEXT("0", serFault["tournament_timed_time_budget_max_ms"], raw);
        CHECK_EQUAL_TEXT(20000,
                         computeClockManagedMoveBudget(polFault, 20000, casualBotBot, 1200000, 20, 0).allocatedBudgetMs,
                         raw);
        CHECK_EQUAL_TEXT(20000,
                         computeClockManagedMoveBudget(polFault, 20000, tourneyHumanBot, 1200000, 20, 0).allocatedBudgetMs,
                         raw);
    }

    // 7. Mode overrides: always unlocks vs humans; never pins tournament & bot-to-bot to the casual cap
    OctiBotConfigStore cfgAlways = cfg;
    cfgAlways.set("timed_max_effort_mode", "Always");
    TimedClockBudgetPolicy polAlways;
    applyConfigToTimedClockPolicy(cfgAlways, polAlways);
    CHECK_EQUAL(35000, computeClockManagedMoveBudget(polAlways, 20000, casualHumanBot, 1200000, 20, 0).allocatedBudgetMs);
    CHECK_EQUAL(35000, computeClockManagedMoveBudget(polAlways, 20000, casualNoSeats, 1200000, 20, 0).allocatedBudgetMs);

    OctiBotConfigStore cfgNever = cfg;
    cfgNever.set("timed_max_effort_mode", " never ");
    TimedClockBudgetPolicy polNever;
    applyConfigToTimedClockPolicy(cfgNever, polNever);
    CHECK_EQUAL(20000, computeClockManagedMoveBudget(polNever, 20000, tourneyHumanBot, 1200000, 20, 0).allocatedBudgetMs);
    CHECK_EQUAL(20000, computeClockManagedMoveBudget(polNever, 20000, casualBotBot, 1200000, 20, 0).allocatedBudgetMs);

    // Invalid mode string in the config store falls back safely to auto
    OctiBotConfigStore cfgBogus = cfgNever;
    cfgBogus.set("timed_max_effort_mode", "bogus");
    TimedClockBudgetPolicy polBogus;
    applyConfigToTimedClockPolicy(cfgBogus, polBogus);
    std::map<std::string, std::string> serBogus;
    serializeTimedClockPolicyToMap(polBogus, serBogus);
    CHECK_EQUAL("auto", serBogus["timed_max_effort_mode"]);
    CHECK_EQUAL(35000, computeClockManagedMoveBudget(polBogus, 20000, casualBotBot, 1200000, 20, 0).allocatedBudgetMs);
    CHECK_EQUAL(20000, computeClockManagedMoveBudget(polBogus, 20000, casualHumanBot, 1200000, 20, 0).allocatedBudgetMs);

    // 8. StockAlphaBetaAgent end-to-end: budget selection + timed soft-stop suppression
    OctiBotConfigStore agentCfg = cfg;
    agentCfg.set("max_search_depth", "1");
    agentCfg.set("use_opening_book", "false");
    StockAlphaBetaAgent stockAgent(agentCfg);
    OctiBoard board(GAME_MODE_2);
    board.getGame()->start(PLAYER_A);

    GameViewData agentHumanBot = casualHumanBot;
    agentHumanBot.plyCount = 20;
    GameViewData agentBotBot = casualBotBot;
    agentBotBot.plyCount = 20;
    GameViewData agentTourney = tourneyHumanBot;
    agentTourney.plyCount = 20;
    BotMoveTelemetry tel;
    CHECK_FALSE(stockAgent.computeMove(board, agentHumanBot, 2, 1200000, &tel).empty());
    CHECK_EQUAL(20000, stockAgent.engine().tuningProfile().timeBudgetMs);
    CHECK_TRUE(stockAgent.engine().tuningProfile().timedSoftStop);
    CHECK_FALSE(stockAgent.computeMove(board, agentBotBot, 1, 1200000, &tel).empty());
    CHECK_EQUAL(35000, stockAgent.engine().tuningProfile().timeBudgetMs);
    CHECK_FALSE(stockAgent.engine().tuningProfile().timedSoftStop);
    CHECK_FALSE(stockAgent.computeMove(board, agentTourney, 2, 1200000, &tel).empty());
    CHECK_EQUAL(35000, stockAgent.engine().tuningProfile().timeBudgetMs);
    CHECK_FALSE(stockAgent.engine().tuningProfile().timedSoftStop);
    GameViewData agentUntimed = untimedBotBot;
    agentUntimed.plyCount = 20;
    CHECK_FALSE(stockAgent.computeMove(board, agentUntimed, 1, 0, &tel).empty());
    CHECK_FALSE(stockAgent.engine().tuningProfile().timedSoftStop);

    // 9. Room governance stays on isTournamentRoom: humans_only still rejects a casual robot table
    //    even when max-effort clock mode is forced on.
    OctiBotConfigStore govCfg;
    govCfg.set("opponent_filter", "humans_only");
    govCfg.set("timed_max_effort_mode", "always");
    OctiBotPolicyEngine govPol(govCfg);
    TableSeatInfo robotSeat;
    robotSeat.seat = 1;
    robotSeat.handle = "bot_beta";
    robotSeat.isRobot = true;
    TableSummaryInfo casualRobotTable;
    casualRobotTable.roomId = "casual-bot-table";
    casualRobotTable.phase = "WAITING_FOR_PLAYERS";
    casualRobotTable.mode = "2P";
    casualRobotTable.bases = 3;
    casualRobotTable.allowRobots = true;
    casualRobotTable.timeControlEnabled = true;
    casualRobotTable.initialMs = 180000;
    casualRobotTable.incrementMs = 20000;
    casualRobotTable.seatsTotal = 2;
    casualRobotTable.seatsFilled = 1;
    casualRobotTable.hostHandle = "bot_beta";
    casualRobotTable.seats = {robotSeat};
    casualRobotTable.isTournamentRoom = false;
    CHECK_FALSE(govPol.isTableCompatible(casualRobotTable, "owner_h", "bot_alpha"));
    CHECK_TRUE(govPol.shouldKickSeatedPlayer(robotSeat, "owner_h", false));
    TableSummaryInfo tourneyRobotTable = casualRobotTable;
    tourneyRobotTable.roomId = "tourney-bot-table";
    tourneyRobotTable.isTournamentRoom = true;
    CHECK_TRUE(govPol.isTableCompatible(tourneyRobotTable, "owner_h", "bot_alpha"));
}

TEST(OctiBotClockAndTournamentTest, BotToBotSeatOccupancyModeParsingAndSentinelHelpers) {
    CHECK_EQUAL(36000000, kMaxSafeTimedBudgetMs);

    // 1. Mode string conversion & parsing (trim + case-insensitive, strict whitelist)
    STRCMP_EQUAL("auto", timedMaxEffortModeToString(TimedMaxEffortMode::Auto));
    STRCMP_EQUAL("always", timedMaxEffortModeToString(TimedMaxEffortMode::Always));
    STRCMP_EQUAL("never", timedMaxEffortModeToString(TimedMaxEffortMode::Never));
    STRCMP_EQUAL("auto", timedMaxEffortModeToString(static_cast<TimedMaxEffortMode>(99)));

    TimedMaxEffortMode parsed = TimedMaxEffortMode::Never;
    CHECK_TRUE(parseTimedMaxEffortMode("auto", parsed));
    CHECK_TRUE(parsed == TimedMaxEffortMode::Auto);
    CHECK_TRUE(parseTimedMaxEffortMode(" \tALWAYS\r\n", parsed));
    CHECK_TRUE(parsed == TimedMaxEffortMode::Always);
    CHECK_TRUE(parseTimedMaxEffortMode("Never", parsed));
    CHECK_TRUE(parsed == TimedMaxEffortMode::Never);
    const char *invalidModes[] = {"", "   ", "bogus", "autox", "al ways", "never!", "1", "true"};
    for (const char *raw : invalidModes) {
        TimedMaxEffortMode untouched = TimedMaxEffortMode::Always;
        CHECK_FALSE_TEXT(parseTimedMaxEffortMode(raw, untouched), raw);
        CHECK_TRUE_TEXT(untouched == TimedMaxEffortMode::Always, raw);
    }

    // 2. Sentinel normalization: -1 kept, > 0 kept, 0 and < -1 collapse to 0
    CHECK_EQUAL(-1, normalizeTournamentTimedBudgetMaxMs(-1));
    CHECK_EQUAL(0, normalizeTournamentTimedBudgetMaxMs(0));
    CHECK_EQUAL(1, normalizeTournamentTimedBudgetMaxMs(1));
    CHECK_EQUAL(35000, normalizeTournamentTimedBudgetMaxMs(35000));
    CHECK_EQUAL(INT_MAX, normalizeTournamentTimedBudgetMaxMs(INT_MAX));
    CHECK_EQUAL(0, normalizeTournamentTimedBudgetMaxMs(-2));
    CHECK_EQUAL(0, normalizeTournamentTimedBudgetMaxMs(-500));
    CHECK_EQUAL(0, normalizeTournamentTimedBudgetMaxMs(INT_MIN));

    // 3. isBotToBotGame seat occupancy rules
    const GameSeatInfo human1 = makeClockTestSeat(1, "alice", "p-alice", false, "");
    const GameSeatInfo alpha1 = makeClockTestSeat(1, "bot_alpha", "p-alpha", true, "r-alpha");
    const GameSeatInfo beta2 = makeClockTestSeat(2, "bot_beta", "p-beta", true, "r-beta");
    const GameSeatInfo human2 = makeClockTestSeat(2, "alice", "p-alice", false, "");
    const GameSeatInfo emptySeat2 = makeClockTestSeat(2, "", "", false, "");
    const GameSeatInfo blankSeat2 = makeClockTestSeat(2, "  ", " ", false, "\t");
    const GameSeatInfo placeholderSeat2 = makeClockTestSeat(2, "(empty)", "", false, "");
    const GameSeatInfo uuidOnlyBot1 = makeClockTestSeat(1, "bot_alpha", "p-alpha", false, "r-alpha");
    const GameSeatInfo uuidOnlyBot2 = makeClockTestSeat(2, "bot_beta", "p-beta", false, " r-beta ");
    const GameSeatInfo anonymousRobot2 = makeClockTestSeat(2, "", "", true, "");
    const GameSeatInfo uuidOnlyHuman2 = makeClockTestSeat(2, "", "p-carol", false, "");
    GameSeatInfo eliminatedBot3 = makeClockTestSeat(3, "bot_gamma", "p-gamma", true, "r-gamma");
    eliminatedBot3.eliminated = true;
    GameSeatInfo eliminatedHuman4 = makeClockTestSeat(4, "bob", "p-bob", false, "");
    eliminatedHuman4.eliminated = true;
    const GameSeatInfo delta4 = makeClockTestSeat(4, "bot_delta", "p-delta", true, "r-delta");

    auto game = [](std::vector<GameSeatInfo> seats, bool tourney) {
        return makeTimedClockTestGame("2P", 3, 180000, 20000, tourney, std::move(seats));
    };
    CHECK_FALSE(isBotToBotGame(game({}, false)));
    CHECK_FALSE(isBotToBotGame(game({alpha1}, false)));
    CHECK_FALSE(isBotToBotGame(game({alpha1, emptySeat2}, false)));
    CHECK_FALSE(isBotToBotGame(game({alpha1, blankSeat2}, false)));
    CHECK_FALSE(isBotToBotGame(game({alpha1, placeholderSeat2}, false)));
    CHECK_FALSE(isBotToBotGame(game({human1, beta2}, false)));
    CHECK_FALSE(isBotToBotGame(game({alpha1, uuidOnlyHuman2}, false)));
    CHECK_TRUE(isBotToBotGame(game({alpha1, beta2}, false)));
    CHECK_TRUE(isBotToBotGame(game({uuidOnlyBot1, uuidOnlyBot2}, false)));
    CHECK_TRUE(isBotToBotGame(game({alpha1, anonymousRobot2}, false)));
    CHECK_TRUE(isBotToBotGame(game({alpha1, beta2, eliminatedBot3, delta4}, false)));
    CHECK_FALSE(isBotToBotGame(game({alpha1, beta2, eliminatedBot3, eliminatedHuman4}, false)));
    CHECK_FALSE(isBotToBotGame(game({alpha1, emptySeat2, eliminatedBot3, human2}, false)));
    // Seat classification ignores clock & room flags
    GameViewData untimedBots = game({alpha1, beta2}, false);
    untimedBots.timeControlEnabled = false;
    CHECK_TRUE(isBotToBotGame(untimedBots));

    // 4. isMaxEffortTimedGame per mode
    TimedClockBudgetPolicy pol;
    pol.timedTimeBudgetMaxMs = 20000;
    pol.tournamentTimedTimeBudgetMaxMs = 35000;
    const GameViewData casualHuman = game({human1, beta2}, false);
    const GameViewData casualBots = game({alpha1, beta2}, false);
    const GameViewData tourneyHuman = game({human1, beta2}, true);
    GameViewData untimedTourneyBots = game({alpha1, beta2}, true);
    untimedTourneyBots.timeControlEnabled = false;

    CHECK_TRUE(pol.timedMaxEffortMode == TimedMaxEffortMode::Auto);
    CHECK_FALSE(isMaxEffortTimedGame(pol, casualHuman));
    CHECK_TRUE(isMaxEffortTimedGame(pol, casualBots));
    CHECK_TRUE(isMaxEffortTimedGame(pol, tourneyHuman));
    CHECK_FALSE(isMaxEffortTimedGame(pol, untimedTourneyBots));

    TimedClockBudgetPolicy polAlways = pol;
    polAlways.timedMaxEffortMode = TimedMaxEffortMode::Always;
    CHECK_TRUE(isMaxEffortTimedGame(polAlways, casualHuman));
    CHECK_TRUE(isMaxEffortTimedGame(polAlways, game({}, false)));
    CHECK_FALSE(isMaxEffortTimedGame(polAlways, untimedTourneyBots));

    TimedClockBudgetPolicy polNever = pol;
    polNever.timedMaxEffortMode = TimedMaxEffortMode::Never;
    CHECK_FALSE(isMaxEffortTimedGame(polNever, casualBots));
    CHECK_FALSE(isMaxEffortTimedGame(polNever, tourneyHuman));

    // 5. effectiveTimedTimeBudgetMaxMs: bool overload stays source-compatible with
    //    isTournamentRoom callers; game overload routes through isMaxEffortTimedGame.
    CHECK_EQUAL(20000, effectiveTimedTimeBudgetMaxMs(pol, casualHuman.isTournamentRoom));
    CHECK_EQUAL(35000, effectiveTimedTimeBudgetMaxMs(pol, tourneyHuman.isTournamentRoom));
    CHECK_EQUAL(20000, effectiveTimedTimeBudgetMaxMs(pol, casualHuman));
    CHECK_EQUAL(35000, effectiveTimedTimeBudgetMaxMs(pol, casualBots));
    CHECK_EQUAL(35000, effectiveTimedTimeBudgetMaxMs(pol, tourneyHuman));
    CHECK_EQUAL(20000, effectiveTimedTimeBudgetMaxMs(polNever, casualBots));
    CHECK_EQUAL(35000, effectiveTimedTimeBudgetMaxMs(polAlways, casualHuman));

    TimedClockBudgetPolicy polUncapped = pol;
    polUncapped.tournamentTimedTimeBudgetMaxMs = -1;
    CHECK_EQUAL(kMaxSafeTimedBudgetMs, effectiveTimedTimeBudgetMaxMs(polUncapped, true));
    CHECK_EQUAL(20000, effectiveTimedTimeBudgetMaxMs(polUncapped, false));
    CHECK_EQUAL(kMaxSafeTimedBudgetMs, effectiveTimedTimeBudgetMaxMs(polUncapped, casualBots));
    CHECK_EQUAL(20000, effectiveTimedTimeBudgetMaxMs(polUncapped, casualHuman));

    TimedClockBudgetPolicy polInherit = pol;
    polInherit.tournamentTimedTimeBudgetMaxMs = 0;
    CHECK_EQUAL(20000, effectiveTimedTimeBudgetMaxMs(polInherit, true));
    CHECK_EQUAL(20000, effectiveTimedTimeBudgetMaxMs(polInherit, casualBots));
    // A raw un-normalized fault value assigned programmatically never acts as a cap
    TimedClockBudgetPolicy polRawFault = pol;
    polRawFault.tournamentTimedTimeBudgetMaxMs = -500;
    CHECK_EQUAL(20000, effectiveTimedTimeBudgetMaxMs(polRawFault, true));
    CHECK_EQUAL(20000, effectiveTimedTimeBudgetMaxMs(polRawFault, casualBots));
    std::map<std::string, std::string> serRawFault;
    serializeTimedClockPolicyToMap(polRawFault, serRawFault);
    CHECK_EQUAL("0", serRawFault["tournament_timed_time_budget_max_ms"]);

    // 6. effectiveTimedSoftStop: off in max-effort and untimed games, on vs humans in casual rooms
    CHECK_TRUE(effectiveTimedSoftStop(pol, casualHuman));
    CHECK_FALSE(effectiveTimedSoftStop(pol, casualBots));
    CHECK_FALSE(effectiveTimedSoftStop(pol, tourneyHuman));
    CHECK_FALSE(effectiveTimedSoftStop(pol, untimedTourneyBots));
    CHECK_FALSE(effectiveTimedSoftStop(polAlways, casualHuman));
    CHECK_TRUE(effectiveTimedSoftStop(polNever, casualBots));
    CHECK_TRUE(effectiveTimedSoftStop(polNever, tourneyHuman));
    TimedClockBudgetPolicy polNoSoft = pol;
    polNoSoft.timedSoftStop = false;
    CHECK_FALSE(effectiveTimedSoftStop(polNoSoft, casualHuman));

    // 7. Config-store parsing of the mode key
    OctiBotConfigStore cfg;
    TimedClockBudgetPolicy fromCfg;
    applyConfigToTimedClockPolicy(cfg, fromCfg);
    CHECK_TRUE(fromCfg.timedMaxEffortMode == TimedMaxEffortMode::Auto);
    cfg.set("timed_max_effort_mode", " NEVER ");
    applyConfigToTimedClockPolicy(cfg, fromCfg);
    CHECK_TRUE(fromCfg.timedMaxEffortMode == TimedMaxEffortMode::Never);
    cfg.set("timed_max_effort_mode", "sometimes");
    applyConfigToTimedClockPolicy(cfg, fromCfg);
    CHECK_TRUE(fromCfg.timedMaxEffortMode == TimedMaxEffortMode::Auto);
    std::map<std::string, std::string> serCfg;
    serializeTimedClockPolicyToMap(fromCfg, serCfg);
    CHECK_EQUAL(17u, serCfg.size());
    CHECK_EQUAL("auto", serCfg["timed_max_effort_mode"]);
}

TEST(OctiBotClockAndTournamentTest, RapidCheckMaxEffortModeSeatsSentinelAndHardCeilingInvariants) {
    bool passed = rc::check(
        "max-effort mode, seat occupancy, -1 sentinel and hard-ceiling budget invariants",
        []() {
            const int modeIdx = *rc::gen::inRange(0, 3);
            const TimedMaxEffortMode mode = static_cast<TimedMaxEffortMode>(modeIdx);
            const int tourneyKind = *rc::gen::inRange(0, 4);
            int rawTourney = 0;
            if (tourneyKind == 0) {
                rawTourney = *rc::gen::inRange(-500, 0);
            } else if (tourneyKind == 1) {
                rawTourney = 0;
            } else if (tourneyKind == 2) {
                rawTourney = -1;
            } else {
                rawTourney = *rc::gen::inRange(250, 120001);
            }
            const int minMs = *rc::gen::inRange(100, 2000);
            const int maxMs = *rc::gen::inRange(minMs, 90000);
            const bool autoPace = *rc::gen::arbitrary<bool>();
            const bool softStop = *rc::gen::arbitrary<bool>();

            OctiBotConfigStore cfg;
            cfg.set("timed_max_effort_mode", timedMaxEffortModeToString(mode));
            cfg.set("tournament_timed_time_budget_max_ms", std::to_string(rawTourney));
            cfg.set("timed_time_budget_min_ms", std::to_string(minMs));
            cfg.set("timed_time_budget_max_ms", std::to_string(maxMs));
            cfg.set("timed_auto_pace", autoPace ? "true" : "false");
            cfg.set("timed_soft_stop", softStop ? "true" : "false");
            TimedClockBudgetPolicy pol;
            applyConfigToTimedClockPolicy(cfg, pol);

            const int expectedNorm = (rawTourney == -1) ? -1 : ((rawTourney > 0) ? rawTourney : 0);
            RC_ASSERT(pol.timedMaxEffortMode == mode);
            RC_ASSERT(pol.tournamentTimedTimeBudgetMaxMs == expectedNorm);

            GameViewData g;
            static const char *kModes[] = {"2P", "4P", "OFK"};
            g.mode = kModes[*rc::gen::inRange(0, 3)];
            g.bases = (*rc::gen::arbitrary<bool>()) ? 3 : 1;
            g.timeControlEnabled = *rc::gen::arbitrary<bool>();
            g.isTournamentRoom = *rc::gen::arbitrary<bool>();
            g.isExhibitionRoom = *rc::gen::arbitrary<bool>();
            g.initialMs = static_cast<std::int64_t>(*rc::gen::inRange(60000, 3600001));
            g.incrementMs = static_cast<std::int64_t>(*rc::gen::inRange(0, 30001));

            const int seatCount = *rc::gen::inRange(0, 5);
            int occupied = 0;
            bool anyHuman = false;
            for (int i = 0; i < seatCount; ++i) {
                const int kind = *rc::gen::inRange(0, 4);
                GameSeatInfo s;
                s.seat = i + 1;
                s.eliminated = *rc::gen::arbitrary<bool>();
                if (kind == 1) {
                    s.handle = "human_" + std::to_string(i);
                    s.playerUuid = "p-" + std::to_string(i);
                    ++occupied;
                    anyHuman = true;
                } else if (kind == 2) {
                    s.handle = "bot_" + std::to_string(i);
                    s.isRobot = true;
                    ++occupied;
                } else if (kind == 3) {
                    s.handle = "bot_" + std::to_string(i);
                    s.robotUuid = "r-" + std::to_string(i);
                    ++occupied;
                }
                g.seats.push_back(s);
            }
            const bool expectedB2B = !anyHuman && occupied >= 2;
            RC_ASSERT(isBotToBotGame(g) == expectedB2B);

            bool expectedMax = false;
            if (g.timeControlEnabled) {
                if (mode == TimedMaxEffortMode::Always) {
                    expectedMax = true;
                } else if (mode == TimedMaxEffortMode::Auto) {
                    expectedMax = g.isTournamentRoom || g.isExhibitionRoom || expectedB2B;
                }
            }
            RC_ASSERT(isMaxEffortTimedGame(pol, g) == expectedMax);
            RC_ASSERT(effectiveTimedSoftStop(pol, g) ==
                      (g.timeControlEnabled && softStop && !expectedMax));

            int expectedCap = maxMs;
            if (expectedMax && expectedNorm == -1) {
                expectedCap = kMaxSafeTimedBudgetMs;
            } else if (expectedMax && expectedNorm > 0) {
                expectedCap = expectedNorm;
            }
            RC_ASSERT(effectiveTimedTimeBudgetMaxMs(pol, g) == expectedCap);

            const int configuredBaseMs = *rc::gen::inRange(100, 60001);
            const int ply = *rc::gen::inRange(0, 200);
            const int extraStopMs = *rc::gen::inRange(0, 2001);
            const std::int64_t remMs =
                static_cast<std::int64_t>(*rc::gen::inRange(-500, 3600001));
            const auto bd = computeClockManagedMoveBudget(
                pol, configuredBaseMs, g, remMs, ply, extraStopMs);

            RC_ASSERT(bd.allocatedBudgetMs >= 1);
            RC_ASSERT(bd.allocatedBudgetMs <= bd.hardClockCeilingMs);
            if (!g.timeControlEnabled) {
                RC_ASSERT(bd.allocatedBudgetMs == configuredBaseMs);
            } else if (bd.inEmergencyTimeTrouble) {
                RC_ASSERT(bd.allocatedBudgetMs >= 50);
            } else {
                RC_ASSERT(static_cast<std::int64_t>(bd.allocatedBudgetMs) <= bd.usableClockMs);
                if (bd.usableClockMs >= 50) {
                    RC_ASSERT(bd.allocatedBudgetMs >= 50);
                }
                const std::int64_t softCap = std::max<std::int64_t>(
                    minMs, autoPace ? static_cast<std::int64_t>(expectedCap) : configuredBaseMs);
                RC_ASSERT(static_cast<std::int64_t>(bd.allocatedBudgetMs) <= softCap);
            }

            // Compare against the same policy pinned to casual (never) mode
            TimedClockBudgetPolicy polCasual = pol;
            polCasual.timedMaxEffortMode = TimedMaxEffortMode::Never;
            const auto bdCasual = computeClockManagedMoveBudget(
                polCasual, configuredBaseMs, g, remMs, ply, extraStopMs);
            RC_ASSERT(bd.hardClockCeilingMs == bdCasual.hardClockCeilingMs);
            if (!expectedMax) {
                RC_ASSERT(bd.allocatedBudgetMs == bdCasual.allocatedBudgetMs);
            } else if (expectedNorm == -1) {
                RC_ASSERT(bd.allocatedBudgetMs >= bdCasual.allocatedBudgetMs);
            }
        });
    CHECK_TRUE(passed);
}

namespace {

class CountingConfigAgent : public StockAlphaBetaAgent {
public:
    explicit CountingConfigAgent(const OctiBotConfigStore &cfg)
        : StockAlphaBetaAgent(cfg) {}

    void onConfigure(const OctiBotConfigStore &cfg) override {
        ++configureCalls;
        StockAlphaBetaAgent::onConfigure(cfg);
    }

    std::string versionString() const override {
        return customVersion;
    }

    std::atomic<int> configureCalls{0};
    std::string customVersion;
};

} // namespace

TEST_GROUP(OctiBotPolicyAndOverrideClockTest) {
    std::unique_ptr<TestServerEnv> env;

    void setup() {
        env = std::make_unique<TestServerEnv>();
        if (env && env->rooms) {
            RoomLimits lim;
            lim.lobbyChatBurst = 200;
            lim.boardChatBurst = 200;
            env->rooms->setLimits(lim);
        }
    }

    void teardown() {
        env.reset();
    }
};

TEST(OctiBotPolicyAndOverrideClockTest, ProportionalThirteenVariantAndZeroIncClockPacing) {
    TimedClockBudgetPolicy pol;
    CHECK_TRUE(pol.timedAutoPace);
    CHECK_TRUE(pol.timedVariantAware);
    CHECK_TRUE(pol.timedSoftStop);
    CHECK_EQUAL(20, pol.timedOpeningTaperMaxPly);
    CHECK_EQUAL(25, pol.timedOpeningTaperPct);
    CHECK_EQUAL(24, pol.timedMidgameHorizonMoves);
    CHECK_EQUAL(16, pol.timedEndgameHorizonMoves);
    CHECK_EQUAL(64, pol.timedEndgameMinPly);
    CHECK_EQUAL(135, pol.timedNoIncHorizonScalePct);

    // Serialize & parse round-trip of all 17 keys
    std::map<std::string, std::string> serialized;
    serializeTimedClockPolicyToMap(pol, serialized);
    CHECK_EQUAL(17u, serialized.size());
    CHECK_EQUAL("auto", serialized["timed_max_effort_mode"]);
    CHECK_EQUAL("true", serialized["timed_variant_aware"]);
    CHECK_EQUAL("true", serialized["timed_soft_stop"]);
    CHECK_EQUAL("0", serialized["tournament_timed_time_budget_max_ms"]);
    CHECK_EQUAL("135", serialized["timed_no_inc_horizon_scale_pct"]);

    OctiBotConfigStore cfg;
    cfg.set("timed_variant_aware", "false");
    cfg.set("timed_soft_stop", "false");
    cfg.set("timed_no_inc_horizon_scale_pct", "150");
    cfg.set("timed_opening_taper_max_ply", "10");
    cfg.set("timed_opening_taper_pct", "60");
    cfg.set("timed_endgame_min_ply", "56");
    TimedClockBudgetPolicy parsed;
    applyConfigToTimedClockPolicy(cfg, parsed);
    CHECK_FALSE(parsed.timedVariantAware);
    CHECK_FALSE(parsed.timedSoftStop);
    CHECK_EQUAL(150, parsed.timedNoIncHorizonScalePct);
    CHECK_EQUAL(10, parsed.timedOpeningTaperMaxPly);
    CHECK_EQUAL(60, parsed.timedOpeningTaperPct);
    CHECK_EQUAL(56, parsed.timedEndgameMinPly);

    // 13-variant shared resolver exact verification against default 20 / 25% / 24 / 64 / 16 baseline
    auto makeVariantGame = [](const std::string &variantCode) {
        GameViewData gv;
        gv.variant = variantCode;
        OctiVariantSpec spec = OctiVariantSpec::fromCode(variantCode);
        gv.mode = spec.mode;
        gv.bases = spec.bases;
        gv.superProngs = spec.superProngs;
        gv.edgeless = spec.edgeless;
        gv.timeControlEnabled = true;
        gv.initialMs = 600000;
        gv.incrementMs = 0;
        return gv;
    };
    struct ExpectedVariantParams {
        const char *code;
        int openPly;
        int openPct;
        int midH;
        int endPly;
        int endH;
    };
    const ExpectedVariantParams kExpected13[13] = {
        {"2P_3B",      20, 25, 24, 64, 16},
        {"2P_3B_SP",   15, 40, 24, 64, 16},
        {"2P_3B_ED",   15, 40, 24, 64, 16},
        {"2P_3B_SPED", 15, 40, 24, 64, 16},
        {"2P_1B",      13, 28, 20, 40, 14},
        {"2P_1B_SP",   10, 43, 20, 40, 14},
        {"2P_1B_ED",   10, 43, 20, 40, 14},
        {"2P_1B_SPED", 10, 43, 20, 40, 14},
        {"4P",         27, 30, 22, 96, 16},
        {"4P_SP",      20, 45, 22, 96, 16},
        {"4P_ED",      20, 45, 22, 96, 16},
        {"4P_SPED",    20, 45, 22, 96, 16},
        {"OFK",         7, 38, 14, 20, 10}
    };
    for (const auto &ev : kExpected13) {
        const auto rv = resolveVariantTimedClockParams(pol, makeVariantGame(ev.code));
        CHECK_EQUAL_TEXT(ev.openPly, rv.openingMaxPly, ev.code);
        CHECK_EQUAL_TEXT(ev.openPct, rv.openingPct, ev.code);
        CHECK_EQUAL_TEXT(ev.midH, rv.midHorizon, ev.code);
        CHECK_EQUAL_TEXT(ev.endPly, rv.endMinPly, ev.code);
        CHECK_EQUAL_TEXT(ev.endH, rv.endHorizon, ev.code);
    }

    // Post-cap quadratic ramp on 25m+0s 2P_3B with effMaxMs = 35000 (moves 4..11 = plies 6..20)
    TimedClockBudgetPolicy pol35 = pol;
    pol35.timedTimeBudgetMaxMs = 35000;
    GameViewData g25m;
    g25m.mode = "2P";
    g25m.bases = 3;
    g25m.timeControlEnabled = true;
    g25m.initialMs = 1500000;
    g25m.incrementMs = 0;
    const int kPlies25m[8] = {6, 8, 10, 12, 14, 16, 18, 20};
    const int kExpected25m[8] = {10850, 12950, 15050, 18200, 21350, 25550, 29750, 35000};
    for (int i = 0; i < 8; ++i) {
        const auto bd25 = computeClockManagedMoveBudget(pol35, 1500, g25m, 1500000, kPlies25m[i], 0);
        CHECK_EQUAL(kExpected25m[i], bd25.allocatedBudgetMs);
    }

    // Post-cap quadratic ramp on 3m+20s tapers BOTH bankTargetMs and incTargetMs so opening banks increment
    GameViewData g3m20s;
    g3m20s.mode = "2P";
    g3m20s.bases = 3;
    g3m20s.timeControlEnabled = true;
    g3m20s.initialMs = 180000;
    g3m20s.incrementMs = 20000;
    auto bd3m0 = computeClockManagedMoveBudget(pol, 1500, g3m20s, 180000, 0, 0);
    auto bd3m18 = computeClockManagedMoveBudget(pol, 1500, g3m20s, 180000, 18, 0);
    auto bd3m20 = computeClockManagedMoveBudget(pol, 1500, g3m20s, 180000, 20, 0);
    CHECK_EQUAL(5609, bd3m0.allocatedBudgetMs);
    CHECK_EQUAL(19071, bd3m18.allocatedBudgetMs);
    CHECK_EQUAL(22437, bd3m20.allocatedBudgetMs);

    // 2P_3B 15m+0s exact pacing verification (usable = 898,500ms, untapered = 28,078ms)
    GameViewData g2p3b;
    g2p3b.mode = "2P";
    g2p3b.bases = 3;
    g2p3b.timeControlEnabled = true;
    g2p3b.initialMs = 900000;
    g2p3b.incrementMs = 0;

    auto bdOpen0 = computeClockManagedMoveBudget(pol, 1500, g2p3b, 900000, 0, 0);
    auto bdOpen2 = computeClockManagedMoveBudget(pol, 1500, g2p3b, 900000, 2, 0);
    auto bdOpen10 = computeClockManagedMoveBudget(pol, 1500, g2p3b, 900000, 10, 0);
    auto bdOpen19 = computeClockManagedMoveBudget(pol, 1500, g2p3b, 900000, 19, 0);
    auto bdMid20 = computeClockManagedMoveBudget(pol, 1500, g2p3b, 900000, 20, 0);
    auto bdMid780 = computeClockManagedMoveBudget(pol, 1500, g2p3b, 780000, 20, 0);
    auto bdMid63 = computeClockManagedMoveBudget(pol, 1500, g2p3b, 326000, 63, 0);
    auto bdEnd64 = computeClockManagedMoveBudget(pol, 1500, g2p3b, 326000, 64, 0);
    CHECK_EQUAL(32, bdOpen2.horizonMoves);
    CHECK_EQUAL(7019, bdOpen0.allocatedBudgetMs);
    CHECK_EQUAL(7019, bdOpen2.allocatedBudgetMs);
    CHECK_EQUAL(12073, bdOpen10.allocatedBudgetMs);
    CHECK_EQUAL(25831, bdOpen19.allocatedBudgetMs);
    CHECK_EQUAL(28078, bdMid20.allocatedBudgetMs);
    CHECK_EQUAL(24328, bdMid780.allocatedBudgetMs);
    CHECK_EQUAL(32, bdMid63.horizonMoves);
    CHECK_EQUAL(21, bdEnd64.horizonMoves);
    CHECK_EQUAL(15452, bdEnd64.allocatedBudgetMs);
    for (int p = 1; p <= 20; ++p) {
        const auto prevBd = computeClockManagedMoveBudget(pol, 1500, g2p3b, 900000, p - 1, 0);
        const auto curBd = computeClockManagedMoveBudget(pol, 1500, g2p3b, 900000, p, 0);
        CHECK_TRUE(curBd.allocatedBudgetMs >= prevBd.allocatedBudgetMs);
    }

    // 4P raw-ply scaling (27 opening / 96 endgame; NO plyScale=2 double-counting!)
    GameViewData g4p;
    g4p.mode = "4P";
    g4p.bases = 1;
    g4p.timeControlEnabled = true;
    g4p.initialMs = 600000;
    g4p.incrementMs = 5000;

    auto bd4pOpen0 = computeClockManagedMoveBudget(pol, 1500, g4p, 600000, 0, 0);
    auto bd4pOpen12 = computeClockManagedMoveBudget(pol, 1500, g4p, 600000, 12, 0);
    auto bd4pOpen26 = computeClockManagedMoveBudget(pol, 1500, g4p, 600000, 26, 0);
    auto bd4pMid27 = computeClockManagedMoveBudget(pol, 1500, g4p, 600000, 27, 0);
    auto bd4pMid95 = computeClockManagedMoveBudget(pol, 1500, g4p, 300000, 95, 0);
    auto bd4pEnd96 = computeClockManagedMoveBudget(pol, 1500, g4p, 300000, 96, 0);
    CHECK_EQUAL(22, bd4pOpen12.horizonMoves);
    CHECK_TRUE(bd4pOpen12.allocatedBudgetMs > bd4pOpen0.allocatedBudgetMs);
    CHECK_TRUE(bd4pOpen26.allocatedBudgetMs > bd4pOpen12.allocatedBudgetMs);
    CHECK_TRUE(bd4pMid27.allocatedBudgetMs > bd4pOpen26.allocatedBudgetMs);
    CHECK_EQUAL(22, bd4pMid95.horizonMoves);
    CHECK_EQUAL(16, bd4pEnd96.horizonMoves);

    // OFK proportional sprint (opening <7, mid 14, endgame >=20, end 10)
    GameViewData gOfk;
    gOfk.mode = "OFK";
    gOfk.bases = 1;
    gOfk.timeControlEnabled = true;
    gOfk.initialMs = 300000;
    gOfk.incrementMs = 5000;
    auto bdOfkOpen0 = computeClockManagedMoveBudget(pol, 1500, gOfk, 300000, 0, 0);
    auto bdOfkOpen6 = computeClockManagedMoveBudget(pol, 1500, gOfk, 300000, 6, 0);
    auto bdOfkMid7 = computeClockManagedMoveBudget(pol, 1500, gOfk, 300000, 7, 0);
    auto bdOfkMid19 = computeClockManagedMoveBudget(pol, 1500, gOfk, 300000, 19, 0);
    auto bdOfkEnd20 = computeClockManagedMoveBudget(pol, 1500, gOfk, 300000, 20, 0);
    CHECK_EQUAL(14, bdOfkOpen6.horizonMoves);
    CHECK_TRUE(bdOfkOpen6.allocatedBudgetMs > bdOfkOpen0.allocatedBudgetMs);
    CHECK_TRUE(bdOfkMid7.allocatedBudgetMs > bdOfkOpen6.allocatedBudgetMs);
    CHECK_EQUAL(14, bdOfkMid19.horizonMoves);
    CHECK_EQUAL(10, bdOfkEnd20.horizonMoves);

    // 2P_1B proportional single-base (opening <13, mid 20, endgame >=40, end 14)
    GameViewData g1b;
    g1b.mode = "2P";
    g1b.bases = 1;
    g1b.timeControlEnabled = true;
    g1b.initialMs = 300000;
    g1b.incrementMs = 5000;
    auto bd1bOpen0 = computeClockManagedMoveBudget(pol, 1500, g1b, 300000, 0, 0);
    auto bd1bOpen12 = computeClockManagedMoveBudget(pol, 1500, g1b, 300000, 12, 0);
    auto bd1bMid13 = computeClockManagedMoveBudget(pol, 1500, g1b, 300000, 13, 0);
    auto bd1bMid39 = computeClockManagedMoveBudget(pol, 1500, g1b, 300000, 39, 0);
    auto bd1bEnd40 = computeClockManagedMoveBudget(pol, 1500, g1b, 300000, 40, 0);
    CHECK_EQUAL(20, bd1bOpen12.horizonMoves);
    CHECK_TRUE(bd1bOpen12.allocatedBudgetMs > bd1bOpen0.allocatedBudgetMs);
    CHECK_TRUE(bd1bMid13.allocatedBudgetMs > bd1bOpen12.allocatedBudgetMs);
    CHECK_EQUAL(20, bd1bMid39.horizonMoves);
    CHECK_EQUAL(14, bd1bEnd40.horizonMoves);

    // SP/ED modifier shortens opening to 15 and raises start pct to 40% without reducing basePct >= 100%
    GameViewData gSp = g2p3b;
    gSp.superProngs = true;
    auto bdSpOpen14 = computeClockManagedMoveBudget(pol, 1500, gSp, 900000, 14, 0);
    auto bdSpMid15 = computeClockManagedMoveBudget(pol, 1500, gSp, 900000, 15, 0);
    CHECK_TRUE(bdSpOpen14.allocatedBudgetMs > bdOpen2.allocatedBudgetMs);
    CHECK_TRUE(bdSpMid15.allocatedBudgetMs > bdSpOpen14.allocatedBudgetMs);

    TimedClockBudgetPolicy highPctPol = pol;
    highPctPol.timedOpeningTaperPct = 100;
    auto bdSpHighPct = computeClockManagedMoveBudget(highPctPol, 1500, gSp, 900000, 2, 0);
    CHECK_EQUAL(bdMid20.allocatedBudgetMs, bdSpHighPct.allocatedBudgetMs);

    TimedClockBudgetPolicy over100Pol = pol;
    over100Pol.timedOpeningTaperPct = 140;
    over100Pol.timedTimeBudgetMaxMs = 35000;
    auto bdOver100Cap = computeClockManagedMoveBudget(over100Pol, 1500, g25m, 1500000, 0, 0);
    CHECK_EQUAL(35000, bdOver100Cap.allocatedBudgetMs);
    CHECK_TRUE(bdOver100Cap.clampedByMax);
    auto bdOver100Unclamped = computeClockManagedMoveBudget(over100Pol, 1500, g2p3b, 600000, 0, 0);
    auto bdOver100Mid = computeClockManagedMoveBudget(over100Pol, 1500, g2p3b, 600000, 20, 0);
    CHECK_TRUE(bdOver100Unclamped.allocatedBudgetMs > bdOver100Mid.allocatedBudgetMs);
    CHECK_TRUE(bdOver100Unclamped.allocatedBudgetMs <= 35000);

    // Boundary: small timedOpeningTaperMaxPly=2 on OFK clamps >=1; 0 stays 0; ordering invariant endMinPly >= openingMaxPly
    TimedClockBudgetPolicy tinyOpenPol = pol;
    tinyOpenPol.timedOpeningTaperMaxPly = 2;
    auto bdOfkTiny0 = computeClockManagedMoveBudget(tinyOpenPol, 1500, gOfk, 300000, 0, 0);
    auto bdOfkTiny1 = computeClockManagedMoveBudget(tinyOpenPol, 1500, gOfk, 300000, 1, 0);
    CHECK_TRUE(bdOfkTiny0.allocatedBudgetMs < bdOfkTiny1.allocatedBudgetMs);

    TimedClockBudgetPolicy zeroOpenPol = pol;
    zeroOpenPol.timedOpeningTaperMaxPly = 0;
    auto bdOfkZero0 = computeClockManagedMoveBudget(zeroOpenPol, 1500, gOfk, 300000, 0, 0);
    auto bdOfkZero5 = computeClockManagedMoveBudget(zeroOpenPol, 1500, gOfk, 300000, 5, 0);
    CHECK_EQUAL(bdOfkZero0.allocatedBudgetMs, bdOfkZero5.allocatedBudgetMs);

    TimedClockBudgetPolicy narrowGapPol = pol;
    narrowGapPol.timedOpeningTaperMaxPly = 12;
    narrowGapPol.timedEndgameMinPly = 13;
    auto bdOfkOrder = computeClockManagedMoveBudget(narrowGapPol, 1500, gOfk, 300000, 3, 0);
    CHECK_EQUAL(14, bdOfkOrder.horizonMoves);

    // Boundary: timedVariantAware=false & timedNoIncHorizonScalePct=100 & empty/unknown mode fallback
    TimedClockBudgetPolicy flatPol = pol;
    flatPol.timedVariantAware = false;
    flatPol.timedNoIncHorizonScalePct = 100;
    auto bdOfkFlat = computeClockManagedMoveBudget(flatPol, 1500, gOfk, 300000, 16, 0);
    CHECK_EQUAL(24, bdOfkFlat.horizonMoves);
    GameViewData gUnknown = g2p3b;
    gUnknown.mode = "UNKNOWN_MODE";
    auto bdUnknown = computeClockManagedMoveBudget(pol, 1500, gUnknown, 900000, 2, 0);
    CHECK_EQUAL(bdOpen2.allocatedBudgetMs, bdUnknown.allocatedBudgetMs);
}

TEST(OctiBotPolicyAndOverrideClockTest, OctiCoreVersionInfoAndEngineTimedSoftStop) {
    const std::string defVer = OctiCore::buildVersionInfo();
    CHECK_TRUE(defVer.rfind("octibot ", 0) == 0);
    CHECK_TRUE(defVer.find(OCTI_VERSION_STRING) != std::string::npos);
    CHECK_TRUE(defVer.find("compiled ") != std::string::npos);
    if (std::string(OCTI_DATE).size() > 0) {
        CHECK_TRUE(defVer.find(OCTI_DATE) != std::string::npos);
    }
    if (std::string(OCTI_WHOAMI).size() > 0) {
        CHECK_TRUE(defVer.find(std::string("by ") + OCTI_WHOAMI) != std::string::npos);
    }
    if (std::string(OCTI_HOSTNAME).size() > 0) {
        CHECK_TRUE(defVer.find(std::string("on ") + OCTI_HOSTNAME) != std::string::npos);
    }
    const std::string customProgVer = OctiCore::buildVersionInfo("mybot");
    CHECK_TRUE(customProgVer.rfind("mybot ", 0) == 0);
    const std::string expectedSemVer =
        std::to_string(OCTI_VERSION_MAJOR) + "." +
        std::to_string(OCTI_VERSION_MINOR) + "." +
        std::to_string(OCTI_VERSION_PATCH);
    CHECK_EQUAL(expectedSemVer, std::string(OCTI_VERSION_STRING));

    // Engine determinism when timedSoftStop == false vs clean early exit & safety guards when timedSoftStop == true
    OctiBoard board(GAME_MODE_2);
    board.getGame()->start(PLAYER_A);

    BotTuningProfile detProf;
    detProf.timeBudgetMs = 2000;
    detProf.maxSearchDepth = 3;
    detProf.useOpeningBook = false;
    detProf.rootScoreJitter = 0;
    detProf.lazySmpThreads = 1;
    detProf.timedSoftStop = false;

    OctiBotEngine eng1;
    eng1.setTuningProfile(detProf);
    BotSearchStats st1;
    const std::string mv1 = eng1.chooseMove(board, &st1);

    OctiBotEngine eng2;
    eng2.setTuningProfile(detProf);
    BotSearchStats st2;
    const std::string mv2 = eng2.chooseMove(board, &st2);
    CHECK_FALSE(mv1.empty());
    CHECK_EQUAL(mv1, mv2);
    CHECK_EQUAL(st1.depthReached, st2.depthReached);
    CHECK_EQUAL(st1.bestScore, st2.bestScore);
    CHECK_EQUAL(st1.nodesVisited, st2.nodesVisited);

    struct PacedSoftStopEvaluator : public OctiLeafEvaluator {
        int shallowScoreA = 50;
        int deepScoreA = 50;
        int sleepTargetPly = 4;
        int depth4SleepMs = 180;
        mutable std::atomic<bool> sleptAtTargetPly{false};
        mutable std::atomic<int> depth5Leaves{0};

        void reset() {
            sleptAtTargetPly.store(false);
            depth5Leaves.store(0);
        }

        bool requiresHeuristicScore() const noexcept override { return false; }

        int evaluateLeaf(const OctiBoard &, OctiPlayer, int) const override {
            return 0;
        }

        int evaluateLeafAtPly(const OctiBoard &,
                              OctiPlayer perspective,
                              int,
                              int ply) const override {
            if (ply == sleepTargetPly && !sleptAtTargetPly.exchange(true)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(depth4SleepMs));
            }
            if (ply >= 5) {
                depth5Leaves.fetch_add(1);
            }
            const int scA = (ply >= 4) ? deepScoreA : shallowScoreA;
            return (perspective == PLAYER_A) ? scA : -scA;
        }
    };

    BotTuningProfile pacedProf;
    pacedProf.timeBudgetMs = 450;
    pacedProf.maxSearchDepth = 6;
    pacedProf.maxQuiesceDepth = 0;
    pacedProf.rootBranchCap = 2;
    pacedProf.treeBranchCap = 2;
    pacedProf.compositeMoveMaxPly = -1;
    pacedProf.useOpeningBook = false;
    pacedProf.rootScoreJitter = 0;
    pacedProf.lazySmpThreads = 1;
    pacedProf.aspirationWindowCp = 0;
    pacedProf.nullMoveMinDepth = 0;
    pacedProf.lmrMinDepth = 0;

    PacedSoftStopEvaluator eval;

    // 1) timedSoftStop == true banks remaining time cleanly at depth 4 without entering depth 5
    {
        eval.reset();
        BotTuningProfile profOn = pacedProf;
        profOn.timedSoftStop = true;
        OctiBotEngine engOn;
        engOn.setTuningProfile(profOn);
        engOn.setLeafEvaluator(&eval);
        BotSearchStats stOn;
        const std::string mvOn = engOn.chooseMove(board, &stOn);
        CHECK_FALSE(mvOn.empty());
        CHECK_EQUAL(4, stOn.depthReached);
        CHECK_EQUAL(0, eval.depth5Leaves.load());
        CHECK_TRUE(stOn.elapsedMs < 380);
    }

    // 2) timedSoftStop == false continues past depth 4 into depth 5
    {
        eval.reset();
        BotTuningProfile profOff = pacedProf;
        profOff.timedSoftStop = false;
        OctiBotEngine engOff;
        engOff.setTuningProfile(profOff);
        engOff.setLeafEvaluator(&eval);
        BotSearchStats stOff;
        const std::string mvOff = engOff.chooseMove(board, &stOff);
        CHECK_FALSE(mvOff.empty());
        CHECK_TRUE(eval.depth5Leaves.load() > 0);
    }

    // 3) Losing-mate guard (bestScore <= -WIN_SCORE + 2000) suppresses soft-stop
    {
        eval.reset();
        eval.shallowScoreA = -998500;
        eval.deepScoreA = -998500;
        BotTuningProfile profMate = pacedProf;
        profMate.timedSoftStop = true;
        OctiBotEngine engMate;
        engMate.setTuningProfile(profMate);
        engMate.setLeafEvaluator(&eval);
        BotSearchStats stMate;
        (void)engMate.chooseMove(board, &stMate);
        CHECK_TRUE(eval.depth5Leaves.load() > 0);
        eval.shallowScoreA = 50;
        eval.deepScoreA = 50;
    }

    // 4) Eval-drop guard (drop > 150 cp at depth 4) suppresses soft-stop
    {
        eval.reset();
        eval.shallowScoreA = 100;
        eval.deepScoreA = -100;
        BotTuningProfile profDrop = pacedProf;
        profDrop.timedSoftStop = true;
        OctiBotEngine engDrop;
        engDrop.setTuningProfile(profDrop);
        engDrop.setLeafEvaluator(&eval);
        BotSearchStats stDrop;
        (void)engDrop.chooseMove(board, &stDrop);
        CHECK_TRUE(eval.depth5Leaves.load() > 0);
        eval.shallowScoreA = 50;
        eval.deepScoreA = 50;
    }

    // 5) searchTopMovesForBook ignores timedSoftStop completely
    {
        eval.reset();
        BotTuningProfile profBook = pacedProf;
        profBook.timedSoftStop = true;
        OctiBotEngine engBook;
        engBook.setTuningProfile(profBook);
        engBook.setLeafEvaluator(&eval);
        BotSearchStats stBook;
        const auto topBook = engBook.searchTopMovesForBook(board, 5, 450, 2, &stBook);
        CHECK_FALSE(topBook.empty());
        CHECK_TRUE(eval.depth5Leaves.load() > 0);
    }

    // 6) Sub-50ms noise guard (lastIterElapsedMs < 50) does NOT cut short at depth 4
    {
        eval.reset();
        eval.depth4SleepMs = 5;
        BotTuningProfile profSub50 = pacedProf;
        profSub50.timedSoftStop = true;
        OctiBotEngine engSub50;
        engSub50.setTuningProfile(profSub50);
        engSub50.setLeafEvaluator(&eval);
        BotSearchStats stSub50;
        (void)engSub50.chooseMove(board, &stSub50);
        CHECK_TRUE(eval.depth5Leaves.load() > 0);
    }

    // 7) Stable-PV easy-move exit (completedDepth >= 7 && stableBestDepths >= 4 && elapsedMs >= 40%)
    {
        eval.reset();
        eval.sleepTargetPly = 3;
        eval.depth4SleepMs = 550;
        BotTuningProfile profEasy = pacedProf;
        profEasy.timeBudgetMs = 1300;
        profEasy.maxSearchDepth = 8;
        profEasy.timedSoftStop = true;
        OctiBotEngine engEasy;
        engEasy.setTuningProfile(profEasy);
        engEasy.setLeafEvaluator(&eval);
        BotSearchStats stEasy;
        (void)engEasy.chooseMove(board, &stEasy);
        CHECK_EQUAL(7, stEasy.depthReached);
        CHECK_TRUE(stEasy.stoppedBySoftStop);
        CHECK_TRUE(stEasy.elapsedMs < 1100);
    }
}

TEST(OctiBotPolicyAndOverrideClockTest, TurnClockAdvisorDecisionsGuardsAndExtensionCaps) {
    auto makeStep = [](int depth,
                       const char *mv,
                       int score,
                       std::int64_t iterMs,
                       std::int64_t totalMs,
                       std::int64_t curBudgetMs = 4000,
                       bool pvChanged = false,
                       bool isMate = false,
                       bool isLosingMate = false) {
        SearchIterationProgress p;
        p.depth = depth;
        p.nodes = static_cast<std::uint64_t>(depth) * 1000ULL;
        p.bestMove = mv;
        p.bestScore = score;
        p.iterElapsedMs = iterMs;
        p.elapsedMs = totalMs;
        p.currentBudgetMs = curBudgetMs;
        p.pvChanged = pvChanged;
        p.isMateScore = isMate;
        p.isLosingMate = isLosingMate;
        return p;
    };

    // 1. Untimed games & allowSoftStop=false & baseBudgetMs<=0 never soft-stop or extend
    {
        TurnClockAdvisorConfig untimedCfg;
        untimedCfg.game.mode = "2P";
        untimedCfg.game.bases = 3;
        untimedCfg.game.timeControlEnabled = false;
        untimedCfg.remainingClockMs = 600000;
        untimedCfg.currentPly = 4;
        untimedCfg.baseBudgetMs = 2000;
        untimedCfg.hardClockCeilingMs = 10000;
        untimedCfg.maxExtraBudgetMs = 4000;
        untimedCfg.allowSoftStop = true;
        untimedCfg.allowInPlaceExtension = true;

        OctiBotTurnClockAdvisor adv(untimedCfg);
        for (int d = 1; d <= 8; ++d) {
            auto act = adv.evaluateIteration(
                makeStep(d, "33+a", 100, 300, d * 300, 2000, d == 6));
            CHECK_EQUAL(static_cast<int>(SearchClockDecision::CONTINUE),
                        static_cast<int>(act.decision));
        }

        TurnClockAdvisorConfig zeroBudgetCfg = untimedCfg;
        zeroBudgetCfg.game.timeControlEnabled = true;
        zeroBudgetCfg.baseBudgetMs = 0;
        zeroBudgetCfg.allowInPlaceExtension = false;
        OctiBotTurnClockAdvisor advZero(zeroBudgetCfg);
        for (int d = 1; d <= 7; ++d) {
            auto act = advZero.evaluateIteration(makeStep(d, "33+a", 100, 100, d * 100, 0));
            CHECK_EQUAL(static_cast<int>(SearchClockDecision::CONTINUE),
                        static_cast<int>(act.decision));
        }
    }

    // 2. Opening fast-exit ("opening_stable") vs tactical score-jump block (> openingStableMaxDeltaCp)
    {
        TurnClockAdvisorConfig openCfg;
        openCfg.game.mode = "2P";
        openCfg.game.bases = 3;
        openCfg.game.timeControlEnabled = true;
        openCfg.remainingClockMs = 900000;
        openCfg.currentPly = 6; // < 20 opening taper on 2P_3B
        openCfg.baseBudgetMs = 4000;
        openCfg.hardClockCeilingMs = 30000;
        openCfg.openingStableMaxDeltaCp = 400;
        openCfg.dropGuardCp = 150;

        OctiBotTurnClockAdvisor advStable(openCfg);
        CHECK_EQUAL(static_cast<int>(SearchClockDecision::CONTINUE),
                    static_cast<int>(advStable.evaluateIteration(makeStep(4, "33+a", 100, 100, 250)).decision));
        CHECK_EQUAL(static_cast<int>(SearchClockDecision::CONTINUE),
                    static_cast<int>(advStable.evaluateIteration(makeStep(5, "33+a", 120, 200, 450)).decision));
        auto act6 = advStable.evaluateIteration(makeStep(6, "33+a", 150, 300, 1300));
        CHECK_EQUAL(static_cast<int>(SearchClockDecision::STOP_NOW),
                    static_cast<int>(act6.decision));
        STRCMP_EQUAL("opening_stable", act6.reason);

        // Score jump +600 (> 400) blocks opening_stable fast exit at 32.5% elapsed!
        OctiBotTurnClockAdvisor advJump(openCfg);
        (void)advJump.evaluateIteration(makeStep(4, "33+a", 100, 100, 250));
        (void)advJump.evaluateIteration(makeStep(5, "33+a", 120, 200, 450));
        auto actJump = advJump.evaluateIteration(makeStep(6, "33+a", 720, 300, 1300));
        CHECK_EQUAL(static_cast<int>(SearchClockDecision::CONTINUE),
                    static_cast<int>(actJump.decision));
    }

    // 3. EBF next-iteration guard ("ebf_next_iter_unlikely"), sub-50ms noise guard, and observedEbf clamping
    {
        TurnClockAdvisorConfig ebfCfg;
        ebfCfg.game.mode = "2P";
        ebfCfg.game.bases = 3;
        ebfCfg.game.timeControlEnabled = true;
        ebfCfg.remainingClockMs = 600000;
        ebfCfg.currentPly = 24; // midgame
        ebfCfg.baseBudgetMs = 1200;
        ebfCfg.hardClockCeilingMs = 20000;

        // Sub-50ms iterations do not update EBF from 3.0 or trigger soft-stop
        OctiBotTurnClockAdvisor advSub50(ebfCfg);
        auto sub4 = advSub50.evaluateIteration(makeStep(4, "33+a", 80, 30, 60, 1200));
        CHECK_EQUAL(static_cast<int>(SearchClockDecision::CONTINUE),
                    static_cast<int>(sub4.decision));
        DOUBLES_EQUAL(3.0, advSub50.observedEbf(), 1e-6);

        // High branching (60ms -> 300ms => observedEbf = 5.0; predicted d+1 = 1500ms, 65% = 975ms > rem 820ms)
        OctiBotTurnClockAdvisor advHighEbf(ebfCfg);
        (void)advHighEbf.evaluateIteration(makeStep(3, "33+a", 80, 60, 80, 1200));
        auto actHigh = advHighEbf.evaluateIteration(makeStep(4, "33+a", 90, 300, 380, 1200));
        DOUBLES_EQUAL(5.0, advHighEbf.observedEbf(), 1e-6);
        CHECK_EQUAL(static_cast<int>(SearchClockDecision::STOP_NOW),
                    static_cast<int>(actHigh.decision));
        STRCMP_EQUAL("ebf_next_iter_unlikely", actHigh.reason);

        // Low branching (100ms -> 120ms => clamped to 2.0; predicted = 240ms, 65% = 156ms <= rem 950ms; elapsed 250 < 720)
        OctiBotTurnClockAdvisor advLowEbf(ebfCfg);
        (void)advLowEbf.evaluateIteration(makeStep(3, "33+a", 80, 100, 130, 1200));
        auto actLow = advLowEbf.evaluateIteration(makeStep(4, "33+a", 90, 120, 250, 1200));
        DOUBLES_EQUAL(2.0, advLowEbf.observedEbf(), 1e-6);
        CHECK_EQUAL(static_cast<int>(SearchClockDecision::CONTINUE),
                    static_cast<int>(actLow.decision));
    }

    // 4. Stable-PV easy-move exit ("stable_pv") in [45%, 60%) window & losing-mate / score-drop guards
    {
        TurnClockAdvisorConfig pvCfg;
        pvCfg.game.mode = "2P";
        pvCfg.game.bases = 3;
        pvCfg.game.timeControlEnabled = true;
        pvCfg.remainingClockMs = 600000;
        pvCfg.currentPly = 24;
        pvCfg.baseBudgetMs = 2000;
        pvCfg.hardClockCeilingMs = 20000;
        pvCfg.dropGuardCp = 150;

        OctiBotTurnClockAdvisor advPv(pvCfg);
        (void)advPv.evaluateIteration(makeStep(4, "33+a", 100, 60, 100, 2000));
        (void)advPv.evaluateIteration(makeStep(5, "33+a", 105, 120, 220, 2000));
        (void)advPv.evaluateIteration(makeStep(6, "33+a", 110, 240, 460, 2000));
        auto actPv7 = advPv.evaluateIteration(makeStep(7, "33+a", 115, 300, 950, 2000));
        CHECK_EQUAL(4, advPv.stableBestDepths());
        CHECK_EQUAL(static_cast<int>(SearchClockDecision::STOP_NOW),
                    static_cast<int>(actPv7.decision));
        STRCMP_EQUAL("stable_pv", actPv7.reason);

        // Losing-mate guard blocks soft-stop
        OctiBotTurnClockAdvisor advLosingMate(pvCfg);
        (void)advLosingMate.evaluateIteration(makeStep(4, "33+a", -999000, 60, 100, 2000, false, true, true));
        (void)advLosingMate.evaluateIteration(makeStep(5, "33+a", -999000, 120, 220, 2000, false, true, true));
        (void)advLosingMate.evaluateIteration(makeStep(6, "33+a", -999000, 240, 460, 2000, false, true, true));
        auto actMate = advLosingMate.evaluateIteration(
            makeStep(7, "33+a", -999000, 900, 1500, 2000, false, true, true));
        CHECK_EQUAL(static_cast<int>(SearchClockDecision::CONTINUE),
                    static_cast<int>(actMate.decision));

        // Score-drop guard (drop 200 > dropGuardCp 150) blocks soft-stop
        OctiBotTurnClockAdvisor advDrop(pvCfg);
        (void)advDrop.evaluateIteration(makeStep(4, "33+a", 250, 100, 200, 2000));
        auto actDrop = advDrop.evaluateIteration(makeStep(5, "33+a", 50, 800, 1500, 2000));
        CHECK_EQUAL(static_cast<int>(SearchClockDecision::CONTINUE),
                    static_cast<int>(actDrop.decision));
    }

    // 5. In-place extension ("instability_extend"), single-extension cap, soft-stop suppression after extend,
    //    opening positive-swing immunity, safety-margin block, and rejected tryGrantExtension callback
    {
        TurnClockAdvisorConfig extCfg;
        extCfg.game.mode = "2P";
        extCfg.game.bases = 3;
        extCfg.game.timeControlEnabled = true;
        extCfg.remainingClockMs = 300000;
        extCfg.currentPly = 24;
        extCfg.baseBudgetMs = 2000;
        extCfg.hardClockCeilingMs = 4500;
        extCfg.maxExtraBudgetMs = 5000; // will clamp to hardClockCeilingMs = 4500
        extCfg.swingThresholdCp = 2500;
        extCfg.allowSoftStop = true;
        extCfg.allowInPlaceExtension = true;
        extCfg.maxInPlaceExtensions = 1;

        OctiBotTurnClockAdvisor advExt(extCfg);
        (void)advExt.evaluateIteration(makeStep(4, "33+a", 200, 300, 500, 2000));
        auto actExt = advExt.evaluateIteration(makeStep(5, "53+a", 150, 600, 1650, 2000, true));
        CHECK_EQUAL(static_cast<int>(SearchClockDecision::EXTEND_BUDGET),
                    static_cast<int>(actExt.decision));
        CHECK_EQUAL(4500LL, actExt.newBudgetMs);
        STRCMP_EQUAL("instability_extend", actExt.reason);
        CHECK_EQUAL(1, advExt.extensionsUsed());
        CHECK_EQUAL(4500LL, advExt.activeBudgetMs());

        // Subsequent iterations neither extend a 2nd time nor soft-stop (extensionsUsed > 0)
        auto actAfterExt = advExt.evaluateIteration(makeStep(6, "73+a", -3000, 1200, 4100, 4500, true));
        CHECK_EQUAL(static_cast<int>(SearchClockDecision::CONTINUE),
                    static_cast<int>(actAfterExt.decision));
        auto actStableAfterExt = advExt.evaluateIteration(makeStep(7, "73+a", -3000, 200, 4300, 4500, false));
        CHECK_EQUAL(static_cast<int>(SearchClockDecision::CONTINUE),
                    static_cast<int>(actStableAfterExt.decision));

        // Opening taper: positive score swing (+3000) without PV change does NOT extend, whereas negative drop (-3000) DOES
        TurnClockAdvisorConfig openExtCfg = extCfg;
        openExtCfg.currentPly = 6;
        OctiBotTurnClockAdvisor advOpenRise(openExtCfg);
        (void)advOpenRise.evaluateIteration(makeStep(4, "33+a", 100, 300, 500, 2000));
        auto actOpenRise = advOpenRise.evaluateIteration(makeStep(5, "33+a", 3100, 600, 1650, 2000, false));
        CHECK_EQUAL(static_cast<int>(SearchClockDecision::STOP_NOW),
                    static_cast<int>(actOpenRise.decision)); // EBF stops instead of extending!

        OctiBotTurnClockAdvisor advOpenDrop(openExtCfg);
        (void)advOpenDrop.evaluateIteration(makeStep(4, "33+a", 100, 300, 500, 2000));
        auto actOpenDrop = advOpenDrop.evaluateIteration(makeStep(5, "33+a", -2900, 600, 1650, 2000, false));
        CHECK_EQUAL(static_cast<int>(SearchClockDecision::EXTEND_BUDGET),
                    static_cast<int>(actOpenDrop.decision));

        // remainingClockMs <= clockSafetyMarginMs strictly blocks EXTEND_BUDGET
        TurnClockAdvisorConfig lowClockCfg = extCfg;
        lowClockCfg.remainingClockMs = 1500; // == clockSafetyMarginMs
        OctiBotTurnClockAdvisor advLowClock(lowClockCfg);
        (void)advLowClock.evaluateIteration(makeStep(4, "33+a", 100, 300, 500, 2000));
        auto actLowClock = advLowClock.evaluateIteration(makeStep(5, "53+a", -3000, 600, 1650, 2000, true));
        CHECK_TRUE(actLowClock.decision != SearchClockDecision::EXTEND_BUDGET);

        // tryGrantExtension returning false (e.g. exhausted long-think slots or game cap) blocks EXTEND_BUDGET
        TurnClockAdvisorConfig slotFullCfg = extCfg;
        int grantCalls = 0;
        slotFullCfg.tryGrantExtension = [&grantCalls](std::int64_t, int, int &outExtra) -> bool {
            ++grantCalls;
            outExtra = 0;
            return false;
        };
        OctiBotTurnClockAdvisor advSlotFull(slotFullCfg);
        (void)advSlotFull.evaluateIteration(makeStep(4, "33+a", 100, 300, 500, 2000));
        auto actSlotFull = advSlotFull.evaluateIteration(makeStep(5, "53+a", -3000, 600, 1650, 2000, true));
        CHECK_EQUAL(1, grantCalls);
        CHECK_TRUE(actSlotFull.decision != SearchClockDecision::EXTEND_BUDGET);
    }
}

TEST(OctiBotPolicyAndOverrideClockTest, OctiBotEngineLazySmpExtendBudgetHelperSurvivalAndRunnerCallbackRaii) {
    OctiBoard board(GAME_MODE_2);
    board.getGame()->start(PLAYER_A);

    struct HelperSurvivalEvaluator : public OctiLeafEvaluator {
        std::thread::id mainThreadId;
        std::atomic<long> extendedGateStartMs{0};
        mutable std::mutex mtx;
        mutable std::set<std::thread::id> helperThreadsAfterOriginalDeadline;
        mutable std::atomic<int> postDeadlineHelperLeaves{0};

        bool requiresHeuristicScore() const noexcept override { return false; }

        int evaluateLeaf(const OctiBoard &, OctiPlayer, int) const override {
            return 0;
        }

        int evaluateLeafAtPly(const OctiBoard &b,
                              OctiPlayer perspective,
                              int,
                              int ply) const override {
            const long gateMs = extendedGateStartMs.load(std::memory_order_relaxed);
            const auto tid = std::this_thread::get_id();
            if (gateMs > 0 && tid != mainThreadId) {
                const auto nowMs = static_cast<long>(
                    std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now().time_since_epoch()).count());
                if (nowMs >= gateMs) {
                    postDeadlineHelperLeaves.fetch_add(1, std::memory_order_relaxed);
                    std::lock_guard<std::mutex> lock(mtx);
                    helperThreadsAfterOriginalDeadline.insert(tid);
                }
            }
            // Light deterministic work so depth 2 finishes fast while deeper depths span >1s
            if (ply >= 3) {
                std::this_thread::sleep_for(std::chrono::microseconds(250));
            }
            const int sc = (b.getBoardWidth() * 10) + ply;
            return (perspective == PLAYER_A) ? sc : -sc;
        }
    };

    // Test BOTH !lazySmpDiversifyHelpers and lazySmpDiversifyHelpers helper loops
    for (bool diversify : {false, true}) {
        HelperSurvivalEvaluator eval;
        eval.mainThreadId = std::this_thread::get_id();

        BotTuningProfile prof;
        prof.timeBudgetMs = 500; // >= 500ms spawns Lazy SMP helpers; unextended deadline at +500ms
        prof.maxSearchDepth = 12;
        prof.maxQuiesceDepth = 0;
        prof.rootBranchCap = 10;
        prof.treeBranchCap = 10;
        prof.compositeMoveMaxPly = -1;
        prof.useOpeningBook = false;
        prof.rootScoreJitter = 0;
        prof.lazySmpThreads = 4;
        prof.lazySmpDiversifyHelpers = diversify;

        OctiBotEngine eng;
        eng.setTuningProfile(prof);
        eng.setLeafEvaluator(&eval);

        const long callStartMs = static_cast<long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now().time_since_epoch()).count());
        // Gate starts at +620ms (120ms AFTER the original 500ms deadline would have killed helpers!)
        eval.extendedGateStartMs.store(callStartMs + 620, std::memory_order_relaxed);

        std::vector<int> seenDepths;
        BotSearchStats stats;
        const std::string chosen = eng.chooseMove(
            board,
            &stats,
            [&](const SearchIterationProgress &p) -> SearchClockAction {
                seenDepths.push_back(p.depth);
                if (p.depth == 2) {
                    return SearchClockAction{
                        SearchClockDecision::EXTEND_BUDGET,
                        1050,
                        "instability_extend"
                    };
                }
                return SearchClockAction{SearchClockDecision::CONTINUE, 0, ""};
            });

        CHECK_FALSE(chosen.empty());
        CHECK_EQUAL(1, stats.clockExtensionCount);
        CHECK_EQUAL(1050, static_cast<int>(stats.extendedBudgetMs));
        CHECK_FALSE(stats.stoppedBySoftStop);
        CHECK_TRUE(stats.elapsedMs >= 950);
        CHECK_TRUE(seenDepths.size() >= 2u);
        CHECK_EQUAL(1, seenDepths[0]);
        CHECK_EQUAL(2, seenDepths[1]);

        const unsigned int hw = std::thread::hardware_concurrency();
        if (hw >= 2u) {
            std::lock_guard<std::mutex> lock(eval.mtx);
            CHECK_TRUE_TEXT(
                !eval.helperThreadsAfterOriginalDeadline.empty(),
                diversify
                    ? "Diversified Lazy SMP helpers died at unextended deadline"
                    : "Standard Lazy SMP helpers died at unextended deadline");
            CHECK_TRUE(eval.postDeadlineHelperLeaves.load() > 0);
        }
    }

    // STOP_NOW via callback sets stats.stoppedBySoftStop and halts immediately at depth 2
    {
        BotTuningProfile prof;
        prof.timeBudgetMs = 2000;
        prof.maxSearchDepth = 6;
        prof.useOpeningBook = false;
        prof.rootScoreJitter = 0;
        prof.lazySmpThreads = 1;

        OctiBotEngine eng;
        eng.setTuningProfile(prof);
        BotSearchStats stStop;
        int cbCount = 0;
        const std::string mvStop = eng.chooseMove(
            board,
            &stStop,
            [&](const SearchIterationProgress &p) -> SearchClockAction {
                ++cbCount;
                if (p.depth == 2) {
                    return SearchClockAction{SearchClockDecision::STOP_NOW, 0, "test_stop"};
                }
                return SearchClockAction{SearchClockDecision::CONTINUE, 0, ""};
            });
        CHECK_FALSE(mvStop.empty());
        CHECK_EQUAL(2, cbCount);
        CHECK_EQUAL(2, stStop.depthReached);
        CHECK_TRUE(stStop.stoppedBySoftStop);
        CHECK_EQUAL(0, stStop.clockExtensionCount);
    }

    // Runner polymorphic setTurnSearchProgressCallback live atomic updates + RAII nullptr cleanup
    {
        struct CustomCallbackProbeAgent : public OctiBotAgent {
            OctiBotRunner *runnerRef = nullptr;
            SearchIterationCallback activeTurnCb;
            std::atomic<int> nonNullInstalls{0};
            std::atomic<int> nullClears{0};
            std::atomic<bool> liveAtomicsMatchedMidTurn{false};

            void setTurnSearchProgressCallback(SearchIterationCallback cb) override {
                if (cb) {
                    nonNullInstalls.fetch_add(1);
                } else {
                    nullClears.fetch_add(1);
                }
                activeTurnCb = std::move(cb);
            }

            std::string computeMove(const OctiBoard &b,
                                    const GameViewData &,
                                    int,
                                    std::int64_t,
                                    BotMoveTelemetry *outTelemetry) override {
                if (activeTurnCb && runnerRef) {
                    SearchIterationProgress p;
                    p.depth = 5;
                    p.nodes = 12345ULL;
                    p.bestScore = 420;
                    p.bestMove = "33+a";
                    const SearchClockAction act = activeTurnCb(p);
                    if (act.decision == SearchClockDecision::CONTINUE &&
                        runnerRef->isSearching() &&
                        runnerRef->liveDepth() == 5 &&
                        runnerRef->liveNodes() == 12345ULL &&
                        runnerRef->liveScore() == 420) {
                        liveAtomicsMatchedMidTurn.store(true);
                    }
                }
                const auto legal = b.getGame()->generateLegalMoves();
                if (outTelemetry) {
                    outTelemetry->depthReached = 5;
                    outTelemetry->nodesVisited = 12345;
                    outTelemetry->evalScore = 420;
                    outTelemetry->elapsedMs = 12;
                    outTelemetry->present = true;
                    outTelemetry->stoppedBySoftStop = true;
                }
                return legal.empty() ? "" : legal.front().asString();
            }
        };

        auto owner = loginTestHuman(*env, "sub-cb-raii-owner", "cb_raii_owner");
        auto rob = env->store.createRobot(owner.profile.playerId, "cb_probe_bot", "Callback Probe Bot");
        CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rob.status));

        OctiBotConfigStore cfg;
        cfg.set("server_host", "127.0.0.1");
        cfg.set("server_port", std::to_string(env->port));
        cfg.set("robot_name", "cb_probe_bot");
        cfg.set("bot_token", rob.rawToken);
        cfg.set("table_behavior", "idle");
        cfg.set("verbosity", "3");
        cfg.set("announce_move_search_chat", "false");
        cfg.set("post_game_linger_sec", "0");

        auto probePtr = std::make_unique<CustomCallbackProbeAgent>();
        CustomCallbackProbeAgent *probe = probePtr.get();
        OctiBotRunner runner(std::move(probePtr), cfg);
        probe->runnerRef = &runner;

        std::string err;
        CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());

        OctiNetworkClient humanClient;
        humanClient.setEndpoint("127.0.0.1", env->port);
        humanClient.setSessionToken(owner.sessionToken);
        CreateTableRequest req;
        req.mode = "2P";
        req.bases = 3;
        req.allowRobots = true;
        req.timeControlEnabled = true;
        req.initialMs = 300000;
        req.incrementMs = 5000;
        req.seat = 2; // Human is seat 2, robot joins seat 1 and moves first
        auto created = humanClient.createTable(req);
        CHECK_TRUE(created.ok);

        int joinedSeat = 0;
        CHECK_TRUE_TEXT(runner.joinRoomById(created.data.roomId, 1, joinedSeat, err), err.c_str());
        CHECK_EQUAL(1, joinedSeat);

        runner.start();
        bool movePlayed = false;
        for (int i = 0; i < 120; ++i) {
            auto gv = humanClient.fetchGameView(created.data.roomId);
            if (gv.ok && gv.data.plyCount >= 1) {
                movePlayed = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        CHECK_TRUE(movePlayed);
        CHECK_TRUE(probe->liveAtomicsMatchedMidTurn.load());
        CHECK_TRUE(probe->nonNullInstalls.load() >= 1);
        CHECK_EQUAL(probe->nonNullInstalls.load(), probe->nullClears.load());
        CHECK_FALSE(static_cast<bool>(probe->activeTurnCb));
        CHECK_TRUE(runner.lastTelemetry().stoppedBySoftStop);
        CHECK_FALSE(runner.isSearching());

        runner.stop();
        humanClient.resignGame(created.data.roomId);
        humanClient.leaveTable(created.data.roomId);
    }
}

TEST(OctiBotPolicyAndOverrideClockTest, PolicyOnlyHotReloadIsolationAndMixedKeyReconfigure) {
    CHECK_TRUE(OctiBotRunner::isPolicyOnlyConfigKey("host_time_control_enabled"));
    CHECK_TRUE(OctiBotRunner::isPolicyOnlyConfigKey("host_initial_ms"));
    CHECK_TRUE(OctiBotRunner::isPolicyOnlyConfigKey("host_increment_ms"));
    CHECK_TRUE(OctiBotRunner::isPolicyOnlyConfigKey("accept_modes"));
    CHECK_TRUE(OctiBotRunner::isPolicyOnlyConfigKey("opponent_filter"));
    CHECK_TRUE(OctiBotRunner::isPolicyOnlyConfigKey("table_behavior"));
    CHECK_TRUE(OctiBotRunner::isPolicyOnlyConfigKey("greeting_lobby"));
    CHECK_TRUE(OctiBotRunner::isPolicyOnlyConfigKey("chat_goodbye"));
    CHECK_TRUE(OctiBotRunner::isPolicyOnlyConfigKey("tournament_suppress_casual_chat"));

    // Timing & engine keys must NOT be policy-only
    CHECK_FALSE(OctiBotRunner::isPolicyOnlyConfigKey("time_budget_ms"));
    CHECK_FALSE(OctiBotRunner::isPolicyOnlyConfigKey("timed_auto_pace"));
    CHECK_FALSE(OctiBotRunner::isPolicyOnlyConfigKey("timed_variant_aware"));
    CHECK_FALSE(OctiBotRunner::isPolicyOnlyConfigKey("timed_soft_stop"));
    CHECK_FALSE(OctiBotRunner::isPolicyOnlyConfigKey("timed_opening_taper_max_ply"));
    CHECK_FALSE(OctiBotRunner::isPolicyOnlyConfigKey("timed_no_inc_horizon_scale_pct"));
    CHECK_FALSE(OctiBotRunner::isPolicyOnlyConfigKey("tournament_timed_time_budget_max_ms"));
    CHECK_FALSE(OctiBotRunner::isPolicyOnlyConfigKey("clock_safety_margin_ms"));
    CHECK_FALSE(OctiBotRunner::isPolicyOnlyConfigKey("max_search_depth"));
    CHECK_FALSE(OctiBotRunner::isPolicyOnlyConfigKey("hw_backend"));

    std::map<std::string, std::string> emptyUpdates;
    CHECK_FALSE(OctiBotRunner::configKeysRequireAgentReconfigure(emptyUpdates));

    OctiBotConfigStore cfg;
    cfg.set("robot_name", "reload_bot");
    auto agentPtr = std::make_unique<CountingConfigAgent>(cfg);
    CountingConfigAgent *agent = agentPtr.get();
    OctiBotRunner runner(std::move(agentPtr), cfg);

    const int baselineCalls = agent->configureCalls.load();
    CHECK_TRUE(baselineCalls >= 1);

    // Policy-only updates must NOT invoke _agent->onConfigure(), while updating _policy!
    std::string err;
    std::map<std::string, std::string> policyUpdates = {
        {"host_time_control_enabled", "true"},
        {"host_initial_ms", "900000"},
        {"host_increment_ms", "0"},
        {"opponent_filter", "humans_only"},
        {"table_behavior", "host_only"}
    };
    CHECK_TRUE_TEXT(runner.applyConfigUpdates(policyUpdates, false, err), err.c_str());
    CHECK_EQUAL(baselineCalls, agent->configureCalls.load());
    auto hostReq = runner.policyEngine().buildHostTableRequest();
    CHECK_TRUE(hostReq.timeControlEnabled);
    CHECK_EQUAL(900000LL, hostReq.initialMs);
    CHECK_EQUAL(0LL, hostReq.incrementMs);
    CHECK_EQUAL("humans_only", runner.policyEngine().opponentFilter());

    // Timed-clock updates MUST invoke _agent->onConfigure()
    std::map<std::string, std::string> timedUpdates = {
        {"timed_opening_taper_max_ply", "10"},
        {"timed_no_inc_horizon_scale_pct", "150"},
        {"timed_soft_stop", "false"},
        {"timed_time_budget_max_ms", "20000"},
        {"tournament_timed_time_budget_max_ms", "35000"}
    };
    CHECK_TRUE_TEXT(runner.applyConfigUpdates(timedUpdates, false, err), err.c_str());
    CHECK_EQUAL(baselineCalls + 1, agent->configureCalls.load());
    CHECK_EQUAL(10, agent->timedClockPolicy().timedOpeningTaperMaxPly);
    CHECK_EQUAL(150, agent->timedClockPolicy().timedNoIncHorizonScalePct);
    CHECK_FALSE(agent->timedClockPolicy().timedSoftStop);
    CHECK_EQUAL("35000", runner.buildEffectiveConfigMap().at("tournament_timed_time_budget_max_ms"));

    std::string clockReply;
    CHECK_TRUE(runner.tryHandleReadOnlyChatCommand(false, "", "alice", false, "@reload_bot clock", clockReply));
    CHECK_TRUE_TEXT(clockReply.find(" | tourney_max=35000ms") != std::string::npos, clockReply.c_str());

    // Negative tournament_timed_time_budget_max_ms normalizes to 0 and omits tourney_max from clock reply
    CHECK_TRUE_TEXT(
        runner.applyConfigUpdates({{"tournament_timed_time_budget_max_ms", "-500"}}, false, err),
        err.c_str());
    CHECK_EQUAL(baselineCalls + 2, agent->configureCalls.load());
    CHECK_EQUAL(0, agent->timedClockPolicy().tournamentTimedTimeBudgetMaxMs);
    CHECK_EQUAL(0, runner.policyEngine().timedClockPolicy().tournamentTimedTimeBudgetMaxMs);
    CHECK_EQUAL("0", runner.buildEffectiveConfigMap().at("tournament_timed_time_budget_max_ms"));
    CHECK_TRUE(runner.tryHandleReadOnlyChatCommand(false, "", "alice", false, "@reload_bot clock", clockReply));
    CHECK_TRUE_TEXT(clockReply.find("tourney_max=") == std::string::npos, clockReply.c_str());

    // Mixed policy + engine batch MUST invoke _agent->onConfigure()
    std::map<std::string, std::string> mixedUpdates = {
        {"host_bases", "1"},
        {"time_budget_ms", "2500"}
    };
    CHECK_TRUE_TEXT(runner.applyConfigUpdates(mixedUpdates, false, err), err.c_str());
    CHECK_EQUAL(baselineCalls + 3, agent->configureCalls.load());
}

TEST(OctiBotPolicyAndOverrideClockTest, TimedMaxEffortModeRuntimeValidationCanonicalStorageAndClockSummary) {
    OctiBotConfigStore store;
    std::string err;
    CHECK_TRUE(store.parseString(
        "server_host = 127.0.0.1\n"
        "[mode_bot]\n"
        "robot_name = mode_bot\n"
        "time_budget_ms = 20000\n"
        "timed_time_budget_max_ms = 20000\n"
        "tournament_timed_time_budget_max_ms = 35000\n"
        "max_search_depth = 1\n"
        "use_opening_book = false\n",
        err));
    OctiBotConfigStore resolved = store.resolveProfile("mode_bot");
    auto agentUPtr = std::make_unique<CountingConfigAgent>(resolved);
    CountingConfigAgent *agent = agentUPtr.get();
    OctiBotRunner runner(std::move(agentUPtr), resolved);

    auto effVal = [&runner](const std::string &k) -> std::string {
        const auto eff = runner.buildEffectiveConfigMap();
        auto it = eff.find(k);
        return (it != eff.end()) ? it->second : std::string("<missing>");
    };

    // 1. Default mode is exported as canonical "auto"
    CHECK_EQUAL("auto", effVal("timed_max_effort_mode"));
    CHECK_EQUAL("35000", effVal("tournament_timed_time_budget_max_ms"));
    std::string clockReply;
    CHECK_TRUE(runner.tryHandleReadOnlyChatCommand(false, "", "alice", false, "@mode_bot clock", clockReply));
    CHECK_TRUE_TEXT(clockReply.find(" | soft_stop=on | max_effort=auto | budget=") != std::string::npos,
                    clockReply.c_str());
    CHECK_TRUE_TEXT(clockReply.find(" | tourney_max=35000ms") != std::string::npos, clockReply.c_str());

    // 2. Case-insensitive equivalent of the effective value does not bloat [mode_bot] and is stored canonically
    CHECK_TRUE_TEXT(runner.applyConfigUpdates({{"timed_max_effort_mode", "AUTO"}}, false, err), err.c_str());
    CHECK_FALSE(runner.config().hasProfileKey("mode_bot", "timed_max_effort_mode"));
    CHECK_EQUAL("auto", runner.config().getString("timed_max_effort_mode", "<missing>"));
    CHECK_EQUAL("auto", effVal("timed_max_effort_mode"));

    // 3. Fault: invalid modes are rejected atomically (no partial mutation, no agent reconfigure)
    const int callsBeforeInvalid = agent->configureCalls.load();
    err.clear();
    CHECK_FALSE(runner.applyConfigUpdates(
        {{"timed_soft_stop", "false"}, {"timed_max_effort_mode", "bogus"}}, false, err));
    CHECK_EQUAL("Invalid timed_max_effort_mode 'bogus'; must be one of auto, always, never.", err);
    CHECK_EQUAL(callsBeforeInvalid, agent->configureCalls.load());
    CHECK_EQUAL("true", effVal("timed_soft_stop"));
    CHECK_EQUAL("auto", effVal("timed_max_effort_mode"));
    CHECK_EQUAL("auto", runner.config().getString("timed_max_effort_mode", "<missing>"));
    CHECK_TRUE(agent->timedClockPolicy().timedSoftStop);
    err.clear();
    CHECK_FALSE(runner.applyConfigUpdates({{"timed_max_effort_mode", ""}}, false, err));
    CHECK_EQUAL("Invalid timed_max_effort_mode ''; must be one of auto, always, never.", err);
    CHECK_EQUAL(callsBeforeInvalid, agent->configureCalls.load());
    CHECK_EQUAL("auto", effVal("timed_max_effort_mode"));

    // 4. " Always " is accepted, canonicalized to "always", recorded on [mode_bot], and reaches the agent
    CHECK_TRUE_TEXT(runner.applyConfigUpdates({{"timed_max_effort_mode", " Always "}}, false, err), err.c_str());
    CHECK_EQUAL(callsBeforeInvalid + 1, agent->configureCalls.load());
    CHECK_TRUE(runner.config().hasProfileKey("mode_bot", "timed_max_effort_mode"));
    CHECK_EQUAL("always", runner.config().getString("timed_max_effort_mode", "<missing>"));
    CHECK_EQUAL("always", effVal("timed_max_effort_mode"));
    CHECK_TRUE(runner.tryHandleReadOnlyChatCommand(false, "", "alice", false, "@mode_bot clock", clockReply));
    CHECK_TRUE_TEXT(clockReply.find(" | max_effort=always") != std::string::npos, clockReply.c_str());

    OctiBoard board(GAME_MODE_2);
    board.getGame()->start(PLAYER_A);
    GameSeatInfo humanSeat;
    humanSeat.seat = 1;
    humanSeat.handle = "alice";
    humanSeat.playerUuid = "p-alice";
    GameSeatInfo botSeat;
    botSeat.seat = 2;
    botSeat.handle = "mode_bot";
    botSeat.playerUuid = "p-mode";
    botSeat.isRobot = true;
    GameSeatInfo otherBotSeat;
    otherBotSeat.seat = 1;
    otherBotSeat.handle = "bot_beta";
    otherBotSeat.playerUuid = "p-beta";
    otherBotSeat.robotUuid = "r-beta";
    GameViewData humanGame;
    humanGame.mode = "2P";
    humanGame.bases = 3;
    humanGame.timeControlEnabled = true;
    humanGame.initialMs = 1200000;
    humanGame.incrementMs = 20000;
    humanGame.plyCount = 20;
    humanGame.seats = {humanSeat, botSeat};
    GameViewData botGame = humanGame;
    botGame.seats = {otherBotSeat, botSeat};
    BotMoveTelemetry tel;

    // always: casual human opponent receives the max-effort cap with soft-stop suppressed
    CHECK_FALSE(agent->computeMove(board, humanGame, 2, 1200000, &tel).empty());
    CHECK_EQUAL(35000, agent->engine().tuningProfile().timeBudgetMs);
    CHECK_FALSE(agent->engine().tuningProfile().timedSoftStop);

    // never: bot-to-bot stays casual with soft-stop on
    CHECK_TRUE_TEXT(runner.applyConfigUpdates({{"timed_max_effort_mode", "never"}}, false, err), err.c_str());
    CHECK_EQUAL("never", effVal("timed_max_effort_mode"));
    CHECK_TRUE(runner.tryHandleReadOnlyChatCommand(false, "", "alice", false, "@mode_bot clock", clockReply));
    CHECK_TRUE_TEXT(clockReply.find(" | max_effort=never") != std::string::npos, clockReply.c_str());
    CHECK_FALSE(agent->computeMove(board, botGame, 2, 1200000, &tel).empty());
    CHECK_EQUAL(20000, agent->engine().tuningProfile().timeBudgetMs);
    CHECK_TRUE(agent->engine().tuningProfile().timedSoftStop);

    // auto: bot-to-bot (robotUuid-only opponent) unlocks the max-effort cap
    CHECK_TRUE_TEXT(runner.applyConfigUpdates({{"timed_max_effort_mode", "auto"}}, false, err), err.c_str());
    CHECK_FALSE(agent->computeMove(board, botGame, 2, 1200000, &tel).empty());
    CHECK_EQUAL(35000, agent->engine().tuningProfile().timeBudgetMs);
    CHECK_FALSE(agent->engine().tuningProfile().timedSoftStop);
    CHECK_FALSE(agent->computeMove(board, humanGame, 2, 1200000, &tel).empty());
    CHECK_EQUAL(20000, agent->engine().tuningProfile().timeBudgetMs);
    CHECK_TRUE(agent->engine().tuningProfile().timedSoftStop);

    // 5. -1 uncapped sentinel round-trips and is summarized as tourney_max=uncapped
    CHECK_TRUE_TEXT(
        runner.applyConfigUpdates({{"tournament_timed_time_budget_max_ms", "-1"}}, false, err), err.c_str());
    CHECK_EQUAL("-1", effVal("tournament_timed_time_budget_max_ms"));
    CHECK_EQUAL(-1, agent->timedClockPolicy().tournamentTimedTimeBudgetMaxMs);
    CHECK_EQUAL(-1, runner.policyEngine().timedClockPolicy().tournamentTimedTimeBudgetMaxMs);
    CHECK_TRUE(runner.tryHandleReadOnlyChatCommand(false, "", "alice", false, "@mode_bot clock", clockReply));
    CHECK_TRUE_TEXT(clockReply.find(" | tourney_max=uncapped") != std::string::npos, clockReply.c_str());
    CHECK_TRUE_TEXT(clockReply.find("tourney_max=-1") == std::string::npos, clockReply.c_str());

    // 6. Fault: -2 and INT_MIN normalize to 0 and omit tourney_max from the clock summary
    const char *faultValues[] = {"-2", "-2147483648"};
    for (const char *raw : faultValues) {
        CHECK_TRUE_TEXT(
            runner.applyConfigUpdates({{"tournament_timed_time_budget_max_ms", raw}}, false, err), err.c_str());
        CHECK_EQUAL_TEXT("0", effVal("tournament_timed_time_budget_max_ms"), raw);
        CHECK_EQUAL_TEXT(0, agent->timedClockPolicy().tournamentTimedTimeBudgetMaxMs, raw);
        CHECK_TRUE(runner.tryHandleReadOnlyChatCommand(false, "", "alice", false, "@mode_bot clock", clockReply));
        CHECK_TRUE_TEXT(clockReply.find("tourney_max=") == std::string::npos, clockReply.c_str());
    }
}

TEST(OctiBotPolicyAndOverrideClockTest, TimedMaxEffortModeRunnerAgentAndPolicyEngineFieldsStayInSync) {
    CHECK_FALSE(OctiBotRunner::isPolicyOnlyConfigKey("timed_max_effort_mode"));
    CHECK_TRUE(OctiBotRunner::configKeysRequireAgentReconfigure({{"timed_max_effort_mode", "auto"}}));

    OctiBotConfigStore cfg;
    cfg.set("robot_name", "sync_bot");
    auto agentPtr = std::make_unique<CountingConfigAgent>(cfg);
    CountingConfigAgent *agent = agentPtr.get();
    OctiBotRunner runner(std::move(agentPtr), cfg);
    std::string err;

    STRCMP_EQUAL("auto", timedMaxEffortModeToString(agent->timedClockPolicy().timedMaxEffortMode));
    STRCMP_EQUAL("auto", timedMaxEffortModeToString(runner.policyEngine().timedClockPolicy().timedMaxEffortMode));

    CHECK_TRUE_TEXT(runner.applyConfigUpdates({{"timed_max_effort_mode", "NEVER"}}, false, err), err.c_str());
    STRCMP_EQUAL("never", timedMaxEffortModeToString(agent->timedClockPolicy().timedMaxEffortMode));
    STRCMP_EQUAL("never", timedMaxEffortModeToString(runner.policyEngine().timedClockPolicy().timedMaxEffortMode));
    CHECK_EQUAL("never", runner.config().getString("timed_max_effort_mode", "<missing>"));

    const int callsBeforeInvalid = agent->configureCalls.load();
    CHECK_FALSE(runner.applyConfigUpdates({{"timed_max_effort_mode", "max"}}, false, err));
    CHECK_EQUAL("Invalid timed_max_effort_mode 'max'; must be one of auto, always, never.", err);
    CHECK_EQUAL(callsBeforeInvalid, agent->configureCalls.load());
    STRCMP_EQUAL("never", timedMaxEffortModeToString(agent->timedClockPolicy().timedMaxEffortMode));
    STRCMP_EQUAL("never", timedMaxEffortModeToString(runner.policyEngine().timedClockPolicy().timedMaxEffortMode));
    CHECK_EQUAL("never", runner.config().getString("timed_max_effort_mode", "<missing>"));

    CHECK_TRUE_TEXT(runner.applyConfigUpdates({{"timed_max_effort_mode", "always"}}, false, err), err.c_str());
    CHECK_EQUAL(callsBeforeInvalid + 1, agent->configureCalls.load());
    STRCMP_EQUAL("always", timedMaxEffortModeToString(agent->timedClockPolicy().timedMaxEffortMode));
    STRCMP_EQUAL("always", timedMaxEffortModeToString(runner.policyEngine().timedClockPolicy().timedMaxEffortMode));
}

TEST(OctiBotPolicyAndOverrideClockTest, MatchOverrideTimedValidationImmediateQueuedAndExpiryLoopback) {
    auto owner = loginTestHuman(*env, "sub-ov-clock-owner", "ov_clock_owner");
    auto r1 = env->store.createRobot(owner.profile.playerId, "ov_timed_bot1", "Override Timed Bot 1");
    auto r2 = env->store.createRobot(owner.profile.playerId, "ov_timed_bot2", "Override Timed Bot 2");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(r1.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(r2.status));

    OctiNetworkClient obsClient;
    obsClient.setEndpoint("127.0.0.1", env->port);
    obsClient.setSessionToken(owner.sessionToken);

    OctiBotConfigStore cfg1;
    cfg1.set("server_host", "127.0.0.1");
    cfg1.set("server_port", std::to_string(env->port));
    cfg1.set("robot_name", "ov_timed_bot1");
    cfg1.set("bot_token", r1.rawToken);
    cfg1.set("table_behavior", "idle");
    cfg1.set("host_time_control_enabled", "false");
    cfg1.set("host_initial_ms", "0");
    cfg1.set("host_increment_ms", "0");
    cfg1.set("verbosity", "0");
    cfg1.set("max_search_depth", "1");
    cfg1.set("time_budget_ms", "120");
    cfg1.set("announce_move_search_chat", "false");
    cfg1.set("post_game_linger_sec", "0");

    OctiBotRunner runner1(std::make_unique<StockAlphaBetaAgent>(cfg1), cfg1);
    std::string summary, err;

    // 1. Offline fault validation BEFORE arming
    {
        BotMatchOverride negInit;
        negInit.hasHostInitialMs = true;
        negInit.hostInitialMs = -100;
        CHECK_FALSE(runner1.applyMatchOverride(negInit, summary, err));
        CHECK_TRUE(err.find("initial_ms") != std::string::npos);
        CHECK_FALSE(runner1.matchOverride().active);

        BotMatchOverride negInc;
        negInc.hasHostIncrementMs = true;
        negInc.hostIncrementMs = -1;
        CHECK_FALSE(runner1.applyMatchOverride(negInc, summary, err));
        CHECK_TRUE(err.find("increment_ms") != std::string::npos);
        CHECK_FALSE(runner1.matchOverride().active);

        BotMatchOverride zeroInitTimed;
        zeroInitTimed.hasHostTimeControl = true;
        zeroInitTimed.hostTimeControlEnabled = true;
        zeroInitTimed.hasHostInitialMs = true;
        zeroInitTimed.hostInitialMs = 0;
        CHECK_FALSE(runner1.applyMatchOverride(zeroInitTimed, summary, err));
        CHECK_TRUE(err.find("initial_ms") != std::string::npos);
        CHECK_FALSE(runner1.matchOverride().active);

        // Minimum positive boundary initial_ms = 1, increment_ms = 0 succeeds offline
        BotMatchOverride minPos;
        minPos.hasHostTimeControl = true;
        minPos.hostTimeControlEnabled = true;
        minPos.hasHostInitialMs = true;
        minPos.hostInitialMs = 1;
        minPos.hasHostIncrementMs = true;
        minPos.hostIncrementMs = 0;
        CHECK_TRUE_TEXT(runner1.applyMatchOverride(minPos, summary, err), err.c_str());
        CHECK_TRUE(runner1.matchOverride().active);
        runner1.clearMatchOverride();
    }

    CHECK_TRUE_TEXT(runner1.connectAndAuthenticate(err), err.c_str());
    runner1.start();

    // 2. Immediate timed override hosts 15m+0s room without mutating standing host_time_control_enabled=false
    {
        BotMatchOverride timedOv;
        timedOv.allowRobots = true;
        timedOv.hasHostTimeControl = true;
        timedOv.hostTimeControlEnabled = true;
        timedOv.hasHostInitialMs = true;
        timedOv.hostInitialMs = 900000;
        timedOv.hasHostIncrementMs = true;
        timedOv.hostIncrementMs = 0;
        timedOv.remainingGames = 1;
        CHECK_TRUE_TEXT(runner1.applyMatchOverride(timedOv, summary, err), err.c_str());
        const std::string roomId = runner1.currentRoomId();
        CHECK_FALSE(roomId.empty());

        auto gv = obsClient.fetchGameView(roomId);
        CHECK_TRUE(gv.ok);
        CHECK_TRUE(gv.data.timeControlEnabled);
        CHECK_EQUAL(900000LL, gv.data.initialMs);
        CHECK_EQUAL(0LL, gv.data.incrementMs);

        // Standing policy must remain untimed!
        CHECK_FALSE(runner1.policyEngine().buildHostTableRequest().timeControlEnabled);
        runner1.clearMatchOverride();
        runner1.leaveRoomById(roomId, err);
    }

    // 3. initial_ms-only override implies time_control_enabled=true
    {
        BotMatchOverride impliedTimed;
        impliedTimed.allowRobots = true;
        impliedTimed.hasHostInitialMs = true;
        impliedTimed.hostInitialMs = 180000;
        CHECK_TRUE_TEXT(runner1.applyMatchOverride(impliedTimed, summary, err), err.c_str());
        const std::string roomId = runner1.currentRoomId();
        CHECK_FALSE(roomId.empty());
        auto gv = obsClient.fetchGameView(roomId);
        CHECK_TRUE(gv.ok);
        CHECK_TRUE(gv.data.timeControlEnabled);
        CHECK_EQUAL(180000LL, gv.data.initialMs);
        runner1.clearMatchOverride();
        runner1.leaveRoomById(roomId, err);
    }

    // 4. Untimed override (time_control_enabled=false) filters out target's waiting timed table
    {
        CreateTableRequest humanTimedReq;
        humanTimedReq.mode = "2P";
        humanTimedReq.bases = 3;
        humanTimedReq.timeControlEnabled = true;
        humanTimedReq.initialMs = 600000;
        humanTimedReq.incrementMs = 0;
        humanTimedReq.allowRobots = true;
        humanTimedReq.seat = 1;
        auto humanTable = obsClient.createTable(humanTimedReq);
        CHECK_TRUE(humanTable.ok);

        BotMatchOverride wantUntimed;
        wantUntimed.targetPlayerHandle = "ov_clock_owner";
        wantUntimed.hasHostTimeControl = true;
        wantUntimed.hostTimeControlEnabled = false;
        CHECK_TRUE_TEXT(runner1.applyMatchOverride(wantUntimed, summary, err), err.c_str());
        const std::string botRoom = runner1.currentRoomId();
        CHECK_FALSE(botRoom.empty());
        CHECK_TRUE(botRoom != humanTable.data.roomId);
        auto gvBot = obsClient.fetchGameView(botRoom);
        CHECK_TRUE(gvBot.ok);
        CHECK_FALSE(gvBot.data.timeControlEnabled);

        runner1.clearMatchOverride();
        runner1.leaveRoomById(botRoom, err);
        obsClient.leaveTable(humanTable.data.roomId);
    }

    // 5. Queued timed override while IN_PROGRESS executes via loopStep() with full timed fields
    {
        OctiNetworkClient raw2;
        raw2.setEndpoint("127.0.0.1", env->port);
        raw2.setBotToken(r2.rawToken);
        CHECK_TRUE(raw2.connectRobot(false).ok);

        CreateTableRequest initUntimed;
        initUntimed.mode = "2P";
        initUntimed.bases = 3;
        initUntimed.timeControlEnabled = false;
        initUntimed.allowRobots = true;
        initUntimed.seat = 1;
        auto created = raw2.createTable(initUntimed);
        CHECK_TRUE(created.ok);
        int joinedSeat = 0;
        CHECK_TRUE_TEXT(runner1.joinRoomById(created.data.roomId, 2, joinedSeat, err), err.c_str());

        // Wait until runner1 sees IN_PROGRESS
        for (int i = 0; i < 80 && runner1.currentPhase() != "IN_PROGRESS"; ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        CHECK_EQUAL("IN_PROGRESS", runner1.currentPhase());

        // Invalid timed override MUST be rejected even while IN_PROGRESS (before queueing)
        BotMatchOverride badQueued;
        badQueued.hasHostTimeControl = true;
        badQueued.hostTimeControlEnabled = true;
        badQueued.hasHostInitialMs = true;
        badQueued.hostInitialMs = 0;
        CHECK_FALSE(runner1.applyMatchOverride(badQueued, summary, err));

        // Valid timed override queues cleanly while IN_PROGRESS
        BotMatchOverride queuedTimed;
        queuedTimed.allowRobots = true;
        queuedTimed.hasHostTimeControl = true;
        queuedTimed.hostTimeControlEnabled = true;
        queuedTimed.hasHostInitialMs = true;
        queuedTimed.hostInitialMs = 600000;
        queuedTimed.hasHostIncrementMs = true;
        queuedTimed.hostIncrementMs = 10000;
        queuedTimed.remainingGames = 1;
        CHECK_TRUE_TEXT(runner1.applyMatchOverride(queuedTimed, summary, err), err.c_str());
        CHECK_TRUE(summary.find("queued") != std::string::npos);

        // End active game via resign on raw2 so loopStep() leaves and hosts the queued timed room
        CHECK_TRUE(raw2.resignGame(created.data.roomId).ok);
        std::string newTimedRoom;
        for (int i = 0; i < 160; ++i) {
            const std::string cur = runner1.currentRoomId();
            if (!cur.empty() && cur != created.data.roomId) {
                newTimedRoom = cur;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
        }
        CHECK_FALSE_TEXT(newTimedRoom.empty(), "Expected loopStep() to host queued timed override room");
        auto gvQueued = obsClient.fetchGameView(newTimedRoom);
        CHECK_TRUE(gvQueued.ok);
        CHECK_TRUE(gvQueued.data.timeControlEnabled);
        CHECK_EQUAL(600000LL, gvQueued.data.initialMs);
        CHECK_EQUAL(10000LL, gvQueued.data.incrementMs);
        CHECK_FALSE(runner1.policyEngine().buildHostTableRequest().timeControlEnabled);

        raw2.disconnectRobot();
    }

    runner1.stop();
}

TEST(OctiBotPolicyAndOverrideClockTest, ReadOnlyChatCommandsVersionMuteTournamentAndLoopback) {
    CHECK_TRUE(OctiBotRunner::isVersionChatQuery("version"));
    CHECK_TRUE(OctiBotRunner::isVersionChatQuery("--version"));
    CHECK_TRUE(OctiBotRunner::isVersionChatQuery("VER?"));
    CHECK_TRUE(OctiBotRunner::isVersionChatQuery("what version are you?"));
    CHECK_TRUE(OctiBotRunner::isVersionChatQuery("which version is this!"));
    CHECK_TRUE(OctiBotRunner::isVersionChatQuery("tell me your build version"));
    CHECK_FALSE(OctiBotRunner::isVersionChatQuery("nice move!"));

    OctiBotConfigStore cfg;
    cfg.set("robot_name", "chat_bot");
    cfg.set("time_budget_ms", "2000");
    cfg.set("tournament_suppress_casual_chat", "true");
    auto agentPtr = std::make_unique<CountingConfigAgent>(cfg);
    CountingConfigAgent *agent = agentPtr.get();
    OctiBotRunner runner(std::move(agentPtr), cfg);

    std::string reply;
    // Lobby chat requires explicit @mention
    CHECK_FALSE(runner.tryHandleReadOnlyChatCommand(false, "", "alice", false, "version", reply));
    CHECK_TRUE(runner.tryHandleReadOnlyChatCommand(false, "", "alice", false, "@chat_bot version", reply));
    CHECK_TRUE(reply.rfind("octibot ", 0) == 0);
    CHECK_TRUE(reply.find(OCTI_VERSION_STRING) != std::string::npos);

    // Custom programName and agent versionString() override
    runner.setProgramName("custom_fork");
    CHECK_TRUE(runner.tryHandleReadOnlyChatCommand(false, "", "alice", false, "@chat_bot what version are you?", reply));
    CHECK_TRUE(reply.rfind("custom_fork ", 0) == 0);

    agent->customVersion = "my_custom_agent 9.9.9 (test-build)";
    CHECK_TRUE(runner.tryHandleReadOnlyChatCommand(false, "", "alice", false, "@chat_bot --version", reply));
    CHECK_EQUAL("my_custom_agent 9.9.9 (test-build)", reply);
    agent->customVersion.clear();
    runner.setProgramName("octibot");

    // ping, uptime, policy, clock, help
    CHECK_TRUE(runner.tryHandleReadOnlyChatCommand(false, "", "alice", false, "@chat_bot ping", reply));
    CHECK_TRUE(reply.find("pong (uptime ") != std::string::npos);
    CHECK_TRUE(runner.tryHandleReadOnlyChatCommand(false, "", "alice", false, "@chat_bot uptime?", reply));
    CHECK_TRUE(reply.find("uptime ") != std::string::npos);
    CHECK_TRUE(reply.find("record=") != std::string::npos);
    CHECK_TRUE(runner.tryHandleReadOnlyChatCommand(false, "", "alice", false, "@chat_bot policy", reply));
    CHECK_TRUE(reply.find("policy:") != std::string::npos);
    CHECK_TRUE(runner.tryHandleReadOnlyChatCommand(false, "", "alice", false, "@chat_bot clock", reply));
    CHECK_TRUE(reply.find("no_inc_scale=135%") != std::string::npos);
    CHECK_TRUE(reply.find("soft_stop=on") != std::string::npos);
    CHECK_TRUE(runner.tryHandleReadOnlyChatCommand(false, "", "alice", false, "@chat_bot help", reply, true));
    CHECK_TRUE(reply.find("version") != std::string::npos);
    CHECK_FALSE(runner.tryHandleReadOnlyChatCommand(false, "", "alice", false, "@chat_bot help", reply, false));

    // Robot senders & messages to other bots ignored (including mid-sentence @other_bot mentions)
    CHECK_FALSE(runner.tryHandleReadOnlyChatCommand(false, "", "other_bot", true, "@chat_bot version", reply));
    CHECK_FALSE(runner.tryHandleReadOnlyChatCommand(true, "r1", "other_bot", true, "version", reply));
    CHECK_FALSE(runner.tryHandleReadOnlyChatCommand(true, "r1", "alice", false, "@other_bot version", reply));
    CHECK_FALSE(runner.tryHandleReadOnlyChatCommand(true, "r1", "alice", false, "hey @other_bot what version are you?", reply));

    // Muted room suppresses bare commands but allows explicit @bot mention
    runner.setRoomChatMuted("r1", true);
    CHECK_FALSE(runner.tryHandleReadOnlyChatCommand(true, "r1", "alice", false, "version", reply));
    CHECK_FALSE(runner.tryHandleReadOnlyChatCommand(true, "r1", "alice", false, "ping", reply));
    CHECK_TRUE(runner.tryHandleReadOnlyChatCommand(true, "r1", "alice", false, "@chat_bot version", reply));
    CHECK_TRUE(runner.tryHandleReadOnlyChatCommand(true, "r1", "alice", false, "@chat_bot ping", reply));
    runner.setRoomChatMuted("r1", false);
    CHECK_TRUE(runner.tryHandleReadOnlyChatCommand(true, "r1", "alice", false, "version", reply));

    // Active tournament room suppresses game-chat replies while lobby chat still responds
    GameViewData tourGv;
    tourGv.roomId = "tour-1";
    tourGv.isTournamentRoom = true;
    runner.updateActiveGameView(tourGv);
    CHECK_FALSE(runner.tryHandleReadOnlyChatCommand(true, "tour-1", "alice", false, "@chat_bot version", reply));
    CHECK_TRUE(runner.tryHandleReadOnlyChatCommand(false, "", "alice", false, "@chat_bot version", reply));

    // Loopback end-to-end lobby chat version + clock verification
    auto owner = loginTestHuman(*env, "sub-chat-ro-owner", "chat_ro_owner");
    auto rBot = env->store.createRobot(owner.profile.playerId, "ro_chat_bot", "RO Chat Bot");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rBot.status));

    OctiNetworkClient humanClient;
    humanClient.setEndpoint("127.0.0.1", env->port);
    humanClient.setSessionToken(owner.sessionToken);

    OctiBotConfigStore liveCfg;
    liveCfg.set("server_host", "127.0.0.1");
    liveCfg.set("server_port", std::to_string(env->port));
    liveCfg.set("robot_name", "ro_chat_bot");
    liveCfg.set("bot_token", rBot.rawToken);
    liveCfg.set("table_behavior", "idle");
    liveCfg.set("verbosity", "0");

    OctiBotRunner liveRunner(std::make_unique<StockAlphaBetaAgent>(liveCfg), liveCfg);
    std::string err;
    CHECK_TRUE_TEXT(liveRunner.connectAndAuthenticate(err), err.c_str());
    liveRunner.start();
    std::this_thread::sleep_for(std::chrono::milliseconds(150));

    CHECK_TRUE(humanClient.postLobbyChat("@ro_chat_bot version").ok);
    CHECK_TRUE(humanClient.postLobbyChat("@ro_chat_bot clock").ok);

    bool sawVersionReply = false;
    bool sawClockReply = false;
    const std::string expectedVer = liveRunner.compiledVersionString();
    for (int i = 0; i < 100 && !(sawVersionReply && sawClockReply); ++i) {
        auto lobby = humanClient.fetchLobbyState();
        if (lobby.ok) {
            for (const auto &c : lobby.data.recentChat) {
                if (c.handle == "ro_chat_bot") {
                    if (c.text == expectedVer) {
                        sawVersionReply = true;
                    }
                    if (c.text.find("no_inc_scale=135%") != std::string::npos) {
                        sawClockReply = true;
                    }
                }
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    CHECK_TRUE_TEXT(sawVersionReply, "Expected bot to reply to @ro_chat_bot version in lobby chat");
    CHECK_TRUE_TEXT(sawClockReply, "Expected bot to reply to @ro_chat_bot clock in lobby chat");

    liveRunner.stop();
}

namespace {

class RaceInjectBotRunner : public OctiBotRunner {
public:
    using OctiBotRunner::OctiBotRunner;
    ~RaceInjectBotRunner() override { stop(); }

    std::atomic<bool> enableStandUp{false};
    std::string standUpRoom;
    std::atomic<bool> standUpInjectTriggered{false};
    std::atomic<bool> standUpOverrideApplied{false};
    BotMatchOverride standUpInjectedOv;
    std::string standUpOverrideErr;

    std::atomic<bool> enableCommitFailRace{false};
    std::string commitFailRoom;
    std::atomic<bool> commitRaceTriggered{false};
    std::atomic<bool> commitOverrideApplied{false};
    BotMatchOverride commitInjectedOv;
    std::string commitOverrideErr;
    std::thread::id workerThreadId;

    void triggerWake(bool mr, bool ml) { wakeLoop(mr, ml); }

protected:
    void onRunnerLoopStarted() override {
        OctiBotRunner::onRunnerLoopStarted();
        workerThreadId = std::this_thread::get_id();
    }

    bool shouldStandUpAndUnhostWaitingRoom(const std::string &roomId) const override {
        return enableStandUp.load() && !standUpRoom.empty() && roomId == standUpRoom;
    }

    void onRoomClosedOrLeft(const std::string &roomId) override {
        OctiBotRunner::onRoomClosedOrLeft(roomId);
        if (std::this_thread::get_id() == workerThreadId &&
            enableStandUp.load() && roomId == standUpRoom &&
            !standUpInjectTriggered.load()) {
            std::thread inj([this]() {
                std::string sum, err;
                const bool ok = applyMatchOverride(standUpInjectedOv, sum, err);
                standUpOverrideErr = err;
                standUpOverrideApplied.store(ok);
            });
            inj.join();
            standUpInjectTriggered.store(true);
        }
    }

    bool onBeforeCommitMatch(const std::string &roomId,
                             std::string &outDeclineReason) override {
        if (std::this_thread::get_id() == workerThreadId &&
            enableCommitFailRace.load() && !commitFailRoom.empty() &&
            roomId == commitFailRoom && !commitRaceTriggered.load()) {
            outDeclineReason = "simulated busy host";
            std::thread inj([this]() {
                std::string sum, err;
                const bool ok = applyMatchOverride(commitInjectedOv, sum, err);
                commitOverrideErr = err;
                commitOverrideApplied.store(ok);
            });
            inj.join();
            commitRaceTriggered.store(true);
            return false;
        }
        return OctiBotRunner::onBeforeCommitMatch(roomId, outDeclineReason);
    }
};

class GraceJoinBotRunner : public OctiBotRunner {
public:
    using OctiBotRunner::OctiBotRunner;
    ~GraceJoinBotRunner() override { stop(); }

    void armOverrideWithGraceAndWake(const BotMatchOverride &ov,
                                     int graceMs,
                                     const std::string &requesterHandle,
                                     bool requesterIsRobot) {
        armMatchOverrideWithGrace(ov, graceMs, requesterHandle, requesterIsRobot);
        wakeLoop(true, true);
    }
};

}  // namespace

TEST(OctiBotPolicyAndOverrideClockTest,
     StandUpWaitingRoomRacePreservesConcurrentlyArmedMatchOverrideAndSse) {
    auto owner = loginTestHuman(*env, "sub-race-owner", "race_owner");
    auto rA = env->store.createRobot(owner.profile.playerId, "race_host_bot", "Race Host Bot");
    auto rB = env->store.createRobot(owner.profile.playerId, "race_join_bot", "Race Join Bot");
    auto rC = env->store.createRobot(owner.profile.playerId, "race_commit_bot", "Race Commit Bot");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rA.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rB.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rC.status));

    OctiNetworkClient obsClient;
    obsClient.setEndpoint("127.0.0.1", env->port);
    obsClient.setSessionToken(owner.sessionToken);

    // 1. Subcase A: Bot B stands up from waiting room R1 because shouldStandUpAndUnhostWaitingRoom(R1)
    // fires; concurrently, applyMatchOverride(join R2, allowRobots=true) runs during onRoomClosedOrLeft(R1)
    // before standUpFromWaitingRoomWithoutResign stops SSE and before loopStep calls clearMatchOverrideIfSeq.
    OctiBotConfigStore cfgA;
    cfgA.set("server_host", "127.0.0.1");
    cfgA.set("server_port", std::to_string(env->port));
    cfgA.set("robot_name", "race_host_bot");
    cfgA.set("bot_token", rA.rawToken);
    cfgA.set("table_behavior", "idle");
    cfgA.set("opponent_filter", "humans_only");
    cfgA.set("verbosity", "0");
    cfgA.set("max_search_depth", "1");
    cfgA.set("time_budget_ms", "80");
    cfgA.set("post_game_linger_sec", "0");

    OctiBotConfigStore cfgB = cfgA;
    cfgB.set("robot_name", "race_join_bot");
    cfgB.set("bot_token", rB.rawToken);
    cfgB.set("table_behavior", "host_only");
    cfgB.set("host_mode", "2P");
    cfgB.set("host_bases", "3");
    cfgB.set("host_allow_robots", "false");

    std::string err;
    OctiBotRunner runnerA(std::make_unique<StockAlphaBetaAgent>(cfgA), cfgA);
    CHECK_TRUE_TEXT(runnerA.connectAndAuthenticate(err), err.c_str());
    runnerA.start();

    CreateTableRequest hostR2;
    hostR2.mode = "2P";
    hostR2.bases = 3;
    hostR2.allowRobots = true;
    hostR2.seat = 1;
    std::string roomR2;
    int seatR2 = 0;
    CHECK_TRUE_TEXT(runnerA.hostRoomWithRequest(hostR2, roomR2, seatR2, err), err.c_str());

    RaceInjectBotRunner runnerB(std::make_unique<StockAlphaBetaAgent>(cfgB), cfgB);
    CHECK_TRUE_TEXT(runnerB.connectAndAuthenticate(err), err.c_str());
    runnerB.standUpInjectedOv.active = true;
    runnerB.standUpInjectedOv.targetRoomId = roomR2;
    runnerB.standUpInjectedOv.allowRobots = true;
    runnerB.standUpInjectedOv.remainingGames = 1;
    runnerB.start();

    std::string roomR1;
    for (int i = 0; i < 120; ++i) {
        std::string cur = runnerB.currentRoomId();
        if (!cur.empty() && runnerB.currentPhase() == "WAITING_FOR_PLAYERS") {
            roomR1 = cur;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    CHECK_FALSE_TEXT(roomR1.empty(), "Expected runnerB to host waiting room R1");

    runnerB.standUpRoom = roomR1;
    runnerB.enableStandUp.store(true);
    runnerB.triggerWake(true, true);

    for (int i = 0; i < 160 && !runnerB.standUpInjectTriggered.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    CHECK_TRUE_TEXT(runnerB.standUpInjectTriggered.load(), "Expected standUp inject trigger to fire");
    CHECK_TRUE_TEXT(runnerB.standUpOverrideApplied.load(),
                    ("Expected applyMatchOverride(R2) to succeed: " + runnerB.standUpOverrideErr).c_str());

    // Disable forced standup and verify R2 is seated, SSE is alive, override allowRobots stayed intact,
    // and both humans_only bots play >= 2 plies in IN_PROGRESS without ply-0 abort/resignation.
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    runnerB.enableStandUp.store(false);
    CHECK_EQUAL(roomR2, runnerB.currentRoomId());
    CHECK_TRUE_TEXT(runnerB.networkClient().isGameEventStreamActive(),
                    "Expected concurrent join R2 game SSE stream not to be killed by old R1 standup");
    const BotMatchOverride ovB = runnerB.matchOverride();
    CHECK_TRUE_TEXT(ovB.active && ovB.allowRobots && ovB.targetRoomId == roomR2,
                    "Expected concurrently armed matchOverride for R2 to remain active with allowRobots=true");

    int maxPly = 0;
    bool abortedAtPly0 = false;
    for (int i = 0; i < 200; ++i) {
        auto gv = obsClient.fetchGameView(roomR2);
        if (gv.ok) {
            maxPly = std::max(maxPly, gv.data.plyCount);
            if ((gv.data.phase == "FINISHED" || gv.data.phase == "GAME_OVER" ||
                 gv.data.phase == "ABANDONED") &&
                gv.data.plyCount == 0) {
                abortedAtPly0 = true;
                break;
            }
            if (maxPly >= 2) {
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(40));
    }
    CHECK_FALSE_TEXT(abortedAtPly0, "R2 must not abort at ply 0 under opponent_filter=humans_only");
    CHECK_TRUE_TEXT(maxPly >= 2, "Expected bots in R2 to play >= 2 moves without ply-0 abort");

    runnerB.stop();
    runnerA.stop();

    // 2. Subcase B: onBeforeCommitMatch returns false on waiting room R3 while an older override
    // targeting R3 is active; concurrently a newer override targeting R4 is armed. Clear-if-seq must
    // NOT wipe R4's newer override.
    CreateTableRequest extR4;
    extR4.mode = "2P";
    extR4.bases = 3;
    extR4.allowRobots = true;
    extR4.seat = 1;
    auto resR4 = obsClient.createTable(extR4);
    CHECK_TRUE(resR4.ok);
    const std::string roomR4 = resR4.data.roomId;

    OctiBotConfigStore cfgC = cfgA;
    cfgC.set("robot_name", "race_commit_bot");
    cfgC.set("bot_token", rC.rawToken);
    cfgC.set("table_behavior", "host_only");
    cfgC.set("host_mode", "2P");
    cfgC.set("host_bases", "3");
    cfgC.set("host_allow_robots", "false");

    RaceInjectBotRunner runnerC(std::make_unique<StockAlphaBetaAgent>(cfgC), cfgC);
    CHECK_TRUE_TEXT(runnerC.connectAndAuthenticate(err), err.c_str());

    CreateTableRequest hostR3;
    hostR3.mode = "2P";
    hostR3.bases = 3;
    hostR3.allowRobots = false;
    hostR3.seat = 1;
    std::string roomR3;
    int seatR3 = 0;
    CHECK_TRUE_TEXT(runnerC.hostRoomWithRequest(hostR3, roomR3, seatR3, err), err.c_str());

    std::string sum, ovErr;
    BotMatchOverride oldOvR3;
    oldOvR3.active = true;
    oldOvR3.targetRoomId = roomR3;
    oldOvR3.allowRobots = true;
    oldOvR3.remainingGames = 1;
    CHECK_TRUE_TEXT(runnerC.applyMatchOverride(oldOvR3, sum, ovErr), ovErr.c_str());

    runnerC.commitInjectedOv.active = true;
    runnerC.commitInjectedOv.targetRoomId = roomR4;
    runnerC.commitInjectedOv.allowRobots = true;
    runnerC.commitInjectedOv.remainingGames = 1;
    runnerC.commitFailRoom = roomR3;
    runnerC.enableCommitFailRace.store(true);
    runnerC.start();

    for (int i = 0; i < 160 && !runnerC.commitRaceTriggered.load(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    CHECK_TRUE_TEXT(runnerC.commitRaceTriggered.load(), "Expected commit-fail inject trigger to fire");
    CHECK_TRUE_TEXT(runnerC.commitOverrideApplied.load(),
                    ("Expected concurrent applyMatchOverride(R4) to succeed: " + runnerC.commitOverrideErr).c_str());

    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    runnerC.enableCommitFailRace.store(false);
    const BotMatchOverride ovC = runnerC.matchOverride();
    CHECK_TRUE_TEXT(ovC.active && ovC.allowRobots && ovC.targetRoomId == roomR4,
                    "Expected newer R4 override to survive failed commit-check clear of old R3 override");
    CHECK_EQUAL(roomR4, runnerC.currentRoomId());

    runnerC.stop();
    obsClient.leaveTable(roomR4);
}

TEST(OctiBotPolicyAndOverrideClockTest, GeneralOverrideSummaryIncludesClockLabelTimedAndUntimed) {
    auto owner = loginTestHuman(*env, "sub-gen-sum-owner", "gen_sum_owner");
    auto r1 = env->store.createRobot(owner.profile.playerId, "gen_sum_bot", "General Summary Bot");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(r1.status));

    OctiNetworkClient obsClient;
    obsClient.setEndpoint("127.0.0.1", env->port);
    obsClient.setSessionToken(owner.sessionToken);

    OctiBotConfigStore cfg;
    cfg.set("server_host", "127.0.0.1");
    cfg.set("server_port", std::to_string(env->port));
    cfg.set("robot_name", "gen_sum_bot");
    cfg.set("bot_token", r1.rawToken);
    cfg.set("table_behavior", "idle");
    cfg.set("host_time_control_enabled", "false");
    cfg.set("host_initial_ms", "0");
    cfg.set("host_increment_ms", "0");
    cfg.set("verbosity", "0");

    OctiBotRunner runner(std::make_unique<StockAlphaBetaAgent>(cfg), cfg);
    std::string summary, err;
    CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
    runner.start();

    // 1. "2P_3B 10m+0s" -> hosts 600000/0 2P_3B room and summary contains clock=10m+0s
    {
        const MatchSpecParseResult specTimed = parseMatchSpecText("2P_3B 10m+0s");
        CHECK_TRUE(specTimed.ok);
        BotMatchOverride ovTimed;
        ovTimed.allowRobots = true;
        ovTimed.remainingGames = 1;
        applyMatchSpecToOverride(specTimed, ovTimed);

        CHECK_TRUE_TEXT(runner.applyMatchOverride(ovTimed, summary, err), err.c_str());
        const std::string timedRoom = runner.currentRoomId();
        CHECK_FALSE(timedRoom.empty());
        auto gv = obsClient.fetchGameView(timedRoom);
        CHECK_TRUE(gv.ok);
        CHECK_EQUAL("2P", gv.data.mode);
        CHECK_EQUAL(3, gv.data.bases);
        CHECK_TRUE(gv.data.timeControlEnabled);
        CHECK_EQUAL(600000LL, gv.data.initialMs);
        CHECK_EQUAL(0LL, gv.data.incrementMs);
        CHECK_TRUE_TEXT(summary.find("clock=10m+0s") != std::string::npos, summary.c_str());

        runner.clearMatchOverride();
        runner.leaveRoomById(timedRoom, err);
    }

    // 2. "2P_3B" with host_time_control_enabled=false -> hosts untimed room and summary contains clock=untimed
    {
        const MatchSpecParseResult specUntimed = parseMatchSpecText("2P_3B");
        CHECK_TRUE(specUntimed.ok);
        BotMatchOverride ovUntimed;
        ovUntimed.allowRobots = true;
        ovUntimed.remainingGames = 1;
        applyMatchSpecToOverride(specUntimed, ovUntimed);

        CHECK_TRUE_TEXT(runner.applyMatchOverride(ovUntimed, summary, err), err.c_str());
        const std::string untimedRoom = runner.currentRoomId();
        CHECK_FALSE(untimedRoom.empty());
        auto gv = obsClient.fetchGameView(untimedRoom);
        CHECK_TRUE(gv.ok);
        CHECK_FALSE(gv.data.timeControlEnabled);
        CHECK_TRUE_TEXT(summary.find("clock=untimed") != std::string::npos, summary.c_str());

        runner.clearMatchOverride();
        runner.leaveRoomById(untimedRoom, err);
    }

    runner.stop();
}

TEST(OctiBotPolicyAndOverrideClockTest, TargetedHostAndJoinOverrideSummariesIncludeClockLabel) {
    auto owner = loginTestHuman(*env, "sub-tgt-sum-owner", "tgt_sum_owner");
    auto r1 = env->store.createRobot(owner.profile.playerId, "tgt_sum_bot1", "Targeted Summary Bot 1");
    auto r2 = env->store.createRobot(owner.profile.playerId, "tgt_sum_bot2", "Targeted Summary Bot 2");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(r1.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(r2.status));

    OctiNetworkClient raw2;
    raw2.setEndpoint("127.0.0.1", env->port);
    raw2.setBotToken(r2.rawToken);
    CHECK_TRUE(raw2.connectRobot(false).ok);

    OctiBotConfigStore cfg1;
    cfg1.set("server_host", "127.0.0.1");
    cfg1.set("server_port", std::to_string(env->port));
    cfg1.set("robot_name", "tgt_sum_bot1");
    cfg1.set("bot_token", r1.rawToken);
    cfg1.set("table_behavior", "idle");
    cfg1.set("host_time_control_enabled", "false");
    cfg1.set("verbosity", "0");
    cfg1.set("max_search_depth", "1");
    cfg1.set("time_budget_ms", "80");

    OctiBotRunner runner1(std::make_unique<StockAlphaBetaAgent>(cfg1), cfg1);
    std::string err;
    CHECK_TRUE_TEXT(runner1.connectAndAuthenticate(err), err.c_str());
    runner1.start();

    const MatchSpecParseResult spec = parseMatchSpecText("2P_3B 10m+0s");
    CHECK_TRUE(spec.ok);

    // 1. Hosting a new 10m+0s table for peer @tgt_sum_bot2 (OctiBotRunner.cxx:3546 branch)
    {
        BotMatchOverride ovHost;
        ovHost.targetPlayerHandle = "tgt_sum_bot2";
        ovHost.allowRobots = true;
        ovHost.remainingGames = 1;
        applyMatchSpecToOverride(spec, ovHost);

        std::string hostSummary;
        CHECK_TRUE_TEXT(runner1.applyMatchOverride(ovHost, hostSummary, err), err.c_str());
        const std::string hostedRoom = runner1.currentRoomId();
        CHECK_FALSE(hostedRoom.empty());
        CHECK_TRUE_TEXT(hostSummary.find("mode=2P") != std::string::npos, hostSummary.c_str());
        CHECK_TRUE_TEXT(hostSummary.find("bases=3") != std::string::npos, hostSummary.c_str());
        CHECK_TRUE_TEXT(hostSummary.find("allow_robots=true") != std::string::npos, hostSummary.c_str());
        CHECK_TRUE_TEXT(hostSummary.find("clock=10m+0s") != std::string::npos, hostSummary.c_str());

        runner1.clearMatchOverride();
        runner1.leaveRoomById(hostedRoom, err);
    }

    // 2. Joining peer @tgt_sum_bot2's already-open allow_robots=true 10m+0s table (OctiBotRunner.cxx:3489 branch)
    {
        CreateTableRequest openReq;
        openReq.mode = "2P";
        openReq.bases = 3;
        openReq.allowRobots = true;
        openReq.timeControlEnabled = true;
        openReq.initialMs = 600000;
        openReq.incrementMs = 0;
        openReq.seat = 1;
        auto openRes = raw2.createTable(openReq);
        CHECK_TRUE(openRes.ok);

        BotMatchOverride ovJoin;
        ovJoin.targetPlayerHandle = "tgt_sum_bot2";
        ovJoin.allowRobots = true;
        ovJoin.remainingGames = 1;
        applyMatchSpecToOverride(spec, ovJoin);

        std::string joinSummary;
        CHECK_TRUE_TEXT(runner1.applyMatchOverride(ovJoin, joinSummary, err), err.c_str());
        CHECK_EQUAL(openRes.data.roomId, runner1.currentRoomId());
        CHECK_TRUE_TEXT(joinSummary.find("clock=10m+0s") != std::string::npos, joinSummary.c_str());

        raw2.resignGame(openRes.data.roomId);
        runner1.clearMatchOverride();
        runner1.leaveRoomById(openRes.data.roomId, err);
    }

    raw2.disconnectRobot();
    runner1.stop();
}

TEST(OctiBotPolicyAndOverrideClockTest, ExplicitTargetRoomClockMismatchFailsClosedWithoutMutatingState) {
    auto owner = loginTestHuman(*env, "sub-room-clk-owner", "room_clk_owner");
    auto r1 = env->store.createRobot(owner.profile.playerId, "room_clk_bot1", "Room Clock Bot 1");
    auto r2 = env->store.createRobot(owner.profile.playerId, "room_clk_bot2", "Room Clock Bot 2");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(r1.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(r2.status));

    OctiNetworkClient obsClient;
    obsClient.setEndpoint("127.0.0.1", env->port);
    obsClient.setSessionToken(owner.sessionToken);

    CreateTableRequest untimedReq;
    untimedReq.mode = "2P";
    untimedReq.bases = 3;
    untimedReq.allowRobots = true;
    untimedReq.timeControlEnabled = false;
    untimedReq.seat = 1;
    auto untimedCreated = obsClient.createTable(untimedReq);
    CHECK_TRUE(untimedCreated.ok);
    const std::string untimedRoom = untimedCreated.data.roomId;

    OctiNetworkClient raw2;
    raw2.setEndpoint("127.0.0.1", env->port);
    raw2.setBotToken(r2.rawToken);
    CHECK_TRUE(raw2.connectRobot(false).ok);

    CreateTableRequest timed5sReq;
    timed5sReq.mode = "2P";
    timed5sReq.bases = 3;
    timed5sReq.allowRobots = true;
    timed5sReq.timeControlEnabled = true;
    timed5sReq.initialMs = 600000;
    timed5sReq.incrementMs = 5000;
    timed5sReq.seat = 1;
    auto timed5sCreated = raw2.createTable(timed5sReq);
    CHECK_TRUE(timed5sCreated.ok);
    const std::string timed5sRoom = timed5sCreated.data.roomId;

    OctiBotConfigStore cfg1;
    cfg1.set("server_host", "127.0.0.1");
    cfg1.set("server_port", std::to_string(env->port));
    cfg1.set("robot_name", "room_clk_bot1");
    cfg1.set("bot_token", r1.rawToken);
    cfg1.set("table_behavior", "idle");
    cfg1.set("verbosity", "0");
    cfg1.set("max_search_depth", "1");
    cfg1.set("time_budget_ms", "80");

    OctiBotRunner runner1(std::make_unique<StockAlphaBetaAgent>(cfg1), cfg1);
    std::string summary, err;
    CHECK_TRUE_TEXT(runner1.connectAndAuthenticate(err), err.c_str());
    runner1.start();

    // Seat runner1 in its own waiting room first to prove failed override does NOT vacate curRoom
    CreateTableRequest priorReq;
    priorReq.mode = "2P";
    priorReq.bases = 3;
    priorReq.allowRobots = false;
    priorReq.timeControlEnabled = false;
    priorReq.seat = 1;
    std::string priorRoom;
    int priorSeat = 0;
    CHECK_TRUE_TEXT(runner1.hostRoomWithRequest(priorReq, priorRoom, priorSeat, err), err.c_str());
    CHECK_EQUAL(priorRoom, runner1.currentRoomId());

    // 1. Untimed room targeted with explicit 10m+0s fails closed
    {
        BotMatchOverride ovMismatch;
        ovMismatch.targetRoomId = untimedRoom;
        ovMismatch.allowRobots = true;
        ovMismatch.hasHostTimeControl = true;
        ovMismatch.hostTimeControlEnabled = true;
        ovMismatch.hasHostInitialMs = true;
        ovMismatch.hostInitialMs = 600000;
        ovMismatch.hasHostIncrementMs = true;
        ovMismatch.hostIncrementMs = 0;

        CHECK_FALSE(runner1.applyMatchOverride(ovMismatch, summary, err));
        CHECK_TRUE_TEXT(err.find("clock") != std::string::npos, err.c_str());
        CHECK_FALSE(runner1.matchOverride().active);
        CHECK_EQUAL(priorRoom, runner1.currentRoomId());

        auto gvUntimed = obsClient.fetchGameView(untimedRoom);
        CHECK_TRUE(gvUntimed.ok);
        CHECK_EQUAL("WAITING_FOR_PLAYERS", gvUntimed.data.phase);
    }

    // 2. 10m+5s room targeted with explicit 10m+0s also fails closed
    {
        BotMatchOverride ovIncMismatch;
        ovIncMismatch.targetRoomId = timed5sRoom;
        ovIncMismatch.allowRobots = true;
        applyMatchSpecToOverride(parseMatchSpecText("10m+0s"), ovIncMismatch);

        CHECK_FALSE(runner1.applyMatchOverride(ovIncMismatch, summary, err));
        CHECK_TRUE_TEXT(err.find("clock") != std::string::npos, err.c_str());
        CHECK_FALSE(runner1.matchOverride().active);
        CHECK_EQUAL(priorRoom, runner1.currentRoomId());
    }

    // 3. Joining targetRoomId when ov sets ONLY mode/bases without explicit clock fields still succeeds
    {
        BotMatchOverride ovModeOnly;
        ovModeOnly.targetRoomId = untimedRoom;
        ovModeOnly.allowRobots = true;
        ovModeOnly.hostMode = "2P";
        ovModeOnly.hostBases = 3;

        CHECK_TRUE_TEXT(runner1.applyMatchOverride(ovModeOnly, summary, err), err.c_str());
        CHECK_EQUAL(untimedRoom, runner1.currentRoomId());
        obsClient.resignGame(untimedRoom);
        runner1.clearMatchOverride();
        runner1.leaveRoomById(untimedRoom, err);
    }

    raw2.leaveTable(timed5sRoom);
    raw2.disconnectRobot();
    runner1.stop();
}

TEST(OctiBotPolicyAndOverrideClockTest, IncompatibleAllowRobotsWaitingRoomTieBreakerHopsOutOfOlderRoom) {
    auto owner = loginTestHuman(*env, "sub-tie-owner", "tie_owner");
    auto rA = env->store.createRobot(owner.profile.playerId, "tie_bot_a", "Tie Bot A");
    auto rB = env->store.createRobot(owner.profile.playerId, "tie_bot_b", "Tie Bot B");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rA.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rB.status));

    OctiNetworkClient obsClient;
    obsClient.setEndpoint("127.0.0.1", env->port);
    obsClient.setSessionToken(owner.sessionToken);

    // botB sits in older allow_robots=true waiting room R_B (10m+5s)
    OctiBotConfigStore cfgB;
    cfgB.set("server_host", "127.0.0.1");
    cfgB.set("server_port", std::to_string(env->port));
    cfgB.set("robot_name", "tie_bot_b");
    cfgB.set("bot_token", rB.rawToken);
    cfgB.set("table_behavior", "host_only");
    cfgB.set("opponent_filter", "any");
    cfgB.set("host_mode", "2P");
    cfgB.set("host_bases", "3");
    cfgB.set("host_allow_robots", "true");
    cfgB.set("host_time_control_enabled", "true");
    cfgB.set("host_initial_ms", "600000");
    cfgB.set("host_increment_ms", "5000");
    cfgB.set("verbosity", "0");
    cfgB.set("max_search_depth", "1");
    cfgB.set("time_budget_ms", "80");
    cfgB.set("post_game_linger_sec", "0");

    std::string err;
    GraceJoinBotRunner botB(std::make_unique<StockAlphaBetaAgent>(cfgB), cfgB);
    CHECK_TRUE_TEXT(botB.connectAndAuthenticate(err), err.c_str());
    botB.start();

    std::string roomB;
    for (int i = 0; i < 120; ++i) {
        const std::string cur = botB.currentRoomId();
        const GameViewData gvB = botB.activeGameView();
        if (!cur.empty() && botB.currentPhase() == "WAITING_FOR_PLAYERS" && gvB.roomId == cur) {
            roomB = cur;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    CHECK_FALSE_TEXT(roomB.empty(), "Expected botB to host older allow_robots=true 10m+5s waiting room R_B");
    CHECK_TRUE(botB.activeGameView().allowRobots);
    CHECK_TRUE(botB.activeGameView().timeControlEnabled);
    CHECK_EQUAL(600000LL, botB.activeGameView().initialMs);
    CHECK_EQUAL(5000LL, botB.activeGameView().incrementMs);

    // botA hosts newer R_A (10m+0s, R_B < R_A)
    OctiBotConfigStore cfgA = cfgB;
    cfgA.set("robot_name", "tie_bot_a");
    cfgA.set("bot_token", rA.rawToken);
    cfgA.set("table_behavior", "idle");
    cfgA.set("host_time_control_enabled", "false");
    cfgA.set("host_initial_ms", "0");
    cfgA.set("host_increment_ms", "0");

    OctiBotRunner botA(std::make_unique<StockAlphaBetaAgent>(cfgA), cfgA);
    CHECK_TRUE_TEXT(botA.connectAndAuthenticate(err), err.c_str());
    botA.start();

    BotMatchOverride ovA;
    ovA.targetPlayerHandle = "tie_bot_b";
    ovA.allowRobots = true;
    ovA.remainingGames = 1;
    applyMatchSpecToOverride(parseMatchSpecText("2P_3B 10m+0s"), ovA);
    std::string sumA;
    CHECK_TRUE_TEXT(botA.applyMatchOverride(ovA, sumA, err), err.c_str());
    const std::string roomA = botA.currentRoomId();
    CHECK_FALSE(roomA.empty());
    CHECK_TRUE(roomA != roomB);
    CHECK_TRUE_TEXT(roomB < roomA, ("Expected R_B < R_A, got " + roomB + " vs " + roomA).c_str());

    // botB with armMatchOverrideWithGrace (targetPlayerHandle=tie_bot_a, 10m+0s) must hop out of R_B into R_A
    BotMatchOverride ovB;
    ovB.active = true;
    ovB.targetPlayerHandle = "tie_bot_a";
    ovB.allowRobots = true;
    ovB.remainingGames = 1;
    applyMatchSpecToOverride(parseMatchSpecText("2P_3B 10m+0s"), ovB);
    botB.armOverrideWithGraceAndWake(ovB, 5000, owner.profile.handle, false);

    bool joinedAndInProgress = false;
    for (int i = 0; i < 120; ++i) {
        if (botB.currentRoomId() == roomA) {
            auto gvA = obsClient.fetchGameView(roomA);
            if (gvA.ok && gvA.data.phase == "IN_PROGRESS") {
                CHECK_TRUE(gvA.data.timeControlEnabled);
                CHECK_EQUAL(600000LL, gvA.data.initialMs);
                CHECK_EQUAL(0LL, gvA.data.incrementMs);
                joinedAndInProgress = true;
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    CHECK_EQUAL(roomA, botB.currentRoomId());
    CHECK_TRUE_TEXT(joinedAndInProgress, "Expected botB to hop out of R_B (10m+5s) into R_A (10m+0s)");

    botB.stop();
    botA.stop();
}

// ============================================================================
// OctiBotMatchSpec Parser, Override Application & Clock Formatter Tests
// ============================================================================

TEST_GROUP(OctiBotMatchSpecParseTest) {
};

TEST(OctiBotMatchSpecParseTest, NominalTimedUntimedAndVariants) {
    {
        const MatchSpecParseResult r = parseMatchSpecText("@a play @b 2P_3B 10m+0s");
        CHECK_TRUE(r.ok);
        CHECK_TRUE(r.error.empty());
        CHECK_TRUE(r.hasVariant);
        CHECK_EQUAL("2P", r.variant.mode);
        CHECK_EQUAL(3, r.variant.bases);
        CHECK_FALSE(r.variant.superProngs);
        CHECK_FALSE(r.variant.edgeless);
        CHECK_TRUE(r.clock.present);
        CHECK_TRUE(r.clock.timed);
        CHECK_EQUAL(600000LL, r.clock.initialMs);
        CHECK_EQUAL(0LL, r.clock.incrementMs);
    }
    {
        const MatchSpecParseResult r = parseMatchSpecText("5m+3s");
        CHECK_TRUE(r.ok);
        CHECK_FALSE(r.hasVariant);
        CHECK_TRUE(r.clock.present);
        CHECK_TRUE(r.clock.timed);
        CHECK_EQUAL(300000LL, r.clock.initialMs);
        CHECK_EQUAL(3000LL, r.clock.incrementMs);
    }
    {
        const MatchSpecParseResult r = parseMatchSpecText("10m+0");
        CHECK_TRUE(r.ok);
        CHECK_FALSE(r.hasVariant);
        CHECK_TRUE(r.clock.present);
        CHECK_TRUE(r.clock.timed);
        CHECK_EQUAL(600000LL, r.clock.initialMs);
        CHECK_EQUAL(0LL, r.clock.incrementMs);
    }
    {
        const MatchSpecParseResult r = parseMatchSpecText("10+0");
        CHECK_TRUE(r.ok);
        CHECK_FALSE(r.hasVariant);
        CHECK_TRUE(r.clock.present);
        CHECK_TRUE(r.clock.timed);
        CHECK_EQUAL(600000LL, r.clock.initialMs);
        CHECK_EQUAL(0LL, r.clock.incrementMs);
    }
    {
        const MatchSpecParseResult r = parseMatchSpecText("2P_3B,10m+0s");
        CHECK_TRUE(r.ok);
        CHECK_TRUE(r.hasVariant);
        CHECK_EQUAL("2P", r.variant.mode);
        CHECK_EQUAL(3, r.variant.bases);
        CHECK_FALSE(r.variant.superProngs);
        CHECK_FALSE(r.variant.edgeless);
        CHECK_TRUE(r.clock.present);
        CHECK_TRUE(r.clock.timed);
        CHECK_EQUAL(600000LL, r.clock.initialMs);
        CHECK_EQUAL(0LL, r.clock.incrementMs);
    }
    {
        const MatchSpecParseResult r = parseMatchSpecText("(2p_3b_sped, 10M+0S).");
        CHECK_TRUE(r.ok);
        CHECK_TRUE(r.hasVariant);
        CHECK_EQUAL("2P", r.variant.mode);
        CHECK_EQUAL(3, r.variant.bases);
        CHECK_TRUE(r.variant.superProngs);
        CHECK_TRUE(r.variant.edgeless);
        CHECK_TRUE(r.clock.present);
        CHECK_TRUE(r.clock.timed);
        CHECK_EQUAL(600000LL, r.clock.initialMs);
        CHECK_EQUAL(0LL, r.clock.incrementMs);
    }
    {
        const MatchSpecParseResult r = parseMatchSpecText("timed 10m+0s");
        CHECK_TRUE(r.ok);
        CHECK_TRUE(r.clock.present);
        CHECK_TRUE(r.clock.timed);
        CHECK_EQUAL(600000LL, r.clock.initialMs);
        CHECK_EQUAL(0LL, r.clock.incrementMs);
    }
    {
        const MatchSpecParseResult r = parseMatchSpecText("@botA play @botB 2P_3B timed 10m+0s");
        CHECK_TRUE(r.ok);
        CHECK_TRUE(r.hasVariant);
        CHECK_TRUE(r.clock.present);
        CHECK_TRUE(r.clock.timed);
        CHECK_EQUAL(600000LL, r.clock.initialMs);
        CHECK_EQUAL(0LL, r.clock.incrementMs);
    }
    {
        const MatchSpecParseResult r = parseMatchSpecText("untimed");
        CHECK_TRUE(r.ok);
        CHECK_FALSE(r.hasVariant);
        CHECK_TRUE(r.clock.present);
        CHECK_FALSE(r.clock.timed);
        CHECK_EQUAL(0LL, r.clock.initialMs);
        CHECK_EQUAL(0LL, r.clock.incrementMs);
    }
    {
        const MatchSpecParseResult r = parseMatchSpecText("2P_3B 2P_3B");
        CHECK_TRUE(r.ok);
        CHECK_TRUE(r.hasVariant);
        CHECK_EQUAL("2P", r.variant.mode);
        CHECK_EQUAL(3, r.variant.bases);
        CHECK_FALSE(r.clock.present);
    }
}

TEST(OctiBotMatchSpecParseTest, AbsentAndInertInputs) {
    const std::vector<std::string> inertInputs = {
        "",
        "   \t\r\n\v\f,,,  ",
        "@bot-alpha-1",
        "#g-20261203-6842",
        "g-20261203-6842",
        "(@botA): (#g-20261203-6842), [g-20261203-6842]!",
        "@botA play a second match with @botB",
        "2p 1b 3b 1-base 3-base 4-player classic superprongs edgeless"
    };
    for (const std::string &in : inertInputs) {
        const MatchSpecParseResult r = parseMatchSpecText(in);
        CHECK_TRUE_TEXT(r.ok, ("Expected ok=true for inert input: " + in + " err=" + r.error).c_str());
        CHECK_TRUE(r.error.empty());
        CHECK_FALSE_TEXT(r.hasVariant, ("Expected hasVariant=false for: " + in).c_str());
        CHECK_FALSE_TEXT(r.clock.present, ("Expected clock.present=false for: " + in).c_str());
    }
}

TEST(OctiBotMatchSpecParseTest, BoundaryRangesAndLengthCap) {
    {
        const MatchSpecParseResult r = parseMatchSpecText("1m+0s");
        CHECK_TRUE(r.ok);
        CHECK_TRUE(r.clock.present);
        CHECK_TRUE(r.clock.timed);
        CHECK_EQUAL(60000LL, r.clock.initialMs);
        CHECK_EQUAL(0LL, r.clock.incrementMs);
    }
    {
        const MatchSpecParseResult r = parseMatchSpecText("1440m+3600s");
        CHECK_TRUE(r.ok);
        CHECK_TRUE(r.clock.present);
        CHECK_TRUE(r.clock.timed);
        CHECK_EQUAL(86400000LL, r.clock.initialMs);
        CHECK_EQUAL(3600000LL, r.clock.incrementMs);
    }
    {
        const MatchSpecParseResult r = parseMatchSpecText("1441m+0s");
        CHECK_FALSE(r.ok);
        CHECK_FALSE(r.error.empty());
        CHECK_TRUE(r.error.size() <= 160);
    }
    {
        const MatchSpecParseResult r = parseMatchSpecText("0m+0s");
        CHECK_FALSE(r.ok);
        CHECK_FALSE(r.error.empty());
        CHECK_TRUE(r.error.size() <= 160);
    }
    {
        const MatchSpecParseResult r = parseMatchSpecText("10m+3601s");
        CHECK_FALSE(r.ok);
        CHECK_FALSE(r.error.empty());
        CHECK_TRUE(r.error.size() <= 160);
    }
    {
        const MatchSpecParseResult r = parseMatchSpecText("99999999999999999999m+0s");
        CHECK_FALSE(r.ok);
        CHECK_FALSE(r.error.empty());
        CHECK_TRUE(r.error.size() <= 160);
    }
    {
        const std::string spaces4096(4096, ' ');
        const MatchSpecParseResult r = parseMatchSpecText(spaces4096);
        CHECK_TRUE(r.ok);
        CHECK_TRUE(r.error.empty());
        CHECK_FALSE(r.hasVariant);
        CHECK_FALSE(r.clock.present);
    }
    {
        const std::string spaces4097(4097, ' ');
        const MatchSpecParseResult r = parseMatchSpecText(spaces4097);
        CHECK_FALSE(r.ok);
        CHECK_FALSE(r.error.empty());
        CHECK_TRUE(r.error.size() <= 160);
    }
}

TEST(OctiBotMatchSpecParseTest, FaultFailClosedCases) {
    const std::vector<std::string> malformedPlusCases = {
        "10m+",
        "10m+5x",
        "+5s",
        "-5m+0s",
        "-10+0",
        "10m+-5s",
        "30s+5s",
        "10+0s",
        "(10m+abc)"
    };
    for (const std::string &in : malformedPlusCases) {
        const MatchSpecParseResult r = parseMatchSpecText(in);
        CHECK_FALSE_TEXT(r.ok, ("Expected ok=false for malformed plus token: " + in).c_str());
        CHECK_FALSE(r.error.empty());
        CHECK_TRUE(r.error.size() <= 160);
        CHECK_TRUE_TEXT(r.error.find("use e.g. 10m+0s") != std::string::npos,
                        ("Expected 'use e.g. 10m+0s' in error for: " + in + " got: " + r.error).c_str());
    }

    const std::vector<std::string> spacedPlusAndProseCases = {
        "10m + 0s",
        "10 + 0",
        "timed",
        "@botA play @botB timed 10",
        "timed untimed",
        "10 minutes",
        "1 minute",
        "30 seconds",
        "0 increment",
        "@concierge set up @bot-alpha-1 vs @bot-beta-2, 2P 3-base classic, timed 10 minutes + 0 increment, 1 game"
    };
    for (const std::string &in : spacedPlusAndProseCases) {
        const MatchSpecParseResult r = parseMatchSpecText(in);
        CHECK_FALSE_TEXT(r.ok, ("Expected ok=false for prose/spaced clock: " + in).c_str());
        CHECK_FALSE(r.error.empty());
        CHECK_TRUE(r.error.size() <= 160);
    }

    const std::vector<std::string> bareDurationCases = {
        "10m",
        "0m",
        "-5m",
        "30s",
        "600s",
        "10min",
        "10mins",
        "10minute",
        "10minutes",
        "30sec",
        "30secs",
        "30second",
        "30seconds",
        "1h",
        "2hr",
        "2hrs",
        "1hour",
        "2hours",
        "600000ms"
    };
    for (const std::string &in : bareDurationCases) {
        const MatchSpecParseResult r = parseMatchSpecText(in);
        CHECK_FALSE_TEXT(r.ok, ("Expected ok=false for bare duration: " + in).c_str());
        CHECK_FALSE(r.error.empty());
        CHECK_TRUE(r.error.size() <= 160);
        CHECK_TRUE_TEXT(r.error.find("use e.g. 10m+0s") != std::string::npos,
                        ("Expected 'use e.g. 10m+0s' in error for: " + in + " got: " + r.error).c_str());
    }

    const std::vector<std::string> conflictCases = {
        "10m+0s 5m+0s",
        "10m+0s 10m+0s",
        "untimed 10m+0s",
        "10m+0s untimed",
        "untimed untimed",
        "2P_3B 2P_1B",
        "2P_3B OFK",
        "2P_3B 2P_3B_SP"
    };
    for (const std::string &in : conflictCases) {
        const MatchSpecParseResult r = parseMatchSpecText(in);
        CHECK_FALSE_TEXT(r.ok, ("Expected ok=false for conflict input: " + in).c_str());
        CHECK_FALSE(r.error.empty());
        CHECK_TRUE(r.error.size() <= 160);
    }
}

TEST(OctiBotMatchSpecParseTest, ApplyMatchSpecToOverrideAndFormatClockLabel) {
    // 1. Both variant and timed clock present
    {
        BotMatchOverride ov;
        ov.targetPlayerHandle = "peer_bot";
        const MatchSpecParseResult spec = parseMatchSpecText("2P_1B_SPED 5m+3s");
        CHECK_TRUE(spec.ok);
        applyMatchSpecToOverride(spec, ov);
        CHECK_EQUAL("peer_bot", ov.targetPlayerHandle);
        CHECK_EQUAL("2P", ov.hostMode);
        CHECK_EQUAL(1, ov.hostBases);
        CHECK_TRUE(ov.hasHostSuperProngs);
        CHECK_TRUE(ov.hostSuperProngs);
        CHECK_TRUE(ov.hasHostEdgeless);
        CHECK_TRUE(ov.hostEdgeless);
        CHECK_TRUE(ov.hasHostTimeControl);
        CHECK_TRUE(ov.hostTimeControlEnabled);
        CHECK_TRUE(ov.hasHostInitialMs);
        CHECK_EQUAL(300000LL, ov.hostInitialMs);
        CHECK_TRUE(ov.hasHostIncrementMs);
        CHECK_EQUAL(3000LL, ov.hostIncrementMs);
    }

    // 2. Pre-set hostMode="OFK" survives when !spec.hasVariant
    {
        BotMatchOverride ov;
        ov.hostMode = "OFK";
        ov.hostBases = 1;
        const MatchSpecParseResult spec = parseMatchSpecText("10m+0s");
        CHECK_TRUE(spec.ok);
        CHECK_FALSE(spec.hasVariant);
        applyMatchSpecToOverride(spec, ov);
        CHECK_EQUAL("OFK", ov.hostMode);
        CHECK_EQUAL(1, ov.hostBases);
        CHECK_TRUE(ov.hasHostTimeControl);
        CHECK_TRUE(ov.hostTimeControlEnabled);
        CHECK_TRUE(ov.hasHostInitialMs);
        CHECK_EQUAL(600000LL, ov.hostInitialMs);
        CHECK_TRUE(ov.hasHostIncrementMs);
        CHECK_EQUAL(0LL, ov.hostIncrementMs);
    }

    // 3. untimed clears pre-set hasHostInitialMs/hasHostIncrementMs while setting hasHostTimeControl=true, hostTimeControlEnabled=false
    {
        BotMatchOverride ov;
        ov.hasHostTimeControl = true;
        ov.hostTimeControlEnabled = true;
        ov.hasHostInitialMs = true;
        ov.hostInitialMs = 600000;
        ov.hasHostIncrementMs = true;
        ov.hostIncrementMs = 5000;
        const MatchSpecParseResult spec = parseMatchSpecText("untimed");
        CHECK_TRUE(spec.ok);
        applyMatchSpecToOverride(spec, ov);
        CHECK_TRUE(ov.hasHostTimeControl);
        CHECK_FALSE(ov.hostTimeControlEnabled);
        CHECK_FALSE(ov.hasHostInitialMs);
        CHECK_EQUAL(0LL, ov.hostInitialMs);
        CHECK_FALSE(ov.hasHostIncrementMs);
        CHECK_EQUAL(0LL, ov.hostIncrementMs);
    }

    // 4. formatClockLabel cases
    CHECK_EQUAL("10m+0s", formatClockLabel(true, 600000, 0));
    CHECK_EQUAL("5m+3s", formatClockLabel(true, 300000, 3000));
    CHECK_EQUAL("90s+2s", formatClockLabel(true, 90000, 2000));
    CHECK_EQUAL("500ms+0ms", formatClockLabel(true, 500, 0));
    CHECK_EQUAL("1ms+0ms", formatClockLabel(true, 1, 0));
    CHECK_EQUAL("60000ms+500ms", formatClockLabel(true, 60000, 500));
    CHECK_EQUAL("0ms+0ms", formatClockLabel(true, INT64_MIN, -5));
    CHECK_EQUAL("untimed", formatClockLabel(false, 600000, 5000));
}

TEST(OctiBotMatchSpecParseTest, RapidCheckProperties) {
    // Property 1: Round trip for all M in [1, 1440], S in [0, 3600]
    const bool roundTripOk = rc::check(
        "OctiBotMatchSpec timed M m + S s round trip",
        []() {
            const int m = *rc::gen::inRange(1, 1441);
            const int s = *rc::gen::inRange(0, 3601);
            const std::string token = std::to_string(m) + "m+" + std::to_string(s) + "s";
            const MatchSpecParseResult res = parseMatchSpecText(token);
            RC_ASSERT(res.ok);
            RC_ASSERT(res.error.empty());
            RC_ASSERT(res.clock.present);
            RC_ASSERT(res.clock.timed);
            RC_ASSERT(res.clock.initialMs == static_cast<std::int64_t>(m) * 60000LL);
            RC_ASSERT(res.clock.incrementMs == static_cast<std::int64_t>(s) * 1000LL);
            RC_ASSERT(formatClockLabel(res.clock.timed, res.clock.initialMs, res.clock.incrementMs) == token);
        });
    CHECK_TRUE(roundTripOk);

    // Property 2: Total function over arbitrary byte strings (empty, embedded NUL, punctuation, up to 64 KiB)
    const bool totalFnOk = rc::check(
        "OctiBotMatchSpec parseMatchSpecText is a total function over arbitrary bytes up to 64 KiB",
        []() {
            const int mode = *rc::gen::inRange(0, 4);
            std::string input;
            if (mode == 0) {
                input = *rc::gen::arbitrary<std::string>();
            } else if (mode == 1) {
                // Embedded NUL and arbitrary bytes
                const std::vector<char> bytes = *rc::gen::container<std::vector<char>>(rc::gen::arbitrary<char>());
                input.assign(bytes.begin(), bytes.end());
                if (!input.empty()) {
                    input[input.size() / 2] = '\0';
                } else {
                    input.push_back('\0');
                }
            } else if (mode == 2) {
                // Around 4096 boundary
                const int len = *rc::gen::inRange(4090, 4110);
                const char fill = *rc::gen::element(' ', 'a', '+', '0', '\0');
                input.assign(static_cast<std::size_t>(len), fill);
            } else {
                // Up to 64 KiB
                const int len = *rc::gen::inRange(4097, 65537);
                const char fill = *rc::gen::element(' ', 'x', '9', '+', ',');
                input.assign(static_cast<std::size_t>(len), fill);
            }
            const MatchSpecParseResult res = parseMatchSpecText(input);
            RC_ASSERT(res.ok == res.error.empty());
            if (!res.ok) {
                RC_ASSERT(res.error.size() <= 160);
            }
        });
    CHECK_TRUE(totalFnOk);

    // Property 3: Inert alpha words
    const bool inertWordsOk = rc::check(
        "OctiBotMatchSpec inert alpha tokens produce ok && !clock.present && !hasVariant",
        []() {
            const int len = *rc::gen::inRange(1, 24);
            std::string word;
            word.reserve(static_cast<std::size_t>(len));
            for (int i = 0; i < len; ++i) {
                const char c = static_cast<char>(*rc::gen::inRange(static_cast<int>('a'), static_cast<int>('z') + 1));
                word.push_back(c);
            }
            RC_PRE(word != "ofk" &&
                   word != "untimed" &&
                   word != "timed" &&
                   word != "minute" &&
                   word != "minutes" &&
                   word != "seconds" &&
                   word != "increment");
            RC_PRE(!isValidOctiVariantCode(word));

            const MatchSpecParseResult res = parseMatchSpecText(word);
            RC_ASSERT(res.ok);
            RC_ASSERT(res.error.empty());
            RC_ASSERT(!res.clock.present);
            RC_ASSERT(!res.hasVariant);
        });
    CHECK_TRUE(inertWordsOk);
}

// ============================================================================
// Parameterized Draw Variables, Robot-vs-Robot Max Plies & OFK Policy Parity
// ============================================================================

namespace {

struct ObservedBoardDrawState {
    int plyCount = -1;
    int basePlyCount = -1;
    int totalPlies = -1;
    int noProgressPlies = -1;
    int noProgressDrawLimit = -1;
    int maxPliesPerGame = -1;
};

class DrawVarsSpyAgent : public StockAlphaBetaAgent {
public:
    using StockAlphaBetaAgent::StockAlphaBetaAgent;

    std::mutex mu;
    std::vector<ObservedBoardDrawState> calls;

    std::string computeMove(const OctiBoard &board,
                            const GameViewData &game,
                            int mySeat,
                            std::int64_t remainingClockMs,
                            BotMoveTelemetry *outTelemetry = nullptr) override {
        if (const OctiGame *g = board.getGame()) {
            ObservedBoardDrawState obs;
            obs.plyCount = game.plyCount;
            obs.basePlyCount = g->getBasePlyCount();
            obs.totalPlies = g->getTotalPlies();
            obs.noProgressPlies = g->getNoProgressPlies();
            obs.noProgressDrawLimit = g->getNoProgressDrawLimit();
            obs.maxPliesPerGame = g->getMaxPliesPerGame();
            std::lock_guard<std::mutex> lock(mu);
            calls.push_back(obs);
        }
        return StockAlphaBetaAgent::computeMove(
            board, game, mySeat, remainingClockMs, outTelemetry);
    }
};

} // namespace

TEST_GROUP(OctiBotDrawVarsAndMaxPliesSdkTest) {
    std::unique_ptr<TestServerEnv> env;

    void setup() override {
        env = std::make_unique<TestServerEnv>();
        CHECK_TRUE(env->port > 0);
    }

    void teardown() override {
        env.reset();
    }
};

TEST(OctiBotDrawVarsAndMaxPliesSdkTest, OfkAcceptBasesExemptionInPolicy) {
    OctiBotConfigStore cfg;
    cfg.set("accept_modes", "2P, OFK, 4P");
    cfg.set("accept_bases", "3");
    OctiBotPolicyEngine policy(cfg);

    TableSummaryInfo tOfk;
    tOfk.roomId = "r-ofk";
    tOfk.mode = "OFK";
    tOfk.bases = 1;
    tOfk.allowRobots = true;
    tOfk.phase = "WAITING_FOR_PLAYERS";
    tOfk.seatsTotal = 2;
    tOfk.seatsFilled = 1;
    CHECK_TRUE(policy.isTableCompatible(tOfk, "owner_a", "bot_a"));

    TableSummaryInfo t4p = tOfk;
    t4p.roomId = "r-4p";
    t4p.mode = "4P";
    t4p.seatsTotal = 4;
    CHECK_TRUE(policy.isTableCompatible(t4p, "owner_a", "bot_a"));

    TableSummaryInfo t2p1b = tOfk;
    t2p1b.roomId = "r-2p1b";
    t2p1b.mode = "2P";
    t2p1b.bases = 1;
    CHECK_FALSE(policy.isTableCompatible(t2p1b, "owner_a", "bot_a"));

    OctiBotRunner runner(std::make_unique<StockAlphaBetaAgent>(cfg), cfg);
    std::string reason;
    OctiVariantSpec ofkSpec;
    ofkSpec.mode = "OFK";
    ofkSpec.bases = 1;
    CHECK_TRUE_TEXT(runner.checkPolicyAndAgentSupportsVariant(ofkSpec, reason), reason.c_str());

    OctiVariantSpec spec2p1b;
    spec2p1b.mode = "2P";
    spec2p1b.bases = 1;
    CHECK_FALSE(runner.checkPolicyAndAgentSupportsVariant(spec2p1b, reason));
}

TEST(OctiBotDrawVarsAndMaxPliesSdkTest, RunnerPropagatesDrawVarsBasePlyCountAndMaxPliesDraw) {
    auto owner = loginTestHuman(*env, "sub-drawvars-sdk-owner", "drawvars_sdk_owner");
    CHECK_TRUE(owner.profile.playerId > 0);

    auto r1 = env->store.createRobot(owner.profile.playerId, "drawvars_bot_a", "DrawVars Bot A");
    auto r2 = env->store.createRobot(owner.profile.playerId, "drawvars_bot_b", "DrawVars Bot B");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(r1.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(r2.status));

    auto makeBotCfg = [&](const std::string &name, const std::string &token) {
        OctiBotConfigStore c;
        c.set("server_host", "127.0.0.1");
        c.set("server_port", std::to_string(env->port));
        c.set("robot_name", name);
        c.set("bot_token", token);
        c.set("table_behavior", "idle");
        c.set("verbosity", "0");
        c.set("min_move_think_ms", "0");
        c.set("max_search_depth", "2");
        c.set("time_budget_ms", "50");
        c.set("announce_move_search_chat", "false");
        return c;
    };

    OctiBotConfigStore cfgA = makeBotCfg("drawvars_bot_a", r1.rawToken);
    OctiBotConfigStore cfgB = makeBotCfg("drawvars_bot_b", r2.rawToken);

    auto agentAUPtr = std::make_unique<DrawVarsSpyAgent>(cfgA);
    auto agentBUPtr = std::make_unique<DrawVarsSpyAgent>(cfgB);
    DrawVarsSpyAgent *spyA = agentAUPtr.get();
    DrawVarsSpyAgent *spyB = agentBUPtr.get();

    OctiBotRunner runnerA(std::move(agentAUPtr), cfgA);
    OctiBotRunner runnerB(std::move(agentBUPtr), cfgB);
    std::string err;
    CHECK_TRUE_TEXT(runnerA.connectAndAuthenticate(err), err.c_str());
    CHECK_TRUE_TEXT(runnerB.connectAndAuthenticate(err), err.c_str());
    runnerA.start();
    runnerB.start();

    // 1. Custom unrated Robot-vs-Robot table with no_progress_draw = 0 and max_plies_per_game = 4
    CreateTableRequest customReq;
    customReq.mode = "2P";
    customReq.bases = 3;
    customReq.rated = false;
    customReq.allowRobots = true;
    customReq.seat = 1;
    customReq.noProgressDraw = 0;
    customReq.maxPliesPerGame = 4;

    std::string roomId;
    int seatA = 0;
    CHECK_TRUE_TEXT(runnerA.hostRoomWithRequest(customReq, roomId, seatA, err), err.c_str());
    CHECK_EQUAL(1, seatA);

    OctiNetworkClient humanClient;
    humanClient.setEndpoint("127.0.0.1", env->port);
    humanClient.setSessionToken(owner.sessionToken);

    auto lobbyRes = humanClient.fetchLobbyState();
    CHECK_TRUE(lobbyRes.ok);
    bool foundTable = false;
    for (const auto &tbl : lobbyRes.data.tables) {
        if (tbl.roomId == roomId) {
            foundTable = true;
            CHECK_EQUAL(0, tbl.noProgressDraw);
            CHECK_EQUAL(4, tbl.maxPliesPerGame);
        }
    }
    CHECK_TRUE(foundTable);

    int seatB = 0;
    CHECK_TRUE_TEXT(runnerB.joinRoomById(roomId, 2, seatB, err), err.c_str());
    CHECK_EQUAL(2, seatB);

    GameViewData finalGv;
    for (int i = 0; i < 200; ++i) {
        auto gvRes = humanClient.fetchGameView(roomId);
        if (gvRes.ok && gvRes.data.phase == "FINISHED") {
            finalGv = gvRes.data;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    CHECK_EQUAL("FINISHED", finalGv.phase);
    CHECK_EQUAL("DRAW", finalGv.result);
    CHECK_EQUAL("MAX_PLIES_DRAW", finalGv.termination);
    CHECK_EQUAL(4, finalGv.plyCount);
    CHECK_EQUAL(0, finalGv.noProgressDraw);
    CHECK_EQUAL(4, finalGv.maxPliesPerGame);

    {
        std::lock_guard<std::mutex> lockA(spyA->mu);
        std::lock_guard<std::mutex> lockB(spyB->mu);
        CHECK_EQUAL(static_cast<std::size_t>(2u), spyA->calls.size());
        CHECK_EQUAL(static_cast<std::size_t>(2u), spyB->calls.size());
        CHECK_EQUAL(0, spyA->calls[0].plyCount);
        CHECK_EQUAL(0, spyA->calls[0].basePlyCount);
        CHECK_EQUAL(0, spyA->calls[0].totalPlies);
        CHECK_EQUAL(0, spyA->calls[0].noProgressDrawLimit);
        CHECK_EQUAL(4, spyA->calls[0].maxPliesPerGame);

        CHECK_EQUAL(1, spyB->calls[0].plyCount);
        CHECK_EQUAL(1, spyB->calls[0].basePlyCount);
        CHECK_EQUAL(1, spyB->calls[0].totalPlies);
        CHECK_EQUAL(0, spyB->calls[0].noProgressDrawLimit);
        CHECK_EQUAL(4, spyB->calls[0].maxPliesPerGame);

        CHECK_EQUAL(2, spyA->calls[1].plyCount);
        CHECK_EQUAL(2, spyA->calls[1].basePlyCount);
        CHECK_EQUAL(2, spyA->calls[1].totalPlies);

        CHECK_EQUAL(3, spyB->calls[1].plyCount);
        CHECK_EQUAL(3, spyB->calls[1].basePlyCount);
        CHECK_EQUAL(3, spyB->calls[1].totalPlies);
    }

    // 2. Rated Human-vs-Robot table defaults to maxPliesPerGame == 0 and noProgressDraw == 30
    (void) runnerA.leaveRoomById(roomId, err);
    (void) runnerB.leaveRoomById(roomId, err);
    {
        std::lock_guard<std::mutex> lockA(spyA->mu);
        spyA->calls.clear();
    }

    CreateTableRequest humanReq;
    humanReq.mode = "2P";
    humanReq.bases = 3;
    humanReq.rated = true;
    humanReq.allowRobots = true;
    humanReq.seat = 1;
    auto humanTbl = humanClient.createTable(humanReq);
    CHECK_TRUE(humanTbl.ok);
    const std::string humanRoomId = humanTbl.data.roomId;
    CHECK_TRUE_TEXT(runnerA.joinRoomById(humanRoomId, 2, seatA, err), err.c_str());

    auto hGv = humanClient.fetchGameView(humanRoomId);
    CHECK_TRUE(hGv.ok);
    CHECK_EQUAL(30, hGv.data.noProgressDraw);
    CHECK_EQUAL(0, hGv.data.maxPliesPerGame);
    OctiBoard hb(GAME_MODE_2, false, false, GAME_BASES_3);
    hb.fromPositionString(hGv.data.fen);
    const auto hMoves = hb.getGame()->generateLegalMoves();
    CHECK_FALSE(hMoves.empty());
    CHECK_TRUE(humanClient.submitMove(humanRoomId, hMoves.front().asString()).ok);

    bool sawHumanBotTurn = false;
    for (int i = 0; i < 120; ++i) {
        {
            std::lock_guard<std::mutex> lockA(spyA->mu);
            if (!spyA->calls.empty()) {
                CHECK_EQUAL(1, spyA->calls[0].plyCount);
                CHECK_EQUAL(1, spyA->calls[0].basePlyCount);
                CHECK_EQUAL(1, spyA->calls[0].totalPlies);
                CHECK_EQUAL(30, spyA->calls[0].noProgressDrawLimit);
                CHECK_EQUAL(0, spyA->calls[0].maxPliesPerGame);
                sawHumanBotTurn = true;
                break;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }
    CHECK_TRUE(sawHumanBotTurn);

    runnerA.stop();
    runnerB.stop();
}

// ============================================================================
// Host Resource Group SDK Hooks, Waiting-Room Cleanup & Fail-Open READY Join
// ============================================================================

namespace {

class PreConnectGroupFleetRunner : public OctiBotFleetRunner {
public:
    explicit PreConnectGroupFleetRunner(std::string rg)
        : targetRg(std::move(rg))
    {
    }

    std::string targetRg;
    int prepareCalls = 0;
    std::size_t sawCandidateCount = 0;
    bool allUnauthenticatedInPrepare = true;

protected:
    void prepareRunnersBeforeConnect(
        const std::vector<std::unique_ptr<OctiBotRunner>> &candidates) override
    {
        ++prepareCalls;
        sawCandidateCount = candidates.size();
        for (const auto &r : candidates) {
            if (!r) {
                continue;
            }
            if (r->networkClient().isAuthenticated() ||
                !r->networkClient().robotLeaseId().empty()) {
                allUnauthenticatedInPrepare = false;
            }
            r->setResourceGroup(targetRg);
        }
    }
};

class LifecycleHookSpyRunner : public OctiBotRunner {
public:
    using OctiBotRunner::OctiBotRunner;

    std::atomic<bool> blockCasualAdmissions{false};
    std::atomic<int> canCommitDeniedCount{0};
    std::atomic<int> beforeCommitDeniedCount{0};

    mutable std::mutex hookMutex;
    std::set<std::string> adoptedRooms;
    std::vector<std::string> forceAdoptedHistory;
    std::vector<std::string> closedOrLeftHistory;
    std::vector<std::string> matchReleasedHistory;

    bool canCommitToMatch(const std::string &roomId,
                          const std::string &actionKind,
                          std::string &outDeclineReason) const override
    {
        (void) actionKind;
        if (blockCasualAdmissions.load()) {
            {
                std::lock_guard<std::mutex> lock(hookMutex);
                if (!roomId.empty() && adoptedRooms.count(roomId) > 0) {
                    outDeclineReason.clear();
                    return true;
                }
            }
            const_cast<std::atomic<int> &>(canCommitDeniedCount).fetch_add(1);
            outDeclineReason = "Host resource group saturated by fail-open casual match";
            return false;
        }
        outDeclineReason.clear();
        return true;
    }

    bool hasClosedOrLeft(const std::string &roomId) const
    {
        std::lock_guard<std::mutex> lock(hookMutex);
        for (const auto &id : closedOrLeftHistory) {
            if (id == roomId) {
                return true;
            }
        }
        return false;
    }

    bool hasReleased(const std::string &roomId) const
    {
        std::lock_guard<std::mutex> lock(hookMutex);
        for (const auto &id : matchReleasedHistory) {
            if (id == roomId) {
                return true;
            }
        }
        return false;
    }

    bool hasForceAdopted(const std::string &roomId) const
    {
        std::lock_guard<std::mutex> lock(hookMutex);
        for (const auto &id : forceAdoptedHistory) {
            if (id == roomId) {
                return true;
            }
        }
        return false;
    }

protected:
    bool onBeforeCommitMatch(const std::string &roomId,
                             std::string &outDeclineReason) override
    {
        if (blockCasualAdmissions.load()) {
            {
                std::lock_guard<std::mutex> lock(hookMutex);
                if (!roomId.empty() && adoptedRooms.count(roomId) > 0) {
                    outDeclineReason.clear();
                    return true;
                }
            }
            beforeCommitDeniedCount.fetch_add(1);
            outDeclineReason = "Host resource group saturated by fail-open casual match";
            return false;
        }
        outDeclineReason.clear();
        return true;
    }

    void onForceAdoptInProgressMatch(const std::string &roomId) override
    {
        if (!roomId.empty()) {
            std::lock_guard<std::mutex> lock(hookMutex);
            adoptedRooms.insert(roomId);
            forceAdoptedHistory.push_back(roomId);
        }
    }

    void onRoomClosedOrLeft(const std::string &roomId) override
    {
        std::lock_guard<std::mutex> lock(hookMutex);
        closedOrLeftHistory.push_back(roomId);
    }

    void onMatchReleased(const std::string &roomId) override
    {
        std::lock_guard<std::mutex> lock(hookMutex);
        if (roomId.empty()) {
            adoptedRooms.clear();
        } else {
            adoptedRooms.erase(roomId);
        }
        matchReleasedHistory.push_back(roomId);
    }

    bool shouldStandUpAndUnhostWaitingRoom(const std::string &roomId) const override
    {
        if (!blockCasualAdmissions.load()) {
            return false;
        }
        std::lock_guard<std::mutex> lock(hookMutex);
        return roomId.empty() || adoptedRooms.count(roomId) == 0;
    }

    bool isAutonomousMatchmakingPaused() const override
    {
        return blockCasualAdmissions.load();
    }
};

} // namespace

TEST_GROUP(ResourceGroupSdk) {
    std::unique_ptr<TestServerEnv> env;

    void setup() override
    {
        env = std::make_unique<TestServerEnv>();
        CHECK_TRUE(env->port > 0);
    }

    void teardown() override
    {
        env.reset();
    }
};

TEST(ResourceGroupSdk, BoundaryConfigExpandUserPathAndEmptyResourceGroupWireOmission) {
    // 1. Verify OctiBotConfigStore::expandUserPath & directory loadFile guard parity
    CHECK_EQUAL("", OctiBotConfigStore::expandUserPath(""));
    CHECK_EQUAL("/etc/octibot.conf", OctiBotConfigStore::expandUserPath("/etc/octibot.conf"));
    CHECK_EQUAL("~otheruser/octibot.conf",
                OctiBotConfigStore::expandUserPath("~otheruser/octibot.conf"));
    const char *homeEnv = std::getenv("HOME");
    if (homeEnv && *homeEnv) {
        std::string expectedHome(homeEnv);
        CHECK_EQUAL(expectedHome, OctiBotConfigStore::expandUserPath("~"));
        std::string expectedSub = (expectedHome.back() == '/')
            ? (expectedHome + "sub/octibot.conf")
            : (expectedHome + "/sub/octibot.conf");
        CHECK_EQUAL(expectedSub, OctiBotConfigStore::expandUserPath("~/sub/octibot.conf"));
    }
    {
        OctiBotConfigStore dirStore;
        std::string dirErr;
        CHECK_FALSE(dirStore.loadFile(env->dir, dirErr));
        CHECK_TRUE(dirErr.find("directory") != std::string::npos);
    }

    // 2. Wire-level check: empty resourceGroup() omits "resource_group" JSON key
    //    and X-Octi-Resource-Group header across connect, heartbeat, and REST calls
    std::mutex wireMu;
    std::vector<nlohmann::json> connectBodies;
    std::vector<bool> connectHadHeader;
    std::vector<nlohmann::json> hbBodies;
    std::vector<std::string> hbHeaders;
    std::vector<std::string> tablesHeaders;

    httplib::Server spySrv;
    spySrv.Post("/api/v1/robots/connect",
                [&](const httplib::Request &req, httplib::Response &res) {
                    {
                        std::lock_guard<std::mutex> lock(wireMu);
                        connectBodies.push_back(nlohmann::json::parse(req.body));
                        connectHadHeader.push_back(req.has_header("X-Octi-Resource-Group"));
                    }
                    nlohmann::json resp = {
                        {"ok", true},
                        {"lease_id", "lease-wire-spy-1"},
                        {"robot_uuid", "ruuid-wire-spy"},
                        {"handle", "wire_spy_bot"},
                        {"owner_uuid", "ouuid-wire-spy"},
                        {"owner_handle", "wire_spy_owner"}
                    };
                    res.set_content(resp.dump(), "application/json");
                });
    spySrv.Post("/api/v1/lobby/presence/heartbeat",
                [&](const httplib::Request &req, httplib::Response &res) {
                    {
                        std::lock_guard<std::mutex> lock(wireMu);
                        hbBodies.push_back(nlohmann::json::parse(req.body));
                        hbHeaders.push_back(req.has_header("X-Octi-Resource-Group")
                                                ? req.get_header_value("X-Octi-Resource-Group")
                                                : std::string());
                    }
                    res.set_content("{\"ok\":true,\"online_count\":1,\"idle_sec\":0}",
                                    "application/json");
                });
    spySrv.Get("/api/v1/tables",
               [&](const httplib::Request &req, httplib::Response &res) {
                   {
                       std::lock_guard<std::mutex> lock(wireMu);
                       tablesHeaders.push_back(
                           req.has_header("X-Octi-Resource-Group")
                               ? req.get_header_value("X-Octi-Resource-Group")
                               : std::string());
                   }
                   res.set_content("{\"ok\":true,\"tables\":[]}", "application/json");
               });

    const int spyPort = spySrv.bind_to_any_port("127.0.0.1");
    CHECK_TRUE(spyPort > 0);
    std::thread spyThread([&]() { spySrv.listen_after_bind(); });

    const std::string kFakeToken =
        "octi_bot_1111111111111111111111111111111111111111111111111111111111111111";
    OctiBotConfigStore spyCfg;
    spyCfg.set("server_host", "127.0.0.1");
    spyCfg.set("server_port", std::to_string(spyPort));
    spyCfg.set("robot_name", "wire_spy_bot");
    spyCfg.set("bot_token", kFakeToken);
    spyCfg.set("table_behavior", "idle");
    spyCfg.set("verbosity", "0");

    OctiBotRunner runner(std::make_unique<StockAlphaBetaAgent>(spyCfg), spyCfg);
    CHECK_EQUAL("", runner.resourceGroup());

    std::string err;
    CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
    PresenceHeartbeatRequest hbReq;
    hbReq.activity = "IN_LOBBY";
    CHECK_TRUE(runner.networkClient().sendPresenceHeartbeat(hbReq).ok);
    CHECK_TRUE(runner.networkClient().listTables(false).ok);

    // Set non-empty resource group, verify emission, then clear back to "" and verify omission
    const std::string kTestRg = "rg_0123456789abcdef0123456789abcdef";
    runner.setResourceGroup(kTestRg);
    CHECK_EQUAL(kTestRg, runner.resourceGroup());
    CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
    CHECK_TRUE(runner.networkClient().sendPresenceHeartbeat(hbReq).ok);
    CHECK_TRUE(runner.networkClient().listTables(false).ok);

    runner.setResourceGroup("");
    CHECK_EQUAL("", runner.resourceGroup());
    CHECK_TRUE(runner.networkClient().sendPresenceHeartbeat(hbReq).ok);
    CHECK_TRUE(runner.networkClient().listTables(false).ok);

    spySrv.stop();
    if (spyThread.joinable()) {
        spyThread.join();
    }

    {
        std::lock_guard<std::mutex> lock(wireMu);
        CHECK_EQUAL(static_cast<std::size_t>(2u), connectBodies.size());
        CHECK_FALSE(connectBodies[0].contains("resource_group"));
        CHECK_FALSE(connectHadHeader[0]);
        CHECK_TRUE(connectBodies[1].contains("resource_group"));
        CHECK_EQUAL(kTestRg, connectBodies[1]["resource_group"].get<std::string>());

        CHECK_EQUAL(static_cast<std::size_t>(3u), hbBodies.size());
        CHECK_FALSE(hbBodies[0].contains("resource_group"));
        CHECK_EQUAL("", hbHeaders[0]);
        CHECK_TRUE(hbBodies[1].contains("resource_group"));
        CHECK_EQUAL(kTestRg, hbBodies[1]["resource_group"].get<std::string>());
        CHECK_EQUAL(kTestRg, hbHeaders[1]);
        CHECK_FALSE(hbBodies[2].contains("resource_group"));
        CHECK_EQUAL("", hbHeaders[2]);

        CHECK_EQUAL(static_cast<std::size_t>(3u), tablesHeaders.size());
        CHECK_EQUAL("", tablesHeaders[0]);
        CHECK_EQUAL(kTestRg, tablesHeaders[1]);
        CHECK_EQUAL("", tablesHeaders[2]);
    }
}

TEST(ResourceGroupSdk, NominalFleetPrepareBeforeConnectAndTableClosedInstantWake) {
    auto owner = loginTestHuman(*env, "sub-rg-sdk-nom-owner", "rg_sdk_owner");
    auto extOwner = loginTestHuman(*env, "sub-rg-sdk-ext-owner", "rg_ext_owner");
    CHECK_TRUE(owner.profile.playerId > 0);
    CHECK_TRUE(extOwner.profile.playerId > 0);

    auto rSibHost = env->store.createRobot(owner.profile.playerId, "rg_sib_host", "RG Sib Host");
    auto rSibTour = env->store.createRobot(owner.profile.playerId, "rg_sib_tour", "RG Sib Tour");
    auto rClone1 = env->store.createRobot(owner.profile.playerId, "rg_clone_1", "RG Clone 1");
    auto rClone2 = env->store.createRobot(owner.profile.playerId, "rg_clone_2", "RG Clone 2");
    auto rExtOpp = env->store.createRobot(extOwner.profile.playerId, "rg_ext_opp", "RG Ext Opp");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rSibHost.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rSibTour.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rClone1.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rClone2.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rExtOpp.status));

    const int64_t sibHostActorId = makeRobotActorId(rSibHost.robot.robotId);
    const int64_t sibTourActorId = makeRobotActorId(rSibTour.robot.robotId);
    const int64_t clone1ActorId = makeRobotActorId(rClone1.robot.robotId);
    const int64_t clone2ActorId = makeRobotActorId(rClone2.robot.robotId);
    const int64_t extOppActorId = makeRobotActorId(rExtOpp.robot.robotId);

    // 1. Verify startProfiles calls prepareRunnersBeforeConnect on all candidates BEFORE auth
    const std::string kSharedRg = "rg_aaaa1111bbbb2222cccc3333dddd4444";
    std::ostringstream confOss;
    confOss << "server_host = 127.0.0.1\n"
            << "server_port = " << env->port << "\n"
            << "verbosity = 0\n"
            << "min_move_think_ms = 0\n"
            << "max_search_depth = 1\n"
            << "time_budget_ms = 40\n"
            << "announce_move_search_chat = false\n"
            << "\n[rg_sib_host]\n"
            << "robot_name = rg_sib_host\n"
            << "bot_token = " << rSibHost.rawToken << "\n"
            << "table_behavior = host_only\n"
            << "host_seat = A\n"
            << "\n[rg_sib_tour]\n"
            << "robot_name = rg_sib_tour\n"
            << "bot_token = " << rSibTour.rawToken << "\n"
            << "table_behavior = idle\n";

    OctiBotConfigStore fleetCfg;
    std::string err;
    CHECK_TRUE_TEXT(fleetCfg.parseString(confOss.str(), err), err.c_str());

    PreConnectGroupFleetRunner fleet(kSharedRg);
    CHECK_TRUE(fleet.startProfiles(fleetCfg, {"rg_sib_host", "rg_sib_tour"}));
    CHECK_EQUAL(1, fleet.prepareCalls);
    CHECK_EQUAL(static_cast<std::size_t>(2u), fleet.sawCandidateCount);
    CHECK_TRUE(fleet.allUnauthenticatedInPrepare);
    CHECK_EQUAL(static_cast<std::size_t>(2u), fleet.runners().size());
    CHECK_EQUAL(kSharedRg, env->rooms->robotResourceGroupOf(sibHostActorId));
    CHECK_EQUAL(kSharedRg, env->rooms->robotResourceGroupOf(sibTourActorId));

    // Also verify startClones calls prepareRunnersBeforeConnect before connectAndAuthenticate
    const std::string kCloneRg = "rg_eeee5555ffff66660000777711118888";
    std::ostringstream cloneOss;
    cloneOss << "server_host = 127.0.0.1\n"
             << "server_port = " << env->port << "\n"
             << "verbosity = 0\n"
             << "bot_token_rg_clone_1 = " << rClone1.rawToken << "\n"
             << "bot_token_rg_clone_2 = " << rClone2.rawToken << "\n"
             << "\n[clone_base]\n"
             << "table_behavior = idle\n";
    OctiBotConfigStore cloneCfg;
    CHECK_TRUE_TEXT(cloneCfg.parseString(cloneOss.str(), err), err.c_str());

    PreConnectGroupFleetRunner cloneFleet(kCloneRg);
    CHECK_TRUE(cloneFleet.startClones(cloneCfg, "clone_base", 2));
    CHECK_EQUAL(1, cloneFleet.prepareCalls);
    CHECK_EQUAL(static_cast<std::size_t>(2u), cloneFleet.sawCandidateCount);
    CHECK_TRUE(cloneFleet.allUnauthenticatedInPrepare);
    CHECK_EQUAL(kCloneRg, env->rooms->robotResourceGroupOf(clone1ActorId));
    CHECK_EQUAL(kCloneRg, env->rooms->robotResourceGroupOf(clone2ActorId));
    cloneFleet.stop();

    // Start external opponent bot
    OctiBotConfigStore extCfg;
    extCfg.set("server_host", "127.0.0.1");
    extCfg.set("server_port", std::to_string(env->port));
    extCfg.set("robot_name", "rg_ext_opp");
    extCfg.set("bot_token", rExtOpp.rawToken);
    extCfg.set("table_behavior", "idle");
    extCfg.set("verbosity", "0");
    extCfg.set("min_move_think_ms", "0");
    extCfg.set("max_search_depth", "1");
    extCfg.set("time_budget_ms", "40");
    extCfg.set("announce_move_search_chat", "false");
    OctiBotRunner extRunner(std::make_unique<StockAlphaBetaAgent>(extCfg), extCfg);
    CHECK_TRUE_TEXT(extRunner.connectAndAuthenticate(err), err.c_str());
    extRunner.start();

    OctiBotRunner *sibHostRunner = fleet.runners()[0].get();
    OctiBotRunner *sibTourRunner = fleet.runners()[1].get();

    // 2. Wait for sibHostRunner to host its casual waiting room AND enter the 5000ms SSE sleep
    for (int i = 0; i < 120; ++i) {
        if (!sibHostRunner->currentRoomId().empty() &&
            sibHostRunner->currentPhase() == "WAITING_FOR_PLAYERS" &&
            sibHostRunner->networkClient().isLobbyEventStreamActive() &&
            sibHostRunner->networkClient().isGameEventStreamActive() &&
            sibTourRunner->networkClient().isLobbyEventStreamActive()) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    const std::string casualWaitRoom = sibHostRunner->currentRoomId();
    CHECK_FALSE(casualWaitRoom.empty());
    CHECK_EQUAL("WAITING_FOR_PLAYERS", sibHostRunner->currentPhase());
    // Let sibHostRunner settle into waitForLoopWake(5000)
    std::this_thread::sleep_for(std::chrono::milliseconds(80));

    // 3. Spawn tournament match for sibTour vs extOpp -> server atomically deletes casualWaitRoom
    //    and emits TABLE_CLOSED on lobby SSE; sibHostRunner MUST wake and return to IDLE < 800ms
    GameTableConfig tCfg;
    tCfg.mode = GAME_MODE_2;
    tCfg.bases = GAME_BASES_3;
    tCfg.timeControl.enabled = true;
    tCfg.timeControl.initialMs = 180000;
    tCfg.timeControl.incrementMs = 5000;
    tCfg.isTournamentRoom = true;
    tCfg.tournamentId = 301;
    tCfg.tournamentSlug = "rg-sdk-nominal";
    tCfg.tournamentTitle = "RG SDK Nominal";
    tCfg.tournamentRound = 1;
    tCfg.tournamentMatchId = "r1-m1";

    const auto wakeStart = std::chrono::steady_clock::now();
    RoomResult tRes = env->rooms->createTournamentRoom(tCfg, sibTourActorId, extOppActorId);
    CHECK_EQUAL(static_cast<int>(RoomCode::OK), static_cast<int>(tRes.code));
    CHECK_FALSE(tRes.roomId.empty());

    bool returnedIdleFast = false;
    std::int64_t elapsedIdleMs = 0;
    for (int i = 0; i < 60; ++i) {
        if (sibHostRunner->currentRoomId().empty() &&
            sibHostRunner->currentPhase() == "IDLE") {
            elapsedIdleMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - wakeStart).count();
            returnedIdleFast = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    CHECK_TRUE_TEXT(returnedIdleFast,
                    "Sibling runner did not wake immediately on self-room TABLE_CLOSED SSE");
    CHECK_TRUE_TEXT(elapsedIdleMs < 800,
                    ("TABLE_CLOSED wake took too long: " + std::to_string(elapsedIdleMs) + "ms").c_str());
    CHECK_EQUAL(0, sibHostRunner->currentSeat());

    extRunner.stop();
    fleet.stop();
}

TEST(ResourceGroupSdk, BoundaryHostOnlyAndSaturatedFailOpenReadyTournamentJoin) {
    auto owner = loginTestHuman(*env, "sub-rg-sdk-ready-owner", "rg_ready_owner");
    auto humanOpp = loginTestHuman(*env, "sub-rg-sdk-ready-human", "rg_ready_human");
    auto otherHuman = loginTestHuman(*env, "sub-rg-sdk-other-human", "rg_other_human");
    CHECK_TRUE(owner.profile.playerId > 0);
    CHECK_TRUE(humanOpp.profile.playerId > 0);
    CHECK_TRUE(otherHuman.profile.playerId > 0);

    auto rAssigned = env->store.createRobot(owner.profile.playerId, "rg_host_only_bot", "RG HostOnly Bot");
    auto rUnrelated = env->store.createRobot(owner.profile.playerId, "rg_other_bot", "RG Other Bot");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rAssigned.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rUnrelated.status));

    const int64_t assignedBotActorId = makeRobotActorId(rAssigned.robot.robotId);
    const int64_t unrelatedBotActorId = makeRobotActorId(rUnrelated.robot.robotId);

    OctiNetworkClient humanOppClient;
    humanOppClient.setEndpoint("127.0.0.1", env->port);
    humanOppClient.setSessionToken(humanOpp.sessionToken);

    OctiNetworkClient otherHumanClient;
    otherHumanClient.setEndpoint("127.0.0.1", env->port);
    otherHumanClient.setSessionToken(otherHuman.sessionToken);

    // Create an unrelated casual WAITING_FOR_PLAYERS table that host_only / saturated bot MUST NOT join
    CreateTableRequest casualReq;
    casualReq.mode = "2P";
    casualReq.bases = 3;
    casualReq.rated = false;
    casualReq.allowRobots = true;
    casualReq.seat = 1;
    auto casualTbl = otherHumanClient.createTable(casualReq);
    CHECK_TRUE(casualTbl.ok);
    const std::string casualRoomId = casualTbl.data.roomId;

    // Create an unassigned READY tournament room (assigned to unrelatedBot vs otherHuman)
    GameTableConfig tCfgOther;
    tCfgOther.mode = GAME_MODE_2;
    tCfgOther.bases = GAME_BASES_3;
    tCfgOther.timeControl.enabled = true;
    tCfgOther.timeControl.initialMs = 180000;
    tCfgOther.timeControl.incrementMs = 5000;
    tCfgOther.isTournamentRoom = true;
    tCfgOther.tournamentId = 302;
    tCfgOther.tournamentSlug = "rg-sdk-ready";
    tCfgOther.tournamentTitle = "RG SDK Ready";
    tCfgOther.tournamentRound = 1;
    tCfgOther.tournamentMatchId = "r1-other";
    RoomResult otherTourRes = env->rooms->createTournamentRoom(
        tCfgOther, unrelatedBotActorId, otherHuman.profile.playerId);
    CHECK_EQUAL(static_cast<int>(RoomCode::OK), static_cast<int>(otherTourRes.code));
    const std::string otherTourRoomId = otherTourRes.roomId;

    // Configure host_only runner; first connect briefly to seed exclPlayer = humanOpp via casual leave
    OctiBotConfigStore cfg;
    cfg.set("server_host", "127.0.0.1");
    cfg.set("server_port", std::to_string(env->port));
    cfg.set("robot_name", "rg_host_only_bot");
    cfg.set("bot_token", rAssigned.rawToken);
    cfg.set("table_behavior", "host_only");
    cfg.set("host_seat", "A");
    cfg.set("verbosity", "0");
    cfg.set("min_move_think_ms", "0");
    cfg.set("max_search_depth", "1");
    cfg.set("time_budget_ms", "40");
    cfg.set("tournament_post_game_linger_sec", "0");
    cfg.set("announce_move_search_chat", "false");

    LifecycleHookSpyRunner runner(std::make_unique<StockAlphaBetaAgent>(cfg), cfg);
    std::string err;
    CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
    {
        auto seedTbl = humanOppClient.createTable(casualReq);
        CHECK_TRUE(seedTbl.ok);
        int joinedSeedSeat = 0;
        CHECK_TRUE_TEXT(runner.joinRoomById(seedTbl.data.roomId, 2, joinedSeedSeat, err), err.c_str());
        // Leaving a room with humanOpp seated stamps _excludedPlayerHandle = humanOpp for 60s
        LeaveRoomResult lr = runner.leaveRoomWithOptions(seedTbl.data.roomId, true, true);
        CHECK_TRUE(lr.ok);
        humanOppClient.leaveTable(seedTbl.data.roomId);
    }
    // Stop SSE streams and disconnect robot temporarily so createTournamentRoom spawns an UNSEATED READY room
    runner.networkClient().stopEventStreams();
    CHECK_TRUE(runner.networkClient().disconnectRobot().ok);

    GameTableConfig tCfgAssigned = tCfgOther;
    tCfgAssigned.tournamentMatchId = "r1-assigned";
    RoomResult assignedTourRes = env->rooms->createTournamentRoom(
        tCfgAssigned,
        assignedBotActorId,
        humanOpp.profile.playerId,
        CasualDeferralPolicy::FAIL_OPEN_ALL_CASUAL);
    CHECK_EQUAL(static_cast<int>(RoomCode::OK), static_cast<int>(assignedTourRes.code));
    CHECK_FALSE(assignedTourRes.gameStarted);
    const std::string assignedTourRoomId = assignedTourRes.roomId;

    // Seat humanOpp in Seat 2 of assignedTourRoomId so exclPlayer is actively seated on the board!
    CHECK_TRUE(humanOppClient.joinTable(assignedTourRoomId, 2).ok);

    // Block all casual admissions (simulating sibling fail-open casual saturation) and reconnect runner
    runner.blockCasualAdmissions.store(true);
    CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
    runner.start();

    bool joinedAssignedReady = false;
    for (int i = 0; i < 120; ++i) {
        auto gv = humanOppClient.fetchGameView(assignedTourRoomId);
        if (gv.ok && gv.data.phase == "IN_PROGRESS" &&
            runner.currentRoomId() == assignedTourRoomId) {
            joinedAssignedReady = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK_TRUE_TEXT(joinedAssignedReady,
                    "host_only saturated runner failed to join assigned READY tournament room");
    CHECK_TRUE(runner.hasForceAdopted(assignedTourRoomId));
    CHECK_FALSE(runner.hasForceAdopted(otherTourRoomId));
    CHECK_FALSE(runner.hasForceAdopted(casualRoomId));
    CHECK_EQUAL(0, runner.beforeCommitDeniedCount.load());

    // Finish the tournament game via human resignation and confirm clean release back to IDLE
    CHECK_TRUE(humanOppClient.resignGame(assignedTourRoomId).ok);
    CHECK_TRUE(humanOppClient.leaveTable(assignedTourRoomId).ok);

    bool releasedAfterFinish = false;
    for (int i = 0; i < 120; ++i) {
        if (runner.currentRoomId().empty() &&
            runner.currentPhase() == "IDLE" &&
            runner.hasReleased(assignedTourRoomId)) {
            releasedAfterFinish = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK_TRUE_TEXT(releasedAfterFinish,
                    "Runner did not release assigned tournament match cleanly after completion");

    runner.stop();
}

TEST(ResourceGroupSdk, FaultInjectionDetachedNonHostFourPlayerCasualWaitingRoomReleasesToLobby) {
    auto owner = loginTestHuman(*env, "sub-rg-sdk-4p-owner", "rg_4p_owner");
    auto humanHost = loginTestHuman(*env, "sub-rg-sdk-4p-human", "rg_4p_human");
    auto extOwner = loginTestHuman(*env, "sub-rg-sdk-4p-ext", "rg_4p_ext");
    CHECK_TRUE(owner.profile.playerId > 0);
    CHECK_TRUE(humanHost.profile.playerId > 0);
    CHECK_TRUE(extOwner.profile.playerId > 0);

    auto rSib4P = env->store.createRobot(owner.profile.playerId, "rg_sib_4p", "RG Sib 4P");
    auto rSibTour = env->store.createRobot(owner.profile.playerId, "rg_sib_4p_tour", "RG Sib 4P Tour");
    auto rExt = env->store.createRobot(extOwner.profile.playerId, "rg_ext_4p_tour", "RG Ext 4P Tour");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rSib4P.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rSibTour.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rExt.status));

    const int64_t sibTourActorId = makeRobotActorId(rSibTour.robot.robotId);
    const int64_t extActorId = makeRobotActorId(rExt.robot.robotId);

    // Test BOTH a third-party human-hosted 4P room AND an owner-hosted 4P room!
    for (int hostCase = 0; hostCase < 2; ++hostCase) {
        const std::string kRg = (hostCase == 0)
            ? "rg_44440000111122223333444455556666"
            : "rg_777788889999aaaabbbbccccddddeeee";

        OctiNetworkClient hostClient;
        hostClient.setEndpoint("127.0.0.1", env->port);
        hostClient.setSessionToken(hostCase == 0 ? humanHost.sessionToken : owner.sessionToken);

        CreateTableRequest req4P;
        req4P.mode = "4P";
        req4P.bases = 1;
        req4P.rated = false;
        req4P.allowRobots = true;
        req4P.seat = 1;
        auto tbl4P = hostClient.createTable(req4P);
        CHECK_TRUE(tbl4P.ok);
        const std::string room4P = tbl4P.data.roomId;

        auto makeCfg = [&](const std::string &name,
                           const std::string &tok,
                           const std::string &beh) {
            OctiBotConfigStore c;
            c.set("server_host", "127.0.0.1");
            c.set("server_port", std::to_string(env->port));
            c.set("robot_name", name);
            c.set("bot_token", tok);
            c.set("table_behavior", beh);
            c.set("verbosity", "0");
            c.set("min_move_think_ms", "0");
            c.set("max_search_depth", "1");
            c.set("time_budget_ms", "40");
            c.set("announce_move_search_chat", "false");
            return c;
        };

        OctiBotConfigStore cfgSib4P = makeCfg("rg_sib_4p", rSib4P.rawToken, "join_only");
        OctiBotConfigStore cfgSibTour = makeCfg("rg_sib_4p_tour", rSibTour.rawToken, "idle");
        OctiBotConfigStore cfgExt = makeCfg("rg_ext_4p_tour", rExt.rawToken, "idle");

        LifecycleHookSpyRunner runnerSib4P(
            std::make_unique<StockAlphaBetaAgent>(cfgSib4P), cfgSib4P);
        OctiBotRunner runnerSibTour(
            std::make_unique<StockAlphaBetaAgent>(cfgSibTour), cfgSibTour);
        OctiBotRunner runnerExt(
            std::make_unique<StockAlphaBetaAgent>(cfgExt), cfgExt);

        runnerSib4P.setResourceGroup(kRg);
        runnerSibTour.setResourceGroup(kRg);

        std::string err;
        CHECK_TRUE_TEXT(runnerSib4P.connectAndAuthenticate(err), err.c_str());
        CHECK_TRUE_TEXT(runnerSibTour.connectAndAuthenticate(err), err.c_str());
        CHECK_TRUE_TEXT(runnerExt.connectAndAuthenticate(err), err.c_str());

        runnerSib4P.start();
        runnerSibTour.start();
        runnerExt.start();

        // Wait for runnerSib4P to join Seat 2 of the human-hosted 4P WAITING_FOR_PLAYERS room
        bool seatedIn4P = false;
        for (int i = 0; i < 120; ++i) {
            if (runnerSib4P.currentRoomId() == room4P &&
                runnerSib4P.currentPhase() == "WAITING_FOR_PLAYERS" &&
                runnerSib4P.currentSeat() > 0 &&
                runnerSib4P.networkClient().isGameEventStreamActive()) {
                seatedIn4P = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        CHECK_TRUE_TEXT(seatedIn4P, "Sibling bot did not join 4P casual waiting room");

        // Spawn tournament match for runnerSibTour vs runnerExt:
        // Server detaches runnerSib4P from room4P while keeping room4P alive for the human host!
        GameTableConfig tCfg;
        tCfg.mode = GAME_MODE_2;
        tCfg.bases = GAME_BASES_3;
        tCfg.timeControl.enabled = true;
        tCfg.timeControl.initialMs = 180000;
        tCfg.timeControl.incrementMs = 5000;
        tCfg.isTournamentRoom = true;
        tCfg.tournamentId = 303 + hostCase;
        tCfg.tournamentSlug = "rg-sdk-4p-fault";
        tCfg.tournamentTitle = "RG SDK 4P Fault";
        tCfg.tournamentRound = 1;
        tCfg.tournamentMatchId = (hostCase == 0) ? "r1-m1" : "r1-m2";

        RoomResult tRes = env->rooms->createTournamentRoom(tCfg, sibTourActorId, extActorId);
        CHECK_EQUAL(static_cast<int>(RoomCode::OK), static_cast<int>(tRes.code));
        CHECK_FALSE(tRes.roomId.empty());

        // Verify room4P still exists on server in WAITING_FOR_PLAYERS with only the human seated
        auto gv4P = hostClient.fetchGameView(room4P);
        CHECK_TRUE(gv4P.ok);
        CHECK_EQUAL("WAITING_FOR_PLAYERS", gv4P.data.phase);

        // Verify runnerSib4P cleans up foundSeat == 0 && !isHost, invokes hooks, stops game SSE & returns to IDLE
        bool detachedCleanly = false;
        for (int i = 0; i < 120; ++i) {
            if (runnerSib4P.currentRoomId().empty() &&
                runnerSib4P.currentPhase() == "IDLE" &&
                runnerSib4P.currentSeat() == 0 &&
                !runnerSib4P.networkClient().isGameEventStreamActive() &&
                runnerSib4P.hasClosedOrLeft(room4P) &&
                runnerSib4P.hasReleased(room4P)) {
                detachedCleanly = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        CHECK_TRUE_TEXT(detachedCleanly,
                        "Detached sibling remained stuck on human-hosted 4P casual waiting room");
        CHECK_TRUE(runnerSib4P.networkClient().isLobbyEventStreamActive());

        // Clean up active tournament room and 4P waiting room before next hostCase iteration
        (void) runnerSibTour.leaveRoomById(tRes.roomId, err);
        (void) runnerExt.leaveRoomById(tRes.roomId, err);
        (void) hostClient.purgeTable(room4P);
        (void) hostClient.leaveTable(room4P);

        runnerSib4P.stop();
        runnerSibTour.stop();
        runnerExt.stop();
    }
}

// ============================================================================
// Envelope 2: Traffic Reduction, Single-Flight SSE-Seq Coalescing & Poll Tests
// ============================================================================

namespace {

template <typename BaseRunner>
class TrafficProbeRunnerT : public BaseRunner {
public:
    using BaseRunner::BaseRunner;

    ApiResult<std::vector<TableSummaryInfo>> probeListTablesCoalesced(bool forceFresh) const
    {
        return this->listTablesCoalesced(forceFresh);
    }

    void triggerLobbyWakeForTest(bool markRoomDirty, bool markLobbyDirty)
    {
        this->wakeLoop(markRoomDirty, markLobbyDirty);
    }

    int waitingLoopEvaluations() const
    {
        return _waitingLoopEvals.load();
    }

    void resetWaitingLoopEvaluations()
    {
        _waitingLoopEvals.store(0);
    }

protected:
    bool shouldStandUpAndUnhostWaitingRoom(const std::string &roomId) const override
    {
        _waitingLoopEvals.fetch_add(1);
        return BaseRunner::shouldStandUpAndUnhostWaitingRoom(roomId);
    }

private:
    mutable std::atomic<int> _waitingLoopEvals{0};
};

struct WireSpyOctiServer {
    struct RegisteredBot {
        std::string token;
        std::string robotUuid;
        std::string handle;
        std::string ownerUuid = "ouuid-traffic-owner";
        std::string ownerHandle = "traffic_owner";
    };

    struct RoomRecord {
        std::string roomId;
        std::string mode = "2P";
        int bases = 3;
        bool superProngs = false;
        bool edgeless = false;
        std::string phase = "WAITING_FOR_PLAYERS";
        bool allowRobots = false;
        bool isTournamentRoom = false;
        bool isExhibitionRoom = false;
        std::string hostUuid;
        std::string hostHandle;
        int turnSeat = 1;
        int plyCount = 0;
        std::string fen = "2:3:0:0:P:A:-:0:4,0,12,0:4,0,12,0:A33,A53,B37,B57";
        struct SeatEntry {
            int seat = 1;
            std::string handle;
            std::string playerUuid;
            std::string robotUuid;
            bool isRobot = false;
            bool connected = true;
        };
        std::vector<SeatEntry> seats;
    };

    struct SseSubscriber {
        std::string token;
        std::string roomId;
        std::deque<std::string> frames;
        bool closeRequested = false;
    };

    httplib::Server srv;
    std::thread srvThread;
    int port = 0;

    mutable std::mutex mu;
    std::condition_variable sseCv;
    std::atomic<bool> stopping{false};

    std::map<std::string, RegisteredBot> botsByToken;
    std::map<std::string, RoomRecord> rooms;
    int nextRoomNum = 1;
    std::int64_t latestLobbySeq = 1;

    std::atomic<int> listTablesHits{0};
    std::atomic<int> listTablesDelayMs{0};
    std::atomic<int> nextListTablesStatus{200};
    std::atomic<int> retryAfterSec{0};
    std::atomic<int> challengesHits{0};
    std::atomic<int> nextChallengesStatus{200};
    std::atomic<int> lobbyStateHits{0};
    std::atomic<int> gameView429Remaining{0};
    std::atomic<int> lobbyStreamConnects{0};
    std::atomic<int> gameStreamConnects{0};
    std::atomic<bool> rejectLobbySseConnect{false};
    std::int64_t roomSeq = 1;
    std::atomic<bool> allowCreateTable{true};
    std::atomic<bool> rejectGameSseConnect{false};
    std::atomic<int> headToHeadStatus{200};
    std::atomic<int> headToHeadHits{0};
    std::atomic<int> resignHits{0};
    std::vector<std::pair<std::string, std::string>> recordedMoves;
    std::vector<std::pair<std::string, std::string>> recordedGameChats;
    std::map<std::string, int> gameViewHitsByRoom;

    std::vector<std::shared_ptr<SseSubscriber>> lobbySubs;
    std::vector<std::shared_ptr<SseSubscriber>> gameSubs;

    static std::string extractBearerToken(const httplib::Request &req)
    {
        if (!req.has_header("Authorization")) {
            return "";
        }
        const std::string auth = req.get_header_value("Authorization");
        if (auth.rfind("Bearer ", 0) == 0) {
            return auth.substr(7);
        }
        return auth;
    }

    static nlohmann::json roomToTableSummaryJson(const RoomRecord &r)
    {
        nlohmann::json seatsJson = nlohmann::json::array();
        std::vector<std::string> players;
        int filled = 0;
        const int totalSeats = (r.mode == "4P") ? 4 : 2;
        for (int s = 1; s <= totalSeats; ++s) {
            const RoomRecord::SeatEntry *found = nullptr;
            for (const auto &se : r.seats) {
                if (se.seat == s && !se.handle.empty()) {
                    found = &se;
                    break;
                }
            }
            if (found) {
                ++filled;
                players.push_back(found->handle);
                seatsJson.push_back({
                    {"seat", s},
                    {"occupied", true},
                    {"handle", found->handle},
                    {"player_uuid", found->playerUuid},
                    {"robot_uuid", found->robotUuid},
                    {"is_robot", found->isRobot},
                    {"connected", found->connected},
                    {"rating", 1500}
                });
            } else {
                seatsJson.push_back({
                    {"seat", s},
                    {"occupied", false},
                    {"handle", ""},
                    {"player_uuid", ""},
                    {"is_robot", false},
                    {"connected", false},
                    {"rating", 1500}
                });
            }
        }
        return {
            {"room_id", r.roomId},
            {"mode", r.mode},
            {"bases", r.bases},
            {"super_prongs", r.superProngs},
            {"edgeless", r.edgeless},
            {"phase", r.phase},
            {"allow_robots", r.allowRobots},
            {"is_tournament_room", r.isTournamentRoom},
            {"is_exhibition_room", r.isExhibitionRoom},
            {"host_uuid", r.hostUuid},
            {"host_handle", r.hostHandle},
            {"seats_total", totalSeats},
            {"seats_filled", filled},
            {"seats", seatsJson},
            {"players", players}
        };
    }

    static nlohmann::json roomToGameViewJson(const RoomRecord &r)
    {
        nlohmann::json j = roomToTableSummaryJson(r);
        j["live"] = true;
        j["turn_seat"] = r.turnSeat;
        j["ply_count"] = r.plyCount;
        j["fen"] = r.fen;
        j["moves"] = nlohmann::json::array();
        return j;
    }

    WireSpyOctiServer()
    {
        srv.new_task_queue = [] { return new httplib::ThreadPool(24); };

        srv.Post("/api/v1/robots/connect",
                 [this](const httplib::Request &req, httplib::Response &res) {
                     const std::string tok = extractBearerToken(req);
                     RegisteredBot bot;
                     {
                         std::lock_guard<std::mutex> lock(mu);
                         auto it = botsByToken.find(tok);
                         if (it != botsByToken.end()) {
                             bot = it->second;
                         } else {
                             bot.token = tok;
                             bot.robotUuid = "ruuid-auto";
                             bot.handle = "auto_bot";
                         }
                     }
                     nlohmann::json resp = {
                         {"ok", true},
                         {"lease_id", "lease-" + bot.handle},
                         {"robot_uuid", bot.robotUuid},
                         {"handle", bot.handle},
                         {"description", "Traffic test bot"},
                         {"owner_uuid", bot.ownerUuid},
                         {"owner_handle", bot.ownerHandle},
                         {"active_room_id", ""},
                         {"games_played", 0},
                         {"wins", 0},
                         {"losses", 0},
                         {"draws", 0}
                     };
                     res.set_content(resp.dump(), "application/json");
                 });

        srv.Post("/api/v1/robots/disconnect",
                 [](const httplib::Request &, httplib::Response &res) {
                     res.set_content("{\"ok\":true}", "application/json");
                 });

        srv.Get("/api/v1/health",
                [](const httplib::Request &, httplib::Response &res) {
                    nlohmann::json resp = {
                        {"ok", true},
                        {"status", "ok"},
                        {"version", "1.0.0"},
                        {"arena_policy", {
                            {"robot_max_plies_2p_3b", OCTI_ROBOT_MAX_PLIES_2P_3B},
                            {"robot_max_plies_2p_1b", OCTI_ROBOT_MAX_PLIES_2P_1B},
                            {"robot_max_plies_4p", OCTI_ROBOT_MAX_PLIES_4P},
                            {"robot_max_plies_ofk", OCTI_ROBOT_MAX_PLIES_OFK},
                            {"no_progress_draw_plies_2p", OCTI_NO_PROGRESS_DRAW_PLIES_2P},
                            {"no_progress_draw_plies_4p", OCTI_NO_PROGRESS_DRAW_PLIES_4P},
                            {"min_rated_resign_plies_casual", OCTI_MIN_RATED_RESIGN_PLIES_CASUAL},
                            {"min_rated_resign_plies_tournament_2seat",
                             OCTI_MIN_RATED_RESIGN_PLIES_TOURNAMENT_2SEAT},
                            {"arena_rated_pair_cap_24h", OCTI_ARENA_RATED_PAIR_CAP_24H},
                            {"arena_rated_quartet_cap_24h", OCTI_ARENA_RATED_QUARTET_CAP_24H}
                        }}
                    };
                    res.set_content(resp.dump(), "application/json");
                });

        srv.Get("/api/v1/archive/head-to-head",
                [this](const httplib::Request &req, httplib::Response &res) {
                    headToHeadHits.fetch_add(1);
                    const int st = headToHeadStatus.load();
                    if (st != 200) {
                        res.status = st;
                        res.set_content("{\"ok\":false,\"error\":\"H2H_UNAVAILABLE\"}",
                                        "application/json");
                        return;
                    }
                    const std::string opp = req.has_param("opponent")
                        ? req.get_param_value("opponent")
                        : "opp-uuid";
                    const std::string var = req.has_param("variant")
                        ? req.get_param_value("variant")
                        : "2P_3B";
                    nlohmann::json resp = {
                        {"ok", true},
                        {"actor", {{"uuid", "ruuid-self"}, {"handle", "self"}, {"is_robot", true}}},
                        {"opponent", {{"uuid", opp}, {"handle", "opp"}, {"is_robot", true}}},
                        {"variant", var},
                        {"elo_pool", 2},
                        {"overall", {{"games", 4}, {"wins", 3}, {"losses", 1}, {"draws", 0}}},
                        {"requested_variant", {
                            {"variant", var}, {"games", 4}, {"wins", 3}, {"losses", 1}, {"draws", 0}
                        }},
                        {"elo_self", 1360},
                        {"elo_opp", 1200},
                        {"elo_diff", 160},
                        {"recent_rated_pair_games_24h", 2},
                        {"pair_cap", 4}
                    };
                    res.set_content(resp.dump(), "application/json");
                });

        srv.Post("/api/v1/lobby/presence/heartbeat",
                 [](const httplib::Request &, httplib::Response &res) {
                     res.set_content(
                         "{\"ok\":true,\"status\":\"IN_LOBBY\",\"activity\":\"IN_LOBBY\",\"active_sessions\":1}",
                         "application/json");
                 });

        srv.Post("/api/v1/lobby/presence/leave",
                 [](const httplib::Request &, httplib::Response &res) {
                     res.set_content("{\"ok\":true,\"online\":false,\"remaining_sessions\":0}",
                                     "application/json");
                 });

        srv.Post("/api/v1/lobby/chat",
                 [](const httplib::Request &, httplib::Response &res) {
                     res.set_content("{\"ok\":true,\"seq\":1}", "application/json");
                 });

        srv.Get("/api/v1/challenges",
                [this](const httplib::Request &, httplib::Response &res) {
                    challengesHits.fetch_add(1);
                    const int status = nextChallengesStatus.load();
                    if (status != 200) {
                        res.status = status;
                        if (status == 429) {
                            res.set_header("Retry-After",
                                           std::to_string(std::max(1, retryAfterSec.load())));
                        }
                        res.set_content("{\"ok\":false,\"error\":\"INJECTED_HTTP_ERROR\"}",
                                        "application/json");
                        return;
                    }
                    res.set_content(
                        "{\"ok\":true,\"incoming\":[],\"outgoing\":[],\"latest_lobby_seq\":1}",
                        "application/json");
                });

        srv.Get("/api/v1/lobby/state",
                [this](const httplib::Request &, httplib::Response &res) {
                    lobbyStateHits.fetch_add(1);
                    nlohmann::json tablesArr = nlohmann::json::array();
                    std::int64_t seq = 1;
                    {
                        std::lock_guard<std::mutex> lock(mu);
                        seq = latestLobbySeq;
                        for (const auto &kv : rooms) {
                            tablesArr.push_back(roomToTableSummaryJson(kv.second));
                        }
                    }
                    nlohmann::json resp = {
                        {"ok", true},
                        {"latest_seq", seq},
                        {"players", nlohmann::json::array()},
                        {"tables", tablesArr},
                        {"recent_chat", nlohmann::json::array()}
                    };
                    res.set_content(resp.dump(), "application/json");
                });

        srv.Get("/api/v1/lobby/events",
                [this](const httplib::Request &req, httplib::Response &res) {
                    if (!req.has_param("stream") || req.get_param_value("stream") != "1") {
                        res.set_content("{\"ok\":true,\"events\":[]}", "application/json");
                        return;
                    }
                    if (rejectLobbySseConnect.load()) {
                        res.status = 404;
                        res.set_content("{\"ok\":false,\"error\":\"STREAM_CLOSED\"}",
                                        "application/json");
                        return;
                    }
                    lobbyStreamConnects.fetch_add(1);
                    auto sub = std::make_shared<SseSubscriber>();
                    sub->token = extractBearerToken(req);
                    sub->frames.push_back(": connected\n\n");
                    {
                        std::lock_guard<std::mutex> lock(mu);
                        lobbySubs.push_back(sub);
                    }
                    sseCv.notify_all();

                    res.set_header("Cache-Control", "no-cache");
                    res.set_chunked_content_provider(
                        "text/event-stream",
                        [this, sub](std::size_t, httplib::DataSink &sink) -> bool {
                            std::string chunk;
                            {
                                std::unique_lock<std::mutex> lock(mu);
                                sseCv.wait_for(
                                    lock, std::chrono::milliseconds(150),
                                    [this, &sub]() {
                                        return stopping.load() || sub->closeRequested ||
                                               !sub->frames.empty();
                                    });
                                if (stopping.load()) {
                                    return false;
                                }
                                while (!sub->frames.empty()) {
                                    chunk += sub->frames.front();
                                    sub->frames.pop_front();
                                }
                                if (chunk.empty() && sub->closeRequested) {
                                    return false;
                                }
                            }
                            if (chunk.empty()) {
                                chunk = ": keepalive\n\n";
                            }
                            if (!sink.write(chunk.data(), chunk.size())) {
                                return false;
                            }
                            return !sub->closeRequested;
                        },
                        [this, sub](bool) {
                            std::lock_guard<std::mutex> lock(mu);
                            lobbySubs.erase(
                                std::remove(lobbySubs.begin(), lobbySubs.end(), sub),
                                lobbySubs.end());
                            sseCv.notify_all();
                        });
                });

        srv.Get("/api/v1/tables",
                [this](const httplib::Request &, httplib::Response &res) {
                    listTablesHits.fetch_add(1);
                    const int delay = listTablesDelayMs.load();
                    if (delay > 0) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(delay));
                    }
                    const int status = nextListTablesStatus.load();
                    if (status != 200) {
                        res.status = status;
                        if (status == 429 && retryAfterSec.load() > 0) {
                            res.set_header("Retry-After", std::to_string(retryAfterSec.load()));
                        }
                        res.set_content("{\"ok\":false,\"error\":\"INJECTED_HTTP_ERROR\"}",
                                        "application/json");
                        return;
                    }
                    nlohmann::json arr = nlohmann::json::array();
                    {
                        std::lock_guard<std::mutex> lock(mu);
                        for (const auto &kv : rooms) {
                            arr.push_back(roomToTableSummaryJson(kv.second));
                        }
                    }
                    nlohmann::json resp = {{"ok", true}, {"tables", arr}};
                    res.set_content(resp.dump(), "application/json");
                });

        srv.Post("/api/v1/tables",
                 [this](const httplib::Request &req, httplib::Response &res) {
                     if (!allowCreateTable.load()) {
                         res.status = 503;
                         res.set_content("{\"ok\":false,\"error\":\"CREATE_DISABLED\"}",
                                         "application/json");
                         return;
                     }
                     const std::string tok = extractBearerToken(req);
                     nlohmann::json body = nlohmann::json::parse(req.body, nullptr, false);
                     if (body.is_discarded()) {
                         body = nlohmann::json::object();
                     }
                     RoomRecord r;
                     int assignedSeat = body.value("seat", 1);
                     if (assignedSeat <= 0) {
                         assignedSeat = 1;
                     }
                     {
                         std::lock_guard<std::mutex> lock(mu);
                         r.roomId = "spy-room-" + std::to_string(nextRoomNum++);
                         r.mode = body.value("mode", "2P");
                         r.bases = body.value("bases", 3);
                         r.superProngs = body.value("super_prongs", false);
                         r.edgeless = body.value("edgeless", false);
                         r.allowRobots = body.value("allow_robots", false);
                         r.phase = "WAITING_FOR_PLAYERS";
                         auto it = botsByToken.find(tok);
                         if (it != botsByToken.end()) {
                             r.hostUuid = it->second.robotUuid;
                             r.hostHandle = it->second.handle;
                             RoomRecord::SeatEntry se;
                             se.seat = assignedSeat;
                             se.handle = it->second.handle;
                             se.playerUuid = it->second.robotUuid;
                             se.robotUuid = it->second.robotUuid;
                             se.isRobot = true;
                             se.connected = true;
                             r.seats.push_back(se);
                         }
                         rooms[r.roomId] = r;
                     }
                     res.status = 201;
                     nlohmann::json resp = {
                         {"ok", true},
                         {"room_id", r.roomId},
                         {"seat", assignedSeat}
                     };
                     res.set_content(resp.dump(), "application/json");
                 });

        srv.Post(R"(/api/v1/tables/([^/]+)/join)",
                 [this](const httplib::Request &req, httplib::Response &res) {
                     const std::string roomId = req.matches[1].str();
                     const std::string tok = extractBearerToken(req);
                     nlohmann::json body = nlohmann::json::parse(req.body, nullptr, false);
                     int reqSeat = body.is_object() ? body.value("seat", 0) : 0;
                     int assignedSeat = 0;
                     bool started = false;
                     {
                         std::lock_guard<std::mutex> lock(mu);
                         auto it = rooms.find(roomId);
                         if (it == rooms.end()) {
                             res.status = 404;
                             res.set_content("{\"ok\":false,\"error\":\"ERR_NOT_FOUND\"}",
                                             "application/json");
                             return;
                         }
                         RoomRecord &r = it->second;
                         auto bit = botsByToken.find(tok);
                         const std::string h = (bit != botsByToken.end()) ? bit->second.handle : "bot";
                         const std::string ruuid = (bit != botsByToken.end()) ? bit->second.robotUuid : "ruuid";
                         for (const auto &se : r.seats) {
                             if (se.handle == h) {
                                 assignedSeat = se.seat;
                                 break;
                             }
                         }
                         if (assignedSeat == 0) {
                             const int total = (r.mode == "4P") ? 4 : 2;
                             for (int s = 1; s <= total; ++s) {
                                 if (reqSeat > 0 && s != reqSeat) {
                                     continue;
                                 }
                                 bool taken = false;
                                 for (const auto &se : r.seats) {
                                     if (se.seat == s && !se.handle.empty()) {
                                         taken = true;
                                         break;
                                     }
                                 }
                                 if (!taken) {
                                     assignedSeat = s;
                                     break;
                                 }
                             }
                             if (assignedSeat > 0) {
                                 RoomRecord::SeatEntry se;
                                 se.seat = assignedSeat;
                                 se.handle = h;
                                 se.playerUuid = ruuid;
                                 se.robotUuid = ruuid;
                                 se.isRobot = true;
                                 se.connected = true;
                                 r.seats.push_back(se);
                             }
                         }
                         started = (r.phase == "IN_PROGRESS");
                     }
                     if (assignedSeat <= 0) {
                         res.status = 409;
                         res.set_content("{\"ok\":false,\"error\":\"TABLE_FULL\"}",
                                         "application/json");
                         return;
                     }
                     nlohmann::json resp = {
                         {"ok", true},
                         {"room_id", roomId},
                         {"seat", assignedSeat},
                         {"game_started", started}
                     };
                     res.set_content(resp.dump(), "application/json");
                 });

        srv.Post(R"(/api/v1/tables/([^/]+)/leave)",
                 [this](const httplib::Request &req, httplib::Response &res) {
                     const std::string roomId = req.matches[1].str();
                     const std::string tok = extractBearerToken(req);
                     {
                         std::lock_guard<std::mutex> lock(mu);
                         auto it = rooms.find(roomId);
                         if (it != rooms.end()) {
                             auto bit = botsByToken.find(tok);
                             const std::string h = (bit != botsByToken.end()) ? bit->second.handle : "";
                             auto &seats = it->second.seats;
                             seats.erase(
                                 std::remove_if(seats.begin(), seats.end(),
                                                [&](const RoomRecord::SeatEntry &se) {
                                                    return !h.empty() && se.handle == h;
                                                }),
                                 seats.end());
                             if (seats.empty() && it->second.phase == "WAITING_FOR_PLAYERS") {
                                 rooms.erase(it);
                             }
                         }
                     }
                     res.set_content("{\"ok\":true}", "application/json");
                 });

        srv.Delete(R"(/api/v1/tables/([^/]+))",
                   [this](const httplib::Request &req, httplib::Response &res) {
                       const std::string roomId = req.matches[1].str();
                       {
                           std::lock_guard<std::mutex> lock(mu);
                           rooms.erase(roomId);
                       }
                       res.set_content("{\"ok\":true}", "application/json");
                   });

        srv.Get(R"(/api/v1/games/([^/]+))",
                [this](const httplib::Request &req, httplib::Response &res) {
                    const std::string roomId = req.matches[1].str();
                    nlohmann::json viewJson;
                    bool found = false;
                    bool rateLimited = false;
                    {
                        std::lock_guard<std::mutex> lock(mu);
                        gameViewHitsByRoom[roomId] += 1;
                        int remaining = gameView429Remaining.load();
                        if (remaining > 0) {
                            gameView429Remaining.store(remaining - 1);
                            rateLimited = true;
                        }
                        auto it = rooms.find(roomId);
                        if (!rateLimited && it != rooms.end()) {
                            found = true;
                            viewJson = roomToGameViewJson(it->second);
                            viewJson["seq"] = roomSeq;
                        }
                    }
                    if (rateLimited) {
                        res.status = 429;
                        res.set_header("Retry-After", std::to_string(std::max(1, retryAfterSec.load())));
                        res.set_content("{\"ok\":false,\"error\":\"RATE_LIMITED\"}",
                                        "application/json");
                        return;
                    }
                    if (!found) {
                        res.status = 404;
                        res.set_content("{\"ok\":false,\"error\":\"ERR_NOT_FOUND\"}",
                                        "application/json");
                        return;
                    }
                    res.set_content(viewJson.dump(), "application/json");
                });

        srv.Post(R"(/api/v1/games/([^/]+)/chat)",
                 [this](const httplib::Request &req, httplib::Response &res) {
                     const std::string roomId = req.matches[1].str();
                     nlohmann::json body = nlohmann::json::parse(req.body, nullptr, false);
                     if (body.is_object()) {
                         std::lock_guard<std::mutex> lock(mu);
                         recordedGameChats.emplace_back(roomId, body.value("text", ""));
                     }
                     res.set_content("{\"ok\":true,\"seq\":1}", "application/json");
                 });

        srv.Post(R"(/api/v1/games/([^/]+)/move)",
                 [this](const httplib::Request &req, httplib::Response &res) {
                     const std::string roomId = req.matches[1].str();
                     nlohmann::json body = nlohmann::json::parse(req.body, nullptr, false);
                     const std::string mv = body.is_object() ? body.value("move", "") : "";
                     std::int64_t moveSeq = 0;
                     {
                         std::lock_guard<std::mutex> lock(mu);
                         recordedMoves.emplace_back(roomId, mv);
                         auto it = rooms.find(roomId);
                         if (it != rooms.end()) {
                             it->second.plyCount += 1;
                             it->second.turnSeat = (it->second.turnSeat == 1) ? 2 : 1;
                         }
                         moveSeq = ++roomSeq;
                     }
                     nlohmann::json resp = {
                         {"ok", true},
                         {"move", mv},
                         {"game_over", false},
                         {"seq", moveSeq}
                     };
                     res.set_content(resp.dump(), "application/json");
                 });

        srv.Post(R"(/api/v1/games/([^/]+)/resign)",
                 [this](const httplib::Request &req, httplib::Response &res) {
                     resignHits.fetch_add(1);
                     const std::string roomId = req.matches[1].str();
                     {
                         std::lock_guard<std::mutex> lock(mu);
                         auto it = rooms.find(roomId);
                         if (it != rooms.end()) {
                             it->second.phase = "FINISHED";
                         }
                     }
                     res.set_content("{\"ok\":true,\"game_over\":true,\"seq\":3}",
                                     "application/json");
                 });

        srv.Get(R"(/api/v1/games/([^/]+)/events)",
                [this](const httplib::Request &req, httplib::Response &res) {
                    const std::string roomId = req.matches[1].str();
                    if (!req.has_param("stream") || req.get_param_value("stream") != "1") {
                        res.set_content("{\"ok\":true,\"events\":[]}", "application/json");
                        return;
                    }
                    if (rejectGameSseConnect.load()) {
                        res.status = 404;
                        res.set_content("{\"ok\":false,\"error\":\"STREAM_CLOSED\"}",
                                        "application/json");
                        return;
                    }
                    gameStreamConnects.fetch_add(1);
                    auto sub = std::make_shared<SseSubscriber>();
                    sub->token = extractBearerToken(req);
                    sub->roomId = roomId;
                    sub->frames.push_back(": connected\n\n");
                    {
                        std::lock_guard<std::mutex> lock(mu);
                        gameSubs.push_back(sub);
                    }
                    sseCv.notify_all();

                    res.set_header("Cache-Control", "no-cache");
                    res.set_chunked_content_provider(
                        "text/event-stream",
                        [this, sub](std::size_t, httplib::DataSink &sink) -> bool {
                            std::string chunk;
                            {
                                std::unique_lock<std::mutex> lock(mu);
                                sseCv.wait_for(
                                    lock, std::chrono::milliseconds(150),
                                    [this, &sub]() {
                                        return stopping.load() || sub->closeRequested ||
                                               !sub->frames.empty();
                                    });
                                if (stopping.load()) {
                                    return false;
                                }
                                while (!sub->frames.empty()) {
                                    chunk += sub->frames.front();
                                    sub->frames.pop_front();
                                }
                                if (chunk.empty() && sub->closeRequested) {
                                    return false;
                                }
                            }
                            if (chunk.empty()) {
                                chunk = ": keepalive\n\n";
                            }
                            if (!sink.write(chunk.data(), chunk.size())) {
                                return false;
                            }
                            return !sub->closeRequested;
                        },
                        [this, sub](bool) {
                            std::lock_guard<std::mutex> lock(mu);
                            gameSubs.erase(
                                std::remove(gameSubs.begin(), gameSubs.end(), sub),
                                gameSubs.end());
                            sseCv.notify_all();
                        });
                });

        port = srv.bind_to_any_port("127.0.0.1");
        srvThread = std::thread([this]() { srv.listen_after_bind(); });
    }

    ~WireSpyOctiServer()
    {
        stop();
    }

    void stop()
    {
        if (!stopping.exchange(true)) {
            sseCv.notify_all();
            srv.stop();
        }
        if (srvThread.joinable()) {
            srvThread.join();
        }
    }

    void registerBot(const std::string &token,
                     const std::string &robotUuid,
                     const std::string &handle)
    {
        std::lock_guard<std::mutex> lock(mu);
        RegisteredBot b;
        b.token = token;
        b.robotUuid = robotUuid;
        b.handle = handle;
        botsByToken[token] = b;
    }

    void upsertRoom(const RoomRecord &room)
    {
        std::lock_guard<std::mutex> lock(mu);
        rooms[room.roomId] = room;
    }

    void eraseRoom(const std::string &roomId)
    {
        std::lock_guard<std::mutex> lock(mu);
        rooms.erase(roomId);
    }

    int gameViewHits(const std::string &roomId) const
    {
        std::lock_guard<std::mutex> lock(mu);
        auto it = gameViewHitsByRoom.find(roomId);
        return (it != gameViewHitsByRoom.end()) ? it->second : 0;
    }

    std::size_t connectedLobbyStreamCount() const
    {
        std::lock_guard<std::mutex> lock(mu);
        return lobbySubs.size();
    }

    std::size_t connectedGameStreamCount(const std::string &roomId) const
    {
        std::lock_guard<std::mutex> lock(mu);
        std::size_t n = 0;
        for (const auto &s : gameSubs) {
            if (roomId.empty() || s->roomId == roomId) {
                ++n;
            }
        }
        return n;
    }

    static std::string formatSseFrame(std::uint64_t seq,
                                      const std::string &eventType,
                                      const nlohmann::json &payload)
    {
        std::ostringstream oss;
        if (seq > 0) {
            oss << "id: " << seq << "\n";
        }
        oss << "event: " << eventType << "\n";
        oss << "data: " << payload.dump() << "\n\n";
        return oss.str();
    }

    void broadcastLobbySse(const std::string &eventType,
                           std::uint64_t seq,
                           nlohmann::json payload)
    {
        if (seq > 0) {
            payload["seq"] = seq;
        }
        const std::string frame = formatSseFrame(seq, eventType, payload);
        {
            std::lock_guard<std::mutex> lock(mu);
            if (static_cast<std::int64_t>(seq) > latestLobbySeq) {
                latestLobbySeq = static_cast<std::int64_t>(seq);
            }
            for (auto &sub : lobbySubs) {
                sub->frames.push_back(frame);
            }
        }
        sseCv.notify_all();
    }

    void sendLobbySseToToken(const std::string &token,
                             const std::string &eventType,
                             std::uint64_t seq,
                             nlohmann::json payload)
    {
        if (seq > 0) {
            payload["seq"] = seq;
        }
        const std::string frame = formatSseFrame(seq, eventType, payload);
        {
            std::lock_guard<std::mutex> lock(mu);
            if (static_cast<std::int64_t>(seq) > latestLobbySeq) {
                latestLobbySeq = static_cast<std::int64_t>(seq);
            }
            for (auto &sub : lobbySubs) {
                if (sub->token == token) {
                    sub->frames.push_back(frame);
                }
            }
        }
        sseCv.notify_all();
    }

    void dropGameSseStreams(const std::string &roomId)
    {
        rejectGameSseConnect.store(true);
        {
            std::lock_guard<std::mutex> lock(mu);
            for (auto &sub : gameSubs) {
                if (roomId.empty() || sub->roomId == roomId) {
                    sub->frames.push_back("event: closed\ndata: {}\n\n");
                    sub->closeRequested = true;
                }
            }
        }
        sseCv.notify_all();
    }

    void sendGameSse(const std::string &roomId,
                     const std::string &eventType,
                     std::uint64_t seq,
                     nlohmann::json payload)
    {
        if (seq > 0) {
            payload["seq"] = seq;
        }
        payload["room_id"] = roomId;
        const std::string frame = formatSseFrame(seq, eventType, payload);
        {
            std::lock_guard<std::mutex> lock(mu);
            if (static_cast<std::int64_t>(seq) > roomSeq) {
                roomSeq = static_cast<std::int64_t>(seq);
            }
            for (auto &sub : gameSubs) {
                if (sub->roomId == roomId) {
                    sub->frames.push_back(frame);
                }
            }
        }
        sseCv.notify_all();
    }

    bool setRoomTurn(const std::string &roomId, int turnSeat, int plyCount)
    {
        std::lock_guard<std::mutex> lock(mu);
        auto it = rooms.find(roomId);
        if (it == rooms.end()) {
            return false;
        }
        it->second.turnSeat = turnSeat;
        it->second.plyCount = plyCount;
        return true;
    }

    std::int64_t currentRoomSeq() const
    {
        std::lock_guard<std::mutex> lock(mu);
        return roomSeq;
    }

    std::size_t recordedMoveCount() const
    {
        std::lock_guard<std::mutex> lock(mu);
        return recordedMoves.size();
    }
};

static OctiBotConfigStore makeTrafficTestConfig(int port,
                                                const std::string &handle,
                                                const std::string &token,
                                                const std::string &tableBehavior,
                                                bool acceptTournamentMatches)
{
    OctiBotConfigStore cfg;
    cfg.set("server_host", "127.0.0.1");
    cfg.set("server_port", std::to_string(port));
    cfg.set("server_use_ssl", "false");
    cfg.set("robot_name", handle);
    cfg.set("bot_token", token);
    cfg.set("table_behavior", tableBehavior);
    cfg.set("accept_tournament_matches", acceptTournamentMatches ? "true" : "false");
    cfg.set("opponent_filter", "humans_only");
    cfg.set("host_allow_robots", "false");
    cfg.set("announce_move_search_chat", "false");
    cfg.set("lazy_smp_threads", "1");
    cfg.set("time_budget_ms", "50");
    cfg.set("max_search_depth", "2");
    cfg.set("verbosity", "0");
    return cfg;
}

} // namespace

TEST_GROUP(OctiBotTrafficReductionTest) {
    void setup() override
    {
        OctiBotRunner::clearCoalescedTablesCacheForTest();
        // These Envelope 2 cases pin the pre-floor coalescing semantics
        // (2s seq-aware freshness, no idle floor, 250 ms SSE-down room
        // poll); the per-actor floors are covered by
        // OctiBotPollFloorsAndRetryAfterTest.
        RunnerPollFloors legacy;
        legacy.lobbyTablesFloorMs = 0;
        legacy.lobbyTablesFreshMs = 2000;
        legacy.challengePollSseMs = 5000;
        legacy.challengePollNoSseMs = 1500;
        legacy.lobbyChatPollMs = 2000;
        legacy.roomPollFallbackMs = 250;
        OctiBotRunner::setPollFloorsForTest(legacy);
    }

    void teardown() override
    {
        OctiBotRunner::clearCoalescedTablesCacheForTest();
        OctiBotRunner::resetPollFloorsForTest();
    }
};

TEST(OctiBotTrafficReductionTest,
     NominalHostOnlyWaitingZeroListTablesNoSpinAndSelfCloseInstantWake) {
    WireSpyOctiServer spy;
    CHECK_TRUE(spy.port > 0);

    const std::string kToken =
        "octi_bot_e2_host_only_111111111111111111111111111111111111111111";
    spy.registerBot(kToken, "ruuid-easybot-clara", "easybot-clara");

    OctiBotConfigStore cfg = makeTrafficTestConfig(
        spy.port, "easybot-clara", kToken, "host_only", /*acceptTournamentMatches=*/false);
    TrafficProbeRunnerT<OctiBotRunner> runner(
        std::make_unique<StockAlphaBetaAgent>(cfg), cfg);

    std::string err;
    CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
    runner.start();

    std::string hostedRoom;
    for (int i = 0; i < 150; ++i) {
        if (!runner.currentRoomId().empty() &&
            runner.currentPhase() == "WAITING_FOR_PLAYERS" &&
            spy.connectedLobbyStreamCount() >= 1 &&
            spy.connectedGameStreamCount(runner.currentRoomId()) >= 1) {
            hostedRoom = runner.currentRoomId();
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK_FALSE_TEXT(hostedRoom.empty(), "host_only runner did not reach WAITING_FOR_PLAYERS");

    std::this_thread::sleep_for(std::chrono::milliseconds(80));
    spy.listTablesHits.store(0);
    runner.resetWaitingLoopEvaluations();

    spy.broadcastLobbySse("TABLE_UPDATED", 10, {{"room_id", "other-room-a"}});
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    spy.broadcastLobbySse("TABLE_UPDATED", 11, {{"room_id", "other-room-b"}});
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    spy.broadcastLobbySse("TABLE_CLOSED", 12, {{"room_id", "other-room-b"}});
    std::this_thread::sleep_for(std::chrono::milliseconds(500));

    CHECK_EQUAL(0, spy.listTablesHits.load());
    CHECK_TRUE_TEXT(runner.waitingLoopEvaluations() <= 1,
                    "host_only WAITING_FOR_PLAYERS runner woke or spun on unrelated table SSE");

    runner.resetWaitingLoopEvaluations();
    runner.triggerLobbyWakeForTest(/*markRoomDirty=*/false, /*markLobbyDirty=*/true);
    std::this_thread::sleep_for(std::chrono::milliseconds(350));
    CHECK_EQUAL(0, spy.listTablesHits.load());
    CHECK_TRUE_TEXT(runner.waitingLoopEvaluations() <= 2,
                    "host_only WAITING_FOR_PLAYERS runner spun at 25 ms after dirty wake");

    spy.allowCreateTable.store(false);
    spy.eraseRoom(hostedRoom);
    const auto closeStart = std::chrono::steady_clock::now();
    spy.broadcastLobbySse("TABLE_CLOSED", 13, {{"room_id", hostedRoom}});

    bool returnedToIdle = false;
    std::int64_t elapsedCloseMs = 9999;
    for (int i = 0; i < 80; ++i) {
        if (runner.currentRoomId().empty() && runner.currentPhase() == "IDLE") {
            returnedToIdle = true;
            elapsedCloseMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - closeStart).count();
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK_TRUE_TEXT(returnedToIdle, "Self-room TABLE_CLOSED did not return host_only runner to IDLE");
    CHECK_TRUE_TEXT(elapsedCloseMs < 800, "Self-room TABLE_CLOSED took >= 800 ms");

    runner.stop();
}

TEST(OctiBotTrafficReductionTest,
     NominalMultiRunnerSingleFlightAndStaggeredSseCoalescing) {
    WireSpyOctiServer spy;
    CHECK_TRUE(spy.port > 0);

    WireSpyOctiServer::RoomRecord seeded;
    seeded.roomId = "ext-seeded-1";
    seeded.hostHandle = "human_host";
    seeded.allowRobots = false;
    seeded.phase = "WAITING_FOR_PLAYERS";
    spy.upsertRoom(seeded);

    const std::string kTok1 = "octi_bot_e2_coal_1_1111111111111111111111111111111111111111";
    const std::string kTok2 = "octi_bot_e2_coal_2_2222222222222222222222222222222222222222";
    const std::string kTok3 = "octi_bot_e2_coal_3_3333333333333333333333333333333333333333";
    const std::string kTok4 = "octi_bot_e2_coal_4_4444444444444444444444444444444444444444";
    spy.registerBot(kTok1, "ruuid-coal-1", "coal_bot_1");
    spy.registerBot(kTok2, "ruuid-coal-2", "coal_bot_2");
    spy.registerBot(kTok3, "ruuid-coal-3", "coal_bot_3");
    spy.registerBot(kTok4, "ruuid-coal-4", "coal_bot_4");

    {
        auto c1 = makeTrafficTestConfig(spy.port, "coal_bot_1", kTok1, "idle", false);
        auto c2 = makeTrafficTestConfig(spy.port, "coal_bot_2", kTok2, "idle", false);
        auto c3 = makeTrafficTestConfig(spy.port, "coal_bot_3", kTok3, "idle", false);
        auto c4 = makeTrafficTestConfig(spy.port, "coal_bot_4", kTok4, "idle", false);

        TrafficProbeRunnerT<OctiBotRunner> r1(std::make_unique<StockAlphaBetaAgent>(c1), c1);
        TrafficProbeRunnerT<OctiBotRunner> r2(std::make_unique<StockAlphaBetaAgent>(c2), c2);
        TrafficProbeRunnerT<OctiBotRunner> r3(std::make_unique<StockAlphaBetaAgent>(c3), c3);
        TrafficProbeRunnerT<OctiBotRunner> r4(std::make_unique<StockAlphaBetaAgent>(c4), c4);

        std::string err;
        CHECK_TRUE(r1.connectAndAuthenticate(err));
        CHECK_TRUE(r2.connectAndAuthenticate(err));
        CHECK_TRUE(r3.connectAndAuthenticate(err));
        CHECK_TRUE(r4.connectAndAuthenticate(err));

        spy.listTablesDelayMs.store(60);
        spy.listTablesHits.store(0);

        ApiResult<std::vector<TableSummaryInfo>> out1, out2, out3, out4;
        std::thread t1([&]() { out1 = r1.probeListTablesCoalesced(false); });
        std::thread t2([&]() { out2 = r2.probeListTablesCoalesced(false); });
        std::thread t3([&]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(25));
            out3 = r3.probeListTablesCoalesced(false);
        });
        std::thread t4([&]() {
            std::this_thread::sleep_for(std::chrono::milliseconds(45));
            out4 = r4.probeListTablesCoalesced(false);
        });
        t1.join();
        t2.join();
        t3.join();
        t4.join();

        CHECK_TRUE(out1.ok);
        CHECK_TRUE(out2.ok);
        CHECK_TRUE(out3.ok);
        CHECK_TRUE(out4.ok);
        CHECK_EQUAL(static_cast<std::size_t>(1u), out1.data.size());
        CHECK_EQUAL(static_cast<std::size_t>(1u), out4.data.size());
        CHECK_EQUAL(1, spy.listTablesHits.load());
    }

    OctiBotRunner::clearCoalescedTablesCacheForTest();
    spy.listTablesDelayMs.store(0);

    auto cc1 = makeTrafficTestConfig(spy.port, "coal_bot_1", kTok1, "auto", true);
    auto cc2 = makeTrafficTestConfig(spy.port, "coal_bot_2", kTok2, "auto", true);
    auto cc3 = makeTrafficTestConfig(spy.port, "coal_bot_3", kTok3, "auto", true);

    TrafficProbeRunnerT<OctiBotRunner> b1(std::make_unique<StockAlphaBetaAgent>(cc1), cc1);
    TrafficProbeRunnerT<OctiBotRunner> b2(std::make_unique<StockAlphaBetaAgent>(cc2), cc2);
    TrafficProbeRunnerT<OctiBotRunner> b3(std::make_unique<StockAlphaBetaAgent>(cc3), cc3);

    std::string err;
    CHECK_TRUE(b1.connectAndAuthenticate(err));
    CHECK_TRUE(b2.connectAndAuthenticate(err));
    CHECK_TRUE(b3.connectAndAuthenticate(err));

    b1.start();
    b2.start();
    b3.start();

    bool allWaiting = false;
    for (int i = 0; i < 150; ++i) {
        if (!b1.currentRoomId().empty() && b1.currentPhase() == "WAITING_FOR_PLAYERS" &&
            !b2.currentRoomId().empty() && b2.currentPhase() == "WAITING_FOR_PLAYERS" &&
            !b3.currentRoomId().empty() && b3.currentPhase() == "WAITING_FOR_PLAYERS" &&
            spy.connectedLobbyStreamCount() >= 3) {
            allWaiting = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK_TRUE_TEXT(allWaiting, "3 OctiBotRunner instances did not settle in WAITING_FOR_PLAYERS");

    std::this_thread::sleep_for(std::chrono::milliseconds(2150));

    spy.listTablesDelayMs.store(45);
    spy.listTablesHits.store(0);
    b1.resetWaitingLoopEvaluations();
    b2.resetWaitingLoopEvaluations();
    b3.resetWaitingLoopEvaluations();

    spy.sendLobbySseToToken(kTok1, "TABLE_UPDATED", 51, {{"room_id", "ext-seeded-1"}});
    spy.sendLobbySseToToken(kTok2, "TABLE_UPDATED", 51, {{"room_id", "ext-seeded-1"}});
    std::this_thread::sleep_for(std::chrono::milliseconds(35));
    spy.sendLobbySseToToken(kTok3, "TABLE_UPDATED", 51, {{"room_id", "ext-seeded-1"}});

    bool allEvaluated = false;
    for (int i = 0; i < 60; ++i) {
        if (b1.waitingLoopEvaluations() >= 1 &&
            b2.waitingLoopEvaluations() >= 1 &&
            b3.waitingLoopEvaluations() >= 1) {
            allEvaluated = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    CHECK_TRUE_TEXT(allEvaluated, "Not all 3 OctiBotRunner threads processed TABLE_UPDATED(seq=51)");
    CHECK_EQUAL(1, spy.listTablesHits.load());

    b1.stop();
    b2.stop();
    b3.stop();
}

TEST(OctiBotTrafficReductionTest,
     BoundarySseSeqAdvanceForceFreshMatchOverrideMutationsAndTtlExpiry) {
    WireSpyOctiServer spy;
    CHECK_TRUE(spy.port > 0);

    const std::string kTokA = "octi_bot_e2_bnd_a_11111111111111111111111111111111111111111";
    const std::string kTokB = "octi_bot_e2_bnd_b_22222222222222222222222222222222222222222";
    spy.registerBot(kTokA, "ruuid-bnd-a", "bnd_bot_a");
    spy.registerBot(kTokB, "ruuid-bnd-b", "bnd_bot_b");

    WireSpyOctiServer::RoomRecord r1;
    r1.roomId = "seq-room-1";
    r1.hostHandle = "bob";
    r1.allowRobots = false;
    spy.upsertRoom(r1);

    auto cfgA = makeTrafficTestConfig(spy.port, "bnd_bot_a", kTokA, "idle", false);
    TrafficProbeRunnerT<OctiBotRunner> runnerA(std::make_unique<StockAlphaBetaAgent>(cfgA), cfgA);
    std::string err;
    CHECK_TRUE(runnerA.connectAndAuthenticate(err));
    runnerA.start();

    for (int i = 0; i < 100 && spy.connectedLobbyStreamCount() < 1; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(15));
    }
    CHECK_TRUE(spy.connectedLobbyStreamCount() >= 1);

    spy.broadcastLobbySse("TABLE_UPDATED", 1, {{"room_id", "seq-room-1"}});
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
    spy.listTablesHits.store(0);

    auto snap1 = runnerA.probeListTablesCoalesced(false);
    CHECK_TRUE(snap1.ok);
    CHECK_EQUAL(static_cast<std::size_t>(1u), snap1.data.size());
    CHECK_EQUAL(1, spy.listTablesHits.load());

    auto snap1Cached = runnerA.probeListTablesCoalesced(false);
    CHECK_TRUE(snap1Cached.ok);
    CHECK_EQUAL(1, spy.listTablesHits.load());

    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    WireSpyOctiServer::RoomRecord r2;
    r2.roomId = "seq-room-2";
    r2.hostHandle = "carol";
    r2.allowRobots = true;
    WireSpyOctiServer::RoomRecord::SeatEntry carolSeat;
    carolSeat.seat = 1;
    carolSeat.handle = "carol";
    carolSeat.playerUuid = "puuid-carol";
    carolSeat.isRobot = false;
    carolSeat.connected = true;
    r2.seats.push_back(carolSeat);
    spy.upsertRoom(r2);

    spy.broadcastLobbySse("TABLE_UPDATED", 2, {{"room_id", "seq-room-2"}});
    std::this_thread::sleep_for(std::chrono::milliseconds(60));

    auto snap2 = runnerA.probeListTablesCoalesced(false);
    CHECK_TRUE(snap2.ok);
    CHECK_EQUAL(2, spy.listTablesHits.load());
    CHECK_EQUAL(static_cast<std::size_t>(2u), snap2.data.size());

    auto snapForced = runnerA.probeListTablesCoalesced(true);
    CHECK_TRUE(snapForced.ok);
    CHECK_EQUAL(3, spy.listTablesHits.load());

    CreateTableRequest hostReq;
    hostReq.mode = "2P";
    hostReq.bases = 3;
    hostReq.allowRobots = false;
    std::string hostedId;
    int hostedSeat = 0;
    CHECK_TRUE_TEXT(runnerA.hostRoomWithRequest(hostReq, hostedId, hostedSeat, err), err.c_str());
    auto afterCreate = runnerA.probeListTablesCoalesced(false);
    CHECK_TRUE(afterCreate.ok);
    CHECK_EQUAL(4, spy.listTablesHits.load());

    CHECK_TRUE_TEXT(runnerA.leaveRoomById(hostedId, err), err.c_str());
    auto afterLeave = runnerA.probeListTablesCoalesced(false);
    CHECK_TRUE(afterLeave.ok);
    CHECK_EQUAL(5, spy.listTablesHits.load());

    int joinedSeat = 0;
    CHECK_TRUE_TEXT(runnerA.joinRoomById("seq-room-2", joinedSeat, err), err.c_str());
    auto afterJoin = runnerA.probeListTablesCoalesced(false);
    CHECK_TRUE(afterJoin.ok);
    CHECK_EQUAL(6, spy.listTablesHits.load());
    CHECK_TRUE_TEXT(runnerA.leaveRoomById("seq-room-2", err), err.c_str());
    (void) runnerA.probeListTablesCoalesced(false);
    const int hitsBeforeOverride = spy.listTablesHits.load();

    WireSpyOctiServer::RoomRecord aliceRoom;
    aliceRoom.roomId = "alice-ov-room";
    aliceRoom.hostHandle = "alice";
    aliceRoom.allowRobots = true;
    WireSpyOctiServer::RoomRecord::SeatEntry aliceSeat;
    aliceSeat.seat = 1;
    aliceSeat.handle = "alice";
    aliceSeat.playerUuid = "puuid-alice";
    aliceSeat.isRobot = false;
    aliceSeat.connected = true;
    aliceRoom.seats.push_back(aliceSeat);
    spy.upsertRoom(aliceRoom);

    BotMatchOverride ov;
    ov.active = true;
    ov.targetPlayerHandle = "alice";
    std::string ovSummary;
    CHECK_TRUE_TEXT(runnerA.applyMatchOverride(ov, ovSummary, err), err.c_str());
    CHECK_EQUAL("alice-ov-room", runnerA.currentRoomId());
    CHECK_TRUE(spy.listTablesHits.load() > hitsBeforeOverride);
    runnerA.clearMatchOverride();
    CHECK_TRUE_TEXT(runnerA.leaveRoomById("alice-ov-room", err), err.c_str());

    (void) runnerA.probeListTablesCoalesced(false);
    const int hitsBeforeExpiry = spy.listTablesHits.load();
    CHECK_EQUAL(hitsBeforeExpiry, (runnerA.probeListTablesCoalesced(false), spy.listTablesHits.load()));
    std::this_thread::sleep_for(std::chrono::milliseconds(2100));
    auto afterExpiry = runnerA.probeListTablesCoalesced(false);
    CHECK_TRUE(afterExpiry.ok);
    CHECK_EQUAL(hitsBeforeExpiry + 1, spy.listTablesHits.load());

    runnerA.stop();

    auto cfgTour = makeTrafficTestConfig(spy.port, "bnd_bot_b", kTokB, "host_only", /*acceptTournamentMatches=*/true);
    TrafficProbeRunnerT<OctiBotRunner> runnerTour(std::make_unique<StockAlphaBetaAgent>(cfgTour), cfgTour);
    CHECK_TRUE(runnerTour.connectAndAuthenticate(err));
    runnerTour.start();

    bool tourWaiting = false;
    for (int i = 0; i < 150; ++i) {
        if (!runnerTour.currentRoomId().empty() &&
            runnerTour.currentPhase() == "WAITING_FOR_PLAYERS" &&
            spy.connectedLobbyStreamCount() >= 1) {
            tourWaiting = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK_TRUE(tourWaiting);
    std::this_thread::sleep_for(std::chrono::milliseconds(2150));
    spy.listTablesHits.store(0);
    spy.broadcastLobbySse("TABLE_UPDATED", 99, {{"room_id", "seq-room-1"}});

    bool tourFetched = false;
    for (int i = 0; i < 80; ++i) {
        if (spy.listTablesHits.load() >= 1) {
            tourFetched = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK_TRUE_TEXT(tourFetched,
                    "host_only runner with accept_tournament_matches=true suppressed table check");
    runnerTour.stop();
}

TEST(OctiBotTrafficReductionTest, FaultHttp500ListTablesNeverCachedImmediateRetry) {
    WireSpyOctiServer spy;
    CHECK_TRUE(spy.port > 0);

    WireSpyOctiServer::RoomRecord r1;
    r1.roomId = "fault-room-1";
    r1.hostHandle = "dave";
    spy.upsertRoom(r1);

    const std::string kTok = "octi_bot_e2_fault_11111111111111111111111111111111111111111";
    spy.registerBot(kTok, "ruuid-fault-1", "fault_bot_1");
    auto cfg = makeTrafficTestConfig(spy.port, "fault_bot_1", kTok, "idle", false);
    TrafficProbeRunnerT<OctiBotRunner> runner(std::make_unique<StockAlphaBetaAgent>(cfg), cfg);

    std::string err;
    CHECK_TRUE(runner.connectAndAuthenticate(err));

    spy.nextListTablesStatus.store(500);
    spy.listTablesHits.store(0);

    auto failRes = runner.probeListTablesCoalesced(false);
    CHECK_FALSE(failRes.ok);
    CHECK_EQUAL(500, failRes.httpStatus);
    CHECK_EQUAL(1, spy.listTablesHits.load());

    spy.nextListTablesStatus.store(200);
    auto okRes = runner.probeListTablesCoalesced(false);
    CHECK_TRUE(okRes.ok);
    CHECK_EQUAL(2, spy.listTablesHits.load());
    CHECK_EQUAL(static_cast<std::size_t>(1u), okRes.data.size());
}

TEST(OctiBotTrafficReductionTest,
     NominalInProgressHealthySseZeroPollsAndDisconnectedFastFallback) {
    WireSpyOctiServer spy;
    CHECK_TRUE(spy.port > 0);

    const std::string kTok = "octi_bot_e2_inprog_1111111111111111111111111111111111111111";
    spy.registerBot(kTok, "ruuid-inprog-1", "inprog_bot_1");

    WireSpyOctiServer::RoomRecord activeRoom;
    activeRoom.roomId = "inprog-room-1";
    activeRoom.mode = "2P";
    activeRoom.bases = 3;
    activeRoom.phase = "IN_PROGRESS";
    activeRoom.allowRobots = false;
    activeRoom.hostUuid = "puuid-human-opp";
    activeRoom.hostHandle = "human_opp";
    activeRoom.turnSeat = 2;
    activeRoom.plyCount = 1;
    {
        WireSpyOctiServer::RoomRecord::SeatEntry s1;
        s1.seat = 1;
        s1.handle = "inprog_bot_1";
        s1.playerUuid = "ruuid-inprog-1";
        s1.robotUuid = "ruuid-inprog-1";
        s1.isRobot = true;
        s1.connected = true;
        activeRoom.seats.push_back(s1);

        WireSpyOctiServer::RoomRecord::SeatEntry s2;
        s2.seat = 2;
        s2.handle = "human_opp";
        s2.playerUuid = "puuid-human-opp";
        s2.isRobot = false;
        s2.connected = true;
        activeRoom.seats.push_back(s2);
    }
    spy.upsertRoom(activeRoom);

    auto cfg = makeTrafficTestConfig(spy.port, "inprog_bot_1", kTok, "auto", false);
    OctiBotRunner runner(std::make_unique<StockAlphaBetaAgent>(cfg), cfg);

    std::string err;
    CHECK_TRUE(runner.connectAndAuthenticate(err));
    runner.start();

    bool adoptedInProgress = false;
    for (int i = 0; i < 150; ++i) {
        if (runner.currentRoomId() == "inprog-room-1" &&
            runner.currentPhase() == "IN_PROGRESS" &&
            runner.networkClient().isGameEventStreamActive() &&
            spy.connectedGameStreamCount("inprog-room-1") >= 1 &&
            spy.gameViewHits("inprog-room-1") >= 1) {
            adoptedInProgress = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK_TRUE_TEXT(adoptedInProgress, "Runner did not adopt IN_PROGRESS room with active game SSE");

    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    const int baselinePolls = spy.gameViewHits("inprog-room-1");

    std::this_thread::sleep_for(std::chrono::milliseconds(3500));
    CHECK_TRUE(runner.networkClient().isGameEventStreamActive());
    CHECK_EQUAL(baselinePolls, spy.gameViewHits("inprog-room-1"));

    spy.dropGameSseStreams("inprog-room-1");
    for (int i = 0; i < 100 && runner.networkClient().isGameEventStreamActive(); ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK_FALSE(runner.networkClient().isGameEventStreamActive());

    const int beforeDropPolls = spy.gameViewHits("inprog-room-1");
    bool sawFirstFallbackPoll = false;
    for (int i = 0; i < 130; ++i) {
        if (spy.gameViewHits("inprog-room-1") > beforeDropPolls) {
            sawFirstFallbackPoll = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK_TRUE_TEXT(sawFirstFallbackPoll, "Fallback fetchGameView did not fire after game SSE drop");

    const int firstFallbackCount = spy.gameViewHits("inprog-room-1");
    const auto cadenceStart = std::chrono::steady_clock::now();
    bool sawSecondFallbackPoll = false;
    std::int64_t cadenceMs = 9999;
    for (int i = 0; i < 60; ++i) {
        if (spy.gameViewHits("inprog-room-1") > firstFallbackCount) {
            sawSecondFallbackPoll = true;
            cadenceMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - cadenceStart).count();
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    CHECK_TRUE_TEXT(sawSecondFallbackPoll,
                    "Disconnected IN_PROGRESS fallback fetchGameView poll did not fire within 600 ms");
    CHECK_TRUE_TEXT(cadenceMs <= 500,
                    "Disconnected IN_PROGRESS fallback fetchGameView interval exceeded 500 ms");

    runner.stop();
}

// ============================================================================
// Per-Actor Polling Floors, 429 Retry-After Discipline & Own-Move Seq Dedup
// ============================================================================

namespace {

static bool waitUntilTrue(const std::function<bool()> &pred, int timeoutMs, int stepMs = 10)
{
    const auto deadline =
        std::chrono::steady_clock::now() + std::chrono::milliseconds(timeoutMs);
    while (std::chrono::steady_clock::now() < deadline) {
        if (pred()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(stepMs));
    }
    return pred();
}

static std::int64_t steadyMsSince(std::chrono::steady_clock::time_point start)
{
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - start).count();
}

static WireSpyOctiServer::RoomRecord makeFloorInProgressRoom(const std::string &roomId,
                                                             const std::string &botHandle,
                                                             const std::string &botUuid)
{
    WireSpyOctiServer::RoomRecord room;
    room.roomId = roomId;
    room.mode = "2P";
    room.bases = 3;
    room.phase = "IN_PROGRESS";
    room.allowRobots = false;
    room.hostUuid = "puuid-floor-human";
    room.hostHandle = "floor_human";
    room.turnSeat = 2;
    room.plyCount = 1;
    WireSpyOctiServer::RoomRecord::SeatEntry s1;
    s1.seat = 1;
    s1.handle = botHandle;
    s1.playerUuid = botUuid;
    s1.robotUuid = botUuid;
    s1.isRobot = true;
    s1.connected = true;
    room.seats.push_back(s1);
    WireSpyOctiServer::RoomRecord::SeatEntry s2;
    s2.seat = 2;
    s2.handle = "floor_human";
    s2.playerUuid = "puuid-floor-human";
    s2.isRobot = false;
    s2.connected = true;
    room.seats.push_back(s2);
    return room;
}

} // namespace

TEST_GROUP(OctiBotPollFloorsAndRetryAfterTest) {
    void setup() override
    {
        OctiBotRunner::clearCoalescedTablesCacheForTest();
        OctiBotRunner::resetPollFloorsForTest();
    }

    void teardown() override
    {
        OctiBotRunner::clearCoalescedTablesCacheForTest();
        OctiBotRunner::resetPollFloorsForTest();
    }
};

TEST(OctiBotPollFloorsAndRetryAfterTest, NominalDefaultsAndCoalescedFloorHoldsAcrossSeqAdvance) {
    const RunnerPollFloors def = OctiBotRunner::pollFloors();
    CHECK_EQUAL(10000, def.lobbyTablesFloorMs);
    CHECK_EQUAL(10000, def.lobbyTablesFreshMs);
    CHECK_EQUAL(30000, def.challengePollSseMs);
    CHECK_EQUAL(15000, def.challengePollNoSseMs);
    CHECK_EQUAL(10000, def.lobbyChatPollMs);
    CHECK_EQUAL(2000, def.roomPollFallbackMs);
    CHECK_EQUAL(1000, def.retryAfterUnitMs);

    RunnerPollFloors floors;
    floors.lobbyTablesFloorMs = 400;
    floors.lobbyTablesFreshMs = 1500;
    OctiBotRunner::setPollFloorsForTest(floors);

    WireSpyOctiServer spy;
    CHECK_TRUE(spy.port > 0);
    WireSpyOctiServer::RoomRecord r1;
    r1.roomId = "floor-room-1";
    r1.hostHandle = "floor_host";
    spy.upsertRoom(r1);

    const std::string kTok = "octi_bot_e3_floor_a_1111111111111111111111111111111111111111";
    spy.registerBot(kTok, "ruuid-floor-a", "floor_bot_a");
    auto cfg = makeTrafficTestConfig(spy.port, "floor_bot_a", kTok, "idle", false);
    TrafficProbeRunnerT<OctiBotRunner> runner(std::make_unique<StockAlphaBetaAgent>(cfg), cfg);
    std::string err;
    CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
    runner.start();
    CHECK_TRUE(waitUntilTrue([&]() { return spy.connectedLobbyStreamCount() >= 1; }, 2000));
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    spy.listTablesHits.store(0);

    auto s1 = runner.probeListTablesCoalesced(false);
    CHECK_TRUE(s1.ok);
    CHECK_EQUAL(1, spy.listTablesHits.load());

    // Unrelated lobby churn advances the seq: the floor still serves the cache.
    spy.broadcastLobbySse("TABLE_UPDATED", 2, {{"room_id", "floor-room-other"}});
    std::this_thread::sleep_for(std::chrono::milliseconds(60));
    auto s2 = runner.probeListTablesCoalesced(false);
    CHECK_TRUE(s2.ok);
    CHECK_EQUAL(1, spy.listTablesHits.load());

    // Floor elapsed with a pending seq advance: exactly one refetch.
    std::this_thread::sleep_for(std::chrono::milliseconds(450));
    auto s3 = runner.probeListTablesCoalesced(false);
    CHECK_TRUE(s3.ok);
    CHECK_EQUAL(2, spy.listTablesHits.load());
    (void) runner.probeListTablesCoalesced(false);
    CHECK_EQUAL(2, spy.listTablesHits.load());

    // Past the floor but inside the freshness window without a seq advance.
    std::this_thread::sleep_for(std::chrono::milliseconds(450));
    (void) runner.probeListTablesCoalesced(false);
    CHECK_EQUAL(2, spy.listTablesHits.load());

    // Explicit forceFresh (room exit / MATCH_FOUND / directive) bypasses.
    auto s6 = runner.probeListTablesCoalesced(true);
    CHECK_TRUE(s6.ok);
    CHECK_EQUAL(3, spy.listTablesHits.load());

    runner.stop();
}

TEST(OctiBotPollFloorsAndRetryAfterTest, BoundaryDefaultFloorsSuppressSseChurnAndMatchFoundBypassesOnce) {
    WireSpyOctiServer spy;
    CHECK_TRUE(spy.port > 0);
    const std::string kTok = "octi_bot_e3_floor_b_2222222222222222222222222222222222222222";
    spy.registerBot(kTok, "ruuid-floor-b", "floor_bot_b");
    auto cfg = makeTrafficTestConfig(spy.port, "floor_bot_b", kTok, "join_only", false);
    TrafficProbeRunnerT<OctiBotRunner> runner(std::make_unique<StockAlphaBetaAgent>(cfg), cfg);
    std::string err;
    CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
    runner.start();

    CHECK_TRUE_TEXT(waitUntilTrue([&]() {
                        return spy.connectedLobbyStreamCount() >= 1 &&
                               spy.listTablesHits.load() >= 1 &&
                               spy.challengesHits.load() >= 1;
                    }, 3000),
                    "runner did not perform its initial lobby scan and challenge poll");
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    const int tables0 = spy.listTablesHits.load();
    const int challenges0 = spy.challengesHits.load();

    // 1.5 s of unrelated lobby churn: the 10 s lobby floor and the 30 s
    // SSE-active challenge floor allow zero further REST reads.
    for (int i = 0; i < 15; ++i) {
        spy.broadcastLobbySse("TABLE_UPDATED", static_cast<std::uint64_t>(10 + i),
                              {{"room_id", "churn-room-" + std::to_string(i)}});
        std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }
    CHECK_EQUAL(tables0, spy.listTablesHits.load());
    CHECK_EQUAL(challenges0, spy.challengesHits.load());
    CHECK_TRUE(runner.networkClient().isLobbyEventStreamActive());

    // A MATCH_FOUND for this robot is a state transition: one immediate scan.
    spy.broadcastLobbySse("MATCH_FOUND", 40,
                          {{"room_id", "floor-match-room"}, {"handle", "floor_bot_b"}});
    CHECK_TRUE_TEXT(waitUntilTrue([&]() { return spy.listTablesHits.load() >= tables0 + 1; }, 1500),
                    "MATCH_FOUND did not bypass the lobby floor");
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    CHECK_EQUAL(tables0 + 1, spy.listTablesHits.load());

    runner.stop();
}

TEST(OctiBotPollFloorsAndRetryAfterTest, Fault429ListTablesAndChallengesBackOffWithoutDroppingSse) {
    RunnerPollFloors floors;
    floors.lobbyTablesFloorMs = 0;
    floors.lobbyTablesFreshMs = 2000;
    floors.challengePollSseMs = 120;
    floors.challengePollNoSseMs = 120;
    floors.retryAfterUnitMs = 200;
    OctiBotRunner::setPollFloorsForTest(floors);

    WireSpyOctiServer spy;
    CHECK_TRUE(spy.port > 0);
    spy.retryAfterSec.store(2);
    WireSpyOctiServer::RoomRecord r1;
    r1.roomId = "rl-room-1";
    r1.hostHandle = "rl_host";
    spy.upsertRoom(r1);

    const std::string kTok = "octi_bot_e3_rl_c_33333333333333333333333333333333333333333";
    spy.registerBot(kTok, "ruuid-rl-c", "rl_bot_c");
    auto cfg = makeTrafficTestConfig(spy.port, "rl_bot_c", kTok, "idle", false);
    TrafficProbeRunnerT<OctiBotRunner> runner(std::make_unique<StockAlphaBetaAgent>(cfg), cfg);
    std::string err;
    CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
    runner.start();
    CHECK_TRUE(waitUntilTrue([&]() {
        return spy.connectedLobbyStreamCount() >= 1 && spy.challengesHits.load() >= 1;
    }, 2000));
    const int lobbyConnects0 = spy.lobbyStreamConnects.load();

    // /tables 429 Retry-After: 2 (x200 ms) -> no further /tables read for 400 ms,
    // not even a forceFresh one.
    spy.nextListTablesStatus.store(429);
    spy.listTablesHits.store(0);
    auto r429 = runner.probeListTablesCoalesced(false);
    CHECK_FALSE(r429.ok);
    CHECK_EQUAL(429, r429.httpStatus);
    CHECK_EQUAL(2, r429.retryAfterSec);
    CHECK_EQUAL(1, spy.listTablesHits.load());
    auto held = runner.probeListTablesCoalesced(false);
    CHECK_FALSE(held.ok);
    CHECK_EQUAL(429, held.httpStatus);
    auto heldForced = runner.probeListTablesCoalesced(true);
    CHECK_FALSE(heldForced.ok);
    CHECK_EQUAL(1, spy.listTablesHits.load());
    spy.nextListTablesStatus.store(200);
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    auto recovered = runner.probeListTablesCoalesced(false);
    CHECK_TRUE(recovered.ok);
    CHECK_EQUAL(2, spy.listTablesHits.load());

    // /challenges 429: the 120 ms poll pauses for the whole Retry-After.
    spy.nextChallengesStatus.store(429);
    const int ch0 = spy.challengesHits.load();
    CHECK_TRUE(waitUntilTrue([&]() { return spy.challengesHits.load() > ch0; }, 1500));
    const auto t429 = std::chrono::steady_clock::now();
    const int chAt429 = spy.challengesHits.load();
    std::this_thread::sleep_for(std::chrono::milliseconds(250));
    CHECK_EQUAL(chAt429, spy.challengesHits.load());
    spy.nextChallengesStatus.store(200);
    CHECK_TRUE(waitUntilTrue([&]() { return spy.challengesHits.load() > chAt429; }, 2000));
    CHECK_TRUE_TEXT(steadyMsSince(t429) >= 350,
                    "challenge poll resumed before Retry-After elapsed");

    // Rate limiting never tears down or reconnects the lobby SSE stream.
    CHECK_TRUE(runner.networkClient().isLobbyEventStreamActive());
    CHECK_EQUAL(lobbyConnects0, spy.lobbyStreamConnects.load());
    runner.stop();
}

TEST(OctiBotPollFloorsAndRetryAfterTest, Fault429GameViewKeepsRoomDirtyPlaysMoveAndSkipsOwnMoveEcho) {
    RunnerPollFloors floors;
    floors.retryAfterUnitMs = 200;
    OctiBotRunner::setPollFloorsForTest(floors);

    WireSpyOctiServer spy;
    CHECK_TRUE(spy.port > 0);
    const std::string kTok = "octi_bot_e3_rl_d_44444444444444444444444444444444444444444";
    const std::string kRoom = "rl-game-room-1";
    spy.registerBot(kTok, "ruuid-rl-d", "rl_bot_d");
    spy.upsertRoom(makeFloorInProgressRoom(kRoom, "rl_bot_d", "ruuid-rl-d"));

    auto cfg = makeTrafficTestConfig(spy.port, "rl_bot_d", kTok, "auto", false);
    OctiBotRunner runner(std::make_unique<StockAlphaBetaAgent>(cfg), cfg);
    std::string err;
    CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
    runner.start();
    CHECK_TRUE_TEXT(waitUntilTrue([&]() {
                        return runner.currentRoomId() == kRoom &&
                               runner.currentPhase() == "IN_PROGRESS" &&
                               runner.networkClient().isGameEventStreamActive() &&
                               spy.connectedGameStreamCount(kRoom) >= 1 &&
                               spy.gameViewHits(kRoom) >= 1;
                    }, 3000),
                    "runner did not adopt the IN_PROGRESS room");
    std::this_thread::sleep_for(std::chrono::milliseconds(150));
    const int gameConnects0 = spy.gameStreamConnects.load();
    const int lobbyConnects0 = spy.lobbyStreamConnects.load();
    CHECK_EQUAL(static_cast<std::size_t>(0u), spy.recordedMoveCount());

    // Opponent moves; the reactive room read gets 429 Retry-After: 2 (400 ms).
    spy.retryAfterSec.store(2);
    spy.gameView429Remaining.store(1);
    CHECK_TRUE(spy.setRoomTurn(kRoom, 1, 2));
    const int hits0 = spy.gameViewHits(kRoom);
    const auto tOpp = std::chrono::steady_clock::now();
    spy.sendGameSse(kRoom, "MOVE",
                    static_cast<std::uint64_t>(spy.currentRoomSeq() + 1),
                    {{"move", "opp"}});
    CHECK_TRUE_TEXT(waitUntilTrue([&]() { return spy.recordedMoveCount() >= 1; }, 5000),
                    "runner dropped its move after a 429 on GET /api/v1/games/:id");
    const std::int64_t moveLatencyMs = steadyMsSince(tOpp);
    CHECK_TRUE_TEXT(moveLatencyMs >= 350, "room re-read did not wait for Retry-After");
    CHECK_EQUAL(0, spy.gameView429Remaining.load());
    const int hitsAtMove = spy.gameViewHits(kRoom);
    CHECK_TRUE(hitsAtMove >= hits0 + 2);
    CHECK_TRUE(hitsAtMove <= hits0 + 3);
    CHECK_TRUE(runner.networkClient().isGameEventStreamActive());
    CHECK_TRUE(runner.networkClient().isLobbyEventStreamActive());
    CHECK_EQUAL(gameConnects0, spy.gameStreamConnects.load());
    CHECK_EQUAL(lobbyConnects0, spy.lobbyStreamConnects.load());

    // Own-move echo: MOVE with seq == our submitMove seq triggers no re-read.
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    const int hitsSettled = spy.gameViewHits(kRoom);
    const std::int64_t ownSeq = spy.currentRoomSeq();
    spy.sendGameSse(kRoom, "MOVE", static_cast<std::uint64_t>(ownSeq), {{"move", "own"}});
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    CHECK_EQUAL(hitsSettled, spy.gameViewHits(kRoom));

    // A newer opponent MOVE still refreshes the room and gets answered.
    CHECK_TRUE(spy.setRoomTurn(kRoom, 1, 4));
    spy.sendGameSse(kRoom, "MOVE", static_cast<std::uint64_t>(ownSeq + 1), {{"move", "opp2"}});
    CHECK_TRUE_TEXT(waitUntilTrue([&]() { return spy.recordedMoveCount() >= 2; }, 4000),
                    "runner did not answer the next opponent MOVE");
    CHECK_TRUE(spy.gameViewHits(kRoom) > hitsSettled);

    runner.stop();
}

TEST(OctiBotPollFloorsAndRetryAfterTest, NominalIdleLoopRespectsInjectedFloorsWithoutLobbySse) {
    RunnerPollFloors floors;
    floors.lobbyTablesFloorMs = 600;
    floors.lobbyTablesFreshMs = 600;
    floors.challengePollSseMs = 900;
    floors.challengePollNoSseMs = 450;
    floors.lobbyChatPollMs = 600;
    OctiBotRunner::setPollFloorsForTest(floors);

    WireSpyOctiServer spy;
    CHECK_TRUE(spy.port > 0);
    spy.rejectLobbySseConnect.store(true);
    const std::string kTok = "octi_bot_e3_floor_e_5555555555555555555555555555555555555555";
    spy.registerBot(kTok, "ruuid-floor-e", "floor_bot_e");
    auto cfg = makeTrafficTestConfig(spy.port, "floor_bot_e", kTok, "join_only", false);
    TrafficProbeRunnerT<OctiBotRunner> runner(std::make_unique<StockAlphaBetaAgent>(cfg), cfg);
    std::string err;
    CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
    runner.start();
    CHECK_TRUE(waitUntilTrue([&]() {
        return !runner.networkClient().isLobbyEventStreamActive() &&
               spy.listTablesHits.load() >= 1 &&
               spy.challengesHits.load() >= 1;
    }, 2000));
    CHECK_FALSE(runner.networkClient().isLobbyEventStreamActive());

    spy.listTablesHits.store(0);
    spy.lobbyStateHits.store(0);
    spy.challengesHits.store(0);
    std::this_thread::sleep_for(std::chrono::milliseconds(1800));
    const int tables = spy.listTablesHits.load();
    const int lobby = spy.lobbyStateHits.load();
    const int challenges = spy.challengesHits.load();

    // 1.8 s window: floor 600 ms -> <= 4 reads, challenges 450 ms -> <= 5.
    CHECK_TRUE_TEXT(tables >= 2 && tables <= 4, ("listTables=" + std::to_string(tables)).c_str());
    CHECK_TRUE_TEXT(lobby >= 2 && lobby <= 4, ("lobbyState=" + std::to_string(lobby)).c_str());
    CHECK_TRUE_TEXT(challenges >= 2 && challenges <= 5,
                    ("challenges=" + std::to_string(challenges)).c_str());

    runner.stop();
}

// ============================================================================
// Envelope 6: 4P2 Two-Principal Mode SDK Tests (17 Variants, Shared Clock & Dual Corners)
// ============================================================================

namespace {

struct Observed4P2Turn {
    OctiGameMode boardMode = GAME_MODE_UNDEF;
    bool boardTwoPrincipals = false;
    int boardPrincipals = 0;
    OctiGameBases boardBases = GAME_BASES_3;
    bool boardSuperProngs = false;
    bool boardEdgeless = false;
    OctiPlayer boardTurn = PLAYER_UNDEF;
    std::string viewMode;
    std::string viewVariant;
    std::string viewBoardTurn;
    int viewTurnSeat = 0;
    int mySeat = 0;
    int plyCount = 0;
    std::int64_t remainingClockMs = -1;
    std::string chosenMove;
};

class FourPlayerTwoPrincipalSpyAgent : public StockAlphaBetaAgent {
public:
    explicit FourPlayerTwoPrincipalSpyAgent(const OctiBotConfigStore &cfg)
        : StockAlphaBetaAgent(cfg)
    {
    }

    std::string computeMove(const OctiBoard &board,
                            const GameViewData &game,
                            int mySeat,
                            std::int64_t remainingClockMs,
                            BotMoveTelemetry *outTelemetry = nullptr) override
    {
        Observed4P2Turn rec;
        rec.boardMode = board.getGameMode();
        rec.boardTwoPrincipals = board.isTwoPrincipals();
        rec.boardPrincipals = board.getPrincipals();
        if (const OctiGame *g = board.getGame()) {
            rec.boardBases = g->getBases();
            rec.boardSuperProngs = g->useSuperProngs();
            rec.boardEdgeless = g->useEdgelessBoard();
            rec.boardTurn = g->getTurn();
        }
        rec.viewMode = game.mode;
        rec.viewVariant = game.variant;
        rec.viewBoardTurn = game.boardTurn;
        rec.viewTurnSeat = game.turnSeat;
        rec.mySeat = mySeat;
        rec.plyCount = game.plyCount;
        rec.remainingClockMs = remainingClockMs;
        rec.chosenMove = StockAlphaBetaAgent::computeMove(
            board, game, mySeat, remainingClockMs, outTelemetry);
        {
            std::lock_guard<std::mutex> lock(_mu);
            _turns.push_back(rec);
        }
        return rec.chosenMove;
    }

    std::vector<Observed4P2Turn> snapshotTurns() const
    {
        std::lock_guard<std::mutex> lock(_mu);
        return _turns;
    }

private:
    mutable std::mutex _mu;
    std::vector<Observed4P2Turn> _turns;
};

} // namespace

TEST_GROUP(OctiBotFourPlayerTwoPrincipalTest) {
    std::unique_ptr<TestServerEnv> env;

    void setup() {
        env = std::make_unique<TestServerEnv>();
    }

    void teardown() {
        env.reset();
    }
};

TEST(OctiBotFourPlayerTwoPrincipalTest,
     PolicyMatchingHostVariantsAndSeatCountAcross17Variants) {
    struct ExpectedVariant17 {
        const char *name;
        const char *mode;
        int bases;
        bool superProngs;
        bool edgeless;
        bool twoPrincipals;
        int seatsTotal;
    };
    static const ExpectedVariant17 kAll17[17] = {
        {"2P_3B",      "2P",  3, false, false, false, 2},
        {"2P_3B_SP",   "2P",  3, true,  false, false, 2},
        {"2P_3B_ED",   "2P",  3, false, true,  false, 2},
        {"2P_3B_SPED", "2P",  3, true,  true,  false, 2},
        {"2P_1B",      "2P",  1, false, false, false, 2},
        {"2P_1B_SP",   "2P",  1, true,  false, false, 2},
        {"2P_1B_ED",   "2P",  1, false, true,  false, 2},
        {"2P_1B_SPED", "2P",  1, true,  true,  false, 2},
        {"4P",         "4P",  1, false, false, false, 4},
        {"4P_SP",      "4P",  1, true,  false, false, 4},
        {"4P_ED",      "4P",  1, false, true,  false, 4},
        {"4P_SPED",    "4P",  1, true,  true,  false, 4},
        {"4P2",        "4P2", 3, false, false, true,  2},
        {"4P2_SP",     "4P2", 3, true,  false, true,  2},
        {"4P2_ED",     "4P2", 3, false, true,  true,  2},
        {"4P2_SPED",   "4P2", 3, true,  true,  true,  2},
        {"OFK",        "OFK", 1, false, false, false, 2}
    };

    const std::string confText =
        "host_variants = 2P_3B, 2P_3B_SP, 2P_3B_ED, 2P_3B_SPED, "
        "2P_1B, 2P_1B_SP, 2P_1B_ED, 2P_1B_SPED, "
        "4P, 4P_SP, 4P_ED, 4P_SPED, "
        "4P2, 4P2_SP, 4P2_ED, 4P2_SPED, OFK\n";

    OctiBotConfigStore cfg;
    std::string err;
    CHECK_TRUE_TEXT(cfg.parseString(confText, err), err.c_str());

    OctiBotPolicyEngine policy;
    CHECK_TRUE_TEXT(policy.configure(cfg, err), err.c_str());
    CHECK_EQUAL(17u, policy.hostVariants().size());

    // Round-robin across all 17 variants (2 cycles = 34 hosted requests)
    for (int step = 0; step < 34; ++step) {
        const ExpectedVariant17 &exp = kAll17[step % 17];
        CreateTableRequest req = policy.buildHostTableRequest();
        CHECK_EQUAL_TEXT(std::string(exp.mode), req.mode, exp.name);
        CHECK_EQUAL_TEXT(exp.bases, req.bases, exp.name);
        CHECK_EQUAL_TEXT(exp.superProngs, req.superProngs, exp.name);
        CHECK_EQUAL_TEXT(exp.edgeless, req.edgeless, exp.name);
        CHECK_EQUAL_TEXT(exp.twoPrincipals, req.twoPrincipals, exp.name);
        CHECK_EQUAL_TEXT(std::string(exp.name), req.variantCode(), exp.name);
    }

    // Default accept_modes ("2P, 4P, 4P2, OFK") accepts all 17 variants
    for (int i = 0; i < 17; ++i) {
        const ExpectedVariant17 &exp = kAll17[i];
        TableSummaryInfo t;
        t.roomId = "r17_" + std::to_string(i);
        t.mode = exp.mode;
        t.bases = exp.bases;
        t.superProngs = exp.superProngs;
        t.edgeless = exp.edgeless;
        t.twoPrincipals = exp.twoPrincipals;
        t.variant = exp.name;
        t.allowRobots = true;
        t.phase = "WAITING_FOR_PLAYERS";
        t.seatsTotal = exp.seatsTotal;
        t.seatsFilled = 1;
        CHECK_TRUE_TEXT(policy.isTableCompatible(t, "owner", "stock"), exp.name);

        OctiVariantSpec fromCodeSpec = OctiVariantSpec::fromCode(exp.name);
        CHECK_EQUAL_TEXT(std::string(exp.mode), fromCodeSpec.mode, exp.name);
        CHECK_EQUAL_TEXT(exp.superProngs, fromCodeSpec.superProngs, exp.name);
        CHECK_EQUAL_TEXT(exp.edgeless, fromCodeSpec.edgeless, exp.name);
        CHECK_EQUAL_TEXT(std::string(exp.name), formatVariantLabel(fromCodeSpec), exp.name);

        OctiVariantSpec fromTableSpec = OctiVariantSpec::fromTable(t);
        CHECK_EQUAL_TEXT(std::string(exp.mode), fromTableSpec.mode, exp.name);
        CHECK_EQUAL_TEXT(std::string(exp.name), formatVariantLabel(fromTableSpec), exp.name);
    }

    // Explicit accept_modes without 4P2 rejects 4P2 tables while keeping 4P accepted
    {
        OctiBotConfigStore no4p2Cfg;
        no4p2Cfg.set("accept_modes", "2P, 4P, OFK");
        OctiBotPolicyEngine no4p2Policy(no4p2Cfg);

        TableSummaryInfo t4p2;
        t4p2.roomId = "room_4p2";
        t4p2.mode = "4P2";
        t4p2.bases = 3;
        t4p2.twoPrincipals = true;
        t4p2.allowRobots = true;
        t4p2.phase = "WAITING_FOR_PLAYERS";
        t4p2.seatsTotal = 2;
        t4p2.seatsFilled = 1;
        CHECK_FALSE(no4p2Policy.isTableCompatible(t4p2, "owner", "stock"));

        TableSummaryInfo t4p = t4p2;
        t4p.mode = "4P";
        t4p.twoPrincipals = false;
        t4p.seatsTotal = 4;
        CHECK_TRUE(no4p2Policy.isTableCompatible(t4p, "owner", "stock"));
    }

    // accept_bases = 1 and accept_bases = 3 both exempt 4P2* in PolicyEngine and Runner
    for (const char *ab : {"1", "3"}) {
        OctiBotConfigStore basesCfg;
        basesCfg.set("accept_bases", ab);
        OctiBotPolicyEngine basesPol(basesCfg);

        TableSummaryInfo t4p2;
        t4p2.roomId = "room_4p2_bases";
        t4p2.mode = "4P2";
        t4p2.bases = 3;
        t4p2.superProngs = true;
        t4p2.edgeless = true;
        t4p2.twoPrincipals = true;
        t4p2.allowRobots = true;
        t4p2.phase = "WAITING_FOR_PLAYERS";
        t4p2.seatsTotal = 2;
        t4p2.seatsFilled = 1;
        CHECK_TRUE(basesPol.isTableCompatible(t4p2, "owner", "stock"));

        OctiBotRunner runner(std::make_unique<StockAlphaBetaAgent>(basesCfg), basesCfg);
        std::string reason;
        CHECK_TRUE_TEXT(
            runner.checkPolicyAndAgentSupportsVariant(OctiVariantSpec::fromCode("4P2_SPED"), reason),
            reason.c_str());
        CHECK_EQUAL(std::string("2P, 4P, 4P2, OFK"),
                    runner.buildEffectiveConfigMap()["accept_modes"]);
    }

    // 4P2 table hosting seatCount == 2 (host_seat = 3 or 4 clamps into 1..2; 1/2/wait_for_human honored)
    {
        OctiBotConfigStore seatCfg;
        seatCfg.set("host_mode", "4P2");
        seatCfg.set("host_seat", "3");
        OctiBotPolicyEngine seatPol(seatCfg);
        for (int k = 0; k < 20; ++k) {
            CreateTableRequest req = seatPol.buildHostTableRequest();
            CHECK_EQUAL("4P2", req.mode);
            CHECK_TRUE(req.twoPrincipals);
            CHECK_TRUE(req.seat == 1 || req.seat == 2);
        }

        seatPol.setHostSeat("2");
        CHECK_EQUAL(2, seatPol.buildHostTableRequest().seat);
        seatPol.setHostSeat("wait_for_human");
        CHECK_EQUAL(0, seatPol.buildHostTableRequest().seat);
    }

    // MatchSpec parser distinguishes 4P2* from 4P*
    {
        const MatchSpecParseResult ms = parseMatchSpecText("let's play 4P2_SPED 10m+5s");
        CHECK_TRUE(ms.ok);
        CHECK_TRUE(ms.hasVariant);
        CHECK_EQUAL("4P2", ms.variant.mode);
        CHECK_EQUAL(3, ms.variant.bases);
        CHECK_TRUE(ms.variant.superProngs);
        CHECK_TRUE(ms.variant.edgeless);

        const MatchSpecParseResult conflict = parseMatchSpecText("4P 4P2");
        CHECK_FALSE(conflict.ok);
    }
}

TEST(OctiBotFourPlayerTwoPrincipalTest,
     VariantTimedClockParamsDoublesHorizonsAndFirstTurnPliesFor4P2) {
    TimedClockBudgetPolicy pol;

    auto makeVariantGame = [](const std::string &variantCode, std::int64_t incMs) {
        GameViewData gv;
        gv.variant = variantCode;
        OctiVariantSpec spec = OctiVariantSpec::fromCode(variantCode);
        gv.mode = spec.mode;
        gv.bases = spec.bases;
        gv.superProngs = spec.superProngs;
        gv.edgeless = spec.edgeless;
        gv.twoPrincipals = (spec.mode == "4P2");
        gv.principals = (spec.mode == "4P") ? 4 : 2;
        gv.timeControlEnabled = true;
        gv.initialMs = 900000;
        gv.incrementMs = incMs;
        return gv;
    };

    struct Expected4P2Params {
        const char *code;
        int openPly;
        int openPct;
        int midInc;
        int midNoInc;
        int endPly;
        int endInc;
        int endNoInc;
    };
    static const Expected4P2Params kExpected4P2[4] = {
        {"4P2",      27, 30, 44, 59, 96, 32, 43},
        {"4P2_SP",   20, 45, 44, 59, 96, 32, 43},
        {"4P2_ED",   20, 45, 44, 59, 96, 32, 43},
        {"4P2_SPED", 20, 45, 44, 59, 96, 32, 43}
    };

    for (const auto &ev : kExpected4P2) {
        const GameViewData gvInc = makeVariantGame(ev.code, 5000);
        const ResolvedVariantClockParams rv = resolveVariantTimedClockParams(pol, gvInc);
        CHECK_EQUAL_TEXT(ev.openPly, rv.openingMaxPly, ev.code);
        CHECK_EQUAL_TEXT(ev.openPct, rv.openingPct, ev.code);
        CHECK_EQUAL_TEXT(ev.midInc, rv.midHorizon, ev.code);
        CHECK_EQUAL_TEXT(ev.endPly, rv.endMinPly, ev.code);
        CHECK_EQUAL_TEXT(ev.endInc, rv.endHorizon, ev.code);

        const auto bdMidInc = computeClockManagedMoveBudget(pol, 1500, gvInc, 900000, 40, 0);
        const auto bdEndInc = computeClockManagedMoveBudget(pol, 1500, gvInc, 450000, 96, 0);
        CHECK_EQUAL_TEXT(ev.midInc, bdMidInc.horizonMoves, ev.code);
        CHECK_EQUAL_TEXT(ev.endInc, bdEndInc.horizonMoves, ev.code);

        const GameViewData gvNoInc = makeVariantGame(ev.code, 0);
        const auto bdMidNoInc = computeClockManagedMoveBudget(pol, 1500, gvNoInc, 900000, 40, 0);
        const auto bdEndNoInc = computeClockManagedMoveBudget(pol, 1500, gvNoInc, 450000, 96, 0);
        CHECK_EQUAL_TEXT(ev.midNoInc, bdMidNoInc.horizonMoves, ev.code);
        CHECK_EQUAL_TEXT(ev.endNoInc, bdEndNoInc.horizonMoves, ev.code);
    }

    // Also resolve cleanly when game.variant is empty and only mode="4P2" is set
    {
        GameViewData gvModeOnly;
        gvModeOnly.mode = "4P2";
        gvModeOnly.bases = 3;
        gvModeOnly.twoPrincipals = true;
        gvModeOnly.timeControlEnabled = true;
        gvModeOnly.initialMs = 900000;
        gvModeOnly.incrementMs = 0;
        const ResolvedVariantClockParams rv = resolveVariantTimedClockParams(pol, gvModeOnly);
        CHECK_EQUAL(27, rv.openingMaxPly);
        CHECK_EQUAL(30, rv.openingPct);
        CHECK_EQUAL(44, rv.midHorizon);
        CHECK_EQUAL(96, rv.endMinPly);
        CHECK_EQUAL(32, rv.endHorizon);
    }

    // firstTurnPlies == 4 for both 4P and 4P2 in computeEffectiveRemainingClockMs
    {
        GameViewData gv = makeVariantGame("4P2", 5000);
        gv.phase = "IN_PROGRESS";
        gv.turnSeat = 1;
        gv.plyCount = 2; // Corner C's first turn (3rd ply of round 1)
        gv.turnElapsedMs = 1200;
        GameSeatInfo s1;
        s1.seat = 1;
        s1.clockMs = 900000; // >= initialMs
        gv.seats.push_back(s1);

        const std::int64_t remPly2 =
            computeEffectiveRemainingClockMs(gv, 1, 10000, 10100);
        CHECK_EQUAL(900000 - 1200 - 100, remPly2);

        gv.plyCount = 4; // Round 2: server snapshot already subtracted turnElapsedMs
        const std::int64_t remPly4 =
            computeEffectiveRemainingClockMs(gv, 1, 10000, 10100);
        CHECK_EQUAL(900000 - 100, remPly4);
    }
}

TEST(OctiBotFourPlayerTwoPrincipalTest,
     RunnerHostsAndExecutesTurnsForBothDualCornersOnRealServer) {
    CHECK_TRUE(env != nullptr && env->port > 0);

    auto loginRes = loginTestHuman(*env, "sub-4p2-e6-owner", "owner_4p2");
    CHECK_TRUE(loginRes.profile.playerId > 0);

    auto r1 = env->store.createRobot(loginRes.profile.playerId, "bot_4p2_p1", "4P2 Principal 1 Bot");
    auto r2 = env->store.createRobot(loginRes.profile.playerId, "bot_4p2_p2", "4P2 Principal 2 Bot");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(r1.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(r2.status));

    auto makeBotCfg = [&](const std::string &name,
                          const std::string &token,
                          const std::string &behavior) {
        OctiBotConfigStore c;
        c.set("server_host", "127.0.0.1");
        c.set("server_port", std::to_string(env->port));
        c.set("server_use_ssl", "false");
        c.set("robot_name", name);
        c.set("bot_token", token);
        c.set("table_behavior", behavior);
        c.set("opponent_filter", "any");
        c.set("host_allow_robots", "true");
        c.set("time_budget_ms", "40");
        c.set("max_search_depth", "2");
        c.set("lazy_smp_threads", "1");
        c.set("timed_auto_pace", "false");
        c.set("announce_move_search_chat", "false");
        c.set("verbosity", "quiet");
        return c;
    };

    OctiBotConfigStore cfg1 = makeBotCfg("bot_4p2_p1", r1.rawToken, "host_only");
    cfg1.set("host_mode", "4P2");
    cfg1.set("host_bases", "3");
    cfg1.set("host_super_prongs", "true");
    cfg1.set("host_edgeless", "false");
    cfg1.set("host_seat", "1");
    cfg1.set("host_time_control_enabled", "true");
    cfg1.set("host_initial_ms", "600000");
    cfg1.set("host_increment_ms", "5000");

    OctiBotConfigStore cfg2 = makeBotCfg("bot_4p2_p2", r2.rawToken, "join_only");

    auto agent1UPtr = std::make_unique<FourPlayerTwoPrincipalSpyAgent>(cfg1);
    auto agent2UPtr = std::make_unique<FourPlayerTwoPrincipalSpyAgent>(cfg2);
    FourPlayerTwoPrincipalSpyAgent *spy1 = agent1UPtr.get();
    FourPlayerTwoPrincipalSpyAgent *spy2 = agent2UPtr.get();

    OctiBotRunner runner1(std::move(agent1UPtr), cfg1);
    OctiBotRunner runner2(std::move(agent2UPtr), cfg2);

    std::string err;
    CHECK_TRUE_TEXT(runner1.connectAndAuthenticate(err), err.c_str());
    CHECK_TRUE_TEXT(runner2.connectAndAuthenticate(err), err.c_str());

    runner1.start();

    std::string hostedRoomId;
    for (int i = 0; i < 200; ++i) {
        if (!runner1.currentRoomId().empty() &&
            runner1.currentPhase() == "WAITING_FOR_PLAYERS") {
            hostedRoomId = runner1.currentRoomId();
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK_FALSE_TEXT(hostedRoomId.empty(), "runner1 did not host 4P2_SP waiting table");
    CHECK_EQUAL(1, runner1.currentSeat());

    // Verify server table metadata has mode="4P2", variant="4P2_SP", seatsTotal==2
    auto gvWait = runner1.networkClient().fetchGameView(hostedRoomId);
    CHECK_TRUE(gvWait.ok);
    CHECK_EQUAL("4P2", gvWait.data.mode);
    CHECK_EQUAL("4P2_SP", gvWait.data.variant);
    CHECK_TRUE(gvWait.data.twoPrincipals);
    CHECK_EQUAL(2, gvWait.data.principals);
    CHECK_EQUAL(2u, gvWait.data.seats.size());

    // Start runner2 (default accept_modes must match 4P2 and join Seat 2)
    runner2.start();

    bool completedFullFourCornerRound = false;
    for (int i = 0; i < 400; ++i) {
        auto gvLive = runner1.networkClient().fetchGameView(hostedRoomId);
        if (gvLive.ok && gvLive.data.plyCount >= 4) {
            completedFullFourCornerRound = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }

    runner2.stop();
    runner1.stop();

    CHECK_TRUE_TEXT(completedFullFourCornerRound,
                    "4P2 runners did not complete A -> B -> C -> D four-corner round");

    const std::vector<Observed4P2Turn> turns1 = spy1->snapshotTurns();
    const std::vector<Observed4P2Turn> turns2 = spy2->snapshotTurns();
    CHECK_TRUE(turns1.size() >= 2u);
    CHECK_TRUE(turns2.size() >= 2u);

    bool sawSeat1CornerA = false;
    bool sawSeat1CornerC = false;
    for (const auto &t : turns1) {
        CHECK_EQUAL(static_cast<int>(GAME_MODE_4), static_cast<int>(t.boardMode));
        CHECK_TRUE(t.boardTwoPrincipals);
        CHECK_EQUAL(2, t.boardPrincipals);
        CHECK_TRUE(t.boardSuperProngs);
        CHECK_FALSE(t.boardEdgeless);
        CHECK_EQUAL("4P2", t.viewMode);
        CHECK_EQUAL("4P2_SP", t.viewVariant);
        CHECK_EQUAL(1, t.mySeat);
        CHECK_EQUAL(1, t.viewTurnSeat);
        CHECK_FALSE(t.chosenMove.empty());
        if (t.boardTurn == PLAYER_A) {
            CHECK_EQUAL("A", t.viewBoardTurn);
            sawSeat1CornerA = true;
        } else if (t.boardTurn == PLAYER_C) {
            CHECK_EQUAL("C", t.viewBoardTurn);
            sawSeat1CornerC = true;
        }
    }
    CHECK_TRUE_TEXT(sawSeat1CornerA, "Seat 1 runner did not execute corner A turn");
    CHECK_TRUE_TEXT(sawSeat1CornerC, "Seat 1 runner did not execute corner C turn");

    bool sawSeat2CornerB = false;
    bool sawSeat2CornerD = false;
    for (const auto &t : turns2) {
        CHECK_EQUAL(static_cast<int>(GAME_MODE_4), static_cast<int>(t.boardMode));
        CHECK_TRUE(t.boardTwoPrincipals);
        CHECK_EQUAL(2, t.boardPrincipals);
        CHECK_TRUE(t.boardSuperProngs);
        CHECK_FALSE(t.boardEdgeless);
        CHECK_EQUAL("4P2", t.viewMode);
        CHECK_EQUAL("4P2_SP", t.viewVariant);
        CHECK_EQUAL(2, t.mySeat);
        CHECK_EQUAL(2, t.viewTurnSeat);
        CHECK_FALSE(t.chosenMove.empty());
        if (t.boardTurn == PLAYER_B) {
            CHECK_EQUAL("B", t.viewBoardTurn);
            sawSeat2CornerB = true;
        } else if (t.boardTurn == PLAYER_D) {
            CHECK_EQUAL("D", t.viewBoardTurn);
            sawSeat2CornerD = true;
        }
    }
    CHECK_TRUE_TEXT(sawSeat2CornerB, "Seat 2 runner did not execute corner B turn");
    CHECK_TRUE_TEXT(sawSeat2CornerD, "Seat 2 runner did not execute corner D turn");
}

// ============================================================================
// Envelope 3: Connect Capabilities, Head-to-Head / onMatchContext,
//             Draw Contempt & Dynamic Contempt Reset, isExhibitionRoom
//             Preemption, and Tournament Self-Service Tests
// ============================================================================

namespace {

class SelectiveCapabilityProbeAgent : public StockAlphaBetaAgent {
public:
    SelectiveCapabilityProbeAgent(const OctiBotConfigStore &cfg,
                                  std::set<std::string> allowedCodes,
                                  std::string customVer)
        : StockAlphaBetaAgent(cfg)
        , _allowedCodes(std::move(allowedCodes))
        , _customVer(std::move(customVer))
    {
    }

    bool supportsVariant(const OctiVariantSpec &spec,
                         std::string &outUnsupportedReason) const override
    {
        const std::string code = formatVariantLabel(spec);
        if (_allowedCodes.count(code) > 0) {
            outUnsupportedReason.clear();
            return true;
        }
        outUnsupportedReason = "variant not enabled in SelectiveCapabilityProbeAgent: " + code;
        return false;
    }

    std::string versionString() const override
    {
        return _customVer;
    }

private:
    std::set<std::string> _allowedCodes;
    std::string _customVer;
};

class MatchContextOrderSpyAgent : public StockAlphaBetaAgent {
public:
    explicit MatchContextOrderSpyAgent(const OctiBotConfigStore &cfg)
        : StockAlphaBetaAgent(cfg)
    {
    }

    void onGameStarted(const GameViewData &game,
                       int mySeat,
                       std::string &outGreetingChat) override
    {
        StockAlphaBetaAgent::onGameStarted(game, mySeat, outGreetingChat);
        std::lock_guard<std::mutex> lock(_mu);
        _events.push_back("onGameStarted:" + game.roomId);
        _contemptAfterGameStarted = effectiveContemptCp();
    }

    void onMatchContext(const GameViewData &game,
                        int mySeat,
                        const BotMatchContext &ctx) override
    {
        StockAlphaBetaAgent::onMatchContext(game, mySeat, ctx);
        std::lock_guard<std::mutex> lock(_mu);
        _events.push_back("onMatchContext:" + ctx.roomId);
        _contexts.push_back(ctx);
        _lastMySeat = mySeat;
        _contemptAfterMatchContext = effectiveContemptCp();
    }

    std::string computeMove(const OctiBoard &board,
                            const GameViewData &game,
                            int mySeat,
                            std::int64_t remainingClockMs,
                            BotMoveTelemetry *outTelemetry = nullptr) override
    {
        {
            std::lock_guard<std::mutex> lock(_mu);
            _events.push_back("computeMove:" + game.roomId + ":ply" +
                              std::to_string(game.plyCount));
            _contemptAtComputeMove = effectiveContemptCp();
        }
        return StockAlphaBetaAgent::computeMove(
            board, game, mySeat, remainingClockMs, outTelemetry);
    }

    void onGameOver(const GameViewData &game, int mySeat) override
    {
        StockAlphaBetaAgent::onGameOver(game, mySeat);
        std::lock_guard<std::mutex> lock(_mu);
        _events.push_back("onGameOver:" + game.roomId);
        _contemptAfterGameOver = effectiveContemptCp();
    }

    std::vector<std::string> snapshotEvents() const
    {
        std::lock_guard<std::mutex> lock(_mu);
        return _events;
    }

    std::vector<BotMatchContext> snapshotContexts() const
    {
        std::lock_guard<std::mutex> lock(_mu);
        return _contexts;
    }

    int lastMySeat() const
    {
        std::lock_guard<std::mutex> lock(_mu);
        return _lastMySeat;
    }

    int contemptAfterGameStarted() const
    {
        std::lock_guard<std::mutex> lock(_mu);
        return _contemptAfterGameStarted;
    }

    int contemptAfterMatchContext() const
    {
        std::lock_guard<std::mutex> lock(_mu);
        return _contemptAfterMatchContext;
    }

    int contemptAtComputeMove() const
    {
        std::lock_guard<std::mutex> lock(_mu);
        return _contemptAtComputeMove;
    }

    int contemptAfterGameOver() const
    {
        std::lock_guard<std::mutex> lock(_mu);
        return _contemptAfterGameOver;
    }

private:
    mutable std::mutex _mu;
    std::vector<std::string> _events;
    std::vector<BotMatchContext> _contexts;
    int _lastMySeat = 0;
    int _contemptAfterGameStarted = 0;
    int _contemptAfterMatchContext = 0;
    int _contemptAtComputeMove = 0;
    int _contemptAfterGameOver = 0;
};

} // namespace

TEST_GROUP(OctiBotCapabilitiesAndContemptEnvelope3Test) {
    std::unique_ptr<TestServerEnv> env;

    void setup() override
    {
        OctiBotRunner::clearCoalescedTablesCacheForTest();
        env = std::make_unique<TestServerEnv>();
    }

    void teardown() override
    {
        env.reset();
        OctiBotRunner::clearCoalescedTablesCacheForTest();
    }
};

TEST(OctiBotCapabilitiesAndContemptEnvelope3Test,
     ConnectCapabilitiesAcrossDirectPoolReclaimAndLobbyOnlyEmptyVariants)
{
    CHECK_TRUE(env != nullptr && env->port > 0);

    auto owner = loginTestHuman(*env, "sub-e3-cap-owner", "cap_owner");
    CHECK_TRUE(owner.profile.playerId > 0);

    auto rDirect = env->store.createRobot(owner.profile.playerId, "cap_direct", "Direct Cap Bot");
    auto rPool1  = env->store.createRobot(owner.profile.playerId, "cap_pool_1", "Pool Bot 1");
    auto rPool2  = env->store.createRobot(owner.profile.playerId, "cap_pool_2", "Pool Bot 2");
    auto rLobby  = env->store.createRobot(owner.profile.playerId, "cap_lobby", "Lobby Concierge");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rDirect.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rPool1.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rPool2.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rLobby.status));

    auto findLobbyBot = [&](const std::string &handle, LobbyPlayerInfo &outInfo) -> bool {
        OctiNetworkClient viewer;
        viewer.setEndpoint("127.0.0.1", env->port);
        auto st = viewer.fetchLobbyState();
        if (!st.ok) {
            return false;
        }
        for (const auto &p : st.data.players) {
            if (p.isRobot && p.handle == handle) {
                outInfo = p;
                return true;
            }
        }
        return false;
    };

    // 1. Direct token connect: capabilities reflect agent.supportsVariant() across all 17 codes,
    //    independent of narrow casual accept_modes / accept_bases / opponent_filter!
    {
        OctiBotConfigStore cfg;
        cfg.set("server_host", "127.0.0.1");
        cfg.set("server_port", std::to_string(env->port));
        cfg.set("robot_name", "cap_direct");
        cfg.set("bot_token", rDirect.rawToken);
        cfg.set("table_behavior", "idle");
        cfg.set("accept_modes", "2P");
        cfg.set("accept_bases", "3");
        cfg.set("opponent_filter", "humans_only");
        cfg.set("verbosity", "quiet");

        auto agent = std::make_unique<SelectiveCapabilityProbeAgent>(
            cfg,
            std::set<std::string>{"2P_3B", "2P_1B", "OFK"},
            "selective-engine/3.1");
        OctiBotRunner runner(std::move(agent), cfg);

        std::string err;
        CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());

        const std::vector<std::string> expectedVars = {"2P_3B", "2P_1B", "OFK"};
        auto meRes = runner.networkClient().fetchRobotSelf();
        CHECK_TRUE(meRes.ok);
        CHECK_TRUE(meRes.data.supportedVariants == expectedVars);
        CHECK_EQUAL("selective-engine/3.1", meRes.data.engineVersion);

        LobbyPlayerInfo lpi;
        CHECK_TRUE(findLobbyBot("cap_direct", lpi));
        CHECK_TRUE(lpi.supportedVariants == expectedVars);
        CHECK_EQUAL("selective-engine/3.1", lpi.engineVersion);

        // 2. Path 3 (reclaimIfUnused): supersede with different capabilities, disconnect external
        //    session, then reclaimIfUnused() and verify capabilities are restored cleanly.
        OctiNetworkClient externalTakeover;
        externalTakeover.setEndpoint("127.0.0.1", env->port);
        externalTakeover.setBotToken(rDirect.rawToken);
        auto takeRes = externalTakeover.connectRobot(
            false, std::vector<std::string>{"2P_3B"}, "other-engine/0.1");
        CHECK_TRUE(takeRes.ok);
        CHECK_TRUE(findLobbyBot("cap_direct", lpi));
        CHECK_EQUAL(1u, lpi.supportedVariants.size());
        CHECK_EQUAL("2P_3B", lpi.supportedVariants[0]);
        CHECK_EQUAL("other-engine/0.1", lpi.engineVersion);

        CHECK_TRUE(externalTakeover.disconnectRobot().ok);
        CHECK_TRUE_TEXT(runner.reclaimIfUnused(err), err.c_str());

        auto meAfterReclaim = runner.networkClient().fetchRobotSelf();
        CHECK_TRUE(meAfterReclaim.ok);
        CHECK_TRUE(meAfterReclaim.data.supportedVariants == expectedVars);
        CHECK_EQUAL("selective-engine/3.1", meAfterReclaim.data.engineVersion);
        CHECK_TRUE(findLobbyBot("cap_direct", lpi));
        CHECK_TRUE(lpi.supportedVariants == expectedVars);
        CHECK_EQUAL("selective-engine/3.1", lpi.engineVersion);
    }

    // 3. Path 2 (Token-pool auto-claim): hold cap_pool_1 active, verify pool runner claims cap_pool_2
    //    and reports all 17 StockAlphaBetaAgent variants + <=64-byte compiled engineVersion
    //    (plus capability_variants override & validation).
    {
        OctiNetworkClient holder1;
        holder1.setEndpoint("127.0.0.1", env->port);
        holder1.setBotToken(rPool1.rawToken);
        CHECK_TRUE(holder1.connectRobot(false, {"2P_3B"}, "holder/1.0").ok);

        OctiBotConfigStore poolCfg;
        poolCfg.set("server_host", "127.0.0.1");
        poolCfg.set("server_port", std::to_string(env->port));
        poolCfg.set("bot_token", "auto");
        poolCfg.set("bot_token_cap_pool_1", rPool1.rawToken);
        poolCfg.set("bot_token_cap_pool_2", rPool2.rawToken);
        poolCfg.set("table_behavior", "idle");
        poolCfg.set("verbosity", "quiet");

        OctiBotRunner poolRunner(std::make_unique<StockAlphaBetaAgent>(poolCfg), poolCfg);
        std::string err;
        CHECK_TRUE_TEXT(poolRunner.connectAndAuthenticate(err), err.c_str());
        CHECK_EQUAL("cap_pool_2", poolRunner.identity().handle);

        auto mePool = poolRunner.networkClient().fetchRobotSelf();
        CHECK_TRUE(mePool.ok);
        CHECK_EQUAL(17u, mePool.data.supportedVariants.size());
        CHECK_TRUE(mePool.data.supportedVariants == allOctiVariantCodes());
        CHECK_FALSE(mePool.data.engineVersion.empty());
        CHECK_TRUE(mePool.data.engineVersion.size() <= 64u);
        CHECK_TRUE(mePool.data.engineVersion.find(OCTI_VERSION_STRING) != std::string::npos);

        // Validate capability_variants hot-reload validation & canonical normalization
        CHECK_FALSE(poolRunner.applyConfigUpdates({{"capability_variants", "OVERALL"}}, false, err));
        CHECK_FALSE(poolRunner.applyConfigUpdates({{"capability_variants", "BOGUS_VAR"}}, false, err));
        CHECK_TRUE_TEXT(
            poolRunner.applyConfigUpdates({{"capability_variants", "ofk, 2p_3b, OFK"}}, false, err),
            err.c_str());
        const std::vector<std::string> expectedOverride = {"2P_3B", "OFK"};
        CHECK_TRUE(poolRunner.declaredSupportedVariants() == expectedOverride);

        CHECK_TRUE(holder1.disconnectRobot().ok);
    }

    // 4. lobby_only runner MUST report empty supported_variants = [] even with 17-variant agent & override
    {
        OctiBotConfigStore lobbyCfg;
        lobbyCfg.set("server_host", "127.0.0.1");
        lobbyCfg.set("server_port", std::to_string(env->port));
        lobbyCfg.set("robot_name", "cap_lobby");
        lobbyCfg.set("bot_token", rLobby.rawToken);
        lobbyCfg.set("lobby_only", "true");
        lobbyCfg.set("capability_variants", "2P_3B, OFK");
        lobbyCfg.set("verbosity", "quiet");

        OctiBotRunner lobbyRunner(std::make_unique<StockAlphaBetaAgent>(lobbyCfg), lobbyCfg);
        CHECK_TRUE(lobbyRunner.isLobbyOnly());
        CHECK_TRUE(lobbyRunner.declaredSupportedVariants().empty());

        std::string err;
        CHECK_TRUE_TEXT(lobbyRunner.connectAndAuthenticate(err), err.c_str());

        auto meLobby = lobbyRunner.networkClient().fetchRobotSelf();
        CHECK_TRUE(meLobby.ok);
        CHECK_TRUE(meLobby.data.supportedVariants.empty());

        LobbyPlayerInfo lpi;
        CHECK_TRUE(findLobbyBot("cap_lobby", lpi));
        CHECK_TRUE(lpi.supportedVariants.empty());
    }
}

TEST(OctiBotCapabilitiesAndContemptEnvelope3Test,
     EngineDrawContemptAndStockDynamicContemptMandatoryResetAndTtHygiene)
{
    // 1. Verify BotTuningProfile config parsing & [-500..500] clamping
    {
        OctiBotConfigStore emptyCfg;
        BotTuningProfile defProf;
        applyConfigToTuningProfile(emptyCfg, defProf);
        CHECK_EQUAL(0, defProf.contemptCp);

        OctiBotConfigStore clampCfg;
        clampCfg.set("contempt", "9999");
        applyConfigToTuningProfile(clampCfg, defProf);
        CHECK_EQUAL(500, defProf.contemptCp);

        clampCfg.set("contempt", "-9999");
        applyConfigToTuningProfile(clampCfg, defProf);
        CHECK_EQUAL(-500, defProf.contemptCp);
    }

    // 2. Verify OctiBotEngine draw terminal scoring (-contemptCp from root searcher's perspective)
    //    across root loop (1-ply draw), negamax (2-ply opponent-forced draw), and quiesce!
    {
        // Root 1-ply terminal draw via maxPliesPerGame = 1: every root move ends the game in a draw
        // (unless 1-ply win, impossible from initial position), so bestScore == -contemptCp!
        OctiBoard rootDrawBoard(GAME_MODE_2, false, false, GAME_BASES_3);
        rootDrawBoard.getGame()->reset();
        rootDrawBoard.getGame()->start(PLAYER_A);
        rootDrawBoard.getGame()->setBasePlyCount(0);
        rootDrawBoard.getGame()->setMaxPliesPerGame(1);

        OctiBotEngine engNeutral(BotDifficulty::TACTICAL);
        BotTuningProfile prof = engNeutral.tuningProfile();
        prof.useOpeningBook = false;
        prof.rootScoreJitter = 0;
        prof.lazySmpThreads = 1;
        prof.maxSearchDepth = 2;
        prof.timeBudgetMs = 2000;
        prof.contemptCp = 0;
        engNeutral.setTuningProfile(prof);

        BotSearchStats stats0;
        std::string mv0 = engNeutral.chooseMove(rootDrawBoard, &stats0);
        CHECK_FALSE(mv0.empty());
        CHECK_EQUAL(0, stats0.bestScore);

        prof.contemptCp = 180;
        engNeutral.setTuningProfile(prof);
        BotSearchStats statsPos;
        std::string mvPos = engNeutral.chooseMove(rootDrawBoard, &statsPos);
        CHECK_FALSE(mvPos.empty());
        CHECK_EQUAL(-180, statsPos.bestScore);

        prof.contemptCp = -180;
        engNeutral.setTuningProfile(prof);
        BotSearchStats statsNeg;
        std::string mvNeg = engNeutral.chooseMove(rootDrawBoard, &statsNeg);
        CHECK_FALSE(mvNeg.empty());
        CHECK_EQUAL(180, statsNeg.bestScore);

        // 2-ply terminal draw inside negamax (opponent forces draw at ply 2 via maxPliesPerGame = 2):
        // Verify opponent node sign negation produces -contemptCp at root (NOT +contemptCp!).
        OctiBoard twoPlyDrawBoard(GAME_MODE_2, false, false, GAME_BASES_3);
        twoPlyDrawBoard.getGame()->reset();
        twoPlyDrawBoard.getGame()->start(PLAYER_A);
        twoPlyDrawBoard.getGame()->setBasePlyCount(0);
        twoPlyDrawBoard.getGame()->setMaxPliesPerGame(2);

        prof.maxSearchDepth = 3;
        prof.maxQuiesceDepth = 0;
        prof.contemptCp = 220;
        engNeutral.setTuningProfile(prof);
        BotSearchStats stats2PlyPos;
        CHECK_FALSE(engNeutral.chooseMove(twoPlyDrawBoard, &stats2PlyPos).empty());
        CHECK_EQUAL(-220, stats2PlyPos.bestScore);

        prof.contemptCp = -220;
        engNeutral.setTuningProfile(prof);
        BotSearchStats stats2PlyNeg;
        CHECK_FALSE(engNeutral.chooseMove(twoPlyDrawBoard, &stats2PlyNeg).empty());
        CHECK_EQUAL(220, stats2PlyNeg.bestScore);

        // Decision shift between drawing quiet step vs non-drawing +prong move near noProgressDrawLimit:
        // Setup board where A33 has North prong ('a'), noProgressDrawLimit = 4, noProgressPlies = 3:
        // Any quiet step (e.g. 33-34) triggers immediate draw (-contemptCp), whereas +prong resets
        // noProgressPlies = 0 and continues with normal heuristic eval!
        OctiBoard choiceBoard(GAME_MODE_2, false, false, GAME_BASES_3);
        choiceBoard.fromPositionString(
            "2:3:0:0:P:A:-:0:4,0,11,0:4,0,10,0:A33a,A53,A73,B37e,B57e,B77");
        choiceBoard.getGame()->setNoProgressDrawLimit(4);
        choiceBoard.getGame()->setNoProgressPlies(3);

        // With strong negative contempt (-500 -> draw = +500 cp) vs strong positive contempt (+500 -> draw = -500 cp)
        // when B holds an extra prong advantage (static eval for A is negative ~ -400 cp):
        // At contempt = -500 (draw = +500 > -400), A MUST take the immediate quiet step draw!
        // At contempt = +500 (draw = -500 < -400), or when A is ahead (A has extra prongs, eval > 0 > -500),
        // A MUST avoid the draw!
        prof.maxSearchDepth = 1;
        prof.maxQuiesceDepth = 0;
        prof.contemptCp = -500;
        engNeutral.setTuningProfile(prof);
        BotSearchStats stSeekDraw;
        const std::string mvSeekDraw = engNeutral.chooseMove(choiceBoard, &stSeekDraw);
        CHECK_EQUAL("33a-34", mvSeekDraw);
        CHECK_EQUAL(500, stSeekDraw.bestScore);

        // Give A two armed pods so continuing play > 0 cp while draw at contempt = +500 is -500 cp:
        OctiBoard aheadBoard(GAME_MODE_2, false, false, GAME_BASES_3);
        aheadBoard.fromPositionString(
            "2:3:0:0:P:A:-:0:4,0,10,0:4,0,12,0:A33a,A53a,A73,B37,B57,B77");
        aheadBoard.getGame()->setNoProgressDrawLimit(4);
        aheadBoard.getGame()->setNoProgressPlies(3);
        prof.contemptCp = 500;
        engNeutral.setTuningProfile(prof);
        BotSearchStats stAvoidDraw;
        const std::string mvAvoidDraw = engNeutral.chooseMove(aheadBoard, &stAvoidDraw);
        CHECK_TRUE(mvAvoidDraw != "33a-34" && mvAvoidDraw != "53a-54");
        CHECK_TRUE(stAvoidDraw.bestScore > -500);

        // Quiescence draw terminal node check: at maxSearchDepth = 1, maxQuiesceDepth = 2,
        // maxPliesPerGame = 2, set up an adjacent jump-capture for B at ply 2 so quiesce()
        // executes B's tactical capture and hits maxPliesPerGame = 2 (draw = +210 for B, -210 for A).
        OctiBoard qDrawBoard(GAME_MODE_2, false, false, GAME_BASES_3);
        qDrawBoard.fromPositionString(
            "2:3:0:0:P:A:-:0:4,0,11,0:4,0,11,0:A35,A53a,B36e,B57");
        qDrawBoard.getGame()->setBasePlyCount(0);
        qDrawBoard.getGame()->setMaxPliesPerGame(2);
        prof.maxSearchDepth = 1;
        prof.maxQuiesceDepth = 2;
        prof.contemptCp = 210;
        engNeutral.setTuningProfile(prof);
        BotSearchStats stQDraw;
        CHECK_FALSE(engNeutral.chooseMove(qDrawBoard, &stQDraw).empty());
        // Moves leaving A35 capturable by B36e ("36-34x35") hit maxPliesPerGame=2 in quiesce() -> -210!
        CHECK_TRUE(stQDraw.bestScore >= -210);
    }

    // 3. StockAlphaBetaAgent opt-in dynamic_contempt, mandatory reset on onGameStarted/onGameOver/onConfigure,
    //    TT preservation within a game vs TT clear when effective contempt changes, and concurrent reconfigure safety!
    {
        OctiBotConfigStore cfg;
        cfg.set("use_opening_book", "false");
        cfg.set("root_score_jitter", "0");
        cfg.set("lazy_smp_threads", "1");
        cfg.set("max_search_depth", "3");
        cfg.set("time_budget_ms", "200");
        cfg.set("tt_size_log2", "12");

        StockAlphaBetaAgent agent(cfg);
        CHECK_FALSE(agent.dynamicContemptEnabled());
        CHECK_EQUAL(0, agent.staticContemptCp());
        CHECK_EQUAL(0, agent.effectiveContemptCp());

        GameViewData gv;
        gv.roomId = "room-g1";
        gv.mode = "2P";
        gv.bases = 3;
        gv.phase = "IN_PROGRESS";

        BotMatchContext strongSelfCtx;
        strongSelfCtx.roomId = "room-g1";
        strongSelfCtx.variantCode = "2P_3B";
        strongSelfCtx.selfVariantElo = 1440;
        strongSelfCtx.opponentVariantElo = 1200;
        strongSelfCtx.eloDiff = 240;
        strongSelfCtx.headToHeadAvailable = true;
        strongSelfCtx.h2h.requestedVariant.games = 8;
        strongSelfCtx.h2h.requestedVariant.wins = 7;
        strongSelfCtx.h2h.requestedVariant.losses = 1;

        // Default dynamic_contempt = false MUST ignore BotMatchContext and stay at 0
        std::string greeting;
        agent.onGameStarted(gv, 1, greeting);
        agent.onMatchContext(gv, 1, strongSelfCtx);
        CHECK_EQUAL(0, agent.effectiveContemptCp());

        // Opt into dynamic_contempt = true
        cfg.set("dynamic_contempt", "true");
        agent.onConfigure(cfg);
        CHECK_TRUE(agent.dynamicContemptEnabled());
        CHECK_EQUAL(0, agent.effectiveContemptCp());

        agent.onGameStarted(gv, 1, greeting);
        agent.onMatchContext(gv, 1, strongSelfCtx);
        const int game1Contempt = agent.effectiveContemptCp();
        CHECK_TRUE(game1Contempt > 0 && game1Contempt <= 250);

        OctiBoard searchBoard(GAME_MODE_2, false, false, GAME_BASES_3);
        searchBoard.fromPositionString(
            "2:3:0:0:P:A:-:0:4,0,11,0:4,0,11,0:A33a,A53,A73,B37e,B57,B77");
        BotMoveTelemetry telem1;
        CHECK_FALSE(agent.computeMove(searchBoard, gv, 1, -1, &telem1).empty());
        CHECK_EQUAL(game1Contempt, agent.engine().tuningProfile().contemptCp);
        CHECK_TRUE(agent.engine().transpositionTablePopulatedCount() > 0u);
        const std::uint64_t genAfterPly1 = agent.engine().transpositionTableClearGeneration();

        // Second turn in the SAME game must NOT clear TT
        gv.plyCount = 2;
        CHECK_FALSE(agent.computeMove(searchBoard, gv, 1, -1, &telem1).empty());
        CHECK_EQUAL(genAfterPly1, agent.engine().transpositionTableClearGeneration());
        CHECK_TRUE(agent.engine().transpositionTablePopulatedCount() > 0u);

        // onGameOver MUST reset effective contempt back to static 0 AND clear TT
        agent.onGameOver(gv, 1);
        CHECK_EQUAL(0, agent.effectiveContemptCp());
        CHECK_EQUAL(0u, agent.engine().transpositionTablePopulatedCount());
        CHECK_TRUE(agent.engine().transpositionTableClearGeneration() > genAfterPly1);

        // Now start Game 2 vs stronger opponent (negative dynamic contempt), populate TT,
        // then start Game 3 WITHOUT onGameOver and simulate failed H2H fetch (headToHeadAvailable=false, eloDiff=0):
        // Game 3 MUST NOT inherit Game 2's negative contempt and MUST clear TT!
        BotMatchContext weakerSelfCtx;
        weakerSelfCtx.roomId = "room-g2";
        weakerSelfCtx.variantCode = "2P_3B";
        weakerSelfCtx.selfVariantElo = 1100;
        weakerSelfCtx.opponentVariantElo = 1400;
        weakerSelfCtx.eloDiff = -300;
        weakerSelfCtx.headToHeadAvailable = true;
        weakerSelfCtx.h2h.requestedVariant.games = 6;
        weakerSelfCtx.h2h.requestedVariant.wins = 0;
        weakerSelfCtx.h2h.requestedVariant.losses = 6;

        gv.roomId = "room-g2";
        gv.plyCount = 0;
        agent.onGameStarted(gv, 1, greeting);
        agent.onMatchContext(gv, 1, weakerSelfCtx);
        const int game2Contempt = agent.effectiveContemptCp();
        CHECK_TRUE(game2Contempt < 0 && game2Contempt >= -250);
        CHECK_FALSE(agent.computeMove(searchBoard, gv, 1, -1, &telem1).empty());
        CHECK_TRUE(agent.engine().transpositionTablePopulatedCount() > 0u);
        const std::uint64_t genGame2 = agent.engine().transpositionTableClearGeneration();

        // Enter Game 3 directly (no onGameOver) with failed H2H
        gv.roomId = "room-g3";
        agent.onGameStarted(gv, 1, greeting);
        CHECK_EQUAL(0, agent.effectiveContemptCp());
        CHECK_EQUAL(0u, agent.engine().transpositionTablePopulatedCount());
        CHECK_TRUE(agent.engine().transpositionTableClearGeneration() > genGame2);

        BotMatchContext failedH2hCtx;
        failedH2hCtx.roomId = "room-g3";
        failedH2hCtx.variantCode = "2P_3B";
        failedH2hCtx.headToHeadAvailable = false;
        failedH2hCtx.eloDiff = 0;
        agent.onMatchContext(gv, 1, failedH2hCtx);
        CHECK_EQUAL(0, agent.effectiveContemptCp());

        // Concurrent onConfigure stress while computeMove runs on another thread (TSan/ASan check)
        std::atomic<bool> keepRunning{true};
        std::thread reconfigThread([&]() {
            for (int iter = 0; iter < 30 && keepRunning.load(); ++iter) {
                OctiBotConfigStore c = cfg;
                c.set("contempt", (iter % 2 == 0) ? "45" : "-45");
                c.set("dynamic_contempt", (iter % 3 == 0) ? "false" : "true");
                agent.onConfigure(c);
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        });
        for (int s = 0; s < 6; ++s) {
            CHECK_FALSE(agent.computeMove(searchBoard, gv, 1, -1, &telem1).empty());
        }
        keepRunning.store(false);
        reconfigThread.join();
    }
}

TEST(OctiBotCapabilitiesAndContemptEnvelope3Test,
     HeadToHeadAndOnMatchContextBeforePly1Including4POpposingSeatPassSeatAndHttpFailure)
{
    CHECK_TRUE(env != nullptr && env->port > 0);

    auto owner = loginTestHuman(*env, "sub-e3-h2h-owner", "h2h_owner");
    auto humanEnemy1 = loginTestHuman(*env, "sub-e3-h2h-enemy1", "h2h_enemy1");
    auto humanPartner = loginTestHuman(*env, "sub-e3-h2h-partner", "h2h_partner");
    auto humanEnemy2 = loginTestHuman(*env, "sub-e3-h2h-enemy2", "h2h_enemy2");
    CHECK_TRUE(owner.profile.playerId > 0);
    CHECK_TRUE(humanEnemy1.profile.playerId > 0);
    CHECK_TRUE(humanPartner.profile.playerId > 0);
    CHECK_TRUE(humanEnemy2.profile.playerId > 0);
    env->store.setAdminPlayerUuids({owner.profile.uuid});
    CHECK_TRUE(env->store.isPlayerAdmin(owner.profile.playerId));

    auto rBot = env->store.createRobot(owner.profile.playerId, "h2h_spy_bot", "H2H Spy Bot");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rBot.status));

    // Seed an archived online 2P_3B win for h2h_spy_bot over h2h_enemy1 + an archived 4P win vs enemy team
    {
        const std::int64_t nowSec = env->store.currentEpochSec();
        GameRecord rec2p;
        rec2p.gameId = "e3-h2h-seed-2p-1";
        rec2p.gameMode = "2P";
        rec2p.gameBases = 3;
        rec2p.p1RobotId = rBot.robot.robotId;
        rec2p.p1Handle = "h2h_spy_bot";
        rec2p.p2PlayerId = humanEnemy1.profile.playerId;
        rec2p.p2Handle = humanEnemy1.profile.handle;
        rec2p.result = "P1_WIN";
        rec2p.winnerSeat = 1;
        rec2p.winner = "A";
        rec2p.termination = "BASE_CAPTURE";
        rec2p.plyCount = 24;
        rec2p.octiTranscript = "{}";
        rec2p.finalFen = "2:3:0:0:P:A:-:0:4,0,12,0:4,0,12,0:A33,A53,A73,B37,B57,B77";
        rec2p.source = "online";
        rec2p.status = "GAME_OVER";
        rec2p.rated = 1;
        rec2p.eloPool = 2;
        rec2p.startedAt = nowSec - 120;
        rec2p.endedAt = nowSec - 60;
        std::string archErr;
        CHECK_EQUAL(static_cast<int>(ArchiveStatus::OK),
                    static_cast<int>(env->store.archiveGame(rec2p, archErr)));

        GameRecord rec4p;
        rec4p.gameId = "e3-h2h-seed-4p-1";
        rec4p.gameMode = "4P";
        rec4p.gameBases = 1;
        rec4p.p1RobotId = rBot.robot.robotId;
        rec4p.p1Handle = "h2h_spy_bot";
        rec4p.p2PlayerId = humanEnemy1.profile.playerId;
        rec4p.p2Handle = humanEnemy1.profile.handle;
        rec4p.p3PlayerId = humanPartner.profile.playerId;
        rec4p.p3Handle = humanPartner.profile.handle;
        rec4p.p4PlayerId = humanEnemy2.profile.playerId;
        rec4p.p4Handle = humanEnemy2.profile.handle;
        rec4p.result = "TEAM_13_WIN";
        rec4p.winnerSeat = 1;
        rec4p.winner = "A";
        rec4p.termination = "BASE_CAPTURE";
        rec4p.plyCount = 40;
        rec4p.octiTranscript = "{}";
        rec4p.finalFen = "4:1:0:0:P:A:-:0:4,0,12,0:4,0,12,0:4,0,12,0:4,0,12,0:A22,B28,C88,D82";
        rec4p.source = "online";
        rec4p.status = "GAME_OVER";
        rec4p.rated = 1;
        rec4p.eloPool = 2;
        rec4p.startedAt = nowSec - 90;
        rec4p.endedAt = nowSec - 30;
        CHECK_EQUAL(static_cast<int>(ArchiveStatus::OK),
                    static_cast<int>(env->store.archiveGame(rec4p, archErr)));
    }

    auto makeBotCfg = [&]() {
        OctiBotConfigStore c;
        c.set("server_host", "127.0.0.1");
        c.set("server_port", std::to_string(env->port));
        c.set("robot_name", "h2h_spy_bot");
        c.set("bot_token", rBot.rawToken);
        c.set("table_behavior", "idle");
        c.set("dynamic_contempt", "true");
        c.set("time_budget_ms", "40");
        c.set("max_search_depth", "1");
        c.set("lazy_smp_threads", "1");
        c.set("min_move_think_ms", "0");
        c.set("announce_move_search_chat", "false");
        c.set("verbosity", "quiet");
        return c;
    };

    // 1. 2P_3B match: verify onGameStarted -> onMatchContext -> computeMove:ply0 strict ordering & H2H payload
    {
        OctiNetworkClient enemy1Client;
        enemy1Client.setEndpoint("127.0.0.1", env->port);
        enemy1Client.setSessionToken(humanEnemy1.sessionToken);

        CreateTableRequest req;
        req.mode = "2P";
        req.bases = 3;
        req.allowRobots = true;
        req.rated = true;
        req.seat = 2; // Bot joins Seat 1 and moves on ply 0
        auto tbl = enemy1Client.createTable(req);
        CHECK_TRUE(tbl.ok);

        OctiBotConfigStore cfg = makeBotCfg();
        auto spyUPtr = std::make_unique<MatchContextOrderSpyAgent>(cfg);
        MatchContextOrderSpyAgent *spy = spyUPtr.get();
        OctiBotRunner runner(std::move(spyUPtr), cfg);

        std::string err;
        CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
        runner.start();

        int seat = 0;
        CHECK_TRUE_TEXT(runner.joinRoomById(tbl.data.roomId, 1, seat, err), err.c_str());

        bool ply1Submitted = false;
        for (int i = 0; i < 120; ++i) {
            auto gv = enemy1Client.fetchGameView(tbl.data.roomId);
            if (gv.ok && gv.data.plyCount >= 1) {
                ply1Submitted = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        runner.stop();
        (void) enemy1Client.resignGame(tbl.data.roomId);
        (void) enemy1Client.leaveTable(tbl.data.roomId);

        CHECK_TRUE_TEXT(ply1Submitted, "Bot did not submit ply-1 move after onMatchContext");

        const auto evs = spy->snapshotEvents();
        CHECK_TRUE(evs.size() >= 3u);
        CHECK_EQUAL("onGameStarted:" + tbl.data.roomId, evs[0]);
        CHECK_EQUAL("onMatchContext:" + tbl.data.roomId, evs[1]);
        CHECK_EQUAL("computeMove:" + tbl.data.roomId + ":ply0", evs[2]);

        const auto ctxs = spy->snapshotContexts();
        CHECK_EQUAL(1u, ctxs.size());
        CHECK_EQUAL(tbl.data.roomId, ctxs[0].roomId);
        CHECK_EQUAL("2P_3B", ctxs[0].variantCode);
        CHECK_EQUAL(humanEnemy1.profile.handle, ctxs[0].opponentHandle);
        CHECK_EQUAL(humanEnemy1.profile.uuid, ctxs[0].opponentUuid);
        CHECK_FALSE(ctxs[0].opponentIsRobot);
        CHECK_TRUE(ctxs[0].headToHeadAvailable);
        CHECK_EQUAL(1, ctxs[0].h2h.requestedVariant.games);
        CHECK_EQUAL(1, ctxs[0].h2h.requestedVariant.wins);
        CHECK_EQUAL(2, ctxs[0].h2h.overall.games);
        CHECK_EQUAL(OCTI_ROBOT_MAX_PLIES_2P_3B, ctxs[0].serverMaxPliesForVariant);
        CHECK_EQUAL(OCTI_MIN_RATED_RESIGN_PLIES_CASUAL, ctxs[0].serverMinResignPlies);
        CHECK_EQUAL(OCTI_ARENA_RATED_PAIR_CAP_24H, ctxs[0].pairCap);
        CHECK_EQUAL(0, spy->contemptAfterGameStarted());
        CHECK_TRUE(spy->contemptAfterMatchContext() > 0);
        CHECK_EQUAL(spy->contemptAfterMatchContext(), spy->contemptAtComputeMove());
    }

    // 2. 4-seat 4P match: Bot in Seat 1, Allied Partner in Seat 3, Opponents in Seats 2 & 4 ->
    //    MUST pick opposing team (Seat 2, (2 % 2) != (1 % 2)), NEVER allied partner Seat 3!
    {
        OctiNetworkClient enemy1Client;
        enemy1Client.setEndpoint("127.0.0.1", env->port);
        enemy1Client.setSessionToken(humanEnemy1.sessionToken);

        OctiNetworkClient partnerClient;
        partnerClient.setEndpoint("127.0.0.1", env->port);
        partnerClient.setSessionToken(humanPartner.sessionToken);

        OctiNetworkClient enemy2Client;
        enemy2Client.setEndpoint("127.0.0.1", env->port);
        enemy2Client.setSessionToken(humanEnemy2.sessionToken);

        CreateTableRequest req4p;
        req4p.mode = "4P";
        req4p.bases = 1;
        req4p.allowRobots = true;
        req4p.rated = true;
        req4p.seat = 3; // Allied partner hosts in Seat 3!
        auto tbl4p = partnerClient.createTable(req4p);
        CHECK_TRUE(tbl4p.ok);
        CHECK_TRUE(enemy1Client.joinTable(tbl4p.data.roomId, 2).ok);
        CHECK_TRUE(enemy2Client.joinTable(tbl4p.data.roomId, 4).ok);

        OctiBotConfigStore cfg = makeBotCfg();
        auto spyUPtr = std::make_unique<MatchContextOrderSpyAgent>(cfg);
        MatchContextOrderSpyAgent *spy = spyUPtr.get();
        OctiBotRunner runner(std::move(spyUPtr), cfg);

        std::string err;
        CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
        runner.start();

        int seat = 0;
        CHECK_TRUE_TEXT(runner.joinRoomById(tbl4p.data.roomId, 1, seat, err), err.c_str());
        CHECK_EQUAL(1, seat);

        bool ply1Submitted = false;
        for (int i = 0; i < 120; ++i) {
            auto gv = partnerClient.fetchGameView(tbl4p.data.roomId);
            if (gv.ok && gv.data.plyCount >= 1) {
                ply1Submitted = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        runner.stop();
        (void) partnerClient.resignGame(tbl4p.data.roomId);
        (void) partnerClient.leaveTable(tbl4p.data.roomId);
        (void) enemy1Client.leaveTable(tbl4p.data.roomId);
        (void) enemy2Client.leaveTable(tbl4p.data.roomId);

        CHECK_TRUE_TEXT(ply1Submitted, "Bot did not submit ply-1 move in 4P match");
        const auto ctxs = spy->snapshotContexts();
        CHECK_EQUAL(1u, ctxs.size());
        CHECK_EQUAL("4P", ctxs[0].variantCode);
        CHECK_TRUE(ctxs[0].opponentHandle != humanPartner.profile.handle);
        CHECK_TRUE(ctxs[0].opponentUuid != humanPartner.profile.uuid);
        CHECK_EQUAL(humanEnemy1.profile.handle, ctxs[0].opponentHandle);
        CHECK_EQUAL(humanEnemy1.profile.uuid, ctxs[0].opponentUuid);
        CHECK_TRUE(ctxs[0].headToHeadAvailable);
        CHECK_EQUAL(1, ctxs[0].h2h.requestedVariant.games);
        CHECK_EQUAL(OCTI_ROBOT_MAX_PLIES_4P, ctxs[0].serverMaxPliesForVariant);
    }

    // 3. Tournament seat-pass opponent fallback: pass seat has empty playerUuid & robotUuid ->
    //    onMatchContext fires cleanly before ply 1 with headToHeadAvailable = false!
    {
        TournamentRecord tourInit;
        tourInit.slug = "e3-pass-cup";
        tourInit.title = "E3 Pass Cup";
        tourInit.status = "LIVE";
        tourInit.format = "swiss";
        tourInit.variantCode = "2P_3B";
        tourInit.participantMode = "mixed";
        tourInit.authMode = "google_or_pass";
        tourInit.initialMs = 180000;
        tourInit.incrementMs = 2000;
        TournamentRecord tourCreated;
        std::string tourErr;
        CHECK_EQUAL(static_cast<int>(TournamentStoreStatus::OK),
                    static_cast<int>(env->store.createTournament(
                        owner.profile.playerId, tourInit, {owner.profile.playerId},
                        true, tourCreated, tourErr)));

        IssuedTournamentPass issuedPass;
        CHECK_EQUAL(static_cast<int>(TournamentStoreStatus::OK),
                    static_cast<int>(env->store.issueTournamentPass(
                        tourCreated.tournamentId, owner.profile.playerId,
                        "Guest Seat 7", env->store.currentEpochSec() + 3600,
                        true, issuedPass, tourErr)));
        auto redeemed = env->store.redeemTournamentPass(
            tourCreated.tournamentId, issuedPass.rawRedeemCode);
        CHECK_EQUAL(static_cast<int>(TournamentStoreStatus::OK),
                    static_cast<int>(redeemed.status));
        const int64_t passActorId =
            makeTournamentPassActorId(redeemed.pass.passId);
        const int64_t botActorId = makeRobotActorId(rBot.robot.robotId);

        OctiBotConfigStore cfg = makeBotCfg();
        cfg.set("table_behavior", "auto");
        auto spyUPtr = std::make_unique<MatchContextOrderSpyAgent>(cfg);
        MatchContextOrderSpyAgent *spy = spyUPtr.get();
        OctiBotRunner runner(std::move(spyUPtr), cfg);

        std::string err;
        CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
        runner.start();

        // Wait briefly for lobby SSE stream
        for (int i = 0; i < 40 && !runner.networkClient().isLobbyEventStreamActive(); ++i) {
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }

        // Bring pass actor online in GameRoomManager so createTournamentRoom starts IN_PROGRESS
        OctiNetworkClient passClient;
        passClient.setEndpoint("127.0.0.1", env->port);
        passClient.setSessionToken(redeemed.rawToken);
        PresenceHeartbeatRequest hb;
        hb.sessionId = "pass-sess-1";
        hb.activity = "IN_LOBBY";
        (void) passClient.sendPresenceHeartbeat(hb);

        GameTableConfig tCfg;
        tCfg.mode = GAME_MODE_2;
        tCfg.bases = GAME_BASES_3;
        tCfg.timeControl.enabled = true;
        tCfg.timeControl.initialMs = 180000;
        tCfg.timeControl.incrementMs = 2000;
        tCfg.isTournamentRoom = true;
        tCfg.tournamentId = tourCreated.tournamentId;
        tCfg.tournamentSlug = tourCreated.slug;
        tCfg.tournamentTitle = tourCreated.title;
        tCfg.tournamentRound = 1;
        tCfg.tournamentMatchId = "r1-pass";

        RoomResult tRes = env->rooms->createTournamentRoom(tCfg, botActorId, passActorId);
        CHECK_EQUAL(static_cast<int>(RoomCode::OK), static_cast<int>(tRes.code));
        if (runner.currentRoomId() != tRes.roomId) {
            (void) passClient.joinTable(tRes.roomId, 2);
        }

        bool sawPassCtxAndMove = false;
        for (int i = 0; i < 150; ++i) {
            const auto evs = spy->snapshotEvents();
            if (evs.size() >= 3u) {
                sawPassCtxAndMove = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        runner.stop();

        CHECK_TRUE_TEXT(sawPassCtxAndMove,
                        "Bot did not fire onMatchContext + computeMove against tournament pass seat");
        const auto evs = spy->snapshotEvents();
        CHECK_EQUAL("onGameStarted:" + tRes.roomId, evs[0]);
        CHECK_EQUAL("onMatchContext:" + tRes.roomId, evs[1]);
        CHECK_EQUAL("computeMove:" + tRes.roomId + ":ply0", evs[2]);

        const auto ctxs = spy->snapshotContexts();
        CHECK_EQUAL(1u, ctxs.size());
        CHECK_FALSE(ctxs[0].headToHeadAvailable);
        CHECK_TRUE(ctxs[0].opponentUuid.empty());
        CHECK_EQUAL("Guest Seat 7", ctxs[0].opponentHandle);
        CHECK_TRUE(ctxs[0].isTournamentRoom);
        CHECK_EQUAL(OCTI_MIN_RATED_RESIGN_PLIES_TOURNAMENT_2SEAT,
                    ctxs[0].serverMinResignPlies);
    }

    // 4. H2H HTTP 500 failure fallback: WireSpyOctiServer injects 500 on /api/v1/archive/head-to-head ->
    //    onMatchContext still runs before ply 1 with headToHeadAvailable = false and submits ply 1 move!
    {
        WireSpyOctiServer spySrv;
        spySrv.headToHeadStatus.store(500);
        spySrv.registerBot("octi_bot_h2h_fail_tok", "ruuid-h2h-fail", "h2h_fail_bot");

        WireSpyOctiServer::RoomRecord r;
        r.roomId = "h2h-fail-room";
        r.mode = "2P";
        r.bases = 3;
        r.phase = "IN_PROGRESS";
        r.allowRobots = true;
        r.turnSeat = 1;
        r.plyCount = 0;
        r.seats = {
            {1, "h2h_fail_bot", "ruuid-h2h-fail", "ruuid-h2h-fail", true, true},
            {2, "opp_human", "puuid-opp-human", "", false, true}
        };
        spySrv.upsertRoom(r);

        OctiBotConfigStore cfg;
        cfg.set("server_host", "127.0.0.1");
        cfg.set("server_port", std::to_string(spySrv.port));
        cfg.set("robot_name", "h2h_fail_bot");
        cfg.set("bot_token", "octi_bot_h2h_fail_tok");
        cfg.set("table_behavior", "auto");
        cfg.set("dynamic_contempt", "true");
        cfg.set("time_budget_ms", "40");
        cfg.set("max_search_depth", "1");
        cfg.set("lazy_smp_threads", "1");
        cfg.set("announce_move_search_chat", "false");
        cfg.set("verbosity", "quiet");

        auto spyUPtr = std::make_unique<MatchContextOrderSpyAgent>(cfg);
        MatchContextOrderSpyAgent *spy = spyUPtr.get();
        OctiBotRunner runner(std::move(spyUPtr), cfg);

        std::string err;
        CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
        runner.start();

        bool submitted = false;
        for (int i = 0; i < 120; ++i) {
            std::unique_lock<std::mutex> lock(spySrv.mu);
            if (!spySrv.recordedMoves.empty()) {
                submitted = true;
                break;
            }
            lock.unlock();
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        runner.stop();
        spySrv.stop();

        CHECK_TRUE_TEXT(submitted, "Bot failed to submit move when H2H returned HTTP 500");
        CHECK_TRUE(spySrv.headToHeadHits.load() >= 1);
        const auto evs = spy->snapshotEvents();
        CHECK_TRUE(evs.size() >= 3u);
        CHECK_EQUAL("onGameStarted:h2h-fail-room", evs[0]);
        CHECK_EQUAL("onMatchContext:h2h-fail-room", evs[1]);
        CHECK_EQUAL("computeMove:h2h-fail-room:ply0", evs[2]);
        const auto ctxs = spy->snapshotContexts();
        CHECK_EQUAL(1u, ctxs.size());
        CHECK_FALSE(ctxs[0].headToHeadAvailable);
        CHECK_EQUAL(0, spy->contemptAtComputeMove());
    }
}

TEST(OctiBotCapabilitiesAndContemptEnvelope3Test,
     ExhibitionRoomPolicyParityAndMatchFoundPreemptionFromHostedCasualWaitingUnderHumansOnly)
{
    // 1. Policy parity unit assertions for isExhibitionRoom = true (isTournamentRoom = false)
    {
        OctiBotConfigStore strictCfg;
        strictCfg.set("opponent_filter", "humans_only");
        strictCfg.set("friends_only", "true");
        strictCfg.set("friend_list", "alice");
        strictCfg.set("accept_modes", "2P");
        strictCfg.set("accept_bases", "3");
        strictCfg.set("accept_time_control", "untimed_only");
        strictCfg.set("accept_takeback", "true");
        strictCfg.set("tournament_timed_time_budget_max_ms", "42000");
        OctiBotPolicyEngine pol(strictCfg);

        TableSeatInfo robotSeat;
        robotSeat.seat = 1;
        robotSeat.handle = "rival_bot";
        robotSeat.isRobot = true;

        TableSummaryInfo casualOfkRobotTable;
        casualOfkRobotTable.roomId = "casual-ofk-bot";
        casualOfkRobotTable.phase = "WAITING_FOR_PLAYERS";
        casualOfkRobotTable.mode = "OFK";
        casualOfkRobotTable.bases = 1;
        casualOfkRobotTable.allowRobots = true;
        casualOfkRobotTable.allowTakeback = false;
        casualOfkRobotTable.timeControlEnabled = true;
        casualOfkRobotTable.initialMs = 300000;
        casualOfkRobotTable.incrementMs = 3000;
        casualOfkRobotTable.seatsTotal = 2;
        casualOfkRobotTable.seatsFilled = 1;
        casualOfkRobotTable.hostHandle = "rival_bot";
        casualOfkRobotTable.seats = {robotSeat};
        casualOfkRobotTable.isTournamentRoom = false;
        casualOfkRobotTable.isExhibitionRoom = false;

        CHECK_FALSE(pol.isTableCompatible(casualOfkRobotTable, "owner_h", "my_bot"));
        CHECK_TRUE(pol.shouldKickSeatedPlayer(robotSeat, "owner_h", false));

        TableSummaryInfo exhibTable = casualOfkRobotTable;
        exhibTable.roomId = "exhib-ofk-bot";
        exhibTable.isExhibitionRoom = true;
        CHECK_TRUE(pol.isTableCompatible(exhibTable, "owner_h", "my_bot"));
        CHECK_FALSE(pol.shouldKickSeatedPlayer(robotSeat, "owner_h", true));

        TableSeatInfo friendSeat;
        friendSeat.seat = 1;
        friendSeat.handle = "alice";
        TableSummaryInfo casualFriendTable;
        casualFriendTable.roomId = "casual-alice";
        casualFriendTable.phase = "WAITING_FOR_PLAYERS";
        casualFriendTable.mode = "2P";
        casualFriendTable.bases = 3;
        casualFriendTable.allowRobots = true;
        casualFriendTable.allowTakeback = true;
        casualFriendTable.timeControlEnabled = false;
        casualFriendTable.seatsTotal = 2;
        casualFriendTable.seatsFilled = 1;
        casualFriendTable.hostHandle = "alice";
        casualFriendTable.seats = {friendSeat};

        auto ranked = pol.rankCompatibleTables({casualFriendTable, exhibTable}, "owner_h", "my_bot");
        CHECK_EQUAL(2u, ranked.size());
        CHECK_EQUAL("exhib-ofk-bot", ranked[0].roomId);

        GameViewData gvExhib;
        gvExhib.mode = "2P";
        gvExhib.bases = 3;
        gvExhib.timeControlEnabled = true;
        gvExhib.initialMs = 600000;
        gvExhib.incrementMs = 5000;
        gvExhib.isTournamentRoom = false;
        gvExhib.isExhibitionRoom = true;
        GameSeatInfo humanS1;
        humanS1.seat = 1;
        humanS1.handle = "human_challenger";
        humanS1.playerUuid = "puuid-1";
        GameSeatInfo botS2;
        botS2.seat = 2;
        botS2.handle = "my_bot";
        botS2.robotUuid = "ruuid-2";
        botS2.isRobot = true;
        gvExhib.seats = {humanS1, botS2};

        CHECK_TRUE(isMaxEffortTimedGame(pol.timedClockPolicy(), gvExhib));
        CHECK_FALSE(effectiveTimedSoftStop(pol.timedClockPolicy(), gvExhib));
        CHECK_EQUAL(42000, effectiveTimedTimeBudgetMaxMs(pol.timedClockPolicy(), gvExhib));

        // accept_tournament_matches = false MUST opt out of exhibition rooms too
        strictCfg.set("accept_tournament_matches", "false");
        pol.configure(strictCfg);
        CHECK_FALSE(pol.isTableCompatible(exhibTable, "owner_h", "my_bot"));
    }

    // 2. Live HTTP + SSE integration: host_only + humans_only runner hosts casual waiting room,
    //    receives MATCH_FOUND for an is_exhibition_room=true (is_tournament_room=false) robot-vs-robot
    //    match, preempts casual room, suppresses casual chat, does NOT resign under humans_only,
    //    plays ply 1, and exits immediately on GAME_OVER with tournament_post_game_linger_sec = 0!
    {
        WireSpyOctiServer spySrv;
        const std::string botTok = "octi_bot_exhib_preempt_tok";
        spySrv.registerBot(botTok, "ruuid-exhib-1", "exhib_bot");

        OctiBotConfigStore cfg;
        cfg.set("server_host", "127.0.0.1");
        cfg.set("server_port", std::to_string(spySrv.port));
        cfg.set("robot_name", "exhib_bot");
        cfg.set("bot_token", botTok);
        cfg.set("table_behavior", "host_only");
        cfg.set("host_seat", "1");
        cfg.set("opponent_filter", "humans_only");
        cfg.set("friends_only", "true");
        cfg.set("friend_list", "nobody_friend");
        cfg.set("accept_modes", "2P");
        cfg.set("accept_tournament_matches", "true");
        cfg.set("tournament_suppress_casual_chat", "true");
        cfg.set("tournament_post_game_linger_sec", "0");
        cfg.set("greeting_game_start", "CASUAL_GREETING_SHOULD_NOT_APPEAR");
        cfg.set("chat_game_over_win", "CASUAL_WIN_SHOULD_NOT_APPEAR");
        cfg.set("chat_goodbye", "CASUAL_GOODBYE_SHOULD_NOT_APPEAR");
        cfg.set("announce_move_search_chat", "false");
        cfg.set("time_budget_ms", "40");
        cfg.set("max_search_depth", "1");
        cfg.set("lazy_smp_threads", "1");
        cfg.set("verbosity", "quiet");

        auto spyAgentUPtr = std::make_unique<MatchContextOrderSpyAgent>(cfg);
        MatchContextOrderSpyAgent *spyAgent = spyAgentUPtr.get();
        OctiBotRunner runner(std::move(spyAgentUPtr), cfg);

        std::string err;
        CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
        runner.start();

        std::string hostedCasualRoom;
        for (int i = 0; i < 120; ++i) {
            if (!runner.currentRoomId().empty() &&
                runner.currentPhase() == "WAITING_FOR_PLAYERS" &&
                spySrv.connectedLobbyStreamCount() >= 1u) {
                hostedCasualRoom = runner.currentRoomId();
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        CHECK_FALSE_TEXT(hostedCasualRoom.empty(),
                         "Runner did not host casual waiting room before exhibition MATCH_FOUND");

        // Create assigned robot-vs-robot Exhibition match (isExhibitionRoom=true, isTournamentRoom=false)
        WireSpyOctiServer::RoomRecord exhibRoom;
        exhibRoom.roomId = "exhib-match-01";
        exhibRoom.mode = "2P";
        exhibRoom.bases = 3;
        exhibRoom.phase = "IN_PROGRESS";
        exhibRoom.allowRobots = true;
        exhibRoom.isTournamentRoom = false;
        exhibRoom.isExhibitionRoom = true;
        exhibRoom.turnSeat = 1;
        exhibRoom.plyCount = 0;
        exhibRoom.fen = "2:3:0:0:P:A:-:0:4,0,12,0:4,0,12,0:A33,A53,A73,B37,B57,B77";
        exhibRoom.seats = {
            {1, "exhib_bot", "ruuid-exhib-1", "ruuid-exhib-1", true, true},
            {2, "rival_exhib_bot", "ruuid-exhib-2", "ruuid-exhib-2", true, true}
        };
        spySrv.upsertRoom(exhibRoom);

        spySrv.broadcastLobbySse("MATCH_FOUND", 10, {
            {"type", "MATCH_FOUND"},
            {"handle", "exhib_bot"},
            {"robot_uuid", "ruuid-exhib-1"},
            {"room_id", "exhib-match-01"},
            {"is_tournament_room", false},
            {"is_exhibition_room", true}
        });

        bool playedExhibitionPly1 = false;
        for (int i = 0; i < 150; ++i) {
            std::unique_lock<std::mutex> lock(spySrv.mu);
            for (const auto &mv : spySrv.recordedMoves) {
                if (mv.first == "exhib-match-01" && !mv.second.empty()) {
                    playedExhibitionPly1 = true;
                    break;
                }
            }
            lock.unlock();
            if (playedExhibitionPly1) {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        CHECK_TRUE_TEXT(playedExhibitionPly1,
                        "Runner did not preempt casual waiting room and submit ply-1 move in exhibition room");
        CHECK_EQUAL(0, spySrv.resignHits.load());

        // Verify hosted casual waiting room was purged/cleaned up on preemption
        {
            std::lock_guard<std::mutex> lock(spySrv.mu);
            CHECK_TRUE(spySrv.rooms.find(hostedCasualRoom) == spySrv.rooms.end());
        }

        // Verify BotMatchContext flagged isExhibitionRoom = true && isTournamentRoom = false
        const auto ctxs = spyAgent->snapshotContexts();
        CHECK_EQUAL(1u, ctxs.size());
        CHECK_EQUAL("exhib-match-01", ctxs[0].roomId);
        CHECK_TRUE(ctxs[0].isExhibitionRoom);
        CHECK_FALSE(ctxs[0].isTournamentRoom);
        CHECK_EQUAL(OCTI_MIN_RATED_RESIGN_PLIES_TOURNAMENT_2SEAT,
                    ctxs[0].serverMinResignPlies);

        // Transition exhibition room to FINISHED and verify immediate post-game exit (linger = 0) & 0 casual chat
        {
            std::lock_guard<std::mutex> lock(spySrv.mu);
            auto it = spySrv.rooms.find("exhib-match-01");
            CHECK_TRUE(it != spySrv.rooms.end());
            it->second.phase = "FINISHED";
        }
        runner.wakeAllActiveRunners(true, false);

        bool leftExhibitionFast = false;
        for (int i = 0; i < 120; ++i) {
            if (runner.currentRoomId() != "exhib-match-01") {
                leftExhibitionFast = true;
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        runner.stop();
        spySrv.stop();

        CHECK_TRUE_TEXT(leftExhibitionFast,
                        "Runner did not leave finished exhibition room promptly under tournament_post_game_linger_sec=0");
        CHECK_TRUE(spySrv.recordedGameChats.empty());
    }
}

TEST(OctiBotCapabilitiesAndContemptEnvelope3Test,
     OptionalAutoJoinAndAutoCheckinTournamentsLifecycle)
{
    CHECK_TRUE(env != nullptr && env->port > 0);

    // 1. Policy-only key registration & effective config defaults
    CHECK_TRUE(OctiBotRunner::isPolicyOnlyConfigKey("auto_join_tournaments"));
    CHECK_TRUE(OctiBotRunner::isPolicyOnlyConfigKey("auto_checkin_tournaments"));
    CHECK_FALSE(OctiBotRunner::configKeysRequireAgentReconfigure({
        {"auto_join_tournaments", "true"},
        {"auto_checkin_tournaments", "true"}
    }));
    CHECK_FALSE(OctiBotRunner::isPolicyOnlyConfigKey("contempt"));
    CHECK_FALSE(OctiBotRunner::isPolicyOnlyConfigKey("dynamic_contempt"));
    CHECK_TRUE(OctiBotRunner::configKeysRequireAgentReconfigure({{"contempt", "50"}}));
    CHECK_TRUE(OctiBotRunner::configKeysRequireAgentReconfigure({{"dynamic_contempt", "true"}}));

    OctiBotConfigStore defCfg;
    OctiBotRunner defRunner(std::make_unique<StockAlphaBetaAgent>(defCfg), defCfg);
    const auto defEff = defRunner.buildEffectiveConfigMap();
    CHECK_EQUAL("false", defEff.at("auto_join_tournaments"));
    CHECK_EQUAL("false", defEff.at("auto_checkin_tournaments"));
    CHECK_EQUAL("false", defEff.at("dynamic_contempt"));
    CHECK_EQUAL("0", defEff.at("contempt"));

    // 2. End-to-end tournament discovery, variant-filtered auto-join, and auto-check-in on real server
    auto admin = loginTestHuman(*env, "sub-e3-tour-admin", "tour_self_admin");
    CHECK_TRUE(admin.profile.playerId > 0);
    env->store.setAdminPlayerUuids({admin.profile.uuid});
    CHECK_TRUE(env->store.isPlayerAdmin(admin.profile.playerId));

    auto rBot = env->store.createRobot(admin.profile.playerId, "self_join_bot", "Self Join Bot");
    auto rLobby = env->store.createRobot(admin.profile.playerId, "self_lobby_bot", "Lobby Only Bot");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rBot.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rLobby.status));

    const std::int64_t nowSec = env->store.currentEpochSec();
    auto createOpenTour = [&](const std::string &slug,
                              const std::string &variantCode,
                              const std::string &participantMode) -> TournamentRecord {
        TournamentRecord rec;
        rec.slug = slug;
        rec.title = "Cup " + slug;
        rec.status = "REGISTRATION";
        rec.visibility = "public";
        rec.format = "swiss";
        rec.variantCode = variantCode;
        rec.participantMode = participantMode;
        rec.registrationMode = "open";
        rec.initialMs = 180000;
        rec.incrementMs = 2000;
        rec.minPlayers = 2;
        rec.maxPlayers = 16;
        rec.numRounds = 3;
        rec.checkinWindowSec = 600;
        rec.scheduledStartAt = nowSec + 120; // Inside checkinWindowSec -> checkin_status.open == true!
        TournamentRecord out;
        std::string err;
        CHECK_EQUAL(static_cast<int>(TournamentStoreStatus::OK),
                    static_cast<int>(env->store.createTournament(
                        admin.profile.playerId, rec, {admin.profile.playerId},
                        true, out, err)));
        return out;
    };

    const TournamentRecord tourSupported = createOpenTour("e3-ofk-open", "OFK", "mixed");
    const TournamentRecord tourUnsupported = createOpenTour("e3-4p2-open", "4P2", "robot_only");
    const TournamentRecord tourHumanOnly = createOpenTour("e3-human-open", "OFK", "human_only");

    // Verify lobby_only runner never joins even when auto_join_tournaments = true
    {
        OctiBotConfigStore lCfg;
        lCfg.set("server_host", "127.0.0.1");
        lCfg.set("server_port", std::to_string(env->port));
        lCfg.set("robot_name", "self_lobby_bot");
        lCfg.set("bot_token", rLobby.rawToken);
        lCfg.set("lobby_only", "true");
        lCfg.set("auto_join_tournaments", "true");
        lCfg.set("auto_checkin_tournaments", "true");
        lCfg.set("verbosity", "quiet");

        OctiBotRunner lRunner(std::make_unique<StockAlphaBetaAgent>(lCfg), lCfg);
        std::string err;
        CHECK_TRUE_TEXT(lRunner.connectAndAuthenticate(err), err.c_str());
        CHECK_FALSE(lRunner.pollTournamentSelfServiceNow());
    }

    // Start idle playing runner supporting {"2P_3B", "OFK"} (NOT "4P2") with auto_join + auto_checkin enabled
    OctiBotConfigStore cfg;
    cfg.set("server_host", "127.0.0.1");
    cfg.set("server_port", std::to_string(env->port));
    cfg.set("robot_name", "self_join_bot");
    cfg.set("bot_token", rBot.rawToken);
    cfg.set("table_behavior", "idle");
    cfg.set("auto_join_tournaments", "true");
    cfg.set("auto_checkin_tournaments", "true");
    cfg.set("verbosity", "quiet");

    auto selAgent = std::make_unique<SelectiveCapabilityProbeAgent>(
        cfg, std::set<std::string>{"2P_3B", "OFK"}, "tour-bot/1.0");
    OctiBotRunner runner(std::move(selAgent), cfg);

    std::string err;
    CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
    runner.start();

    const int64_t botActorId = makeRobotActorId(rBot.robot.robotId);
    bool checkedInSupported = false;
    for (int i = 0; i < 120; ++i) {
        TournamentParticipant p;
        if (env->store.getTournamentParticipant(tourSupported.tournamentId, botActorId, p) &&
            p.status == "CHECKED_IN" && p.roundCheckedInFor == 1) {
            checkedInSupported = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    runner.stop();

    CHECK_TRUE_TEXT(checkedInSupported,
                    "Idle runner did not auto-join and auto-check-in to supported OFK tournament");

    // Verify unsupported variant (4P2) and human_only tournament were NOT joined
    TournamentParticipant dummyPart;
    CHECK_FALSE(env->store.getTournamentParticipant(
        tourUnsupported.tournamentId, botActorId, dummyPart));
    CHECK_FALSE(env->store.getTournamentParticipant(
        tourHumanOnly.tournamentId, botActorId, dummyPart));
}

TEST_GROUP(OctiBotChallengeSdkTest) {
    std::unique_ptr<TestServerEnv> env;

    void setup() override
    {
        OctiBotRunner::clearCoalescedTablesCacheForTest();
        env = std::make_unique<TestServerEnv>();
    }

    void teardown() override
    {
        env.reset();
        OctiBotRunner::clearCoalescedTablesCacheForTest();
    }
};

TEST(OctiBotChallengeSdkTest, PolicyAcceptChallengesAndEffectiveConfigMap)
{
    OctiBotConfigStore cfg;
    cfg.set("robot_name", "pol_ch_bot");
    cfg.set("accept_modes", "2P");
    cfg.set("accept_bases", "3");
    cfg.set("accept_time_control", "timed_only");
    cfg.set("min_initial_time_sec", "60");
    cfg.set("max_initial_time_sec", "600");
    cfg.set("ban_list", "griefer");
    cfg.set("opponent_filter", "humans_only");

    OctiBotPolicyEngine pol(cfg);
    CHECK_TRUE(pol.acceptChallenges());

    ChallengeInfo ch;
    ch.challengeId = "c-1";
    ch.status = "PENDING";
    ch.challengerHandle = "alice";
    ch.challengerIsRobot = false;
    ch.mode = "2P";
    ch.bases = 3;
    ch.variant = "2P_3B";
    ch.timeControlEnabled = true;
    ch.initialMs = 180000;
    ch.incrementMs = 2000;

    std::string reason;
    CHECK_TRUE(pol.isChallengeCompatible(ch, "owner", "pol_ch_bot", reason));

    // Banned sender
    ChallengeInfo chBan = ch;
    chBan.challengerHandle = "griefer";
    CHECK_FALSE(pol.isChallengeCompatible(chBan, "owner", "pol_ch_bot", reason));
    STRCMP_EQUAL("banned", reason.c_str());

    // Robot challenger rejected under humans_only
    ChallengeInfo chRob = ch;
    chRob.challengerIsRobot = true;
    CHECK_FALSE(pol.isChallengeCompatible(chRob, "owner", "pol_ch_bot", reason));
    STRCMP_EQUAL("humans_only", reason.c_str());

    // Disallowed mode
    ChallengeInfo chOfk = ch;
    chOfk.mode = "OFK";
    chOfk.bases = 1;
    chOfk.variant = "OFK";
    CHECK_FALSE(pol.isChallengeCompatible(chOfk, "owner", "pol_ch_bot", reason));
    STRCMP_EQUAL("mode_not_accepted", reason.c_str());

    // Untimed rejected under timed_only
    ChallengeInfo chUntimed = ch;
    chUntimed.timeControlEnabled = false;
    CHECK_FALSE(pol.isChallengeCompatible(chUntimed, "owner", "pol_ch_bot", reason));
    STRCMP_EQUAL("timed_only", reason.c_str());

    // accept_challenges = false
    cfg.set("accept_challenges", "false");
    pol.configure(cfg);
    CHECK_FALSE(pol.acceptChallenges());
    CHECK_FALSE(pol.isChallengeCompatible(ch, "owner", "pol_ch_bot", reason));
    STRCMP_EQUAL("challenges_disabled", reason.c_str());

    // Verify effective config map registration and isPolicyOnlyConfigKey
    CHECK_TRUE(OctiBotRunner::isPolicyOnlyConfigKey("accept_challenges"));
    OctiBotRunner runner(std::make_unique<StockAlphaBetaAgent>(cfg), cfg);
    const auto eff = runner.buildEffectiveConfigMap();
    CHECK_TRUE(eff.count("accept_challenges") == 1u);
    STRCMP_EQUAL("false", eff.at("accept_challenges").c_str());
}

TEST(OctiBotChallengeSdkTest, HumanToRobotWaitForHumanObserveAndAutoSit)
{
    CHECK_TRUE(env != nullptr && env->port > 0);

    auto owner = loginTestHuman(*env, "sub-ch-wfh-owner", "ch_wfh_owner");
    auto alice = loginTestHuman(*env, "sub-ch-wfh-alice", "ch_wfh_alice");
    auto rBot = env->store.createRobot(owner.profile.playerId, "ch_wfh_bot", "WFH Bot");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rBot.status));

    OctiNetworkClient aliceClient;
    aliceClient.setEndpoint("127.0.0.1", env->port);
    aliceClient.setSessionToken(alice.sessionToken);
    CHECK_TRUE(aliceClient.sendPresenceHeartbeat("IN_LOBBY").ok);

    OctiBotConfigStore cfg;
    cfg.set("server_host", "127.0.0.1");
    cfg.set("server_port", std::to_string(env->port));
    cfg.set("robot_name", "ch_wfh_bot");
    cfg.set("bot_token", rBot.rawToken);
    cfg.set("table_behavior", "idle");
    cfg.set("host_seat", "wait_for_human");
    cfg.set("accept_challenges", "true");
    cfg.set("time_budget_ms", "100");
    cfg.set("max_search_depth", "2");
    cfg.set("verbosity", "quiet");

    OctiBotRunner runner(std::make_unique<StockAlphaBetaAgent>(cfg), cfg);
    std::string err;
    CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
    runner.start();

    CreateChallengeRequest req;
    req.targetHandle = "ch_wfh_bot";
    req.mode = "2P";
    req.bases = 3;
    const auto cr = aliceClient.createChallenge(req);
    CHECK_TRUE_TEXT(cr.ok, cr.errorMessage.c_str());

    // Wait for robot to accept and observe unseated (_currentSeat == 0)
    std::string roomId;
    bool observedUnseated = false;
    for (int i = 0; i < 150; ++i) {
        std::string cur = runner.currentRoomId();
        if (!cur.empty() && runner.currentSeat() == 0 &&
            runner.currentPhase() == "WAITING_FOR_PLAYERS") {
            roomId = cur;
            observedUnseated = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK_TRUE_TEXT(observedUnseated, "Robot did not observe accepted challenge room unseated");

    // Human chooses Seat 2; robot must auto-sit in Seat 1 and start the game
    const auto jRes = aliceClient.joinTable(roomId, 2);
    CHECK_TRUE_TEXT(jRes.ok, jRes.errorMessage.c_str());

    bool robotAutoSat = false;
    for (int i = 0; i < 150; ++i) {
        if (runner.currentRoomId() == roomId &&
            runner.currentSeat() == 1 &&
            runner.currentPhase() == "IN_PROGRESS") {
            robotAutoSat = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    runner.stop();
    CHECK_TRUE_TEXT(robotAutoSat, "Robot did not auto-sit in remaining seat after human SEAT_JOINED");
}

TEST(OctiBotChallengeSdkTest, HumanToRobotImmediateSitWhenHostSeatConfigured)
{
    CHECK_TRUE(env != nullptr && env->port > 0);

    auto owner = loginTestHuman(*env, "sub-ch-imm-owner", "ch_imm_owner");
    auto bob = loginTestHuman(*env, "sub-ch-imm-bob", "ch_imm_bob");
    auto rBot = env->store.createRobot(owner.profile.playerId, "ch_imm_bot", "Imm Bot");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rBot.status));

    OctiNetworkClient bobClient;
    bobClient.setEndpoint("127.0.0.1", env->port);
    bobClient.setSessionToken(bob.sessionToken);
    CHECK_TRUE(bobClient.sendPresenceHeartbeat("IN_LOBBY").ok);

    OctiBotConfigStore cfg;
    cfg.set("server_host", "127.0.0.1");
    cfg.set("server_port", std::to_string(env->port));
    cfg.set("robot_name", "ch_imm_bot");
    cfg.set("bot_token", rBot.rawToken);
    cfg.set("table_behavior", "idle");
    cfg.set("host_seat", "1");
    cfg.set("accept_challenges", "true");
    cfg.set("verbosity", "quiet");

    OctiBotRunner runner(std::make_unique<StockAlphaBetaAgent>(cfg), cfg);
    std::string err;
    CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
    runner.start();

    CreateChallengeRequest req;
    req.targetHandle = "ch_imm_bot";
    req.mode = "2P";
    req.bases = 3;
    const auto cr = bobClient.createChallenge(req);
    CHECK_TRUE_TEXT(cr.ok, cr.errorMessage.c_str());

    bool satImmediately = false;
    for (int i = 0; i < 150; ++i) {
        if (!runner.currentRoomId().empty() && runner.currentSeat() > 0) {
            satImmediately = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    runner.stop();
    CHECK_TRUE_TEXT(satImmediately, "Robot did not immediately sit when host_seat != wait_for_human");
}

TEST(OctiBotChallengeSdkTest, RobotToRobotChallengeUnderHumansOnlyDoesNotAutoResign)
{
    CHECK_TRUE(env != nullptr && env->port > 0);

    auto owner = loginTestHuman(*env, "sub-ch-r2r-owner", "ch_r2r_owner");
    auto rBotA = env->store.createRobot(owner.profile.playerId, "ch_r2r_a", "Bot A");
    auto rBotB = env->store.createRobot(owner.profile.playerId, "ch_r2r_b", "Bot B");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rBotA.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rBotB.status));

    OctiBotConfigStore cfgA;
    cfgA.set("server_host", "127.0.0.1");
    cfgA.set("server_port", std::to_string(env->port));
    cfgA.set("robot_name", "ch_r2r_a");
    cfgA.set("bot_token", rBotA.rawToken);
    cfgA.set("table_behavior", "idle");
    cfgA.set("opponent_filter", "humans_only");
    cfgA.set("host_seat", "1");
    cfgA.set("time_budget_ms", "80");
    cfgA.set("max_search_depth", "2");
    cfgA.set("verbosity", "quiet");

    OctiBotConfigStore cfgB = cfgA;
    cfgB.set("robot_name", "ch_r2r_b");
    cfgB.set("bot_token", rBotB.rawToken);
    cfgB.set("opponent_filter", "any");

    OctiBotRunner runnerA(std::make_unique<StockAlphaBetaAgent>(cfgA), cfgA);
    OctiBotRunner runnerB(std::make_unique<StockAlphaBetaAgent>(cfgB), cfgB);
    std::string errA, errB;
    CHECK_TRUE_TEXT(runnerA.connectAndAuthenticate(errA), errA.c_str());
    CHECK_TRUE_TEXT(runnerB.connectAndAuthenticate(errB), errB.c_str());
    runnerA.start();
    runnerB.start();

    CreateChallengeRequest req;
    req.targetHandle = "ch_r2r_b";
    req.mode = "2P";
    req.bases = 3;
    ChallengeInfo sentCh;
    std::string sendErr;
    CHECK_TRUE_TEXT(runnerA.sendChallenge(req, sentCh, sendErr), sendErr.c_str());
    CHECK_FALSE(sentCh.challengeId.empty());
    CHECK_TRUE(sentCh.targetIsRobot);

    bool bothInProgressAndMoved = false;
    std::string matchRoom;
    for (int i = 0; i < 200; ++i) {
        std::string rA = runnerA.currentRoomId();
        std::string rB = runnerB.currentRoomId();
        if (!rA.empty() && rA == rB &&
            runnerA.currentPhase() == "IN_PROGRESS" &&
            runnerB.currentPhase() == "IN_PROGRESS" &&
            runnerA.plyCount() >= 2) {
            matchRoom = rA;
            bothInProgressAndMoved = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(25));
    }

    // Verify neither robot resigned due to opponent_filter=humans_only
    if (!matchRoom.empty()) {
        OctiNetworkClient viewer;
        viewer.setEndpoint("127.0.0.1", env->port);
        auto gv = viewer.fetchGameView(matchRoom);
        CHECK_TRUE(gv.ok);
        CHECK_TRUE(gv.data.termination != "RESIGNATION");
    }

    runnerA.stop();
    runnerB.stop();
    CHECK_TRUE_TEXT(bothInProgressAndMoved,
                    "Robot-vs-robot challenge failed to reach IN_PROGRESS and play moves without auto-resign");
}

TEST(OctiBotChallengeSdkTest, WaitingRoomAutoVacateAndPolicyAutoRejects)
{
    CHECK_TRUE(env != nullptr && env->port > 0);

    auto owner = loginTestHuman(*env, "sub-ch-vac-owner", "ch_vac_owner");
    auto carol = loginTestHuman(*env, "sub-ch-vac-carol", "ch_vac_carol");
    auto bannedUser = loginTestHuman(*env, "sub-ch-vac-banned", "ch_vac_banned");
    auto rVac = env->store.createRobot(owner.profile.playerId, "ch_vac_bot", "Vac Bot");
    auto rOff = env->store.createRobot(owner.profile.playerId, "ch_off_bot", "Off Bot");
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rVac.status));
    CHECK_EQUAL(static_cast<int>(RobotStatus::OK), static_cast<int>(rOff.status));

    OctiNetworkClient carolClient;
    carolClient.setEndpoint("127.0.0.1", env->port);
    carolClient.setSessionToken(carol.sessionToken);
    CHECK_TRUE(carolClient.sendPresenceHeartbeat("IN_LOBBY").ok);

    OctiNetworkClient bannedClient;
    bannedClient.setEndpoint("127.0.0.1", env->port);
    bannedClient.setSessionToken(bannedUser.sessionToken);
    CHECK_TRUE(bannedClient.sendPresenceHeartbeat("IN_LOBBY").ok);

    // 1. Robot hosting a WAITING_FOR_PLAYERS table auto-vacates on valid challenge,
    //    and auto-rejects banned user.
    OctiBotConfigStore cfgVac;
    cfgVac.set("server_host", "127.0.0.1");
    cfgVac.set("server_port", std::to_string(env->port));
    cfgVac.set("robot_name", "ch_vac_bot");
    cfgVac.set("bot_token", rVac.rawToken);
    cfgVac.set("table_behavior", "host_only");
    cfgVac.set("host_seat", "1");
    cfgVac.set("ban_list", "ch_vac_banned");
    cfgVac.set("verbosity", "quiet");

    OctiBotRunner vacRunner(std::make_unique<StockAlphaBetaAgent>(cfgVac), cfgVac);
    std::string err;
    CHECK_TRUE_TEXT(vacRunner.connectAndAuthenticate(err), err.c_str());
    vacRunner.start();

    std::string hostedRoom;
    for (int i = 0; i < 150; ++i) {
        if (!vacRunner.currentRoomId().empty() &&
            vacRunner.currentPhase() == "WAITING_FOR_PLAYERS") {
            hostedRoom = vacRunner.currentRoomId();
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK_FALSE(hostedRoom.empty());

    // Banned user challenges vacRunner -> rejected, vacRunner stays in hostedRoom
    CreateChallengeRequest banReq;
    banReq.targetHandle = "ch_vac_bot";
    banReq.mode = "2P";
    banReq.bases = 3;
    const auto banCr = bannedClient.createChallenge(banReq);
    CHECK_TRUE_TEXT(banCr.ok, banCr.errorMessage.c_str());
    bool banRejected = false;
    for (int i = 0; i < 150; ++i) {
        const auto listed = bannedClient.listChallenges();
        if (listed.ok && listed.data.outgoing.empty()) {
            banRejected = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    CHECK_TRUE_TEXT(banRejected, "Banned challenger was not auto-rejected");
    STRCMP_EQUAL(hostedRoom.c_str(), vacRunner.currentRoomId().c_str());

    // Carol challenges vacRunner -> vacRunner vacates hostedRoom and joins new challenge room
    CreateChallengeRequest vacReq;
    vacReq.targetHandle = "ch_vac_bot";
    vacReq.mode = "2P";
    vacReq.bases = 3;
    const auto vacCr = carolClient.createChallenge(vacReq);
    CHECK_TRUE_TEXT(vacCr.ok, vacCr.errorMessage.c_str());

    bool vacatedAndJoinedNew = false;
    for (int i = 0; i < 150; ++i) {
        std::string cur = vacRunner.currentRoomId();
        if (!cur.empty() && cur != hostedRoom && vacRunner.currentSeat() > 0) {
            vacatedAndJoinedNew = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    vacRunner.stop();
    CHECK_TRUE_TEXT(vacatedAndJoinedNew, "Robot did not vacate waiting room to accept challenge");

    // 2. Robot with accept_challenges = false auto-rejects incoming challenge
    OctiBotConfigStore cfgOff;
    cfgOff.set("server_host", "127.0.0.1");
    cfgOff.set("server_port", std::to_string(env->port));
    cfgOff.set("robot_name", "ch_off_bot");
    cfgOff.set("bot_token", rOff.rawToken);
    cfgOff.set("table_behavior", "idle");
    cfgOff.set("accept_challenges", "false");
    cfgOff.set("verbosity", "quiet");

    OctiBotRunner offRunner(std::make_unique<StockAlphaBetaAgent>(cfgOff), cfgOff);
    CHECK_TRUE_TEXT(offRunner.connectAndAuthenticate(err), err.c_str());
    offRunner.start();

    CreateChallengeRequest offReq;
    offReq.targetHandle = "ch_off_bot";
    offReq.mode = "2P";
    offReq.bases = 3;
    const auto offCr = carolClient.createChallenge(offReq);
    CHECK_TRUE_TEXT(offCr.ok, offCr.errorMessage.c_str());

    bool offRejected = false;
    for (int i = 0; i < 150; ++i) {
        const auto listed = carolClient.listChallenges();
        if (listed.ok && listed.data.outgoing.empty()) {
            offRejected = true;
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(20));
    }
    offRunner.stop();
    CHECK_TRUE_TEXT(offRejected, "Robot with accept_challenges=false did not auto-reject");
}

TEST(OctiBotChallengeSdkTest, MidFlightInProgressRejectLobbyOnlyUnsupportedVariantAndSseExpiry)
{
    using Json = nlohmann::json;
    httplib::Server mockSrv;

    std::mutex mu;
    std::map<std::string, std::string> rejectedReasons;
    std::atomic<int> acceptCalls{0};
    std::atomic<int> resignCalls{0};
    std::atomic<bool> sendEvents{false};
    std::atomic<bool> sseClosed{false};

    mockSrv.Post("/api/v1/robots/connect", [](const httplib::Request &, httplib::Response &res) {
        res.set_content(Json{
            {"lease_id", "0123456789abcdef0123456789abcdef"},
            {"robot_uuid", "r-mock-1"},
            {"handle", "mock_bot"},
            {"owner_uuid", "u-owner-1"},
            {"owner_handle", "owner_one"},
            {"active_room_id", ""}
        }.dump(), "application/json");
    });
    mockSrv.Post("/api/v1/robots/disconnect", [](const httplib::Request &, httplib::Response &res) {
        res.set_content(Json{{"status", "disconnected"}}.dump(), "application/json");
    });
    mockSrv.Post("/api/v1/lobby/presence/heartbeat", [](const httplib::Request &, httplib::Response &res) {
        res.set_content(Json{{"ok", true}, {"status", "IN_LOBBY"}}.dump(), "application/json");
    });
    mockSrv.Get("/api/v1/tables", [](const httplib::Request &, httplib::Response &res) {
        res.set_content(Json{{"tables", Json::array()}}.dump(), "application/json");
    });
    mockSrv.Get("/api/v1/lobby/state", [](const httplib::Request &, httplib::Response &res) {
        res.set_content(Json{
            {"players", Json::array()},
            {"tables", Json::array()},
            {"recent_chat", Json::array()},
            {"latest_seq", 1}
        }.dump(), "application/json");
    });
    mockSrv.Get("/api/v1/challenges", [](const httplib::Request &, httplib::Response &res) {
        res.set_content(Json{
            {"ok", true},
            {"incoming", Json::array()},
            {"outgoing", Json::array()}
        }.dump(), "application/json");
    });
    mockSrv.Post("/api/v1/tables", [](const httplib::Request &, httplib::Response &res) {
        res.status = 201;
        res.set_content(Json{{"room_id", "room-waiting-race"}, {"seat", 1}}.dump(), "application/json");
    });
    mockSrv.Get("/api/v1/games/room-waiting-race", [&](const httplib::Request &, httplib::Response &res) {
        // Once challenge arrives, simulate a third player having just started the waiting room!
        const std::string phase = sendEvents.load() ? "IN_PROGRESS" : "WAITING_FOR_PLAYERS";
        res.set_content(Json{
            {"room_id", "room-waiting-race"},
            {"mode", "2P"},
            {"bases", 3},
            {"variant", "2P_3B"},
            {"phase", phase},
            {"turn_seat", 2},
            {"ply_count", 0},
            {"fen", "40/40/40/40/40/40/40/40/40 A"},
            {"seats", Json::array({
                {{"seat", 1}, {"handle", "mock_bot"}, {"robot_uuid", "r-mock-1"}, {"is_robot", true}, {"connected", true}},
                {{"seat", 2}, {"handle", "third_player"}, {"player_uuid", "u-3"}, {"is_robot", false}, {"connected", true}}
            })}
        }.dump(), "application/json");
    });
    mockSrv.Post("/api/v1/games/room-waiting-race/resign", [&](const httplib::Request &, httplib::Response &res) {
        ++resignCalls;
        res.set_content(Json{{"ok", true}}.dump(), "application/json");
    });
    mockSrv.Post("/api/v1/tables/room-waiting-race/leave", [](const httplib::Request &, httplib::Response &res) {
        res.set_content(Json{{"ok", true}}.dump(), "application/json");
    });
    mockSrv.Post("/api/v1/tables/room-waiting-race/join", [](const httplib::Request &, httplib::Response &res) {
        res.set_content(Json{{"room_id", "room-waiting-race"}, {"seat", 1}, {"game_started", true}}.dump(), "application/json");
    });
    mockSrv.Get("/api/v1/games/room-waiting-race/events", [&](const httplib::Request &, httplib::Response &res) {
        res.set_content("event: heartbeat\ndata: {}\n\n", "text/event-stream");
    });
    mockSrv.Post(R"(/api/v1/challenges/([^/]+)/reject)",
                 [&](const httplib::Request &req, httplib::Response &res) {
        const std::string id = req.matches[1];
        Json body = Json::parse(req.body, nullptr, false);
        std::string r = (body.is_object() && body.contains("reason") && body["reason"].is_string())
            ? body["reason"].get<std::string>()
            : "";
        {
            std::lock_guard<std::mutex> lk(mu);
            rejectedReasons[id] = r;
        }
        res.set_content(Json{{"ok", true}, {"challenge_id", id}}.dump(), "application/json");
    });
    mockSrv.Post(R"(/api/v1/challenges/([^/]+)/accept)",
                 [&](const httplib::Request &, httplib::Response &res) {
        ++acceptCalls;
        res.status = 409;
        res.set_content(Json{{"error", "CONFLICT"}, {"message", "expired"}}.dump(), "application/json");
    });

    std::atomic<int> sseMode{0}; // 0: race + unsupported + expired, 1: lobby_only
    mockSrv.Get("/api/v1/lobby/events", [&](const httplib::Request &, httplib::Response &res) {
        res.set_chunked_content_provider("text/event-stream",
            [&](std::size_t, httplib::DataSink &sink) -> bool {
                for (int w = 0; w < 1000 && !sendEvents.load() && !sseClosed.load(); ++w) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(10));
                }
                if (sseClosed.load() || !sendEvents.load()) {
                    sink.done();
                    return false;
                }
                if (sseMode.load() == 0) {
                    // 1. Unsupported variant (OFK on 2P_3B-only agent)
                    const Json ev1 = {
                        {"seq", 10}, {"type", "CHALLENGE_RECEIVED"}, {"challenge_id", "c-unsup"},
                        {"challenge", {
                            {"challenge_id", "c-unsup"}, {"status", "PENDING"},
                            {"challenger_handle", "alice"}, {"challenger_is_robot", false},
                            {"mode", "OFK"}, {"bases", 1}, {"variant", "OFK"}
                        }}
                    };
                    // 2. Supported variant arriving right as waiting room turned IN_PROGRESS
                    const Json ev2 = {
                        {"seq", 11}, {"type", "CHALLENGE_RECEIVED"}, {"challenge_id", "c-race"},
                        {"challenge", {
                            {"challenge_id", "c-race"}, {"status", "PENDING"},
                            {"challenger_handle", "bob"}, {"challenger_is_robot", false},
                            {"mode", "2P"}, {"bases", 3}, {"variant", "2P_3B"}
                        }}
                    };
                    // 3. CHALLENGE_EXPIRED event
                    const Json ev3 = {
                        {"seq", 12}, {"type", "CHALLENGE_EXPIRED"}, {"challenge_id", "c-exp"},
                        {"challenge", {
                            {"challenge_id", "c-exp"}, {"status", "EXPIRED"},
                            {"challenger_handle", "eve"}, {"challenger_is_robot", false},
                            {"mode", "2P"}, {"bases", 3}, {"variant", "2P_3B"}
                        }}
                    };
                    const std::string payload =
                        "id: 10\nevent: CHALLENGE_RECEIVED\ndata: " + ev1.dump() + "\n\n" +
                        "id: 11\nevent: CHALLENGE_RECEIVED\ndata: " + ev2.dump() + "\n\n" +
                        "id: 12\nevent: CHALLENGE_EXPIRED\ndata: " + ev3.dump() + "\n\n";
                    sink.write(payload.data(), payload.size());
                } else {
                    const Json evL = {
                        {"seq", 20}, {"type", "CHALLENGE_RECEIVED"}, {"challenge_id", "c-lobby"},
                        {"challenge", {
                            {"challenge_id", "c-lobby"}, {"status", "PENDING"},
                            {"challenger_handle", "alice"}, {"challenger_is_robot", false},
                            {"mode", "2P"}, {"bases", 3}, {"variant", "2P_3B"}
                        }}
                    };
                    const std::string payload =
                        "id: 20\nevent: CHALLENGE_RECEIVED\ndata: " + evL.dump() + "\n\n";
                    sink.write(payload.data(), payload.size());
                }
                while (!sseClosed.load()) {
                    std::this_thread::sleep_for(std::chrono::milliseconds(15));
                }
                sink.done();
                return false;
            });
    });

    const int mockPort = mockSrv.bind_to_any_port("127.0.0.1");
    CHECK_TRUE(mockPort > 0);
    std::thread mockThread([&mockSrv]() { mockSrv.listen_after_bind(); });
    mockSrv.wait_until_ready();
    struct MockServerGuard {
        httplib::Server &srv;
        std::thread &thr;
        std::atomic<bool> &closed;
        ~MockServerGuard() {
            closed.store(true);
            srv.stop();
            if (thr.joinable()) {
                thr.join();
            }
        }
    } mockGuard{mockSrv, mockThread, sseClosed};

    // Run 1: Selective agent (only 2P_3B), hosting waiting room that turns IN_PROGRESS mid-flight
    {
        OctiBotConfigStore cfg;
        cfg.set("server_host", "127.0.0.1");
        cfg.set("server_port", std::to_string(mockPort));
        cfg.set("robot_name", "mock_bot");
        cfg.set("bot_token", "octi_bot_0000000000000000000000000000000000000000000000000000000000000001");
        cfg.set("table_behavior", "host_only");
        cfg.set("host_seat", "1");
        cfg.set("verbosity", "quiet");

        auto selAgent = std::make_unique<SelectiveCapabilityProbeAgent>(
            cfg, std::set<std::string>{"2P_3B"}, "mock/1.0");
        OctiBotRunner runner(std::move(selAgent), cfg);
        std::string err;
        CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
        runner.start();

        // Wait until runner hosts room-waiting-race and fetches WAITING_FOR_PLAYERS
        for (int i = 0; i < 100; ++i) {
            if (runner.currentRoomId() == "room-waiting-race" &&
                runner.currentPhase() == "WAITING_FOR_PLAYERS") {
                break;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(15));
        }
        STRCMP_EQUAL("room-waiting-race", runner.currentRoomId().c_str());

        // Trigger SSE events (room-waiting-race now reports IN_PROGRESS!)
        sendEvents.store(true);

        bool gotBothRejects = false;
        for (int i = 0; i < 150; ++i) {
            {
                std::lock_guard<std::mutex> lk(mu);
                if (rejectedReasons.count("c-unsup") > 0 && rejectedReasons.count("c-race") > 0) {
                    gotBothRejects = true;
                    break;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        sseClosed.store(true);
        runner.stop();

        std::string rejectedSummary;
        {
            std::lock_guard<std::mutex> lk(mu);
            for (const auto &kv : rejectedReasons) {
                if (!rejectedSummary.empty()) {
                    rejectedSummary += ",";
                }
                rejectedSummary += kv.first + "=" + kv.second;
            }
        }
        CHECK_TRUE_TEXT(gotBothRejects,
                        ("Runner did not reject unsupported variant and mid-flight IN_PROGRESS race; "
                         "rejected={" + rejectedSummary + "}"
                         " acceptCalls=" + std::to_string(acceptCalls.load()) +
                         " phase=" + runner.currentPhase()).c_str());
        CHECK_EQUAL(0, resignCalls.load());
        CHECK_EQUAL(0, acceptCalls.load());
        {
            std::lock_guard<std::mutex> lk(mu);
            STRCMP_EQUAL("variant_not_supported", rejectedReasons["c-unsup"].c_str());
            STRCMP_EQUAL("busy_in_game", rejectedReasons["c-race"].c_str());
        }
    }

    // Run 2: lobby_only runner rejects incoming challenge with "lobby_only"
    {
        sseMode.store(1);
        sseClosed.store(false);
        sendEvents.store(true);

        OctiBotConfigStore cfg;
        cfg.set("server_host", "127.0.0.1");
        cfg.set("server_port", std::to_string(mockPort));
        cfg.set("robot_name", "mock_bot");
        cfg.set("bot_token", "octi_bot_0000000000000000000000000000000000000000000000000000000000000002");
        cfg.set("lobby_only", "true");
        cfg.set("verbosity", "quiet");

        OctiBotRunner runner(std::make_unique<StockAlphaBetaAgent>(cfg), cfg);
        std::string err;
        CHECK_TRUE_TEXT(runner.connectAndAuthenticate(err), err.c_str());
        runner.start();

        bool gotLobbyReject = false;
        for (int i = 0; i < 150; ++i) {
            {
                std::lock_guard<std::mutex> lk(mu);
                if (rejectedReasons.count("c-lobby") > 0) {
                    gotLobbyReject = true;
                    break;
                }
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(20));
        }
        sseClosed.store(true);
        runner.stop();

        CHECK_TRUE_TEXT(gotLobbyReject, "lobby_only runner did not reject incoming challenge");
        {
            std::lock_guard<std::mutex> lk(mu);
            STRCMP_EQUAL("lobby_only", rejectedReasons["c-lobby"].c_str());
        }
    }
}

int main(int argc, char **argv) {
#if !defined(_WIN32)
    ::signal(SIGPIPE, SIG_IGN);
#endif
    MemoryLeakWarningPlugin::turnOffNewDeleteOverloads();
    return CommandLineTestRunner::RunAllTests(argc, argv);
}

/*
 * Local variables:
 * mode: C++
 * c-file-style: "BSD"
 * c-basic-offset: 4
 * tab-width: 4
 * indent-tabs-mode: nil
 * End:
 */
