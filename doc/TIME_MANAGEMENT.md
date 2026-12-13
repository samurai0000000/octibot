# OCTIBOT Time Management & Clock Pacing Guide

Copyright (C) 2026, Charles Chiou

This guide explains how the `octibot` SDK paces search budgets across untimed games, timed sudden-death games (`15m+0s`, `5m+0s`), Fischer-increment games (`3m+20s`, `5m+3s`), and all **17 OCTI game variants** (`2P_3B*`, `2P_1B*`, `4P*`, `4P2*`, and `OFK`).

---

## 1. Untimed vs. Timed Games

`octibot` strictly separates **untimed** and **timed** time-budget control:

- **Untimed Games (`time_control.enabled = false`)**:
  - `computeClockManagedMoveBudget()` returns the profile's `time_budget_ms` unchanged (`usedDynamicClock == false`).
  - `timed_soft_stop` is **never** activated (`BotTuningProfile::timedSoftStop = false`), preserving 100% deterministic behavior for benchmarks, unit tests, and fixed-budget untimed play.
- **Timed Games (`time_control.enabled = true`)**:
  - `OctiBotRunner` calculates `effectiveRemainingClockMs` via `computeEffectiveRemainingClockMs()`, compensating for local snapshot fetch latency without double-counting server-side `turnElapsedMs`.
  - `computeClockManagedMoveBudget()` computes a per-move soft target (`allocatedBudgetMs`) and a hard sudden-death ceiling (`hardClockCeilingMs`) using the **17 global `timed_*` / `timed_max_effort_mode` / `tournament_timed_time_budget_max_ms` / `clock_safety_margin_ms` keys** from `octibot.conf`, applying a **post-cap quadratic opening ramp** across `0 <= currentPly < openingMaxPly` so both sudden-death and Fischer-increment games conserve clock cleanly during routine setup moves.
  - When `timed_soft_stop = true` (default) and the game is not a max-effort timed game (see Section 2.1), `StockAlphaBetaAgent` attaches a turn-scoped `OctiBotTurnClockAdvisor` via `OctiBotEngine::chooseMove(..., SearchIterationCallback)`, enabling opening fast-exit (`opening_stable`), empirical-branching-factor (EBF) next-iteration stopping (`ebf_next_iter_unlikely`), and stable-PV easy-move exits (`stable_pv`)—banking unused clock for sharper middlegame and endgame positions while custom agents can also extend live Lazy SMP deadlines in-place (`EXTEND_BUDGET` via `sharedDeadlineMs`).

---

## 2. Complete `octibot.conf` Timed-Clock Reference (17 Keys)

Define these keys at **global scope** in `octibot.conf` so all slim `[profile]` sections inherit consistent pacing, and override per profile only when a specific bot intentionally needs a different cap (such as `timed_auto_pace = false` on a fast/test profile).

| Key | Default | Range / Type | Description |
| :--- | :---: | :---: | :--- |
| `timed_auto_pace` | `true` | `bool` | When `true`, timed moves scale dynamically up to `effectiveTimedTimeBudgetMaxMs(policy, game)`. When `false`, the soft upper cap stays at the profile's `time_budget_ms` (hard safety ceiling still protects against flagging). |
| `timed_variant_aware` | `true` | `bool` | When `true`, proportionally scales opening ply cutoffs, opening taper %, and midgame/endgame horizons across all 17 OCTI variants from the global `2P_3B` baseline. When `false`, applies literal global keys to every variant. |
| `timed_soft_stop` | `true` | `bool` | Enables iterative-deepening soft-stop (skipping doomed `d + 1` passes) and stable-PV easy-move early exits during timed games (inactive in untimed games and in max-effort timed games; resolved per game by `effectiveTimedSoftStop(policy, game)`). |
| `timed_max_effort_mode` | `auto` | `auto` \| `always` \| `never` | Selects max-effort timed games (Section 2.1): `auto` = official tournament rooms (`game.isTournamentRoom`) **or** bot-to-bot games (`isBotToBotGame(game)`), `always` = every timed game, `never` = no game. Max-effort games use `tournament_timed_time_budget_max_ms` and skip `timed_soft_stop`. Parsing trims whitespace and ignores case; invalid values in `octibot.conf` fall back to `auto`, and invalid runtime updates are rejected. |
| `timed_time_budget_min_ms` | `250` | `int` (`>= 10` ms) | Minimum soft move budget (unless the hard safety ceiling forces a smaller emergency budget). |
| `timed_time_budget_max_ms` | `60000` | `int` (`>= min` ms) | Maximum soft move budget in casual/friendly timed games when `timed_auto_pace = true` (and in max-effort timed games when `tournament_timed_time_budget_max_ms = 0`). |
| `tournament_timed_time_budget_max_ms` | `0` | `int` (`-1`, `0`, or `>= min` ms) | Maximum soft move budget used automatically in max-effort timed games (`isMaxEffortTimedGame(policy, game)`) when `timed_auto_pace = true`. `> 0` = explicit ms cap; `0` (default) = inherit `timed_time_budget_max_ms`; `-1` = uncapped (resolves to `kMaxSafeTimedBudgetMs = 36000000`, so only the pacing formula, `hardClockCeilingMs`, and `clock_safety_margin_ms` bound the move); any value `< -1` is normalized to `0`. |
| `clock_safety_margin_ms` | `1500` | `int` (`>= 50` ms) | Hard reserve subtracted from remaining clock (`usableMs = remMs - safetyMs`) to absorb network RTT and engine stop latency without flagging. |
| `timed_opening_taper_max_ply` | `20` | `int` (`>= 0` plies) | `2P_3B` baseline opening cutoff (`20` plies = 10 full moves per side). Set `0` to disable the opening ramp. |
| `timed_opening_taper_pct` | `25` | `int` (`1..200` %) | Starting percentage of the clamped soft move target at `ply = 0`, ramping quadratically (`startPct -> 100%`) while `currentPly < openingMaxPly`. |
| `timed_midgame_horizon_moves` | `24` | `int` (`1..200` moves) | `2P_3B` baseline expected remaining moves during midgame (`openingMaxPly <= ply < endMinPly`). |
| `timed_endgame_horizon_moves` | `16` | `int` (`1..200` moves) | `2P_3B` baseline expected remaining moves during endgame (`ply >= endMinPly`). |
| `timed_endgame_min_ply` | `64` | `int` (`>= 0` plies) | `2P_3B` baseline ply threshold for transitioning from midgame horizon to endgame horizon (`64` plies = move 33 in `2P_3B`). |
| `timed_increment_weight_pct` | `75` | `int` (`0..100` %) | Percentage of Fischer increment (`increment_ms`) added directly to each move's target budget. |
| `timed_max_bank_fraction_pct` | `40` | `int` (`1..100` %) | Hard cap preventing any single move from consuming more than this fraction of `usableMs`. |
| `timed_emergency_floor_ms` | `200` | `int` (`>= 50` ms) | Floor used when remaining clock drops at or below `effectiveSafetyMs` (`clamp(remMs / 3, 50, emergencyFloorMs)`). |
| `timed_no_inc_horizon_scale_pct` | `135` | `int` (`100..300` %) | Horizon multiplier applied strictly to **zero-increment** (`increment_ms == 0`) games (`135%` turns `24/16` into `32/21` on `2P_3B`), leaving increment formats (`increment_ms > 0`) untouched. |

### 2.1 Max-Effort Timed Games (`timed_max_effort_mode`)

A **max-effort timed game** gets the full `tournament_timed_time_budget_max_ms` move cap and never uses `timed_soft_stop`, so a bot facing another bot (or a tournament opponent) spends its clock instead of finishing with most of it unused. The SDK resolves this per game in `OctiBotClock.hxx`:

```text
isBotToBotGame(game)
    occupied seat = non-blank handle other than "(empty)", or non-blank playerUuid / robotUuid, or isRobot
    robot seat    = isRobot || non-blank robotUuid   (eliminated seats still count)
    -> true iff >= 2 occupied seats and every occupied seat is a robot seat

isMaxEffortTimedGame(policy, game)
    !game.timeControlEnabled -> false   (untimed games never change)
    always                   -> true
    never                    -> false
    auto                     -> game.isTournamentRoom || isBotToBotGame(game)

effectiveTimedTimeBudgetMaxMs(policy, game)
    max-effort && tournament_timed_time_budget_max_ms == -1 -> kMaxSafeTimedBudgetMs (36000000)
    max-effort && tournament_timed_time_budget_max_ms >  0  -> tournament_timed_time_budget_max_ms
    otherwise                                               -> timed_time_budget_max_ms

effectiveTimedSoftStop(policy, game)
    game.timeControlEnabled && timed_soft_stop && !isMaxEffortTimedGame(policy, game)
```

- **Fail-safe seats**: empty `seats`, a lone seated bot next to an empty seat, or any human seat (`!isRobot` and blank `robotUuid`) keeps the game casual, so human opponents always get the casual cap and `timed_soft_stop`.
- **Room governance is unchanged**: `accept_tournament_matches`, the casual `opponent_filter` / `friends_only` / `ban_list` / clock-filter exemptions, `tournament_post_game_linger_sec`, and `tournament_suppress_casual_chat` stay keyed on `game.isTournamentRoom` alone. A `humans_only` bot still rejects casual robot tables in every mode.
- **`-1` uncapped sentinel**: `-1` is stored and reported as `-1`, but `effectiveTimedTimeBudgetMaxMs()` resolves it to `kMaxSafeTimedBudgetMs` so the `[10, 36000000]` clamp in `computeClockManagedMoveBudget()` can never shrink it. The move is then bounded only by `bankTargetMs + incTargetMs`, the opening ramp, `timed_max_bank_fraction_pct`, `hardClockCeilingMs`, and `clock_safety_margin_ms`.
- **Bool overload**: `effectiveTimedTimeBudgetMaxMs(policy, bool isMaxEffort)` remains available, so existing callers passing `game.isTournamentRoom` still compile and behave as before for tournament rooms.
- **Custom agents**: `effectiveTimedSoftStop()` only removes early **stop** decisions. Agents that grant in-place extensions should keep `allowInPlaceExtension = true` and set `allowSoftStop = effectiveTimedSoftStop(policy, game)` on `TurnClockAdvisorConfig`.

Worked example (`2P_3B`, `25m+0s`, default globals, `timed_time_budget_max_ms = 20000`, `tournament_timed_time_budget_max_ms = -1`, `timed_max_effort_mode = auto`): the zero-increment horizon is `24 * 135% = 32` moves and `usableMs = 1,500,000 - 1,500 = 1,498,500`.

| Game | Ply | Remaining Clock | Allocated Budget |
| :--- | :---: | :---: | :---: |
| Bot vs. bot (max-effort) | `0` | `1500.0 s` | **`11.71 s`** (`11,707 ms`, `25%` ramp of `46,828 ms`) |
| Bot vs. bot (max-effort) | `10` | `1500.0 s` | **`20.14 s`** (`20,136 ms`, `43%` ramp) |
| Bot vs. bot (max-effort) | `20` | `1500.0 s` | **`46.83 s`** (`46,828 ms` = `1,498,500 / 32`; hard ceiling `599,400 ms`) |
| Bot vs. bot (max-effort) | `20` | `2.0 s` | **`0.20 s`** (`200 ms`, bounded by `hardClockCeilingMs`) |
| Human vs. bot (casual) | `20` | `1500.0 s` | **`20.00 s`** (`20,000 ms` casual cap) |

---

## 3. Budget Formula & Zero-Increment Horizon Scaling

For any timed move:

1. **Usable Clock**:
   ```text
   effectiveSafetyMs = clock_safety_margin_ms + extraEngineStopOverheadMs
   usableMs          = remainingClockMs - effectiveSafetyMs
   ```
   If `remainingClockMs <= effectiveSafetyMs`, emergency time-trouble mode activates and returns `clamp(remainingClockMs / 3, 50, timed_emergency_floor_ms)`.
2. **Variant-Scaled Phase Parameters** (when `timed_variant_aware = true`, via `resolveVariantTimedClockParams()`, see Section 4):
   Select `openingMaxPly`, `openingPct`, `midHorizon`, `endMinPly`, and `endHorizon` proportionally from the global `2P_3B` keys.
3. **Horizon & Zero-Increment Conservation**:
   ```text
   baseHorizon   = (currentPly >= endMinPly) ? endHorizon : midHorizon
   noIncScalePct = (incrementMs == 0) ? clamp(timed_no_inc_horizon_scale_pct, 100, 300) : 100
   horizon       = clamp((baseHorizon * noIncScalePct) / 100, 1, 600)
   ```
4. **Post-Cap Quadratic Opening Ramp & Safety Clamps**:
   ```text
   rawMaxMs        = effectiveTimedTimeBudgetMaxMs(policy, game)   // max-effort: -1 -> 36000000, > 0 -> cap
   effMaxMs        = max(timed_time_budget_min_ms, timed_auto_pace ? rawMaxMs : configuredUntimedBudgetMs)
   bankTargetMs    = usableMs / horizon
   incTargetMs     = (incrementMs * timed_increment_weight_pct) / 100
   untaperedSoftMs = clamp(bankTargetMs + incTargetMs, timed_time_budget_min_ms, effMaxMs)
   effOpenPct      = (openingMaxPly > 0 && currentPly >= 0 && currentPly < openingMaxPly)
                       ? openingPct + ((100 - openingPct) * currentPly^2) / (openingMaxPly^2)
                       : 100
   softTargetMs    = clamp((untaperedSoftMs * effOpenPct) / 100, timed_time_budget_min_ms, effMaxMs)
   hardCeilingMs   = min(usableMs, max(timed_emergency_floor_ms, usableMs * timed_max_bank_fraction_pct / 100))
   allocatedMs     = min(softTargetMs, hardCeilingMs)
   ```
   Because `effOpenPct` scales `untaperedSoftMs` *after* clamping to `effMaxMs`, both large-bank classical games (`25m+0s` with `timed_time_budget_max_ms = 35000`) and high-increment rapid games (`3m+20s`) ramp smoothly through the opening and actively bank Fischer increment on early moves.

---

## 4. Proportional 17-Variant Pacing Matrix (`resolveVariantTimedClockParams`)

When `timed_variant_aware = true` (default), the global keys act as the **`2P_3B`** baseline and every other variant scales proportionally in **raw `currentPly`** via `resolveVariantTimedClockParams()` (with round-to-nearest integer math, a `>= 1` floor for any positive configured baseline, `0` preserved when `timed_opening_taper_max_ply = 0`, and `endMinPly >= openingMaxPly` guaranteed when `baseEnd > baseOpen`):

- **Base Variant Ratios** (relative to global `2P_3B` baseline `20 / 25% / 24 / 64 / 16`):
  - **`2P_3B*`**: `1:1` (baseline)
  - **`2P_1B*`**: `openingMaxPly * 8/12`, `openingPct * 55/50`, `midHorizon * 20/24`, `endMinPly * 40/64`, `endHorizon * 14/16`
  - **`4P*`**: `openingMaxPly * 16/12`, `openingPct * 60/50`, `midHorizon * 22/24`, `endMinPly * 96/64`, `endHorizon * 16/16` (scaled directly in raw plies, where 4 plies = 1 full round)
  - **`4P2*`**: `openingMaxPly * 16/12`, `openingPct * 60/50`, `midHorizon * 44/24`, `endMinPly * 96/64`, `endHorizon * 32/16` (`4P` ply cutoffs with `2x` move horizons because 1 shared principal clock funds 2 moves per 4-ply round)
  - **`OFK`**: `openingMaxPly * 4/12`, `openingPct * 75/50`, `midHorizon * 14/24`, `endMinPly * 20/64`, `endHorizon * 10/16`
- **SuperProng (`SP`) / Edgeless (`ED`) Tactical Modifier** (non-`OFK` variants with `superProngs || edgeless`):
  - Shortens opening ramp (`openingMaxPly = max(1, round(openingMaxPly * 3/4))` when `openingMaxPly > 0`) and lifts starting `openingPct` by `+15` (capped at `max(90, basePct)`) because long-range jumps and wrap-around threats appear earlier.

With default globals (`20`, `25%`, `24`, `64`, `16`, `no_inc_scale = 135%`), the effective table across all 17 variants is:

| Variant | Opening Cutoff (ply) | Opening Start (%) | Mid Horizon (inc / 0-inc) | Endgame Onset (ply) | End Horizon (inc / 0-inc) |
| :--- | :---: | :---: | :---: | :---: | :---: |
| `2P_3B` | `< 20` | `25%` | `24` / `32` | `>= 64` | `16` / `21` |
| `2P_3B_SP`, `2P_3B_ED`, `2P_3B_SPED` | `< 15` | `40%` | `24` / `32` | `>= 64` | `16` / `21` |
| `2P_1B` | `< 13` | `28%` | `20` / `27` | `>= 40` | `14` / `18` |
| `2P_1B_SP`, `2P_1B_ED`, `2P_1B_SPED` | `< 10` | `43%` | `20` / `27` | `>= 40` | `14` / `18` |
| `4P` | `< 27` | `30%` | `22` / `29` | `>= 96` | `16` / `21` |
| `4P_SP`, `4P_ED`, `4P_SPED` | `< 20` | `45%` | `22` / `29` | `>= 96` | `16` / `21` |
| `4P2` | `< 27` | `30%` | `44` / `59` | `>= 96` | `32` / `43` |
| `4P2_SP`, `4P2_ED`, `4P2_SPED` | `< 20` | `45%` | `44` / `59` | `>= 96` | `32` / `43` |
| `OFK` | `< 7` | `38%` | `14` / `18` | `>= 20` | `10` / `13` |

Unrecognized or empty `game.mode` strings fall back safely to `2P_3B`.

---

## 5. Worked Move-Time Examples (`2P_3B`, Default Globals)

Assuming `clock_safety_margin_ms = 1500`, `timed_time_budget_max_ms = 60000`, `timed_increment_weight_pct = 75`, `timed_no_inc_horizon_scale_pct = 135`:

### A. Classical Sudden-Death `15m+0s` (`900,000 ms`, `inc = 0`)
| Phase | Sample Ply | Remaining Clock | Usable Clock | Horizon | Quadratic Factor | Allocated Budget |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| Early Opening | `ply = 2` | `900.0 s` | `898.5 s` | `32` | `25%` | **`7.02 s`** (`7,019 ms`) |
| Late Opening | `ply = 10` | `900.0 s` | `898.5 s` | `32` | `43%` | **`12.07 s`** (`12,073 ms`) |
| Midgame | `ply = 20` | `780.0 s` | `778.5 s` | `32` | `100%` | **`24.33 s`** (`24,328 ms`) |
| Endgame | `ply = 68` | `326.0 s` | `324.5 s` | `21` | `100%` | **`15.45 s`** (`15,452 ms`) |
| Low Clock | `ply = 96` | `30.0 s` | `28.5 s` | `21` | `100%` | **`1.36 s`** (`1,357 ms`) |

*(On `25m+0s` with `timed_time_budget_max_ms = 35000`, `untaperedSoftMs = 35.0 s`, so moves 4–10 (`ply = 6..18`) allocate **`10.85 s, 12.95 s, 15.05 s, 18.20 s, 21.35 s, 25.55 s, 29.75 s`**, reaching `35.00 s` smoothly on move 11 (`ply = 20`).)*

### B. Rapid Increment `3m+20s` (`180,000 ms`, `inc = 20,000 ms`)
Because `increment_ms > 0`, `noIncScalePct = 100%` (`horizon = 24 / 16`), and the post-cap quadratic ramp tapers `bankTargetMs + incTargetMs` together so early moves actively bank increment:

| Phase | Sample Ply | Remaining Clock | Usable Clock | Untapered Soft | Quadratic Factor | Allocated Budget |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| Opening | `ply = 0` | `180.0 s` | `178.5 s` | `22.44 s` | `25%` | **`5.61 s`** (`5,609 ms`) |
| Late Opening | `ply = 10` | `210.0 s` | `208.5 s` | `23.69 s` | `43%` | **`10.19 s`** (`10,185 ms`) |
| Midgame | `ply = 20` | `160.0 s` | `158.5 s` | `21.60 s` | `100%` | **`21.60 s`** (`21,604 ms`) |
| Endgame | `ply = 68` | `90.0 s` | `88.5 s` | `20.53 s` | `100%` | **`20.53 s`** (`20,531 ms`) |

### C. Blitz Increment `5m+3s` (`300,000 ms`, `inc = 3,000 ms`)
| Phase | Sample Ply | Remaining Clock | Usable Clock | Untapered Soft | Quadratic Factor | Allocated Budget |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| Opening | `ply = 2` | `300.0 s` | `298.5 s` | `14.69 s` | `25%` | **`3.67 s`** (`3,671 ms`) |
| Midgame | `ply = 20` | `240.0 s` | `238.5 s` | `12.19 s` | `100%` | **`12.19 s`** (`12,187 ms`) |
| Endgame | `ply = 68` | `90.0 s` | `88.5 s` | `7.78 s` | `100%` | **`7.78 s`** (`7,781 ms`) |

---

## 6. Per-Depth `SearchIterationCallback`, `OctiBotTurnClockAdvisor` & Atomic Lazy SMP Extension

`OctiBotEngine::chooseMove(board, &stats, iterCb)` invokes an optional `SearchIterationCallback` strictly once per completed root depth `d` (`!timedOut`), returning a `SearchClockAction` (`CONTINUE`, `STOP_NOW`, or `EXTEND_BUDGET`). `OctiBotRunner::onMyTurn()` installs a RAII-guarded turn progress sink via `OctiBotAgent::setTurnSearchProgressCallback(...)`, and `StockAlphaBetaAgent` composes a turn-scoped `OctiBotTurnClockAdvisor` when `effectiveTimedSoftStop(policy, game)` is `true` (`timed_soft_stop = true` in a timed game that is not max-effort):

- **Losing-Mate, Eval-Drop & Opening Score-Jump Guards**: Soft-stop is strictly disabled if `!game.timeControlEnabled`, if `isLosingMate` is true (`bestScore <= -WIN_SCORE + 2000`), if the evaluation dropped by more than `dropGuardCp` (default `150` cp) from depth `d - 1`, or after an in-place extension (`extensionsUsed > 0`).
- **Opening Fast Exit (`"opening_stable"`)**: While `currentPly < openingMaxPly`, if `depth >= 6`, the best move has held for `>= 3` consecutive depths, `|scoreDelta| <= openingStableMaxDeltaCp` (default `400` cp, blocking premature exits on tactical opening score jumps), and `elapsedMs >= max(400 ms, 30% of activeBudgetMs)`, search stops early and banks the remaining opening budget.
- **Observed-EBF Next-Iteration Guard (`"ebf_next_iter_unlikely"`)**: Tracks `observedEbf = clamp(iterElapsedMs / prevIterElapsedMs, 2.0, 6.0)` (default `3.0` until two iterations `>= 50 ms`). At `depth >= 4` with unchanged PV and `iterElapsedMs >= 50 ms`, stops when `remainingBudgetMs < 0.65 * iterElapsedMs * observedEbf` (or `elapsedMs >= 60%` of budget with `>= 2` stable depths).
- **Stable-PV Easy-Move Exit (`"stable_pv"`)**: At `depth >= 7` with `>= 4` consecutive stable depths and `elapsedMs >= max(500 ms, 45% of activeBudgetMs)`, search exits early and banks clock.
- **Thread-Safe In-Place Lazy SMP Extension (`EXTEND_BUDGET`)**: Custom agents enabling `allowInPlaceExtension = true` on `TurnClockAdvisorConfig` can extend `activeBudgetMs` in-place (clamped by `hardClockCeilingMs`, `remainingClockMs - clockSafetyMarginMs`, and `tryGrantExtension`) when PV instability or a large evaluation swing occurs near deadline (`depth >= 5`). `OctiBotEngine` publishes the updated deadline through `std::atomic<long> sharedDeadlineMs` (`memory_order_relaxed`), which all Lazy SMP helper threads reload only when their cached local `deadlineMs` expires—preserving zero hot-path atomic overhead and 100% multi-thread helper survival.

---

## 7. Ready-to-Use `octibot.conf` Presets

### Balanced Default (Recommended for Mixed Club & Tournament Play)
```ini
timed_auto_pace = true
timed_variant_aware = true
timed_soft_stop = true
timed_time_budget_min_ms = 250
timed_time_budget_max_ms = 60000
clock_safety_margin_ms = 1500
timed_opening_taper_max_ply = 20
timed_opening_taper_pct = 25
timed_midgame_horizon_moves = 24
timed_endgame_horizon_moves = 16
timed_endgame_min_ply = 64
timed_increment_weight_pct = 75
timed_max_bank_fraction_pct = 40
timed_emergency_floor_ms = 200
timed_no_inc_horizon_scale_pct = 135
```

### Aggressive / Tactical Sudden-Death (Front-Loaded Midgame)
```ini
timed_auto_pace = true
timed_variant_aware = true
timed_soft_stop = true
timed_time_budget_max_ms = 45000
timed_opening_taper_max_ply = 14
timed_opening_taper_pct = 40
timed_midgame_horizon_moves = 20
timed_endgame_horizon_moves = 14
timed_endgame_min_ply = 56
timed_no_inc_horizon_scale_pct = 120
```

### Conservative Classical (Deep Endgame Reserve for Long Sudden-Death Games)
```ini
timed_auto_pace = true
timed_variant_aware = true
timed_soft_stop = true
timed_time_budget_max_ms = 35000
clock_safety_margin_ms = 2000
timed_opening_taper_max_ply = 22
timed_opening_taper_pct = 25
timed_midgame_horizon_moves = 26
timed_endgame_horizon_moves = 18
timed_endgame_min_ply = 72
timed_no_inc_horizon_scale_pct = 150
```

### Fast / Fixed-Budget Profile Exception
To keep a fast or casual profile capped at its untimed `time_budget_ms` while still honoring sudden-death safety margins:
```ini
[bot_fast]
robot_name = bot_fast
algorithm = alpha_beta
time_budget_ms = 500
max_search_depth = 4
timed_auto_pace = false
```

### Human-Friendly Timed Hosting + Automatic Friendly (~20s) vs. Max-Effort (35s) Split
To give human opponents unhurried clocks on bot-hosted tables (`2P` / `4P2`: `20m+20s`, `4P`: `15m+20s`, `OFK`: `10m+20s`) while keeping friendly bot moves snappy (`<= 20s`) and automatically unlocking full `35s` base search budgets in max-effort timed games (official tournament rooms with `game.isTournamentRoom == true`, plus bot-to-bot games under `timed_max_effort_mode = auto`):
```ini
host_time_control_enabled = true
host_initial_ms = 1200000                        # 2P / 4P2 default: 20m+20s (4P override: 900000 = 15m+20s; OFK override: 600000 = 10m+20s)
host_increment_ms = 20000
accept_pause = friends_only
max_initial_time_sec = 2700                      # Tournament rooms are automatically exempt

time_budget_ms = 20000
timed_auto_pace = true
timed_time_budget_max_ms = 20000                 # Friendly timed tables cap at ~20s/move
timed_max_effort_mode = auto                     # Tournament rooms + bot-to-bot games are max-effort
tournament_timed_time_budget_max_ms = 35000      # Max-effort games unlock up to 35s/move (-1 = uncapped)
```
