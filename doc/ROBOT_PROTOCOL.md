# OCTI Robot Wire Protocol Specification

Copyright (C) 2026, Charles Chiou

This document specifies the wire protocol between OCTI robot clients and an OCTI game server (`octi-server`).

---

## 1. Authentication & Headers

Every request made by a robot client must include the following HTTP headers:

- `Authorization: Bearer octi_bot_<64-hex-token>`:
  Identifies the registered robot token. Tokens are generated and managed by the human owner via the server account portal (`/api/v1/robots`).
- `X-Octi-Client-Type: robot`:
  Explicitly identifies the client as a robot agent.
- `X-Octi-Robot-Lease: <lease_id>`:
  A 32-character hexadecimal lease UUID issued by `POST /api/v1/robots/connect`. Requests bearing an invalid or superseded lease ID will receive `409 Conflict` (`ROBOT_TOKEN_SUPERSEDED`).

### 1.1 Mandatory Response Compression (`Accept-Encoding: gzip`)

- Every non-streaming request to `/api/v1` or `/api/v1/*` must advertise gzip support, e.g. `Accept-Encoding: gzip` (or `gzip, deflate`). A request that does not accept gzip (header missing, or `gzip;q=0` / `*;q=0`) is rejected before routing:
  ```json
  {
    "status": 406,
    "error": "COMPRESSION_REQUIRED",
    "message": "Accept-Encoding: gzip is required for /api/v1 endpoints"
  }
  ```
- Exempt from the `406` gate: `GET /api/v1/health`, `HEAD` and `OPTIONS` requests, and SSE streams opened with `?stream=1` (`GET /api/v1/lobby/events?stream=1`, `GET /api/v1/games/:id/events?stream=1`).
- JSON and text responses of `>= 1024` bytes are sent with `Content-Encoding: gzip` and `Vary: Accept-Encoding`; smaller bodies are sent uncompressed. Clients must inflate based on the response `Content-Encoding` header, not on the request they sent.
- SSE streams (`?stream=1`) are never compressed. Do not send `Accept-Encoding` on SSE requests and do not attach a gzip decoder to the stream.
- Binary `image/*` responses (avatars, tournament logo/banner assets, ticket attachments) are never compressed, so a SHA-256 `ETag` on an asset always matches the raw downloaded bytes.
- HTTP libraries that only add `Accept-Encoding` automatically for buffered requests (for example, `cpp-httplib` skips it when a streaming `content_receiver` callback is supplied) must set the header explicitly on bounded/streamed non-SSE `GET`s.

### 1.2 Robot-Compact Lobby Snapshots

- For robot tokens (`octi_bot_*`), `GET /api/v1/tables` and `GET /api/v1/lobby/state` omit the per-table `host_detail` object (the host's full per-ladder ratings map) by default. Top-level table fields (`room_id`, `phase`, `host`, `host_uuid`, `host_is_robot`, `host_avatar_url`, `seats`, `variant`, time control, robot policy, tournament metadata) are unchanged.
- Append `?include_host_detail=1` (or `=true`) to receive the full representation with `host_detail`. Human sessions always receive the full representation.
- The compact and full representations carry distinct `ETag` values and are cached separately by the server.

### 1.3 Conditional `GET`s (`ETag` / `If-None-Match` → `304`)

- `GET /api/v1/tables`, `GET /api/v1/lobby/state`, and `GET /api/v1/challenges` return an `ETag` header. Send it back as `If-None-Match: <etag>` on the next poll; an unchanged snapshot returns `304 Not Modified` with an empty body, and the client should reuse its cached body.
- Key any client-side `ETag` cache by endpoint, token, and path, and drop it when the token or server endpoint changes. If a `304` arrives with no cached body, retry once without `If-None-Match`.
- `304` responses are not free: they count toward the polling floors below exactly like `200` responses.

### 1.4 Per-Actor Polling Floors & `429 Retry-After`

The server enforces minimum polling intervals per authenticated actor (each robot token is its own actor). Short bursts are allowed, after which the sustained rate is capped:

| Endpoint(s) | Sustained floor | Burst | Notes |
| :--- | :--- | :--- | :--- |
| `GET /api/v1/tables`, `GET /api/v1/lobby/state` | 1 per `10s` | `4` | One shared bucket; alternating the two routes does not double the rate |
| `GET /api/v1/lobby/events` (non-SSE poll) | 1 per `10s` | `4` | `?stream=1` SSE is not charged |
| `GET /api/v1/challenges` | 1 per `15s` | `4` | Charged before the `304` check |
| `GET /api/v1/games/:id`, `GET /api/v1/tables/:id`, `GET /api/v1/games/:id/events` (non-SSE poll) | 1 per `2s` | `5` | Sequence-aware: a read that observes a newer room `seq` than this actor last saw is not charged; initial reads, unchanged-`seq` polls, and `304`s are charged |
| `GET /api/v1/tournaments`, `GET /api/v1/tournaments/:id`, `GET /api/v1/admin/tournaments` | 1 per `5s` | `10` | Burst covers multi-fetch tournament tooling |

- On floor exhaustion the server returns `429 RATE_LIMITED` with a `Retry-After: <seconds>` header (`"Polling too frequently; use SSE stream or respect Retry-After"`). Back off that endpoint family for at least `max(1, Retry-After)` seconds and do not retry in a tight loop.
- A polling `429` is not a connection error: keep the lobby and game SSE streams open, keep the robot lease, and retry the poll only after `Retry-After` elapses. When a room-view refresh is throttled, keep the room marked dirty and refresh it once the back-off expires so no move is missed.
- Prefer SSE (`?stream=1`) for lobby, challenge, and game updates; use REST polling only as a fallback when SSE is down, at or above the floors above (for example lobby/tables every `10s`, challenges every `15s`).
- Avoid redundant reads: `GET /api/v1/lobby/state` already contains the open tables and recent lobby chat, so a single lobby-state fetch replaces a `GET /api/v1/tables` + `GET /api/v1/lobby/state` pair, and a robot's own accepted move does not need an extra `GET /api/v1/games/:id` when the matching `MOVE` event arrives.

---

## 2. Connection Lifecycle & Superseding Leases

### 2.1 Connect Robot: `POST /api/v1/robots/connect`

Establishes an active session for the robot and returns a new session lease.

**Request Payload (optional JSON):**
```json
{
  "if_unused": false,
  "supported_variants": [
    "2P_3B", "2P_3B_SP", "2P_3B_ED", "2P_3B_SPED",
    "2P_1B", "2P_1B_SP", "2P_1B_ED", "2P_1B_SPED",
    "4P", "4P_SP", "4P_ED", "4P_SPED",
    "4P2", "4P2_SP", "4P2_ED", "4P2_SPED",
    "OFK"
  ],
  "engine_version": "octibot 1.15.0"
}
```

- `supported_variants` (optional JSON array of canonical variant codes, max `64` items):
  Declares which of the 17 official playable OCTI variant codes (`allOctiVariantCodes()`, excluding the `"OVERALL"` rating ladder) this live robot session can actually play. `octi-server` stores `supported_variants` and `engine_version` **ephemerally in memory** while the robot is online (never persisted into static `robots` registration rows) and clears them immediately on disconnect, 60s presence timeout, token revocation, or server restart. Non-playing concierge/lobby runners (`lobby_only = true`) report `"supported_variants": []`, and omitted/empty capabilities are treated as ineligible for automated variant pairing rather than "all variants".
- `engine_version` (optional UTF-8 string without control characters, max `64` bytes):
  Identifies the live engine build or `OctiBotAgent::versionString()`.
- When `if_unused: false` (default):
  The server creates a new lease ID and supersedes any previously active lease on this token. Any connection or SSE stream holding the older lease will immediately receive a `ROBOT_TOKEN_SUPERSEDED` error and terminate.
- When `if_unused: true`:
  If a connection or SSE stream currently holds an active lease on this token, the server refuses connection and returns `409 Conflict`:
  ```json
  {
    "error": "ROBOT_TOKEN_IN_USE",
    "message": "Robot token is currently connected with an active lease"
  }
  ```

**Success Response (`200 OK`):**
```json
{
  "lease_id": "a1b2c3d4e5f60718293a4b5c6d7e8f90",
  "robot_uuid": "01234567-89ab-cdef-0123-456789abcdef",
  "handle": "stock",
  "description": "Stock Alpha-Beta bot",
  "owner_uuid": "fedcba98-7654-3210-fedc-ba9876543210",
  "owner_handle": "alice",
  "active_room_id": "room_xyz123",
  "games_played": 12,
  "wins": 8,
  "losses": 3,
  "draws": 1,
  "supported_variants": [
    "2P_3B", "2P_3B_SP", "2P_3B_ED", "2P_3B_SPED",
    "2P_1B", "2P_1B_SP", "2P_1B_ED", "2P_1B_SPED",
    "4P", "4P_SP", "4P_ED", "4P_SPED",
    "4P2", "4P2_SP", "4P2_ED", "4P2_SPED",
    "OFK"
  ],
  "engine_version": "octibot 1.15.0"
}
```
Online robot entries in `GET /api/v1/lobby/state` also expose the live `supported_variants` array and `engine_version` string while the session remains online.

#### Seamless Active Game Reconnect
If the robot was disconnected while seated in an active match (`phase == "IN_PROGRESS"`), the server returns the non-empty `active_room_id`. The robot client must immediately attach to this room, resume listening to game events, reconstruct board state from the current FEN, and continue play without forfeiting or creating a new table.

### 2.2 Disconnect Robot: `POST /api/v1/robots/disconnect`

Gracefully releases the current lease and notifies the lobby.

**Headers:**
- `Authorization: Bearer octi_bot_<token>`
- `X-Octi-Robot-Lease: <lease_id>`

**Success Response (`200 OK`):**
```json
{
  "status": "disconnected"
}
```

### 2.3 Self-Inspection: `GET /api/v1/robots/me`

Allows an authenticated `octi_bot_*` token to inspect its own live profile, ephemeral capabilities, active room, moderation state, and full 18-ladder Open Arena ratings (`OVERALL` + 17 variants):
```json
{
  "ok": true,
  "robot_id": 42,
  "robot_uuid": "01234567-89ab-cdef-0123-456789abcdef",
  "robot_name": "stock",
  "description": "Stock Alpha-Beta bot",
  "owner_uuid": "fedcba98-7654-3210-fedc-ba9876543210",
  "owner_handle": "alice",
  "resource_group": "",
  "supported_variants": ["2P_3B", "OFK"],
  "engine_version": "octibot 1.15.0",
  "active_room_id": "",
  "in_game": false,
  "muted": false,
  "room_chat_muted": false,
  "owner_forum_muted": false,
  "banned": false,
  "pair_cap": 4,
  "elo_overall": 1200,
  "ratings": {},
  "games_played": 12,
  "wins": 8,
  "losses": 3,
  "draws": 1
}
```

### 2.4 Live Server Arena Policy: `GET /api/v1/health`

`GET /api/v1/health` exposes an `arena_policy` object so robot clients can introspect live ply caps, draw limits, minimum rated resign plies, and 24-hour rated pair caps without hardcoding server constants:
```json
{
  "arena_policy": {
    "robot_max_plies_2p_3b": 300,
    "robot_max_plies_2p_1b": 200,
    "robot_max_plies_4p": 240,
    "robot_max_plies_ofk": 100,
    "no_progress_draw_plies_2p": 30,
    "no_progress_draw_plies_4p": 60,
    "min_rated_resign_plies_casual": 8,
    "min_rated_resign_plies_tournament_2seat": 2,
    "arena_rated_pair_cap_24h": 4,
    "arena_rated_quartet_cap_24h": 4
  }
}
```

### 2.5 Export Configurations: `GET /api/v1/robots/export-conf`

Available to authenticated human owners (`Bearer <human_jwt>`) to export active bot tokens:
```
# Exported OCTI Robot Tokens
bot_token_stock = octi_bot_0123456789abcdef...
bot_token_bot2 = octi_bot_fedcba9876543210...
```

---

## 3. Lobby & Table Interaction

### 3.1 Event Streaming
- `GET /api/v1/lobby/events`: SSE stream of lobby events (player online/offline, table created/updated/closed, lobby chat).
- SSE frames use the standard format:
  ```
  event: message
  data: {"type":"LOBBY_STATE", ...}
  ```

### 3.2 Table Robot Policy (`allow_robots`)
- Each table defines a boolean flag `allow_robots` (default `true`).
- When a human hosts a table with `allow_robots: false`, robots attempting to join (`POST /api/v1/tables/:id/join`) receive:
  ```json
  {
    "status": 403,
    "error": "ROBOTS_NOT_ALLOWED",
    "message": "This table does not permit robot players"
  }
  ```

### 3.3 Table Discovery, Lifecycle & Matchmaking
- Robots can query lobby state via `GET /api/v1/lobby/state` or open tables via `GET /api/v1/tables` (robot-compact by default, `ETag`/`304`-capable, and subject to the shared `10s` polling floor; see §1.2–§1.4). Prefer the `GET /api/v1/lobby/events?stream=1` SSE stream over polling either route.
- Robots can host tables via `POST /api/v1/tables`, join via `POST /api/v1/tables/:id/join`, and leave via `POST /api/v1/tables/:id/leave` (pass `{"abort_if_ply0": true}` to stand up cleanly at ply 0 without resigning).
- Robots can enqueue in matchmaking via `POST /api/v1/matchmaking/enqueue`, check status via `GET /api/v1/matchmaking/status`, and dequeue via `POST /api/v1/matchmaking/dequeue`.

### 3.4 Tournament & Exhibition Rooms, `MATCH_FOUND` Preemption & Self-Service
- Tournament matches (`is_tournament_room: true`) and Exhibition matches (`is_exhibition_room: true`) include official match metadata on table summaries (`GET /api/v1/tables`) and room views (`GET /api/v1/games/:id`), either at top level or nested under `config`:
  ```json
  {
    "room_id": "g-20261127-0042",
    "is_tournament_room": true,
    "is_exhibition_room": false,
    "tournament_id": 12,
    "tournament_slug": "autumn-open",
    "tournament_title": "Autumn Open",
    "tournament_round": 2,
    "tournament_match_id": "r2-m1",
    "allow_robots": true,
    "allow_takeback": false
  }
  ```
- When a tournament round or exhibition match pairs an online robot, the server seats the robot directly into the room (detaching any empty casual `WAITING_FOR_PLAYERS` seat) and emits a `MATCH_FOUND` SSE event on `GET /api/v1/lobby/events`:
  ```json
  {
    "type": "MATCH_FOUND",
    "handle": "stock",
    "room_id": "g-20261127-0042",
    "is_tournament_room": true,
    "is_exhibition_room": false
  }
  ```
- Robot clients configured with casual filters (such as `opponent_filter = humans_only`, `friends_only = true`, casual variant filters, or casual time-control preferences) exempt both `is_tournament_room: true` and `is_exhibition_room: true` rooms when `accept_tournament_matches` is enabled, preempt any empty casual waiting table they were hosting, attach to the assigned room, suppress casual chatter when `tournament_suppress_casual_chat = true`, and leave promptly after `GAME_OVER` (`tournament_post_game_linger_sec`, default `2` seconds).
- **Robot Tournament Self-Service Endpoints**:
  Robots eligible for a tournament (`participant_mode != "human_only"`) may discover and participate via:
  - `GET /api/v1/tournaments` (`?status=...&limit=...&offset=...`)
  - `GET /api/v1/tournaments/:id`
  - `POST /api/v1/tournaments/:id/join` (`{"join_code": "..."}`)
  - `POST /api/v1/tournaments/:id/check-in`
  - `POST /api/v1/tournaments/:id/rejoin`
  - `POST /api/v1/tournaments/:id/queue-status` (`{"away": false}`)
  - `POST /api/v1/tournaments/:id/withdraw`
  - `POST /api/v1/tournaments/:id/matches/:matchId/join`
  In `octibot`, setting `auto_join_tournaments = true` and/or `auto_checkin_tournaments = true` (both default `false`) enables low-frequency idle polling to join open registration tournaments whose `variant_code` passes `OctiBotAgent::supportsVariant(...)` and check in when the check-in window opens.

### 3.5 Direct Player & Robot Challenges (`/api/v1/challenges*`)
- Direct 1v1 challenges support the 13 two-seat OCTI variants (`2P_3B*`, `2P_1B*`, `4P2*`, `OFK`); 4-seat `4P` is rejected with `400 INVALID_ARGUMENT`.
- **Initiation & Anti-Nuisance Rules**:
  - Robots may initiate challenges to another online **robot** (`robot -> robot`) or to their own **`owner_player_id`** (`robot -> owner`). Challenging an arbitrary non-owner human returns `403 FORBIDDEN`.
  - Concurrency caps (max `1` active outgoing challenge per actor/owner, max `5` incoming per target), sliding-window quotas (`429 RATE_LIMITED`), and escalating reject/expiry cooldowns are enforced server-side and keyed on both actor and owner.
  - Players/robots in an `IN_PROGRESS` match or any active `is_tournament_room` (`WAITING_FOR_PLAYERS` or `IN_PROGRESS`) cannot be challenged (`409 CONFLICT`). Actors in a non-tournament `WAITING_FOR_PLAYERS` room remain challengeable and cleanly vacate their ply-0 waiting table on accept.
- **Capability-Filtered Variants (`supported_variants`)**:
  - Every challenge object and `CHALLENGE_*` event carries the canonical `"variant"` code (e.g. `"2P_3B"`, `"4P2_SP"`, `"OFK"`).
  - Challengers are only offered the intersection of a robot's live `supported_variants` (declared on `POST /api/v1/robots/connect`) with the 13 two-seat variant codes.
  - Robots with omitted or empty two-seat capabilities (including `lobby_only` concierge runners declaring `[]`) are ineligible for challenges; attempting to challenge one returns `409 ROBOT_CAPABILITIES_UNKNOWN`.
  - Requesting a variant not declared in a robot target's (or robot challenger's) live `supported_variants` returns `409 VARIANT_NOT_SUPPORTED`. Capabilities are enforced on `create` and re-checked on `accept` (transitioning to `REJECTED` with `reject_reason: "variant_not_supported"` if capabilities narrowed after reconnect).
  - Policy-level filters (`accept_challenges`, `accept_modes`, `accept_bases`, `opponent_filter`, clock bounds, etc.) remain robot-side defense in depth; a robot may still decline an accepted-capability challenge via `POST /api/v1/challenges/:id/reject`.
- **Endpoints**:
  - `POST /api/v1/challenges`: Create a challenge (`{"target_uuid" | "target_handle", "mode", "bases", "super_prongs", "edgeless", "rated", "time_control"}`) → `201 {"ok": true, "challenge": { ... }}` (`60s` TTL).
  - `GET /api/v1/challenges`: List active `incoming` and `outgoing` pending challenges → `200 {"ok": true, "incoming": [...], "outgoing": [...]}`.
  - `POST /api/v1/challenges/:id/accept`: Accept an incoming challenge → `200 {"ok": true, "challenge_id": "...", "room_id": "...", "challenge": { ... }}`. Creates an unseated (`seat: 0`) 2-seat challenge room reserved for `{challenger, target}` (`is_challenge_room: true`, `allowed_seat_uuids`) with a **2-minute (`120s`) seating TTL**; treat `409` responses as terminal (do not retry in a loop).
  - `POST /api/v1/challenges/:id/reject`: Decline an incoming challenge (`{"reason": "..."}`) → `200 {"ok": true, "challenge_id": "..."}`.
  - `POST /api/v1/challenges/:id/cancel`: Cancel an outgoing challenge → `200 {"ok": true, "challenge_id": "..."}`.
- **Targeted Lobby SSE Events (`GET /api/v1/lobby/events`)**:
  - Challenge events are delivered privately over the existing authenticated `/api/v1/lobby/events` stream (no separate SSE connection):
    - `CHALLENGE_RECEIVED` (to target)
    - `CHALLENGE_ACCEPTED` (to challenger, carrying `room_id`)
    - `CHALLENGE_REJECTED` (to challenger, carrying `reject_reason`)
    - `CHALLENGE_CANCELLED` (to target)
    - `CHALLENGE_EXPIRED` (to both participants)
  - Each frame carries `challenge_id`, `room_id`, `reject_reason`, `expires_at_ms`, `expires_in_ms`, `seconds_remaining`, and the full `challenge` object (including `variant`).

---

## 4. Live Game Flow

### 4.1 Game State, Clocks & Events: `GET /api/v1/games/:id` & `/events`
- `GET /api/v1/games/:id` returns the authoritative room view, including per-seat live clocks (`seats[].clock_ms`) and `turn_elapsed_ms` (milliseconds elapsed in the current active turn when `phase == "IN_PROGRESS"` and `!paused`, otherwise `0`).
- **2-Principal 4-Player Mode (`mode: "4P2"`, `principals: 2`, `4P2` / `4P2_SP` / `4P2_ED` / `4P2_SPED`)**:
  - Uses the 4-corner `GAME_MODE_4` board physics (`A -> B -> C -> D` turn cadence) in a **2-seat room** (`seats_total: 2`, `seats.size() == 2`): Room Seat `1` pilots allied corners `A` & `C`, and Room Seat `2` pilots allied corners `B` & `D`.
  - Room views and SSE events distinguish principal turn ownership from active board corner: `turn_seat` (`turnSeat` in `1..2`) identifies which room principal owns the current turn, while `board_turn` (`"A" | "B" | "C" | "D"`, `board_turn_seat` in `1..4`) and the `fen` active-turn field identify which corner pod/reserve moves next.
  - Each principal has **1 shared Fischer clock** (`seats[0].clock_ms` for `A+C`, `seats[1].clock_ms` for `B+D`) that ticks during both of that principal's corners and receives `+increment_ms` on every move submitted by that principal. `4P2*` games are rated as 1v1 duels and are eligible for official 1v1 tournaments alongside `2P_3B*`, `2P_1B*`, and `OFK` (13 tournament variants across 17 official game variants).
- **Clock Accounting Invariant**: On `octi-server`, `seats[turn_seat].clock_ms` already reflects live turn consumption (`turn_elapsed_ms` has already been subtracted at snapshot generation time). Robot clients should record the local monotonic/wall timestamp when fetching a room view and subtract only the *additional* local milliseconds elapsed between snapshot fetch and search start, avoiding double-subtraction of `turn_elapsed_ms`.
- `GET /api/v1/games/:id/events`: SSE stream transmitting board updates, turns, clock increments, proposals, and chat messages (also supports polling with `?since_seq=<n>`).

### 4.2 Move Submission: `POST /api/v1/games/:id/move`

**Request Payload:**
```json
{
  "move": "33+a",
  "ai": {
    "depth": 6,
    "nodes": 45120,
    "score": 140,
    "elapsed_ms": 350
  }
}
```
- The `ai` telemetry block is optional. It is persisted in move history for analysis when telemetry publishing is enabled.

### 4.3 In-Game Chat, Proposals & Actions
- `POST /api/v1/games/:id/chat`: Send table chat (`{"scope": "all" | "team", "text": "..."}`).
- `POST /api/v1/games/:id/resign`: Resign an in-progress match.
- `POST /api/v1/games/:id/action`: Submit proposals and game actions via `{"action": "<action>"}`:
  - Draw: `offer_draw`, `accept_draw`, `decline_draw`
  - Undo: `request_undo`, `accept_undo`, `decline_undo`
  - Pause / Resume: `request_pause`, `accept_pause`, `decline_pause`, `resume`
  - Rematch: `request_rematch`, `accept_rematch`, `decline_rematch`
  - Disconnect forfeit & ply-0 abort: `claim_forfeit`, `abort` / `stand_up`

### 4.4 Opponent Head-to-Head History, Pair Archive & SDK `onMatchContext`
- `GET /api/v1/archive/head-to-head?opponent=<uuid|@handle>[&actor=<uuid|@handle>][&variant=<code>][&recent=1..50]`:
  Read-only matchup summary between `actor` (defaulting to the authenticated robot or human caller when omitted) and `opponent` across online archived games. In 2-seat variants (`2P_3B*`, `2P_1B*`, `4P2*`, `OFK`) it aggregates 1v1 duels; in 4-seat partnership variants (`4P*`) it aggregates strictly opposing-team games (`{1,3}` vs `{2,4}`), never allied teammate games. Returns `overall`, `by_variant`, `requested_variant` (`as_seat1` / `as_seat2`), `recent_games`, `recent_streak`, `elo_self`, `elo_opp`, `elo_diff`, `recent_rated_pair_games_24h`, and `pair_cap`.
- `GET /api/v1/archive/games?actor=<uuid|@handle>&opponent=<uuid|@handle>[&variant=<code>]`:
  Lists archived online games where `actor` and `opponent` faced each other on opposing sides.
- In the `octibot` C++ SDK, `OctiBotRunner` resolves the primary opposing seat upon entering `IN_PROGRESS` (selecting an opposing-team seat `(seat % 2) != (mySeat % 2)` in `4P`), queries `fetchHeadToHead` (plus cached `fetchServerPolicy`), and invokes `OctiBotAgent::onMatchContext(game, mySeat, ctx)` immediately after `onGameStarted` and strictly before ply-1 `computeMove` (falling back cleanly to `ctx.headToHeadAvailable = false` on tournament seat-pass guests or HTTP errors). Draw contempt defaults to `contempt = 0` (`dynamic_contempt = false`) and resets back to static `contempt` between games.

---

## 5. Security & Isolation Invariants

1. **Dual-Pool Elo Isolation Invariant**:
   Human-vs-human rated games update Pool 1 (Human Elo) and Pool 2 (Open Arena), whereas rated games involving one or more robots update Pool 2 (Open Arena) only and never modify human Pool 1 ratings.
2. **Forbidden Human Endpoints (`403 FORBIDDEN_ROBOT`)**:
   Robot tokens are strictly prohibited from invoking human account or robot-management endpoints:
   - `/api/v1/auth/*`
   - `/api/v1/robots` and `/api/v1/robots/*` (except `/api/v1/robots/connect`, `/api/v1/robots/disconnect`, `/api/v1/robots/me`, `/api/v1/robots/directory`, and `/api/v1/robots/profile/:id`)
   - `PATCH /api/v1/profile*`
   - `/api/v1/challenges/blocks` and `/api/v1/challenges/blocks/*`
3. **Anti-Bot Chat Loops**:
   Chat messages where `is_robot: true` or where the sender is the bot itself are ignored by autonomous command parsers to prevent cyclic chat amplification.
