# OCTIBOT Time Management & Clock Pacing Guide

Copyright (C) 2026, Charles Chiou

This guide explains how the `octibot` SDK paces search budgets across untimed games, timed sudden-death games (`15m+0s`, `5m+0s`), Fischer-increment games (`3m+20s`, `5m+3s`), and all **13 OCTI game variants** (`2P_3B*`, `2P_1B*`, `4P*`, and `OFK`).

---

## 1. Untimed vs. Timed Games

`octibot` strictly separates **untimed** and **timed** time-budget control:

- **Untimed Games (`time_control.enabled = false`)**:
  - `computeClockManagedMoveBudget()` returns the profile's `time_budget_ms` unchanged (`usedDynamicClock == false`).
  - `timed_soft_stop` is **never** activated (`BotTuningProfile::timedSoftStop = false`), preserving 100% deterministic behavior for benchmarks, unit tests, and fixed-budget untimed play.
- **Timed Games (`time_control.enabled = true`)**:
  - `OctiBotRunner` calculates `effectiveRemainingClockMs` via `computeEffectiveRemainingClockMs()`, compensating for local snapshot fetch latency without double-counting server-side `turnElapsedMs`.
  - `computeClockManagedMoveBudget()` computes a per-move soft target (`allocatedBudgetMs`) and a hard sudden-death ceiling (`hardClockCeilingMs`) using the **15 global `timed_*` / `clock_safety_margin_ms` keys** from `octibot.conf`.
  - When `timed_soft_stop = true` (default), `StockAlphaBetaAgent` sets `searchProfile.timedSoftStop = true`, allowing `OctiBotEngine::chooseMove` to exit cleanly after a completed depth when the next depth cannot finish in time or when the principal variation has stabilized on an easy move—banking unused clock for sharper middlegame and endgame positions.

---

## 2. Complete `octibot.conf` Timed-Clock Reference (15 Keys)

Define these keys at **global scope** in `octibot.conf` so all slim `[profile]` sections inherit consistent pacing, and override per profile only when a specific bot intentionally needs a different cap (such as `timed_auto_pace = false` on a fast/test profile).

| Key | Default | Range / Type | Description |
| :--- | :---: | :---: | :--- |
| `timed_auto_pace` | `true` | `bool` | When `true`, timed moves scale dynamically up to `timed_time_budget_max_ms`. When `false`, the soft upper cap stays at the profile's `time_budget_ms` (hard safety ceiling still protects against flagging). |
| `timed_variant_aware` | `true` | `bool` | When `true`, proportionally scales opening ply cutoffs, opening taper %, and midgame/endgame horizons across all 13 OCTI variants from the global `2P_3B` baseline. When `false`, applies literal global keys to every variant. |
| `timed_soft_stop` | `true` | `bool` | Enables iterative-deepening soft-stop (skipping doomed `d + 1` passes) and stable-PV easy-move early exits during timed games (inactive in untimed games). |
| `timed_time_budget_min_ms` | `250` | `int` (`>= 10` ms) | Minimum soft move budget (unless the hard safety ceiling forces a smaller emergency budget). |
| `timed_time_budget_max_ms` | `60000` | `int` (`>= min` ms) | Maximum soft move budget when `timed_auto_pace = true`. |
| `clock_safety_margin_ms` | `1500` | `int` (`>= 50` ms) | Hard reserve subtracted from remaining clock (`usableMs = remMs - safetyMs`) to absorb network RTT and engine stop latency without flagging. |
| `timed_opening_taper_max_ply` | `12` | `int` (`>= 0` plies) | `2P_3B` baseline opening cutoff (`12` plies = 6 full moves per side). Set `0` to disable opening taper. |
| `timed_opening_taper_pct` | `50` | `int` (`1..200` %) | Percentage of normal bank target spent while `currentPly < openingMaxPly`. At `50%`, opening moves spend half a normal midgame share. |
| `timed_midgame_horizon_moves` | `24` | `int` (`1..200` moves) | `2P_3B` baseline expected remaining moves during midgame (`openingMaxPly <= ply < endMinPly`). |
| `timed_endgame_horizon_moves` | `16` | `int` (`1..200` moves) | `2P_3B` baseline expected remaining moves during endgame (`ply >= endMinPly`). |
| `timed_endgame_min_ply` | `64` | `int` (`>= 0` plies) | `2P_3B` baseline ply threshold for transitioning from midgame horizon to endgame horizon (`64` plies = move 33 in `2P_3B`). |
| `timed_increment_weight_pct` | `75` | `int` (`0..100` %) | Percentage of Fischer increment (`increment_ms`) added directly to each move's target budget. |
| `timed_max_bank_fraction_pct` | `40` | `int` (`1..100` %) | Hard cap preventing any single move from consuming more than this fraction of `usableMs`. |
| `timed_emergency_floor_ms` | `200` | `int` (`>= 50` ms) | Floor used when remaining clock drops at or below `effectiveSafetyMs` (`clamp(remMs / 3, 50, emergencyFloorMs)`). |
| `timed_no_inc_horizon_scale_pct` | `135` | `int` (`100..300` %) | Horizon multiplier applied strictly to **zero-increment** (`increment_ms == 0`) games (`135%` turns `24/16` into `32/21` on `2P_3B`), leaving increment formats (`increment_ms > 0`) untouched. |

---

## 3. Budget Formula & Zero-Increment Horizon Scaling

For any timed move:

1. **Usable Clock**:
   ```text
   effectiveSafetyMs = clock_safety_margin_ms + extraEngineStopOverheadMs
   usableMs          = remainingClockMs - effectiveSafetyMs
   ```
   If `remainingClockMs <= effectiveSafetyMs`, emergency time-trouble mode activates and returns `clamp(remainingClockMs / 3, 50, timed_emergency_floor_ms)`.
2. **Variant-Scaled Phase Parameters** (when `timed_variant_aware = true`, see Section 4):
   Select `openingMaxPly`, `openingPct`, `midHorizon`, `endMinPly`, and `endHorizon` proportionally from the global `2P_3B` keys.
3. **Horizon & Zero-Increment Conservation**:
   ```text
   baseHorizon   = (currentPly >= endMinPly) ? endHorizon : midHorizon
   noIncScalePct = (incrementMs == 0) ? clamp(timed_no_inc_horizon_scale_pct, 100, 300) : 100
   horizon       = clamp((baseHorizon * noIncScalePct) / 100, 1, 600)
   ```
4. **Target Budget & Safety Clamps**:
   ```text
   openingFactor = (currentPly >= 0 && currentPly < openingMaxPly) ? openingPct : 100
   bankTargetMs  = (usableMs * openingFactor) / (horizon * 100)
   incTargetMs   = (incrementMs * timed_increment_weight_pct) / 100
   softTargetMs  = clamp(bankTargetMs + incTargetMs, timed_time_budget_min_ms, effMaxMs)
   hardCeilingMs = min(usableMs, max(timed_emergency_floor_ms, usableMs * timed_max_bank_fraction_pct / 100))
   allocatedMs   = min(softTargetMs, hardCeilingMs)
   ```

---

## 4. Proportional 13-Variant Pacing Matrix

When `timed_variant_aware = true` (default), the global keys act as the **`2P_3B`** baseline and every other variant scales proportionally in **raw `currentPly`** (with round-to-nearest integer math, a `>= 1` floor for any positive configured baseline, `0` preserved when `timed_opening_taper_max_ply = 0`, and `endMinPly >= openingMaxPly` guaranteed when `baseEnd > baseOpen`):

- **Base Variant Ratios** (relative to global `2P_3B` baseline `12 / 50% / 24 / 64 / 16`):
  - **`2P_3B*`**: `1:1` (baseline)
  - **`2P_1B*`**: `openingMaxPly * 8/12`, `openingPct * 55/50`, `midHorizon * 20/24`, `endMinPly * 40/64`, `endHorizon * 14/16`
  - **`4P*`**: `openingMaxPly * 16/12`, `openingPct * 60/50`, `midHorizon * 22/24`, `endMinPly * 96/64`, `endHorizon * 16/16` (scaled directly in raw plies, where 4 plies = 1 full round)
  - **`OFK`**: `openingMaxPly * 4/12`, `openingPct * 75/50`, `midHorizon * 14/24`, `endMinPly * 20/64`, `endHorizon * 10/16`
- **SuperProng (`SP`) / Edgeless (`ED`) Tactical Modifier** (non-`OFK` variants with `superProngs || edgeless`):
  - Shortens opening taper (`openingMaxPly = max(1, round(openingMaxPly * 3/4))` when `openingMaxPly > 0`) and lifts `openingPct` by `+15` (capped at `max(90, basePct)`) because long-range jumps and wrap-around threats appear earlier.

With default globals (`12`, `50%`, `24`, `64`, `16`, `no_inc_scale = 135%`), the effective table across all 13 variants is:

| Variant | Opening Cutoff (ply) | Opening Taper (%) | Mid Horizon (inc / 0-inc) | Endgame Onset (ply) | End Horizon (inc / 0-inc) |
| :--- | :---: | :---: | :---: | :---: | :---: |
| `2P_3B` | `< 12` | `50%` | `24` / `32` | `>= 64` | `16` / `21` |
| `2P_3B_SP`, `2P_3B_ED`, `2P_3B_SPED` | `< 9` | `65%` | `24` / `32` | `>= 64` | `16` / `21` |
| `2P_1B` | `< 8` | `55%` | `20` / `27` | `>= 40` | `14` / `18` |
| `2P_1B_SP`, `2P_1B_ED`, `2P_1B_SPED` | `< 6` | `70%` | `20` / `27` | `>= 40` | `14` / `18` |
| `4P` | `< 16` | `60%` | `22` / `29` | `>= 96` | `16` / `21` |
| `4P_SP`, `4P_ED`, `4P_SPED` | `< 12` | `75%` | `22` / `29` | `>= 96` | `16` / `21` |
| `OFK` | `< 4` | `75%` | `14` / `18` | `>= 20` | `10` / `13` |

Unrecognized or empty `game.mode` strings fall back safely to `2P_3B`.

---

## 5. Worked Move-Time Examples (`2P_3B`, Default Globals)

Assuming `clock_safety_margin_ms = 1500`, `timed_time_budget_max_ms = 60000`, `timed_increment_weight_pct = 75`, `timed_no_inc_horizon_scale_pct = 135`:

### A. Classical Sudden-Death `15m+0s` (`900,000 ms`, `inc = 0`)
| Phase | Sample Ply | Remaining Clock | Usable Clock | Horizon | Opening Factor | Allocated Budget |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| Opening | `ply = 2` | `900.0 s` | `898.5 s` | `32` | `50%` | **`14.04 s`** (`14,039 ms`) |
| Midgame | `ply = 16` | `780.0 s` | `778.5 s` | `32` | `100%` | **`24.33 s`** (`24,328 ms`) |
| Endgame | `ply = 68` | `326.0 s` | `324.5 s` | `21` | `100%` | **`15.45 s`** (`15,452 ms`) |
| Low Clock | `ply = 96` | `30.0 s` | `28.5 s` | `21` | `100%` | **`1.36 s`** (`1,357 ms`) |

### B. Rapid Increment `3m+20s` (`180,000 ms`, `inc = 20,000 ms`)
Because `increment_ms > 0`, `noIncScalePct = 100%` (`horizon = 24 / 16`):

| Phase | Sample Ply | Remaining Clock | Usable Clock | Bank Share | Inc Share (`75%`) | Allocated Budget |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| Opening | `ply = 2` | `180.0 s` | `178.5 s` | `3.72 s` | `15.00 s` | **`18.72 s`** (`18,718 ms`) |
| Midgame | `ply = 16` | `160.0 s` | `158.5 s` | `6.60 s` | `15.00 s` | **`21.60 s`** (`21,604 ms`) |
| Endgame | `ply = 68` | `90.0 s` | `88.5 s` | `5.53 s` | `15.00 s` | **`20.53 s`** (`20,531 ms`) |

### C. Blitz Increment `5m+3s` (`300,000 ms`, `inc = 3,000 ms`)
| Phase | Sample Ply | Remaining Clock | Usable Clock | Bank Share | Inc Share (`75%`) | Allocated Budget |
| :--- | :---: | :---: | :---: | :---: | :---: | :---: |
| Opening | `ply = 2` | `300.0 s` | `298.5 s` | `6.22 s` | `2.25 s` | **`8.47 s`** (`8,468 ms`) |
| Midgame | `ply = 16` | `240.0 s` | `238.5 s` | `9.94 s` | `2.25 s` | **`12.19 s`** (`12,187 ms`) |
| Endgame | `ply = 68` | `90.0 s` | `88.5 s` | `5.53 s` | `2.25 s` | **`7.78 s`** (`7,781 ms`) |

---

## 6. Timed Soft-Stop Early Exit (`timed_soft_stop`)

In iterative-deepening alpha-beta search (`OctiBotEngine::chooseMove`), starting depth `d + 1` with only a fraction of the time it took to complete depth `d` rarely completes before timeout and burns clock bank without improving the move. When `timed_soft_stop = true` in a timed game:

- **Losing-Mate & Eval-Drop Safety**: Soft-stop is strictly disabled if `completedDepth < 4`, if the current evaluation indicates a forced loss (`bestScore <= -WIN_SCORE + 2000`), or if the score dropped by more than `150` points from the previous depth.
- **Next-Iteration Time Guard**: After completing depth `d` in `lastIterElapsedMs >= 50 ms`, if `remainingMs < lastIterElapsedMs * 2` (or `elapsedMs >= 60%` of budget with the best move unchanged for `>= 2` depths), search stops cleanly at depth `d`.
- **Stable-PV Easy-Move Exit**: If `completedDepth >= 7`, the same best move has held for `>= 4` consecutive depths, and `elapsedMs >= max(500 ms, 40% of budget)`, search exits early and banks the remaining clock.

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
timed_opening_taper_max_ply = 12
timed_opening_taper_pct = 50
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
timed_opening_taper_max_ply = 8
timed_opening_taper_pct = 65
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
timed_opening_taper_max_ply = 14
timed_opening_taper_pct = 45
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
