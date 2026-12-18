/*
 * OctiNetworkClient.hxx
 *
 * Copyright (C) 2026, Charles Chiou
 */

#ifndef OCTI_CORE_OCTI_NETWORK_CLIENT_HXX
#define OCTI_CORE_OCTI_NETWORK_CLIENT_HXX

#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>
#include "OctiDefs.hxx"

#if defined(QT_CORE_LIB) || defined(QT_VERSION) || defined(QT_WIDGETS_LIB)
#include <QString>
#endif

namespace octi {

template <typename T>
struct ApiResult {
    bool ok = false;
    int httpStatus = 0;
    std::string errorCode;
    std::string errorMessage;
    int retryAfterSec = 0;
    T data{};
};

struct ServerArenaPolicySnapshot {
    bool presentOnServer = false;
    int robotMaxPlies2p3b = OCTI_ROBOT_MAX_PLIES_2P_3B;
    int robotMaxPlies2p1b = OCTI_ROBOT_MAX_PLIES_2P_1B;
    int robotMaxPlies4p = OCTI_ROBOT_MAX_PLIES_4P;
    int robotMaxPliesOfk = OCTI_ROBOT_MAX_PLIES_OFK;
    int noProgressDrawPlies2p = OCTI_NO_PROGRESS_DRAW_PLIES_2P;
    int noProgressDrawPlies4p = OCTI_NO_PROGRESS_DRAW_PLIES_4P;
    int minRatedResignPliesCasual = OCTI_MIN_RATED_RESIGN_PLIES_CASUAL;
    int minRatedResignPliesTournament2Seat =
        OCTI_MIN_RATED_RESIGN_PLIES_TOURNAMENT_2SEAT;
    int arenaRatedPairCap24h = OCTI_ARENA_RATED_PAIR_CAP_24H;
    int arenaRatedQuartetCap24h = OCTI_ARENA_RATED_QUARTET_CAP_24H;

    int robotMaxPliesForVariant(const std::string &variantCode) const
    {
        OctiGameMode m = GAME_MODE_2;
        int bases = 3;
        bool sp = false;
        bool ed = false;
        bool tp = false;
        if (parseOctiVariantCode(variantCode, m, bases, sp, ed, tp)) {
            if (m == GAME_MODE_OFK) return robotMaxPliesOfk;
            if (m == GAME_MODE_4)   return robotMaxPlies4p;
            return (bases == 1) ? robotMaxPlies2p1b : robotMaxPlies2p3b;
        }
        return robotMaxPlies2p3b;
    }

    int minRatedResignPlies(const std::string &variantCode,
                            bool isTournamentRoom) const
    {
        if (isTournamentRoom && isTwoSeatOctiVariantCode(variantCode)) {
            return minRatedResignPliesTournament2Seat;
        }
        return minRatedResignPliesCasual;
    }
};

struct HealthInfo {
    std::string status;
    std::string version;
    std::int64_t uptimeSec = 0;
    std::int64_t activeTables = 0;
    std::int64_t onlinePlayers = 0;
    int protocolVersion = OCTI_PROTOCOL_VERSION;
    int minProtocolVersion = OCTI_MIN_PROTOCOL_VERSION;
    ServerArenaPolicySnapshot arenaPolicy;
};

struct AuthProviderInfo {
    std::string name;
    std::string displayName;
    std::vector<std::string> clientIds;
};

struct LinkedIdentityInfo {
    std::string provider;
    std::string providerEmail;
    std::string displayHint;
    std::int64_t linkedAt = 0;
    std::int64_t lastLoginAt = 0;
};

struct ArchivedGamePlayer {
    int seat = 0;
    std::string handle;
    std::string playerUuid;
    bool isRobot = false;
    std::string robotUuid;
};

struct ArchivedGameSummary {
    std::string gameId;
    std::string mode;
    int bases = 3;
    bool superProngs = false;
    bool edgeless = false;
    bool twoPrincipals = false;
    int principals = 2;
    std::string variant;
    std::string timeControl;
    std::vector<ArchivedGamePlayer> players;
    std::string result;
    int winnerSeat = 0;
    std::string termination;
    int plyCount = 0;
    std::int64_t startedAt = 0;
    std::int64_t endedAt = 0;
    bool rated = false;
    int eloPool = 0;
    std::string finalFen;
    std::string octiTranscript;

    std::string variantCode() const
    {
        if (!variant.empty() && isValidOctiVariantCode(variant)) {
            return octiVariantCodeFromModeStr(
                variant, bases, superProngs, edgeless, twoPrincipals);
        }
        return octiVariantCodeFromModeStr(
            mode, bases, superProngs, edgeless, twoPrincipals);
    }
};

struct ArchivedGamesPage {
    std::int64_t total = 0;
    int limit = 20;
    int offset = 0;
    std::vector<ArchivedGameSummary> games;
};

struct UploadTranscriptRequest {
    std::string transcriptJson;
    std::string clientId;
    std::string installDeleteToken;
};

struct UploadTranscriptResponse {
    std::string gameId;
    int plyCount = 0;
};

struct CrashReportRequest {
    std::string crashId;
    std::int64_t createdAt = 0;
    std::string platform;
    std::string appVersion;
    std::string osVersion;
    std::string exceptionType;
    std::string exceptionMessage;
    std::string threadName;
    std::string stackTrace;
    std::string contextJson = "{}";
    std::string installId;
    std::string installDeleteToken;
};

struct CrashReportResponse {
    bool ok = false;
    int httpStatus = 0;
    std::string crashId;
    bool deduplicated = false;
    std::string errorMessage;
};

/* Stats of one ladder from an 18-ladder ratings map; 1200 / 0 games when the
 * ladder is absent. */
inline LadderRatingStats ladderStatsFor(
    const std::map<std::string, LadderRatingStats> &ratings,
    const std::string &ladder)
{
    std::map<std::string, LadderRatingStats>::const_iterator it =
        ratings.find(ladder);
    return (it != ratings.end()) ? it->second : LadderRatingStats();
}

struct PlayerProfileInfo {
    std::string uuid;
    std::string handle;
    std::string displayName;
    std::string avatarUrl;
    std::string bio;
    std::string location;
    int elo2p = 1200;
    int elo2p3b = 1200;
    int elo2p1b = 1200;
    int elo4p = 1200;
    int elo4p2 = 1200;
    int eloOfk = 1200;
    int gamesPlayed = 0;
    int wins = 0;
    int losses = 0;
    int draws = 0;
    int arenaElo2p3b = 1200;
    int arenaElo2p1b = 1200;
    int arenaElo4p2 = 1200;
    int arenaEloOfk = 1200;
    int arenaGamesPlayed = 0;
    int arenaWins = 0;
    int arenaLosses = 0;
    int arenaDraws = 0;
    /* 18 official ladders (OVERALL + 17 variant codes). `ratings` is the
     * Pool 1 (human-only) map for humans and the Pool 2 map for robots;
     * `arenaRatings` is Pool 2 (Open Arena). Missing ladders read as
     * 1200 / 0 games via ladderStatsFor(). */
    int eloOverall = 1200;
    int gamesOverall = 0;
    int arenaEloOverall = 1200;
    int arenaGamesOverall = 0;
    std::map<std::string, LadderRatingStats> ratings;
    std::map<std::string, LadderRatingStats> arenaRatings;
    std::int64_t createdAt = 0;
    std::int64_t lastSeenAt = 0;
    bool isAdmin = false;
    std::vector<LinkedIdentityInfo> identities;
    std::vector<ArchivedGameSummary> recentGames;
    bool isRobot = false;
    std::string robotUuid;
    std::string description;
    std::string ownerUuid;
    std::string ownerHandle;
    int robotGamesPlayed = 0;
    int robotWins = 0;
    int robotLosses = 0;
    int robotDraws = 0;
    std::vector<std::string> supportedVariants;
    std::string engineVersion;
};

struct SsoLoginData {
    std::string sessionToken;
    std::int64_t expiresAt = 0;
    bool isNewAccount = false;
    PlayerProfileInfo profile;
    std::vector<LinkedIdentityInfo> identities;
};

struct LinkIdentityData {
    std::string status;
    std::vector<LinkedIdentityInfo> identities;
    bool conflictAlreadyLinked = false;
    PlayerProfileInfo existingProfile;
};

struct UnlinkIdentityData {
    std::string status;
    std::vector<LinkedIdentityInfo> identities;
};

struct LeaderboardRow {
    int rank = 0;
    std::string uuid;
    std::string handle;
    std::string displayName;
    /* Elo on the requested ladder (1200 when ladderGames == 0). */
    int elo = 1200;
    int gamesPlayed = 0;
    int wins = 0;
    int losses = 0;
    int draws = 0;
    /* Ladder-scoped: rated games on the requested ladder; `ranked` is true
     * when ladderGames > 0 (rank 0 / "-" Elo otherwise). */
    int ladderGames = 0;
    bool ranked = false;
    double winRate = 0.0;
    int eloOverall = 1200;
    std::map<std::string, LadderRatingStats> ratings;
};

struct LobbyPlayerInfo {
    std::string playerUuid;
    std::string handle;
    std::string avatarUrl;
    std::string status;
    std::string roomId;
    std::string activity;
    std::string activityDetail;
    std::string localMode;
    std::string localOpponent;
    bool tabVisible = true;
    int activeSessions = 0;
    std::vector<std::string> clients;
    std::int64_t onlineSec = 0;
    std::int64_t idleSec = 0;
    bool isRobot = false;
    std::string robotUuid;
    std::string description;
    std::string ownerUuid;
    std::string ownerHandle;
    int robotGamesPlayed = 0;
    int robotWins = 0;
    int robotLosses = 0;
    int robotDraws = 0;
    std::vector<std::string> supportedVariants;
    std::string engineVersion;
};

/*
 * Host capacity a robot reports so the server can admit tables per host:
 * the host budget (shared by every robot with the same resource_group) and
 * this robot's own reservation while it plays.
 */
struct RobotHostCapacity {
    std::uint32_t budgetCpuCores = 0;
    std::uint32_t budgetGpuStreams = 0;
    std::uint64_t budgetRamMiB = 0;
    std::uint64_t budgetVramMiB = 0;
    std::uint32_t reserveCpuThreads = 0;
    std::uint32_t reserveGpuStreams = 0;
    std::uint64_t reserveStaticRamMiB = 0;
    std::uint64_t reserveScratchRamMiB = 0;
    std::uint64_t reserveStaticVramMiB = 0;
    std::uint64_t reserveScratchVramMiB = 0;
};

struct PresenceHeartbeatRequest {
    std::string sessionId;
    std::string activity = "IN_LOBBY";
    std::string activityDetail;
    std::string localMode;
    std::string localOpponent;
    bool visible = true;
    bool interactive = false;
    std::string resourceGroup;
};

struct PresenceHeartbeatData {
    bool ok = false;
    std::string status = "IN_LOBBY";
    std::string activity = "IN_LOBBY";
    std::string activityDetail;
    std::string localMode;
    std::string localOpponent;
    bool tabVisible = true;
    int activeSessions = 0;
};

struct PresenceLeaveData {
    bool ok = false;
    bool online = false;
    int remainingSessions = 0;
};

struct LobbyChatEntry {
    std::int64_t seq = 0;
    std::int64_t atMs = 0;
    std::string playerUuid;
    std::string handle;
    std::string text;
    std::int64_t createdAtMs = 0;
    bool isRobot = false;
    std::string robotUuid;
    std::string ownerUuid;
    std::string ownerHandle;
    bool isSystem = false;
    std::string announcementJson;
};
using LobbyChatMessage = LobbyChatEntry;

struct TableSeatInfo {
    int seat = 0;
    std::string playerUuid;
    std::string handle;
    int rating = 1500;
    bool connected = false;
    bool isRobot = false;
    std::string robotUuid;
    std::string description;
    std::string ownerUuid;
    std::string ownerHandle;
    std::string avatarUrl;
    int robotGamesPlayed = 0;
    int robotWins = 0;
    int robotLosses = 0;
    int robotDraws = 0;
    std::vector<std::string> supportedVariants;
    std::string engineVersion;
};

struct TableSummaryInfo {
    std::string roomId;
    std::string mode = "2P";
    int bases = 3;
    bool superProngs = false;
    bool edgeless = false;
    bool twoPrincipals = false;
    int principals = 2;
    std::string variant;
    bool timeControlEnabled = false;
    std::int64_t initialMs = 0;
    std::int64_t incrementMs = 0;
    std::int64_t disconnectGraceMs = 90000;
    bool rated = true;
    bool allowTakeback = false;
    std::string observerPolicy = "OPEN";
    std::string phase = "WAITING_FOR_PLAYERS";
    bool hasPasscode = false;
    std::string hostUuid;
    std::string hostHandle;
    bool hostIsRobot = false;
    std::int64_t createdAtMs = 0;
    std::int64_t lastMoveAtMs = 0;
    std::int64_t idleMs = 0;
    std::int64_t ttlRemainingMs = -1;
    int seatsTotal = 2;
    int seatsFilled = 0;
    std::vector<TableSeatInfo> seats;
    std::vector<std::string> players;
    std::vector<std::string> observerHandles;
    int observerCount = 0;
    bool allowRobots = true;
    int noProgressDraw = 0;
    int maxPliesPerGame = 0;
    bool isTournamentRoom = false;
    bool isExhibitionRoom = false;
    std::int64_t tournamentId = 0;
    std::string tournamentSlug;
    std::string tournamentTitle;
    int tournamentRound = 0;
    std::string tournamentMatchId;

    std::string variantCode() const
    {
        if (!variant.empty() && isValidOctiVariantCode(variant)) {
            return octiVariantCodeFromModeStr(
                variant, bases, superProngs, edgeless, twoPrincipals);
        }
        return octiVariantCodeFromModeStr(
            mode, bases, superProngs, edgeless, twoPrincipals);
    }
};

struct LobbyStateData {
    std::vector<LobbyPlayerInfo> players;
    std::vector<TableSummaryInfo> tables;
    std::vector<LobbyChatEntry> recentChat;
    std::int64_t latestSeq = 0;
};

struct CreateTableRequest {
    std::string mode = "2P";
    int bases = 3;
    bool superProngs = false;
    bool edgeless = false;
    bool twoPrincipals = false;
    std::string variant;
    bool timeControlEnabled = false;
    std::int64_t initialMs = 600000;
    std::int64_t incrementMs = 5000;
    std::int64_t disconnectGraceMs = 90000;
    bool rated = true;
    bool allowTakeback = false;
    std::string observerPolicy = "OPEN";
    std::string passcode;
    bool allowRobots = true;
    int seat = 1;
    int noProgressDraw = -1;
    int maxPliesPerGame = -1;

    std::string variantCode() const
    {
        if (!variant.empty() && isValidOctiVariantCode(variant)) {
            return octiVariantCodeFromModeStr(
                variant, bases, superProngs, edgeless, twoPrincipals);
        }
        return octiVariantCodeFromModeStr(
            mode, bases, superProngs, edgeless, twoPrincipals);
    }
};

struct CreateTableResponse {
    std::string roomId;
    int seat = 1;
};

struct JoinTableResponse {
    std::string roomId;
    int seat = 0;
    bool gameStarted = false;
};

struct PublicDocInfo {
    std::string slug;
    std::string title;
    std::int64_t bytes = 0;
};

struct MatchmakingRequest {
    std::string mode = "2P";
    int bases = 3;
    bool superProngs = false;
    bool edgeless = false;
    bool twoPrincipals = false;
    std::string variant;
    bool timeControlEnabled = false;
    std::int64_t initialMs = 0;
    std::int64_t incrementMs = 0;
    bool allowRobots = true;

    std::string variantCode() const
    {
        if (!variant.empty() && isValidOctiVariantCode(variant)) {
            return octiVariantCodeFromModeStr(
                variant, bases, superProngs, edgeless, twoPrincipals);
        }
        return octiVariantCodeFromModeStr(
            mode, bases, superProngs, edgeless, twoPrincipals);
    }
};

struct MatchmakingStatusData {
    bool queued = false;
    std::int64_t waitedMs = 0;
    int window = 0;
    int rating = 1200;
    std::string matchedRoomId;
};

struct ChallengeInfo {
    std::string challengeId;
    std::string status;
    std::string challengerUuid;
    std::string challengerHandle;
    bool challengerIsRobot = false;
    int challengerElo = 1200;
    std::string challengerAvatarUrl;
    std::string challengerOwnerUuid;
    std::string challengerOwnerHandle;
    std::string targetUuid;
    std::string targetHandle;
    bool targetIsRobot = false;
    int targetElo = 1200;
    std::string targetAvatarUrl;
    std::string mode = "2P";
    int bases = 3;
    bool superProngs = false;
    bool edgeless = false;
    bool twoPrincipals = false;
    std::string variant;
    bool rated = true;
    bool timeControlEnabled = false;
    std::int64_t initialMs = 0;
    std::int64_t incrementMs = 0;
    std::int64_t disconnectGraceMs = 90000;
    std::int64_t createdAtMs = 0;
    std::int64_t expiresAtMs = 0;
    std::int64_t expiresInMs = 0;
    int secondsRemaining = 0;
    std::string rejectReason;
    std::string roomId;

    std::string variantCode() const
    {
        if (!variant.empty() && isValidOctiVariantCode(variant)) {
            return octiVariantCodeFromModeStr(
                variant, bases, superProngs, edgeless, twoPrincipals);
        }
        return octiVariantCodeFromModeStr(
            mode, bases, superProngs, edgeless, twoPrincipals);
    }
};

struct CreateChallengeRequest {
    std::string targetUuid;
    std::string targetHandle;
    std::string mode = "2P";
    int bases = 3;
    bool superProngs = false;
    bool edgeless = false;
    bool twoPrincipals = false;
    std::string variant;
    bool rated = true;
    bool timeControlEnabled = false;
    std::int64_t initialMs = 600000;
    std::int64_t incrementMs = 5000;
    std::int64_t disconnectGraceMs = 90000;

    std::string variantCode() const
    {
        if (!variant.empty() && isValidOctiVariantCode(variant)) {
            return octiVariantCodeFromModeStr(
                variant, bases, superProngs, edgeless, twoPrincipals);
        }
        return octiVariantCodeFromModeStr(
            mode, bases, superProngs, edgeless, twoPrincipals);
    }
};

struct CreateChallengeResponse {
    ChallengeInfo challenge;
};

struct AcceptChallengeResponse {
    std::string challengeId;
    std::string roomId;
    ChallengeInfo challenge;
};

struct ListChallengesResponse {
    std::vector<ChallengeInfo> incoming;
    std::vector<ChallengeInfo> outgoing;
};

struct GameSeatInfo {
    int seat = 0;
    std::string playerUuid;
    std::string handle;
    int rating = 1200;
    bool connected = true;
    std::int64_t disconnectedForMs = 0;
    bool forfeitClaimable = false;
    std::int64_t clockMs = -1;
    bool eliminated = false;
    bool isRobot = false;
    std::string robotUuid;
    std::string description;
    std::string ownerUuid;
    std::string ownerHandle;
    std::string avatarUrl;
    int robotGamesPlayed = 0;
    int robotWins = 0;
    int robotLosses = 0;
    int robotDraws = 0;
    std::vector<std::string> supportedVariants;
    std::string engineVersion;
};

struct GameProposalInfo {
    std::string type;
    std::string proposerUuid;
    std::vector<std::string> acceptedBy;
    std::vector<std::string> awaiting;
    std::int64_t expiresAtMs = 0;
};

struct GameViewData {
    bool live = true;
    std::string roomId;
    std::string mode = "2P";
    int bases = 3;
    bool superProngs = false;
    bool edgeless = false;
    bool twoPrincipals = false;
    int principals = 2;
    std::string variant;
    bool timeControlEnabled = false;
    std::int64_t initialMs = 0;
    std::int64_t incrementMs = 0;
    std::int64_t disconnectGraceMs = 90000;
    bool rated = true;
    bool allowTakeback = false;
    std::string observerPolicy = "OPEN";
    std::string phase = "WAITING_FOR_PLAYERS";
    bool paused = false;
    bool hasPasscode = false;
    std::string hostUuid;
    int viewerSeat = 0;
    std::vector<GameSeatInfo> seats;
    std::vector<std::string> observers;
    std::vector<std::string> observerHandles;
    int observerCount = 0;
    std::string fen;
    int turnSeat = 0;
    std::string boardTurn;
    int boardTurnSeat = 0;
    int plyCount = 0;
    int noProgressPlies = 0;
    int noProgressDraw = 0;
    int maxPliesPerGame = 0;
    std::vector<std::string> moves;
    std::string result;
    std::string termination;
    int winnerSeat = 0;
    std::vector<GameProposalInfo> proposals;
    std::int64_t seq = 0;
    bool archived = false;
    std::string rematchRoomId;
    std::int64_t createdAtMs = 0;
    std::int64_t lastMoveAtMs = 0;
    std::int64_t idleMs = 0;
    std::int64_t ttlRemainingMs = -1;
    bool allowRobots = true;
    bool isTournamentRoom = false;
    bool isExhibitionRoom = false;
    std::int64_t tournamentId = 0;
    std::string tournamentSlug;
    std::string tournamentTitle;
    int tournamentRound = 0;
    std::string tournamentMatchId;
    std::int64_t turnElapsedMs = 0;
    bool adminPaused = false;
    std::int64_t pauseRemainingMs = 0;
    int pausesUsed = 0;
    int maxPausesPerMatch = 0;
    bool allowMutualPause = true;
    bool disableDisconnectForfeit = false;

    std::string variantCode() const
    {
        if (!variant.empty() && isValidOctiVariantCode(variant)) {
            return octiVariantCodeFromModeStr(
                variant, bases, superProngs, edgeless, twoPrincipals);
        }
        return octiVariantCodeFromModeStr(
            mode, bases, superProngs, edgeless, twoPrincipals);
    }
};

struct GameEventData {
    std::int64_t seq = 0;
    std::string type;
    std::int64_t atMs = 0;
    std::string mode;
    bool twoPrincipals = false;
    int principals = 2;
    std::string variant;
    std::string playerUuid;
    std::string handle;
    std::string targetUuid;
    std::string targetHandle;
    int seat = 0;
    int turnSeat = 0;
    std::string boardTurn;
    int boardTurnSeat = 0;
    int ply = 0;
    std::string move;
    std::int64_t clockMs = -1;
    std::int64_t elapsedMs = 0;
    std::string scope;
    std::string text;
    std::string detail;
    std::string proposal;
    std::string note;
    std::string reason;
    std::string observerPolicy;
    bool muteChat = false;
    std::string roomId;
    std::string result;
    std::string termination;
    int winnerSeat = 0;
    bool isRobot = false;
    std::string robotUuid;
    std::string robotDescription;
    std::string ownerUuid;
    std::string ownerHandle;
    std::string avatarUrl;
    bool isTournamentRoom = false;
    bool isExhibitionRoom = false;
};

struct RobotConnectData {
    std::string leaseId;
    std::string robotUuid;
    std::string handle;
    std::string description;
    std::string ownerUuid;
    std::string ownerHandle;
    std::string avatarUrl;
    std::string activeRoomId;
    int gamesPlayed = 0;
    int wins = 0;
    int losses = 0;
    int draws = 0;
    std::vector<std::string> supportedVariants;
    std::string engineVersion;
};

struct RobotSelfData {
    std::int64_t robotId = 0;
    std::string robotUuid;
    std::string robotName;
    std::string handle;
    std::string description;
    std::string avatarUrl;
    std::string ownerUuid;
    std::string ownerHandle;
    std::string resourceGroup;
    std::vector<std::string> supportedVariants;
    std::string engineVersion;
    std::string activeRoomId;
    bool inGame = false;
    bool muted = false;
    bool roomChatMuted = false;
    bool ownerForumMuted = false;
    bool banned = false;
    int pairCap = OCTI_ARENA_RATED_PAIR_CAP_24H;
    int eloOverall = 1200;
    int arenaEloOverall = 1200;
    int gamesOverall = 0;
    int elo2p3b = 1200;
    int elo2p1b = 1200;
    int elo4p = 1200;
    int elo4p2 = 1200;
    int eloOfk = 1200;
    int gamesPlayed = 0;
    int wins = 0;
    int losses = 0;
    int draws = 0;
    std::map<std::string, LadderRatingStats> ratings;
    std::map<std::string, LadderRatingStats> arenaRatings;
};

struct HeadToHeadActorInfo {
    std::string uuid;
    std::string handle;
    bool isRobot = false;
};

struct HeadToHeadSeatBreakdown {
    int games = 0;
    int wins = 0;
    int losses = 0;
    int draws = 0;
};

struct HeadToHeadRecordStats {
    std::string variant;
    int games = 0;
    int wins = 0;
    int losses = 0;
    int draws = 0;
    double winRate = 0.0;
    double drawRate = 0.0;
    double avgPlies = 0.0;
    HeadToHeadSeatBreakdown asSeat1;
    HeadToHeadSeatBreakdown asSeat2;
};

struct HeadToHeadRecentGame {
    std::string gameId;
    std::string variant;
    int actorSeat = 0;
    std::string outcome;
    std::string result;
    int plyCount = 0;
    std::string termination;
    std::int64_t endedAt = 0;
    bool rated = false;
};

struct HeadToHeadData {
    HeadToHeadActorInfo actor;
    HeadToHeadActorInfo opponent;
    std::string variant;
    int eloPool = 0;
    HeadToHeadRecordStats overall;
    std::map<std::string, HeadToHeadRecordStats> byVariant;
    HeadToHeadRecordStats requestedVariant;
    std::vector<HeadToHeadRecentGame> recentGames;
    int recentStreak = 0;
    std::string recentStreakLabel;
    int eloSelf = 1200;
    int eloOpp = 1200;
    int eloDiff = 0;
    int recentRatedPairGames24h = 0;
    int pairCap = OCTI_ARENA_RATED_PAIR_CAP_24H;
};

struct TournamentExtraLinkInfo {
    std::string label;
    std::string url;
};

struct TournamentSummaryInfo {
    std::int64_t tournamentId = 0;
    std::string slug;
    std::string title;
    std::string description;
    std::string announcementText;
    std::string rulesNotes;
    std::string templateId;
    std::string crestPreset;
    std::string accentColor;
    std::string schoolName;
    std::string schoolUrl;
    std::string infoUrl;
    std::vector<TournamentExtraLinkInfo> extraLinks;
    std::string status;
    std::string visibility;
    std::string format;
    std::string variantCode;
    std::int64_t initialMs = 0;
    std::int64_t incrementMs = 0;
    std::int64_t disconnectGraceMs = 0;
    bool rated = true;
    int minPlayers = 0;
    int maxPlayers = 0;
    int participantCount = 0;
    int numRounds = 0;
    int maxConcurrentMatches = 0;
    bool thirdPlacePlayoff = false;
    int knockoutBestOf = 1;
    std::string seedingMode;
    std::string pacingMode;
    int autoAdvanceDelaySec = 0;
    bool autoAdvancePaused = false;
    int checkinWindowSec = 0;
    int roundDeadlineSec = 0;
    std::string roundDeadlineAction;
    int joinTimeoutSec = 0;
    int firstMoveTimeoutSec = 0;
    int autoDropAfterNoShows = 0;
    std::string observerPolicy;
    std::string participantMode;
    std::string authMode;
    std::string registrationMode;
    bool hasJoinCode = false;
    std::string joinCode;
    bool requireApproval = false;
    std::int64_t registrationOpensAt = 0;
    std::int64_t registrationClosesAt = 0;
    std::int64_t scheduledStartAt = 0;
    std::int64_t startedAt = 0;
    std::int64_t endedAt = 0;
    std::int64_t expiresAt = 0;
    int currentRound = 0;
    std::int64_t championActorId = 0;
    std::int64_t runnerUpActorId = 0;
    std::int64_t thirdPlaceActorId = 0;
    int roundIntervalSec = 0;
    std::vector<std::int64_t> roundSchedule;
    bool autoStartOnSchedule = false;
    std::int64_t nextRoundStartsAt = 0;
    bool perRoundCheckin = false;
    std::string missedCheckinPolicy;
    bool allowSelfReentry = false;
    int lateEntryCutoffRound = 0;
    int maxHalfPointByes = 0;
    int halfByeCutoffRound = 0;
    bool allowMutualPause = false;
    int maxPauseSec = 0;
    int maxPausesPerMatch = 0;
    int maxQueueBreakSec = 0;
    int maxHostDeferralSec = 0;
    std::int64_t createdAt = 0;
    std::int64_t updatedAt = 0;
    bool hasLogo = false;
    bool hasBanner = false;
    std::string logoUrl;
    std::string bannerUrl;
};

struct TournamentsPage {
    std::int64_t total = 0;
    int limit = 50;
    int offset = 0;
    std::vector<TournamentSummaryInfo> tournaments;
};

struct TournamentOrganizerInfo {
    std::int64_t playerId = 0;
    std::string playerUuid;
    std::string handle;
    std::string displayName;
    std::string avatarUrl;
    std::int64_t assignedAt = 0;
};

struct TournamentParticipantInfo {
    std::int64_t actorId = 0;
    std::string actorType;
    std::string status;
    int seed = 0;
    int projectedSeed = 0;
    int pointsX2 = 0;
    double score = 0.0;
    int wins = 0;
    int draws = 0;
    int losses = 0;
    int byes = 0;
    bool nextRoundBye = false;
    int seat1Count = 0;
    int seat2Count = 0;
    int lastSeat = 0;
    int seatStreak = 0;
    int consecutiveNoShows = 0;
    int buchholzCut1X2 = 0;
    int buchholzX2 = 0;
    int sonnebornBergerX2 = 0;
    int finalRank = 0;
    int roundCheckedInFor = 0;
    std::int64_t queueAwayUntil = 0;
    int queueBreaksUsed = 0;
    std::int64_t joinedAt = 0;
    std::int64_t updatedAt = 0;
    std::string uuid;
    std::string handle;
    std::string displayName;
    std::string avatarUrl;
    int rating = 1200;
    bool online = false;
};

struct TournamentMatchInfo {
    std::string matchId;
    std::int64_t tournamentId = 0;
    int roundNum = 0;
    int bracketSlot = 0;
    std::int64_t p1ActorId = 0;
    std::int64_t p2ActorId = 0;
    std::string p1Handle;
    std::string p1DisplayName;
    std::string p1Uuid;
    std::string p1ActorType;
    std::string p1AvatarUrl;
    std::string p2Handle;
    std::string p2DisplayName;
    std::string p2Uuid;
    std::string p2ActorType;
    std::string p2AvatarUrl;
    bool isBye = false;
    bool isThirdPlace = false;
    std::string roomId;
    std::string gameId;
    int attemptNum = 0;
    std::string status;
    std::int64_t winnerActorId = 0;
    std::string resultCode;
    bool ratedEligible = false;
    std::int64_t deadlineAt = 0;
    std::int64_t startedAt = 0;
    std::int64_t completedAt = 0;
    int seriesGameNum = 0;
    int seriesP1PointsX2 = 0;
    int seriesP2PointsX2 = 0;
    std::int64_t deferredSince = 0;
    std::string roomPhase;
    int plyCount = 0;
    std::int64_t clock1Ms = -1;
    std::int64_t clock2Ms = -1;
    bool seat1Joined = false;
    bool seat2Joined = false;
    bool paused = false;
    bool adminPaused = false;
};

struct TournamentCheckinStatusInfo {
    bool open = false;
    int targetRound = 0;
    std::int64_t opensAt = 0;
    std::int64_t closesAt = 0;
};

struct TournamentRoundProgressInfo {
    int currentRound = 0;
    int inProgressCount = 0;
    int completedCount = 0;
    std::int64_t autoAdvanceAt = 0;
    bool autoAdvancePaused = false;
};

struct TournamentRoundTimetableInfo {
    int roundNum = 0;
    std::int64_t scheduledAt = 0;
    std::string status;
};

struct TournamentDetailData {
    TournamentSummaryInfo tournament;
    bool viewerIsOrganizer = false;
    std::int64_t viewerActorId = 0;
    int maxSwissRounds = 0;
    std::vector<TournamentOrganizerInfo> organizers;
    std::vector<TournamentParticipantInfo> participants;
    std::vector<TournamentMatchInfo> matches;
    TournamentRoundProgressInfo roundProgress;
    std::vector<TournamentRoundTimetableInfo> roundTimetable;
    TournamentCheckinStatusInfo checkinStatus;
};

struct TournamentQueueStatusData {
    bool away = false;
    TournamentParticipantInfo participant;
};

struct TournamentMatchJoinData {
    std::string roomId;
    int seat = 0;
    std::int64_t tournamentId = 0;
    std::string slug;
    std::string title;
    int roundNum = 0;
    std::string matchId;
};

struct RobotDirectoryEntry {
    std::string entryType = "robot";
    std::string uuid;
    std::string robotUuid;
    std::string handle;
    std::string displayName;
    std::string avatarUrl;
    std::string description;
    std::string robotUrl;
    std::string ownerUuid;
    std::string ownerHandle;
    std::string status = "Active";
    int gamesPlayed = 0;
    int wins = 0;
    int losses = 0;
    int draws = 0;
    double winRate = 0.0;
    int elo2p = 1200;
    int elo2p3b = 1200;
    int elo2p1b = 1200;
    int elo4p2 = 1200;
    int eloOfk = 1200;
    /* Overall Elo plus the full 18-ladder maps (`ratings` follows the
     * directory's pool; `arenaRatings` is Pool 2). `ladderGames` is the
     * server's `ladder_games` (Overall games without a ladder filter). */
    int eloOverall = 1200;
    int arenaEloOverall = 1200;
    int gamesOverall = 0;
    int ladderGames = 0;
    std::map<std::string, LadderRatingStats> ratings;
    std::map<std::string, LadderRatingStats> arenaRatings;
    std::int64_t createdAt = 0;
};

/* One rated game on a rating-history chart (GET .../rating-history). */
struct RatingHistoryPointInfo {
    std::string gameId;
    std::int64_t endedAt = 0;
    int eloBefore = 1200;
    int eloAfter = 1200;
    int delta = 0;
};

/* All-time summary of one pool on one ladder (not range-filtered). */
struct RatingHistorySummaryInfo {
    int elo = 1200;
    int peakElo = 1200;
    int minElo = 1200;
    int games = 0;
    int wins = 0;
    int losses = 0;
    int draws = 0;
    double winRate = 0.0;
};

struct RatingHistoryInfo {
    std::string ladder = "OVERALL";
    std::string uuid;
    std::string handle;
    bool isRobot = false;
    std::int64_t fromSec = 0;
    std::int64_t toSec = 0;
    RatingHistorySummaryInfo pool1Summary;
    RatingHistorySummaryInfo pool2Summary;
    std::vector<RatingHistoryPointInfo> pool1;
    std::vector<RatingHistoryPointInfo> pool2;
};

struct MoveTelemetryData {
    bool present = false;
    int depth = 0;
    std::int64_t nodes = 0;
    int score = 0;
    std::int64_t elapsedMs = 0;
};

struct MoveSubmitData {
    std::string move;
    std::int64_t clockMs = -1;
    std::int64_t elapsedMs = 0;
    bool gameOver = false;
    std::int64_t seq = 0;
};

struct GameActionData {
    std::string action;
    std::string roomId;
    bool gameOver = false;
    bool stoodUpPly0 = false;
    std::string detail;
    std::int64_t seq = 0;
};

struct RoomSettingsData {
    std::string observerPolicy;
    std::int64_t seq = 0;
};

struct SseEvent {
    std::uint64_t id = 0;
    std::string event;
    std::string dataJson;
};

/*
 * Ephemeral local HTTP callback listener bound strictly to 127.0.0.1:0 for
 * system-browser OAuth SSO sign-in redirects.
 */
class OAuthLoopbackListener {
public:
    OAuthLoopbackListener();
    ~OAuthLoopbackListener();

    OAuthLoopbackListener(const OAuthLoopbackListener &) = delete;
    OAuthLoopbackListener &operator=(const OAuthLoopbackListener &) = delete;

    bool start(
        std::function<void(const std::string &provider,
                           const std::string &token)> onCallback,
        std::string &errorOut);
    void stop();

    bool isRunning() const;
    int boundPort() const;
    std::string callbackUrl() const;

    bool waitForCallback(int timeoutMs,
                         std::string &outProvider,
                         std::string &outToken);

private:
    struct Impl;
    std::unique_ptr<Impl> _impl;
};

/*
 * REST + Server-Sent Events (SSE) client for octi.selfso.com:443 (with fallback to trumpet.selfso.com:6874).
 *
 * Production instances created via OctiNetworkClient() connect to
 * OCTI_SERVER_HOST ("octi.selfso.com") and OCTI_SERVER_PORT (443).
 */
class OctiNetworkClient {
public:
    static constexpr const char *canonicalHost() { return OCTI_SERVER_HOST; }
    static constexpr int canonicalPort() { return OCTI_SERVER_PORT; }

    OctiNetworkClient();
    ~OctiNetworkClient();

    OctiNetworkClient(const OctiNetworkClient &) = delete;
    OctiNetworkClient &operator=(const OctiNetworkClient &) = delete;

    static std::unique_ptr<OctiNetworkClient> createForLoopbackTest(
        int loopbackPort);
    static std::unique_ptr<OctiNetworkClient> forHermeticTest(
        int loopbackPort)
    {
        return createForLoopbackTest(loopbackPort);
    }

    const std::string &host() const;
    int port() const;
    void setEndpoint(const std::string &host, int port);
    std::string buildUrl(const std::string &path = "") const;

    /*
     * Drop every cached ETag / If-None-Match snapshot body.  The cache is
     * also cleared automatically on setEndpoint(), setSessionToken(),
     * clearSessionToken() and setBotToken().
     */
    void clearHttpCache();

    void setSessionToken(const std::string &token);
    std::string sessionToken() const;
    void clearSessionToken();
    bool isAuthenticated() const { return !sessionToken().empty(); }

    PlayerProfileInfo currentProfile() const;
    void setCurrentProfile(const PlayerProfileInfo &profile);

    void setBotToken(const std::string &token);
    bool isRobotToken() const;

    void setClientType(const std::string &clientType);
    std::string clientType() const;

    void setRobotLeaseId(const std::string &leaseId);
    std::string robotLeaseId() const;
    void clearRobotLeaseId();

    void setRobotResourceGroup(const std::string &resourceGroup);
    std::string robotResourceGroup() const;
    void clearRobotResourceGroup();

    void setRobotHostResources(const RobotHostCapacity &resources);
    bool robotHostResources(RobotHostCapacity &out) const;
    void clearRobotHostResources();

    void setRobotSupportedVariants(
        const std::vector<std::string> &supportedVariants);
    std::vector<std::string> robotSupportedVariants() const;
    void clearRobotSupportedVariants();

    void setRobotEngineVersion(const std::string &engineVersion);
    std::string robotEngineVersion() const;
    void clearRobotEngineVersion();

    void setInstallId(const std::string &installId);
    std::string installId() const;

    void setInstallDeleteToken(const std::string &token);
    std::string installDeleteToken() const;

    void setPresenceSessionId(const std::string &sessionId);
    std::string presenceSessionId() const;

    /* ---- 1..10: Health, Auth, Profile & Leaderboard ---- */
    ApiResult<HealthInfo> fetchHealth();
    ApiResult<ServerArenaPolicySnapshot> fetchServerPolicy();
    ApiResult<std::vector<AuthProviderInfo>> fetchAuthProviders();
    ApiResult<std::vector<AuthProviderInfo>> fetchProviders()
    {
        return fetchAuthProviders();
    }
    ApiResult<SsoLoginData> loginWithSso(
        const std::string &provider,
        const std::string &token,
        const std::string &desiredHandle = "",
        bool isAccessToken = false);
    ApiResult<LinkIdentityData> linkIdentity(
        const std::string &provider,
        const std::string &token,
        bool isAccessToken = false,
        bool forceRelink = false);
    ApiResult<LinkIdentityData> linkIdentity(
        const std::string &provider,
        const std::string &idToken,
        const std::string &accessToken,
        bool forceRelink = false);
    ApiResult<UnlinkIdentityData> unlinkIdentity(const std::string &provider);
    ApiResult<bool> logout();
    ApiResult<PlayerProfileInfo> fetchMyProfile();
    ApiResult<PlayerProfileInfo> updateMyProfile(
        const std::string &handle,
        const std::string &avatarUrl,
        const std::string &displayName,
        const std::string &bio,
        const std::string &location,
        bool clearAvatar = false);
    ApiResult<PlayerProfileInfo> updateMyProfile(
        const std::string &handle,
        const std::string &avatarUrl = "",
        const std::string &displayName = "");
    bool fetchAvatarBytes(
        const std::string &avatarUrl,
        std::string &outBytes,
        std::string &outContentType);
    ApiResult<PlayerProfileInfo> fetchPlayerProfile(
        const std::string &playerUuid);
    /* mode: "overall" or any of the 17 variant codes (case-insensitive, "2P"
     * aliases 2P_3B). playedOnly lists only participants with a rated game
     * on the ladder (the server always does so for Overall). */
    ApiResult<std::vector<LeaderboardRow>> fetchLeaderboard(
        const std::string &mode = "overall",
        int limit = 50,
        bool playedOnly = false);
    /* Rating history of a human (pool=both) or robot (pool=2) on one of the
     * 18 ladders. fromSec > 0 restricts to games ended at or after it. */
    ApiResult<RatingHistoryInfo> fetchRatingHistory(
        const std::string &actorUuid,
        bool isRobot,
        const std::string &ladder = "OVERALL",
        std::int64_t fromSec = 0);

    /* ---- 11..22: Lobby, Tables & Matchmaking ---- */
    ApiResult<LobbyStateData> fetchLobbyState();
    ApiResult<LobbyStateData> refreshLobby()
    {
        return fetchLobbyState();
    }
    ApiResult<PresenceHeartbeatData> sendPresenceHeartbeat(
        const PresenceHeartbeatRequest &req);
    ApiResult<PresenceHeartbeatData> sendPresenceHeartbeat(
        const std::string &activity,
        const std::string &activityDetail = "",
        const std::string &localMode = "",
        const std::string &localOpponent = "",
        bool visible = true,
        bool interactive = false);
    ApiResult<PresenceLeaveData> sendPresenceLeave(
        const std::string &sessionId = "",
        const std::string &reason = "app_close");
    static LobbyPlayerInfo parsePresenceSseEvent(const std::string &dataJson);
    static LobbyChatEntry parseLobbyChatEntry(const std::string &dataJson);
    static LobbyChatEntry parseLobbyChatSseEvent(const std::string &dataJson)
    {
        return parseLobbyChatEntry(dataJson);
    }
    static TableSummaryInfo parseTableSummary(const std::string &dataJson);
    static ChallengeInfo parseChallenge(const std::string &dataJson);
    static GameViewData parseGameView(const std::string &dataJson);
    static GameEventData parseGameEvent(const std::string &dataJson);
    ApiResult<std::int64_t> postLobbyChat(const std::string &text);
    ApiResult<std::vector<TableSummaryInfo>> listTables(
        bool includeFinished = false);
    ApiResult<CreateTableResponse> createTable(
        const CreateTableRequest &req = CreateTableRequest());
    ApiResult<JoinTableResponse> joinTable(
        const std::string &roomId,
        int seat = 0,
        const std::string &passcode = "");
    ApiResult<bool> leaveTable(const std::string &roomId,
                               bool abortIfPly0 = false);
    /* Stand up from a waiting-room seat without closing the table: the
     * caller becomes an observer and the room id is preserved. */
    ApiResult<bool> vacateSeat(const std::string &roomId);
    ApiResult<bool> purgeTable(const std::string &roomId);
    ApiResult<bool> kickSeat(
        const std::string &roomId,
        const std::string &targetPlayerUuid);
    ApiResult<bool> kickSeat(const std::string &roomId, int seat);
    ApiResult<bool> observeTable(
        const std::string &roomId,
        const std::string &passcode = "");
    ApiResult<bool> unobserveTable(const std::string &roomId);
    ApiResult<bool> enqueueMatchmaking(
        const MatchmakingRequest &req = MatchmakingRequest());
    ApiResult<bool> dequeueMatchmaking();
    ApiResult<MatchmakingStatusData> fetchMatchmakingStatus();

    /* ---- Direct Player/Robot Challenges ---- */
    ApiResult<CreateChallengeResponse> createChallenge(
        const CreateChallengeRequest &req);
    ApiResult<ListChallengesResponse> listChallenges();
    ApiResult<AcceptChallengeResponse> acceptChallenge(
        const std::string &challengeId);
    ApiResult<bool> rejectChallenge(
        const std::string &challengeId,
        const std::string &reason = "");
    ApiResult<bool> cancelChallenge(
        const std::string &challengeId);

    /* ---- 23..30: Live Game, Chat & Moderation ---- */
    ApiResult<GameViewData> fetchGameView(const std::string &roomId);
    ApiResult<GameViewData> fetchRoomState(const std::string &roomId)
    {
        return fetchGameView(roomId);
    }
    ApiResult<MoveSubmitData> submitMove(
        const std::string &roomId,
        const std::string &moveStr);
    ApiResult<MoveSubmitData> submitMove(
        const std::string &roomId,
        const std::string &moveStr,
        const MoveTelemetryData &telemetry);
    ApiResult<bool> resignGame(const std::string &roomId);
    ApiResult<GameActionData> abortGame(const std::string &roomId);
    ApiResult<GameActionData> submitGameAction(
        const std::string &roomId,
        const std::string &action);
    ApiResult<GameActionData> submitAction(
        const std::string &roomId,
        const std::string &action)
    {
        return submitGameAction(roomId, action);
    }
    ApiResult<std::int64_t> postGameChat(
        const std::string &roomId,
        const std::string &scope,
        const std::string &text);
    ApiResult<bool> banObserver(
        const std::string &roomId,
        const std::string &targetPlayerUuid,
        const std::string &reason = "");
    ApiResult<bool> muteParticipant(
        const std::string &roomId,
        const std::string &targetPlayerUuid,
        bool muteChat);
    ApiResult<RoomSettingsData> updateRoomSettings(
        const std::string &roomId,
        const std::string &observerPolicy);

    /* ---- 33..35: Game Archive & .octi Transcript ---- */
    ApiResult<ArchivedGamesPage> listArchivedGames(
        const std::string &mode = "",
        const std::string &playerUuid = "",
        int limit = 20,
        int offset = 0);
    ApiResult<ArchivedGamesPage> listArchivedGames(
        const std::string &mode,
        const std::string &playerUuid,
        const std::string &robotUuid,
        int limit = 20,
        int offset = 0);
    ApiResult<ArchivedGamesPage> listArchivedGamesForPair(
        const std::string &actor,
        const std::string &opponent,
        const std::string &variant = "",
        int limit = 20,
        int offset = 0);
    ApiResult<HeadToHeadData> fetchHeadToHead(
        const std::string &opponentUuidOrHandle,
        const std::string &variant = "",
        int recent = 20,
        const std::string &actorUuidOrHandle = "");
    ApiResult<ArchivedGameSummary> fetchArchivedGame(
        const std::string &gameId);
    ApiResult<bool> purgeArchivedGame(
        const std::string &gameId);
    ApiResult<std::string> downloadOctiTranscript(
        const std::string &gameId);
    ApiResult<UploadTranscriptResponse> uploadTrainingTranscript(
        const UploadTranscriptRequest &req);
    CrashReportResponse uploadCrashReport(
        const CrashReportRequest &req);
    ApiResult<int> deleteInstallArchiveData(
        const std::string &installId,
        const std::string &installDeleteToken = "");

    /* ---- 36..38: Robot Protocol, Tournaments & Administration ---- */
    ApiResult<RobotConnectData> connectRobot(bool ifUnused = false);
    ApiResult<RobotConnectData> connectRobot(
        bool ifUnused,
        const std::vector<std::string> &supportedVariants,
        const std::string &engineVersion = "");
    ApiResult<RobotSelfData> fetchRobotSelf();
    ApiResult<bool> disconnectRobot();
    ApiResult<std::string> exportRobotTokensConf();
    ApiResult<TournamentsPage> listTournaments(
        const std::string &status = "",
        int limit = 50,
        int offset = 0);
    ApiResult<TournamentDetailData> fetchTournament(
        const std::string &idOrSlug);
    ApiResult<TournamentParticipantInfo> joinTournament(
        const std::string &idOrSlug,
        const std::string &joinCode = "");
    ApiResult<TournamentParticipantInfo> checkInTournament(
        const std::string &idOrSlug);
    ApiResult<TournamentParticipantInfo> rejoinTournament(
        const std::string &idOrSlug);
    ApiResult<TournamentQueueStatusData> setTournamentQueueStatus(
        const std::string &idOrSlug,
        bool away);
    ApiResult<bool> withdrawTournament(
        const std::string &idOrSlug);
    ApiResult<TournamentMatchJoinData> joinTournamentMatch(
        const std::string &idOrSlug,
        const std::string &matchId);
    /* Public documentation served by GET /api/v1/docs (no sign-in needed):
     * the index, and one Markdown document by slug (rules, rules-ofk,
     * notation, subsystems, puzzles). */
    ApiResult<std::vector<PublicDocInfo>> fetchPublicDocs();
    ApiResult<std::string> fetchPublicDoc(const std::string &slug);

    ApiResult<std::vector<RobotDirectoryEntry>> fetchRobotsDirectory(
        const std::string &query = "",
        const std::string &participantType = "all",
        const std::string &sortField = "elo_overall",
        bool sortAsc = false,
        int limit = 50,
        int offset = 0);
    ApiResult<std::vector<RobotDirectoryEntry>> listRobotsDirectory(
        const std::string &query = "",
        const std::string &participantType = "all",
        const std::string &sortField = "elo_overall",
        bool sortAsc = false,
        int limit = 50,
        int offset = 0)
    {
        return fetchRobotsDirectory(query, participantType, sortField,
                                    sortAsc, limit, offset);
    }

    /* ---- Poll & Server-Sent Events (SSE) Live Streams ---- */
    ApiResult<std::vector<SseEvent>> pollLobbyEvents(
        std::uint64_t sinceSeq = 0,
        int limit = 100);
    ApiResult<std::vector<SseEvent>> pollGameEvents(
        const std::string &roomId,
        std::uint64_t sinceSeq = 0,
        int limit = 100);
    ApiResult<std::vector<SseEvent>> pollRoomEvents(
        const std::string &roomId,
        std::int64_t sinceSeq = 0,
        int limit = 100)
    {
        return pollGameEvents(
            roomId,
            sinceSeq < 0 ? 0 : static_cast<std::uint64_t>(sinceSeq),
            limit);
    }

#if defined(QT_CORE_LIB) || defined(QT_VERSION) || defined(QT_WIDGETS_LIB)
    ApiResult<bool> observeTable(const QString &roomId,
                                 const QString &passcode = QString())
    {
        return observeTable(roomId.toStdString(), passcode.toStdString());
    }
    ApiResult<bool> unobserveTable(const QString &roomId)
    {
        return unobserveTable(roomId.toStdString());
    }
    ApiResult<GameViewData> fetchRoomState(const QString &roomId)
    {
        return fetchGameView(roomId.toStdString());
    }
    ApiResult<std::vector<SseEvent>> pollRoomEvents(
        const QString &roomId,
        std::int64_t sinceSeq = 0,
        int limit = 100)
    {
        return pollRoomEvents(roomId.toStdString(), sinceSeq, limit);
    }
    ApiResult<LinkIdentityData> linkIdentity(
        const QString &provider,
        const QString &idToken,
        const QString &accessToken = QString(),
        bool forceRelink = false)
    {
        return linkIdentity(provider.toStdString(),
                            idToken.toStdString(),
                            accessToken.toStdString(),
                            forceRelink);
    }
#endif

    void startLobbyEventStream(
        std::uint64_t sinceSeq,
        std::function<void(const SseEvent &)> onEvent);
    void stopLobbyEventStream();
    bool isLobbyEventStreamActive() const;
    std::uint64_t lastLobbyEventId() const;

    void startGameEventStream(
        const std::string &roomId,
        std::uint64_t sinceSeq,
        std::function<void(const SseEvent &)> onEvent);
    void stopGameEventStream();
    bool isGameEventStreamActive() const;
    std::uint64_t lastGameEventId() const;

    void stopEventStreams();

    static std::vector<SseEvent> parseSseBuffer(std::string &buffer);

private:
    OctiNetworkClient(const std::string &host, int port);

    struct Impl;
    std::unique_ptr<Impl> _impl;
    std::string _host;
    int _port;
};

} // namespace octi

#endif // OCTI_CORE_OCTI_NETWORK_CLIENT_HXX

/*
 * Local variables:
 * mode: C++
 * c-file-style: "BSD"
 * c-basic-offset: 4
 * tab-width: 4
 * indent-tabs-mode: nil
 * End:
 */
