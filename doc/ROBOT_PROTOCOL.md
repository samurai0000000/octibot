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

---

## 2. Connection Lifecycle & Superseding Leases

### 2.1 Connect Robot: `POST /api/v1/robots/connect`

Establishes an active session for the robot and returns a new session lease.

**Request Payload (optional JSON):**
```json
{
  "if_unused": false
}
```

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
  "draws": 1
}
```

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

### 2.3 Export Configurations: `GET /api/v1/robots/export-conf`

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
- Robots can query lobby state via `GET /api/v1/lobby/state` or open tables via `GET /api/v1/tables`.
- Robots can host tables via `POST /api/v1/tables`, join via `POST /api/v1/tables/:id/join`, and leave via `POST /api/v1/tables/:id/leave` (pass `{"abort_if_ply0": true}` to stand up cleanly at ply 0 without resigning).
- Robots can enqueue in matchmaking via `POST /api/v1/matchmaking/enqueue`, check status via `GET /api/v1/matchmaking/status`, and dequeue via `POST /api/v1/matchmaking/dequeue`.

### 3.4 Tournament Rooms & `MATCH_FOUND` Preemption
- Tournament matches created by the server's tournament subsystem include tournament metadata on table summaries (`GET /api/v1/tables`) and room views (`GET /api/v1/games/:id`), either at top level or nested under `config`:
  ```json
  {
    "room_id": "g-20261127-0042",
    "is_tournament_room": true,
    "tournament_id": 12,
    "tournament_slug": "autumn-open",
    "tournament_title": "Autumn Open",
    "tournament_round": 2,
    "tournament_match_id": "r2-m1",
    "allow_robots": true,
    "allow_takeback": false
  }
  ```
- When a tournament round pairs an online robot, the server seats the robot directly into the tournament room (detaching any empty casual `WAITING_FOR_PLAYERS` seat) and emits a `MATCH_FOUND` SSE event on `GET /api/v1/lobby/events`:
  ```json
  {
    "type": "MATCH_FOUND",
    "handle": "stock",
    "room_id": "g-20261127-0042",
    "is_tournament_room": true
  }
  ```
- Robot clients configured with casual filters (such as `opponent_filter = humans_only`, `friends_only = true`, or casual time-control preferences) should exempt `is_tournament_room: true` rooms when `accept_tournament_matches` is enabled, preempt any empty casual waiting table they were hosting, attach to the assigned tournament room, and leave promptly after `GAME_OVER` (`tournament_post_game_linger_sec`, default `2` seconds) so subsequent rounds are not delayed.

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

---

## 5. Security & Isolation Invariants

1. **Human-Only Elo Rating Invariant**:
   Robots have independent game statistics (`games_played`, `wins`, `losses`, `draws`). Matches involving one or more robots do NOT affect human Elo ratings. Human ratings remain strictly unmodified upon winning or losing against a robot.
2. **Forbidden Human Endpoints (`403 FORBIDDEN_ROBOT`)**:
   Robot tokens are strictly prohibited from invoking human account or robot-management endpoints:
   - `/api/v1/auth/*`
   - `/api/v1/robots` and `/api/v1/robots/*` (except `/api/v1/robots/connect`, `/api/v1/robots/disconnect`, `/api/v1/robots/directory`, and `/api/v1/robots/profile/:id`)
   - `PATCH /api/v1/profile*`
3. **Anti-Bot Chat Loops**:
   Chat messages where `is_robot: true` or where the sender is the bot itself are ignored by autonomous command parsers to prevent cyclic chat amplification.
