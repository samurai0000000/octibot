# OCTIBOT Chat Commands & Version Query Protocol

Copyright (C) 2026, Charles Chiou

Every bot built on `octibot_sdk` (`OctiBotRunner`) includes a deterministic, read-only chat command baseline for inspecting bot version metadata, liveness, uptime, match policy, and timed-clock pacing directly from **Lobby Chat** and **Game Chat**.

---

## 1. Addressing, Normalization & Access Rules

- **Lobby Chat**: Commands **must** explicitly address the bot with `@<bot_handle>` (case-insensitive), for example:
  - `@stock version`
  - `@stock: ping`
  - `@stock, what version are you?`
  - Unaddressed lobby messages are ignored so bots never interrupt casual lobby conversation.
- **Game Chat**: Commands accept **either** an explicit mention (`@<bot_handle> <cmd>`) **or** a bare short command (`version`, `ping`, `uptime`, `policy`, `clock`, `help`).
  - Messages explicitly addressed to a *different* handle (`@other_bot version`) are ignored.
- **Normalization**: Matching is case-insensitive, collapses extra whitespace, ignores optional leading `!` or `/` prefixes (`!ping`, `/clock`), and trims trailing punctuation (`?`, `!`, `.`, `,`, `;`, `:`).
- **Human-Public & Loop-Safe**: All built-in read-only commands are open to any human player or observer. Messages sent by robot accounts (`is_robot = true`) or by the bot itself are always ignored to prevent bot-to-bot reply loops.
- **Muted Rooms (`setRoomChatMuted`)**:
  - Bare unaddressed game-chat commands stay suppressed when the room is muted.
  - Explicit `@<bot_handle> <cmd>` mentions still reply so operators and humans can inspect a quiet bot on demand.
- **Tournament Rooms**:
  - When `tournament_suppress_casual_chat = true` (default), read-only chat replies are suppressed inside active tournament game rooms (`isTournamentRoom = true`).
  - Lobby `@<bot_handle>` queries continue to work normally.

---

## 2. Built-In Read-Only Commands

| Command | Accepted Syntaxes | Reply Format / Content |
| :--- | :--- | :--- |
| **`version`** | `version`, `--version`, `-v`, `ver`, `!version`, `/version`, and natural phrasing containing `"what version"`, `"which version"`, `"your version"`, `"bot version"`, or `"build version"` (e.g. `@stock what version are you?`) | `<program> <major>.<minor>.<patch> (compiled <YYYY-MM-DD HH:MM:SS> by <user> on <hostname>)` |
| **`ping`** | `ping`, `!ping`, `/ping` | `pong (uptime <Xh Ym Zs>, <lobby\|room #<id> <phase>>)` |
| **`uptime`** | `uptime`, `!uptime`, `/uptime` | `uptime <Xh Ym Zs> \| <lobby\|room #<id> <phase>> \| record=<W>W/<L>L/<D>D` |
| **`policy`** | `policy`, `!policy`, `/policy` | Concise summary of `table_behavior`, `accept_modes`, `accept_bases`, `accept_time_control`, `opponent_filter` / `friends_only`, and default hosted variant/clock |
| **`clock`** | `clock`, `!clock`, `/clock` | Concise summary of `timed_auto_pace`, `timed_variant_aware`, `timed_soft_stop`, `timed_max_effort_mode` (`max_effort=auto\|always\|never`), `min..max` + untimed budget, the max-effort cap (`tourney_max=<ms>ms` when `tournament_timed_time_budget_max_ms > 0`, `tourney_max=uncapped` when `-1`, omitted when `0`), `clock_safety_margin_ms`, opening taper, mid/end horizons, and `timed_no_inc_horizon_scale_pct` |
| **`help`** | `help`, `commands`, `!help`, `/help` | Concise list of supported read-only commands and addressing syntax |

### Example Version Queries & Output

```text
Human (lobby): @stock version
stock:         octibot 1.9.0 (compiled 2026-12-03 09:30:00 by builder_user on build-host)

Human (lobby): @stock what version are you?
stock:         octibot 1.9.0 (compiled 2026-12-03 09:30:00 by builder_user on build-host)

Human (game):  --version
stock:         octibot 1.9.0 (compiled 2026-12-03 09:30:00 by builder_user on build-host)

Human (game):  clock?
stock:         clock: auto_pace=on | variant_aware=on | soft_stop=on | max_effort=auto | budget=250..60000ms (untimed=1500ms) | safety=1500ms | open_taper=<12p@50% | horizon=24/16 (end>=64p) | no_inc_scale=135%
```

If build metadata tokens (`OCTI_WHOAMI` or `OCTI_HOSTNAME`) are empty in a minimal build environment, `OctiCore::buildVersionInfo()` omits the empty token cleanly instead of printing dangling `by` or `on` clauses.

---

## 3. Customizing Compiled-In Version Strings & Extending Chat

### 3.1 How Compiled-In Version Metadata Is Populated

1. Root `README.md` declares `**Version: <major>.<minor>.<patch>**`.
2. `CMakeLists.txt` and `core/CMakeLists.txt` parse that version and capture compile timestamp (`DATE_OUTPUT`), build user (`WHOAMI_OUTPUT`), and hostname (`HOSTNAME_OUTPUT`) into generated `Version.hxx` (`OCTI_VERSION_STRING`, `OCTI_DATE`, `OCTI_WHOAMI`, `OCTI_HOSTNAME`).
3. `OctiCore::buildVersionInfo(const char *programName)` formats the canonical single-line version string.

### 3.2 Customizing the Program Name or Full Version String

- **Downstream / Forked Runner Binary**: Call `runner.setProgramName("my_octibot")` (defaults to `"octibot"`) so `runner.compiledVersionString()` emits `my_octibot <major>.<minor>.<patch> (compiled ...)`.
- **Per-Agent Override (`OctiBotAgent::versionString()`)**: Override `versionString()` on any `OctiBotAgent` subclass to include model hashes, search engine identifiers, or custom release metadata:

```cpp
#include "OctiBotAgent.hxx"
#include "OctiCore.hxx"

class MyEngineAgent : public octi::OctiBotAgent {
public:
    std::string versionString() const override {
        return octi::OctiCore::buildVersionInfo("my_engine") + " [nnue-v2]";
    }
    // ...
};
```

When `OctiBotAgent::versionString()` returns a non-empty string, `OctiBotRunner::compiledVersionString()` returns it directly; otherwise it falls back to `OctiCore::buildVersionInfo(programName().c_str())`.

### 3.3 Chat Dispatch Order & Subclassing Hooks

`OctiBotRunner` evaluates incoming lobby and game chat in strict precedence order:

1. **Runner Subclass Hook**: `onLobbyChatReceived(...)` / `onGameChatReceived(...)`. Returning `true` consumes the message and prevents fallback handlers from double-replying. Subclasses can call `tryHandleReadOnlyChatCommand(..., /*includeHelp=*/false)` directly to reuse the baseline deterministic commands while providing a custom `help` output.
2. **Agent Hook**: `OctiBotAgent::onLobbyChat(...)` / `OctiBotAgent::onGameChat(...)`. If the agent writes a non-empty `outReply`, `OctiBotRunner` posts it (honoring room mute state in game chat) and skips the baseline fallback.
3. **Built-In Read-Only Fallback**: `OctiBotRunner::tryHandleReadOnlyChatCommand(...)` handles `version`, `ping`, `uptime`, `policy`, `clock`, and `help`.

---

## 4. Upstream SDK vs. Downstream Extensions

- **Upstream `octibot` SDK** provides the deterministic read-only baseline documented above (`version`, `ping`, `uptime`, `policy`, `clock`, `help`) out of the box with zero external dependencies.
- **Downstream bot deployments** (such as multi-engine fleet forks) may layer additional interactive commands (`info`, `eval`, `play`, match requests, or owner controls) inside `onLobbyChatReceived` / `onGameChatReceived` while delegating `version`, `ping`, `uptime`, `policy`, and `clock` to `OctiBotRunner::tryHandleReadOnlyChatCommand(..., /*includeHelp=*/false)` to guarantee consistent single replies with zero double-reply.

### 4.1 Parsing Owner & Match Spec Text (OctiBotMatchSpec)

Upstream `octibot_sdk` also provides pure, deterministic match-specification primitives in `OctiBotMatchSpec.hxx` so downstream extensions can parse owner or match-directive text without duplicating tokenizer or clock-validation logic:

- **`parseMatchSpecText(const std::string &text)`**: Pure, exception-free, allocation-bounded (`<= 4096` bytes) scan of whitespace- and comma-separated tokens (skipping `@handle`, `#room`, and bare `g-...` room IDs). Recognizes canonical OCTI variant codes (`2P_3B`, `2P_1B`, `4P`, `OFK`, and `_SP` / `_ED` / `_SPED` suffixes) and explicit clock specs (`<M>m+<S>s`, `<M>m+<S>`, `<M>+<S>` within `1 <= M <= 1440` minutes and `0 <= S <= 3600` seconds, optional `timed` keyword before a valid timed token, or `untimed`). Fails closed (`ok == false` with a bounded `<= 160`-byte `error` reason) on malformed `+` tokens, bare duration units (`10m`, `30s`, `10min`, `1h`), conflicting variant/clock tokens, or ambiguous clock prose (`minutes`, `seconds`, `increment`, or `timed` without a valid clock token).
- **`applyMatchSpecToOverride(const MatchSpecParseResult &spec, BotMatchOverride &ov)`**: Applies only the variant and/or clock fields present in `spec` onto a one-shot `BotMatchOverride` without clearing pre-populated fields (clearing millisecond fields cleanly when `untimed` is specified).
- **`formatClockLabel(bool timed, std::int64_t initialMs, std::int64_t incrementMs)`**: Formats canonical clock labels (`"10m+0s"`, `"5m+3s"`, `"90s+2s"`, `"500ms+0ms"`, or `"untimed"`), which `OctiBotRunner::applyMatchOverride` also appends (`clock=<label>`) across all hosted and joined override summaries.

Upstream `octibot_sdk` intentionally provides only these pure parsing, override-application, and formatting primitives; interactive chat command authorization and multi-bot dispatch remain strictly downstream inside `onLobbyChatReceived` / `onGameChatReceived`.
