# Old game attitude / A.S.S. / real-time burn audit → v2 flight-loop gaps

Read-only audit of the OLD game at `D:\Principia` (`src/`, read-only, not modified) and
the CURRENT v2 implementation (`c/` C ABI kernel + `crates/`). Purpose: document the
existing attitude / A.S.S. / real-time burn implementation and identify precisely what
is missing for a KSP/Principia-like flight loop, plus a faithful-but-simplified design.

All line references are 1-based and were taken from the files in this tree
(`src/core/physics.h` 603 lines, `src/core/physics.c` 2300 lines, `src/main/main.c` 6452
lines, `src/ui/ui.cpp` 2558 lines; v2 files as listed below). Shorthand:
`physics.c:558-633` = `src/core/physics.c` lines 558-633, etc.

Cross-checked against the repo's own docs:
`docs/04-core-physics.md` (§ attitude/burn), `docs/research/principia-ui-old-notes.md`
(§2.5 A.S.S., §4.5-4.6), `docs/12-reset-plan.md` (planned v2 state model),
`docs/13-decisions-log.md` (D024), `docs/17-m4-m5-report.md` (A.S.S. ❌).

---

## 0. Source map / what actually exists

| Brief name | Actual file | Role |
|---|---|---|
| old `src/core/physics.h/.c` | same | `ShipState`/`BodyDef`, attitude, RCS, burns, integrator |
| old `src/main/main.c` | same | frame loop: A.S.S. wiring, throttle, warp, AUTO BURN, prediction cadence |
| old `src/ui/ui.cpp` | same | A.S.S. panel (7 dirs), FIRING panel (nodes, AUTO BURN) |
| old `src/core/hotkey.c`, `camera.c`, `config.c` | same | keys, orbit camera, warp ladder / `burn_warp_max` |
| v2 kernel | `c/include/principia_core.h`, `c/src/integrator.c`, `c/src/core_internal.h` | 6-double single-ship RK45 + thrust/events |
| v2 sim | `crates/sim/src/{lib,flight,prediction,frames}.rs` | `Simulation`, plans, TNB, finite burns, warp |
| v2 app/UI | `crates/app/src/{app,game}.rs`, `crates/ui/src/{model,hud}.rs` | game loop, HUD, commands |
| v2 data | `crates/data/src/{config,save}.rs` | `ShipDef` (thrust/isp/fuel/rcs_thrust/torque), saves |

Old-game defaults used in the examples below (`config/solar_system.json:52-77`):
ship mass `5000 kg`, radius `2 m`, `thrust 800000 N`, `isp 300 s`, `fuel 4000 kg`,
`rcs_thrust 2000 N`, `torque 2000 N·m`. ⇒ engine accel `a = T/m = 160 m/s²`,
MOI heuristic `I = 0.2·m·r² = 4000 kg·m²`, wheel angular accel `τ/I = 0.5 rad/s²`,
rate cap `0.6 rad/s` ⇒ a 180° flip takes ≈ 6.4 s of real time.

---

## 1. Old game: attitude / control model

### 1.1 State variables

`ShipState` (`physics.h:258-323`) is per-ship; a sandbox world has exactly one
(`System.ships[]`, `active_ship`, `physics.h:345-350`).

| Group | Field | Line | Meaning / units |
|---|---|---|---|
| plan | `plan_set`, `firing_center` | `physics.h:261-262` | plates; `firing_center` = burn-plot frame centre body, `-1` = HCI |
| engine burn | `burning`, `burn_kind` | `physics.h:270-271` | `burn_kind`: 0 none, 1 scheduled node, 2 manual |
| | `burn_start`, `burn_start_mass` | `physics.h:272-273` | sim s; wet mass snapshot (kg) |
| | `burn_duration`, `burn_target_dv` | `physics.h:274-275` | scheduled burns: planned seconds and \|Δv\| m/s |
| | `burn_dir` | `physics.h:276` | unit thrust direction, HCI (scheduled burns) |
| | `burn_result` | `physics.h:277` | 0 none/in-progress, 1 completed |
| | `dv_used` | `physics.h:281` | cumulative delivered Δv, m/s |
| survival | `skin_temp`, `crashed` | `physics.h:286,289` | K; impact flag |
| manual control | `throttle` | `physics.h:297` | 0..1 |
| | `burn_direction` | `physics.h:298` | SAS target, `BURN_DIR_*` |
| RCS | `rcs_mode`, `rcs_cmd`, `rcs_key[6]` | `physics.h:308-310` | FIRE⇄RCS mode; net command in local orbital frame, each comp ∈ {-1,0,1}; 6 key flags for the HUD lights |
| attitude | `att_fwd`, `att_up`, `att_right` | `physics.h:317-319` | **orthonormal basis**, world/HCI, unit vectors |
| | `angvel` | `physics.h:320` | world angular velocity rad/s |
| | `moi` | `physics.h:321` | scalar moment of inertia kg·m² (isotropic, no tensor) |
| | `torque_max` | `physics.h:322` | reaction-wheel torque limit N·m (0 = no wheel) |

Actuator parameters live on `BodyDef` (`physics.h:78-142`): `thrust` (`:115`), `isp`
(`:116`), `fuel_kg` (`:117`), `solid` (`:118`), `torque` (`:135`), `rcs_thrust`
(`:141`). `Body.mass` (`physics.h:151`) is the current total mass.

SAS target enum: `BURN_DIR_PROGRADE=0, RETROGRADE, NORMAL, ANTINORMAL, RADIAL_IN,
RADIAL_OUT, NODE` (`physics.h:48-57`). Comment at `physics.h:43-47` states the
directions are resolved in the burn-plot frame, but the implementation resolves them in
the ship's **local orbital frame around its parent body** and `firing_center` only
affects how node Δv is expressed (`physics.c:503-551`; cross-check
`docs/04-core-physics.md:184`).

There is **no quaternion and no inertia tensor**: attitude is three redundant basis
vectors re-orthonormalised after every rotation (`physics.c:630`).

### 1.2 Attitude dynamics / controller (reaction wheel)

Initialisation (`physics.c:489-501`): `att_fwd` from a hint direction, `att_up`
projected ⟂ nose, `att_right = fwd × up`; `angvel = 0`;
`moi = 0.2 · m · r²` (floored at 1.0 kg·m²). `torque_max` comes from
`BodyDef.torque` at ship setup (`physics.c:124`); default spawn attitude = prograde
(`physics.c:125-126`, `main.c:416-420`).

`system_update_attitude(System*, dt)` (`physics.c:558-633`) runs every game frame on a
**real-time clock**, not sim time. Per ship:

1. Resolve target `t̂` (`system_attitude_resolve`, see §1.3); if wheel exists and target
   exists:
   - error axis `a = normalize(att_fwd × t̂)`, `ang = atan2(|att_fwd × t̂|, att_fwd·t̂)`
     ∈ [0,π] (`physics.c:572-582`). The `atan2` form is a bug-fix: `asin(|cross|)` maps
     >90° errors to their supplement, so RETROGRADE never engaged; anti-parallel
     (180°) is special-cased with an arbitrary ⟂ axis (`physics.c:583-597`).
   - desired rate `ω_des = a · (ang / TAU)`, `TAU = 1.2 s` (`physics.c:560,603`).
   - torque `τ = I·(ω_des − ω)`, clamped to `|τ| ≤ torque_max`
     (`physics.c:604-607`).
   - semi-implicit Euler: `ω += τ/I · dt` (`physics.c:608-609`).
2. No target / no wheel: only residual-spin damping `ω *= exp(−dt/2)` (`physics.c:611-613`).
3. Rate clamp `|ω| ≤ MAX_RATE = 0.6 rad/s` (`physics.c:561,615-616`).
4. Rotate the basis by Rodrigues with angle `|ω|·dt` (`physics.c:617-631`) and
   re-orthonormalise (`attitude_basis`, `physics.c:475-487`).

Equations (linear/unsaturated regime, `e = angle(t̂, att_fwd)`, `ω_n = ω·a`):
`ω_des = e/TAU`, `ω̇_n = (e/TAU − ω_n)/1` ⇒ `ė = −e/TAU` (first-order error decay,
time constant 1.2 s). The "critically damped PD" in the comments is loose: it is a
velocity-form proportional law with rate feedback; the torque/rate limits are what
actually shape the motion (bang-bang then cruise). With the shipped ship numbers:
`τ/I = 0.5 rad/s²`, cruise `0.6 rad/s`, 180° flip ≈ 1.2 s accel + 4.0 s cruise +
1.2 s decel ≈ **6.4 s**.

The whole attitude state is advanced **outside** the RK45 integrator: it is a snapshot
constant for all 7 stages of every step in a frame (see §2.1 order).

### 1.3 A.S.S. / SAS semantics

`system_attitude_resolve` (`physics.c:513-551`):

```
parent c = system_find_parent(ship)          (physics.c:519; -1/self = heliocentric)
r = ship.pos − c.pos,  v = ship.vel − c.vel
r̂ = normalize(r) (fallback (0,0,1)),  v̂ = normalize(v),  ĥ = normalize(r × v)
PROGRADE      →  v̂
RETROGRADE    → −v̂
NORMAL        →  ĥ
ANTINORMAL    → −ĥ
RADIAL_IN     → −r̂
RADIAL_OUT    →  r̂
NODE          →  normalize(plan.m[first_unexecuted].dv)   (HCI resolved Δv)
```

- `NODE` requires an unexecuted node with a resolved Δv (`physics.c:540-546`).
- `firing_center` (burn-plot frame) does **not** affect the SAS target; directions are
  always the local orbital frame of the current parent. This is deliberate
  (`physics.h:551-563`) and is the correct KSP-like SAS behaviour; the comment in
  `ui.cpp:1741-1748` saying it follows the burn-plot frame is stale.
- `ui.cpp:1749-1818`: A.S.S. panel = header + hint + 7 buttons (100×40, 3/row, lit =
  active) + `Steering: %s` + hint. Clicking writes `UIState.burn_direction`
  (`ui.cpp:1811-1817`); the game copies it into the active ship every UI-poll
  (`main.c:4737-4743`). No hotkeys for SAS modes; no SAS off button (the old default is
  PROGRADE, `physics.c:115`). The comment "clicking again flips to the opposite pair"
  (`ui.cpp:1746-1748`) is not implemented — clicking just re-selects.

### 1.4 Actuators and how thrust enters the equations

All accelerations are added per-ship inside `derivs` (`physics.c:790-964`):

| Actuator | Equation | Line |
|---|---|---|
| main engine, any burning ship | `a⃗ += b̂ · (T / burn_start_mass)`, `b̂ = normalize(att_fwd)` for **manual** (`burn_kind==2`), else `burn_dir` | `physics.c:860-882` (dispatch `874-876`) |
| RCS translation | `a⃗ += normalize( x·v̂ + y·ĥ + z·r̂ ) · (rcs_thrust/mass)`, `x,y,z ∈ {-1,0,1}` (local orbital frame, several axes at once, opposite keys cancel the net command) | `physics.c:884-919` |
| drag (atmo) | `F = 0.5·ρ·Cd·A·|v_rel|² / m` opposite `v_rel`, `A = πr²` | `physics.c:921-963` |
| gravity | N-body + spherical harmonics | `physics.c:824-858` |

Notes:
- The manual-burn thrust direction is the **current nose** `att_fwd`; `burn_dir` is only
  snapshotted at ignition (`physics.c:446-449`) and then ignored for manual burns. This
  contradicts the header comment that manual burns re-point from the Frenet trihedron
  each step (`physics.h:266-268`); `docs/04-core-physics.md:179,411` flags it as a
  stale comment.
- Scheduled (node) burns use the **fixed inertial** `burn_dir`; the nose attitude does
  **not** gate, aim, or affect a scheduled burn. This is physically inconsistent but
  gameplay-relevant: it makes AUTO BURN work even when the wheel is slow/absent.
- RCS **produces translation only** — no RCS torque / attitude authority (`physics.h:300-310`).
- `dv_used` is accounted per accepted step (not per RK stage):
  engine `dv_used += (T/burn_start_mass)·h` (`physics.c:1354-1376`), RCS
  `dv_used += (rcs_thrust/mass)·h·|rcs_cmd|` (`physics.c:1377-1392`).
- Trail sampling is clamped to 2 s spacing while `any_burn` is true
  (`physics.c:1516-1531`) so the burn arc renders as a curve.

### 1.5 Mass / fuel / Isp model (important simplification)

- **Propellant is unlimited and mass is constant.** Header comments state the rocket
  equation is not used and `isp`/`fuel` are reserved for the data model / readouts
  (`physics.h:21-24,108-118`; `physics.c:332-339`). `Body.mass` stays at the wet mass;
  `system_ship_engine_sh` reports `fuel_now` as full capacity (`physics.c:336-338`).
- Burn duration is therefore closed-form:
  `t_burn = |Δv| · m_wet / T` (**centered and non-centered forms are identical**,
  `physics.c:402-431`).
- An engine exists only if `thrust > 0 && isp > 0` (`physics.c:332`) — so `isp` is
  required even though it is never used in dynamics. A ship without an engine
  (`thrust==0`) falls back to **instantaneous impulses** at nodes (§2.2).
- HUD "fuel" is fake: `fuel = mass − dry` (`main.c:106-107`); the real gauge is
  `dv_used` (`render.c` engine block, see `docs/research/principia-ui-old-notes.md:498-510`).

### 1.6 Burn state machines

**Manual burn** (`physics.c:433-458`):
- `system_start_manual_burn`: requires engine, `throttle > 0`, not already burning;
  sets `burning=true, burn_kind=2, burn_start=sim_time, burn_start_mass=mass,
  burn_duration=0, burn_target_dv=0, burn_result=0, burn_dir=normalize(att_fwd)`.
- `system_stop_manual_burn`: clears `burning/burn_kind`; leaves `burn_result` untouched.
- Game-thread driver: if `!rcs_mode && !auto_burn_armed && throttle>0 && !burning`
  → start; if `burn_kind==2 && throttle<=0` → stop (`main.c:5794-5801`).
- A manual burn stays on across integration calls because its thrust term is in
  `derivs`; `system_integrate` has no manual-burn special case (`physics.c:1775-1777`).

**Scheduled (node) burn**:
- `start_scheduled_burn` (`physics.c:1614-1626`): `burning=true, burn_kind=1,
  burn_start=t, burn_start_mass=mass, burn_duration=t_burn, burn_target_dv=|dv|,
  burn_dir=normalize(node.dv)`, and **marks `node.executed=true` immediately** so a
  chunked warp cannot trigger it twice.
- `finish_burn` (`physics.c:1631-1639`): `burn_result=1, burning=false, burn_kind=0`.
- Executed nodes are kept in the plan as history (`physics.h:200-214`); the first
  unexecuted node is the next to fire (`physics.c:260-265`).

### 1.7 Warp coupling (old semantics)

- Warp ladder: `view.warp_rates[]`, default `{0,1,10,...,1e7}` (9 notches)
  (`config.c:482-487`). `warp_idx` indexes it (`main.c:2791,5874`).
- While **any** burn (manual or scheduled) or RCS is active: `warp_rate` is clamped to
  `[1, burn_warp_max=10]` and `warp_idx` itself is clamped to a notch ≤ max, so the rate
  cannot jump after the burn ends (`main.c:5950-5979`; `config.c:520,533`).
  A manual burn started at warp 0 therefore forces the sim to advance at 1×.
- If a frame would cross a scheduled burn's start, the frame rate is trimmed to land
  exactly on it: `warp_rate = (bstart − sim_time)/real_dt` (`main.c:5980-5995`).
- Overlays (pause/save/death/challenge) force warp 0 (`main.c:5875-5877`).
- `real_dt` is clamped to ≤ 0.1 s per frame (`main.c:5867-5872`), so at burn warp max
  a frame integrates ≤ 1 sim second while burning.
- Attitude keeps ticking on the **real-time** clock while the sim is frozen
  (`main.c:5811-5846`) — you can aim on the pad.
- Prediction (post-burn "fire" line) is rebased every frame during a manual burn
  (`main.c:5802-5809`) and at burn start/end (`main.c:6055-6076`).

---

## 2. Old game: the real-time burn loop

### 2.1 Per-game-frame order (main.c, sandbox frame)

The relevant per-frame ordering in `main()` (inside the sandbox loop) is:

1. **RCS input** read from raw keyboard (6 axes + mode toggle `R`, edge-detected);
   only when `warp_idx <= 1 && !burning`; `rcs_active` = any key lit
   (`main.c:5684-5745`).
2. **Throttle trim** hold-to-repeat ±5 % every 80 ms (`main.c:5746-5792`).
3. **Manual burn start/stop** from throttle (`main.c:5794-5801`); mark prediction dirty
   while a manual burn runs (`main.c:5802-5809`).
4. **Attitude step**: `att_dt` = wall-clock Δ since last frame, clamped to [0, 0.1] s;
   `system_update_attitude(&sys, att_dt)` — **before** integration (`main.c:5811-5846`).
5. Burn-plot frame follows the ship's current parent unless locked (`main.c:5848-5858`).
6. **Wall clock** `real_dt` (clamp ≤ 0.1 s) and `warp_rate` from the ladder
   (`main.c:5867-5874`); overlays zero the rate.
7. **Warp-to** smart rate (pure 10^n ladder, ~1.5 s to target, final frame clamped to
   land exactly) (`main.c:5878-5901`).
8. **AUTO BURN** progression state machine (`main.c:5902-5949`, see §2.4).
9. **Burn/RCS warp clamp** then **scheduled-burn-start interception** (only while not
   burning) (`main.c:5950-5995`).
10. **`system_integrate(&sys, sim_time, sim_time + warp_rate·real_dt, true,
    live_history, NULL)`** (`main.c:6000`) — this is the only live integration call.
11. Death check → freeze + overlay (`main.c:6004-6031`); challenge check
    (`main.c:6036-6053`).
12. Instant-impulse rebase, burn-completion `burn_result` edge → feedback + rebase
    (`main.c:6060-6076`).
13. Prediction cache prefetch / worker adopt / HUD push / render (`main.c:6080-6176`,
    `6183-6328`).

The **frame integration slice** at warp `w` is `Δ(t) = w · real_dt ≤ 0.1·w` sim seconds
(1 s at burn max), and a scheduled burn is always started by the integrator, never by
the frame loop. Attitude is a per-frame snapshot; the integrator's RK stages see a
constant thrust direction for the whole slice.

### 2.2 Integrator-level order: `system_integrate` with `apply_maneuver=true`

`system_integrate` (`physics.c:1641-1809`):

1. Demote kernel-uncovered ephemeris bodies (`physics.c:1647`), pack the 6-double
   states of all integrated bodies (`1653-1661`).
2. Outer loop while `t < t_to`:
   - **(A) Finish a running scheduled burn (all ships).** Pick the earliest
     `burn_start + burn_duration`; integrate `t → min(end, t_to)`; if the end is reached
     within 1e-9 s call `finish_burn`; `continue` (`physics.c:1674-1695`).
   - **(B) Pick the earliest unexecuted node across all vessels**; none or
     `burn_time > t_to` ⇒ break (`physics.c:1696-1709`).
   - **(C) Re-resolve a stale cached impulse**: if `|node.dv| ≠ |node.dv_tnb|` (worker
     snapshot older than the user's last edit / never resolved) call
     `resolve_manoeuvre_live` from the live state so a planned burn always fires with
     the current Δv (`physics.c:1719-1729`).
   - **(D) Node already due (`burn_time ≤ t`)**: with engine and `|dv|>1e-6` start the
     burn **now with the full duration** and `continue` (the burn block A runs it);
     without engine apply the Δv impulse and mark executed (`physics.c:1730-1744`).
   - **(E) Engine, node in the future**: **centered finite burn**:
     `t_burn = |dv|·m/T`, `bstart = burn_time − t_burn/2`, clamp `bstart ≥ t`,
     integrate `t → bstart`, `start_scheduled_burn(s, ship, node, t=bstart, t_burn)`,
     `continue` (`physics.c:1745-1761`).
   - **(F) No engine**: integrate to `burn_time`, add `node.dv` to the velocity, mark
     executed (`physics.c:1762-1773`).
3. After the loop: run any still-running scheduled burn to `min(end, t_to)` and finish
   it; then integrate the remaining `t → t_to`. Any death (impact/overheat) halts and
   parks the state at the event (`physics.c:1775-1809`).

Inside `rk45_integrate` (`physics.c:1210-1608`): adaptive Dormand-Prince 5(4), same
tableau as v2; per accepted step: write back the live ship state, accumulate
`dv_used`, run the impact bisection / skin-heating model, record the trail (2 s clamp
while burning), FSAL, cap the step from the local orbital period
(`physics.c:1195-1206,1354-1600`).

**Center-of-burn convention:** the node time stored in `Manoeuvre.burn_time` is the
**mean-force midpoint** (`physics.h:201-202`); the integrator starts half a duration
early, so an ideal point-mass trajectory from that node sees the same net impulse
location. Crucially, the old game does **not** aim the ship for scheduled burns; the
burn direction is the node's resolved HCI Δv (fixed for the whole burn), and attitude
is irrelevant to scheduled burns.

### 2.3 Timings, tolerances, lead, cutoff

| Quantity | Value / rule | Line |
|---|---|---|
| ignition lead | `t_burn/2` before the node time (centered burn) | `physics.c:1752-1754` |
| start clamp | `bstart = max(bstart, t)` (late node ⇒ full duration from now) | `physics.c:1754` |
| frame interception | trim the frame's warp rate so the slice ends exactly on `bstart` | `main.c:5980-5995` |
| burn duration | `t_burn = |Δv|·m_wet/T` (mass constant) | `physics.c:402-431` |
| cutoff (scheduled) | `t ≥ burn_start + burn_duration − 1e-9` ⇒ `finish_burn` | `physics.c:1691-1692,1788-1789` |
| cutoff (manual) | throttle cut, **not** a Δv target | `physics.c:452-458` |
| warp during burn | rate ∈ [1, `burn_warp_max`=10], `warp_idx` clamped | `main.c:5950-5979` |
| attitude gating | **none** for scheduled burns | `physics.c:874-876` |
| impact/overheat | halts integration exactly at the event | `physics.c:1447-1510` |
| dv accounting | `|a|·h` per accepted step, engine + RCS both | `physics.c:1354-1392` |
| prediction horizon | `pred_horizon`/`fire_horizon` (UI powers of two / `fire_predict_seconds`) | `main.c:6080-6176` |

Note the granularity: at 60 fps, the burn is executed in ≥1-frame slices; a short burn
(0.6 s for 100 m/s at x1) completes inside a single frame's slice, and the centered
split is still honoured because the integrator, not the frame, does the split.

### 2.4 AUTO BURN state machine (firing panel)

State lives in `main()` locals (`main.c:2796-2804`): `auto_burn_armed`,
`auto_burn_phase` (−1 idle / 0 warping / 1 burning), `auto_burn_start`,
`auto_burn_dv`; one-shot `ui.auto_burn_request`; back to the UI as
`auto_burn_state ∈ {0,1,2}` (`main.c:6323-6328`; UI text `ui.cpp:1470-1487`).

**Arm** (`main.c:4958-5004`): take first unexecuted, non-anomalous node;
`dv = |dv_tnb|` (the resolved `dv` may still be 0 before the worker ran);
`t_burn = system_burn_duration_centered(dv)`; `bstart = burn_time − t_burn/2`;
set `burn_direction = BURN_DIR_NODE`, `rcs_mode = false`, `burn_result = 0` (stale-result
bug guard), throttle 0; if `bstart > sim_time` set `warp_to_active = WARP_TO_NODE` and
`warp_to_time = bstart`, else immediately `warp_idx = t_burn ≥ 15 ? 2 : 1` and phase 1.

**Progress** (`main.c:5902-5949`):
- phase 0: when `sim_time ≥ auto_burn_start − 1e-6` → phase 1, clear `burn_result`,
  `warp_idx = t_burn ≥ 15 ? 2 : 1`.
- phase 1: while `burning && burn_kind==1`: throttle = 1 **for display only** (the
  scheduled burn ignores it), keep warp at the long-burn notch (≤ x10);
  when `burn_result==1 && !burning`: disarm, phase −1, throttle 0, **warp_idx = 0**,
  prediction dirty.

It does not polarise the wheel before ignition: it relies on the SSE that a scheduled
burn's direction is inertial and independent of the nose.

### 2.5 Prediction / feedback cadence

- Background worker resolves plan nodes (TNB→HCI via the predicted trail) and
  integrates the plan's finite burns (`physics.c:2032-2227`, same centered-burn rule as
  the live integrator, `physics.c:2124-2171`); only `dv/dv_axes/anomalous/coast_*` are
  written back, never `executed` (`physics.c:2205-2221`).
- On a burn completion edge (`burn_result` 0→1) the game emits
  `BURN complete: Δv delivered` and rebases (`main.c:6065-6076`).
- Manual burns re-anchor the prediction every frame (`main.c:5802-5809`).

### 2.6 Old-game quirks worth NOT copying

1. Scheduled burns ignore nose alignment (no ignition gate) — physically wrong.
2. `firing_center` and the A.S.S. are decoupled (this part is *good*; the stale
   comment in `ui.cpp:1741-1748` is the problem).
3. Rewind only restores `Body`, not `ShipState`/plan/`dv_used`/attitude
   (`physics.c:2238-2242`; `docs/04-core-physics.md:412`).
4. AUTO BURN locals are not reset on sandbox teardown (`docs/06-main-render-ui.md:438`).
5. Stale `burn_result==1` can cancel a new AUTO BURN (`main.c:4979-4984` guards it).
6. A.S.S. has no OFF/hold and no inertially-fixed target; a scheduled burn cannot be
   "aimed" beyond its stored direction.
7. RCS-torque (attitude RCS) was reserved in the header but never implemented
   (`physics.h:470` "RCS reserved for later").

---

## 3. v2 (current) implementation and what is missing

### 3.1 Kernel / C ABI (`c/include/principia_core.h`, `c/src/integrator.c`)

- `pc_ship_state` = `{t, pos[3], vel[3], skin_temp, dv_used}` — **6 dynamic doubles, no
  attitude** (`principia_core.h:115-121`; Rust mirror `crates/core-sys/src/lib.rs:174-182`).
- `pc_body_desc` has mass/gm/radius/atmosphere/drag/max_skin_temp/grav — **no thrust,
  no isp, no fuel, no torque, no rcs_thrust** (`principia_core.h:48-59`;
  `crates/core-sys/src/lib.rs:61-74`).
- Thrust API: `pc_sim_set_thrust(s, dir[3], accel, dv_target)` /
  `pc_sim_set_thrust_off` — a **constant world-frame direction + constant accel** for
  the next steps; `dv_target > 0` stops with `PC_EVENT_DV_REACHED`
  (`principia_core.h:164-169`). State in `struct pc_sim`: `thrust_dir[3]`,
  `thrust_accel`, `thrust_dv_target`, `thrust_dv` (`c/src/core_internal.h:63-74`).
- Derivatives add `a += dir·accel` (`integrator.c:125-129`); `dv_used`/`thrust_dv`
  accumulate per accepted step (`integrator.c:249-253`); cutoff event when
  `thrust_dv ≥ target` (`integrator.c:341-356`). No mass change.
- Events: `IMPACT`, `OVERHEAT`, `DV_REACHED` (`principia_core.h:123-134`). Impact
  bisection/overheat in `integrator.c:258-339`.
- **No attitude, angular velocity, torque, reaction wheel, RCS translation, SAS,
  throttle, ignition/cutoff state machine in the kernel.**

### 3.2 sim layer (`crates/sim`)

- `Simulation` owns one `Sim` handle + immutable `ShipVisual {mass, thrust, isp,
  rcs_thrust, ...}` (`sim/src/lib.rs:60-88,300-310`); `engine_accel() = thrust/mass`,
  `burn_duration(dv) = dv/a` (`sim/src/lib.rs:72-87`) — **constant mass, unlimited
  propellant**, same simplification as v1.
- `Simulation::set_thrust(dir, accel, dv_target)` / `thrust_off`
  (`sim/src/lib.rs:468-474`).
- Flight plans: `PlanNode {burn_time, dv_tnb, firing_center, executed, anomalous,
  resolved_dv, axes, resolved, ...}` (`flight.rs:73-116`), `Plan::next_unexecuted(after)`
  filters `burn_time >= after` (`flight.rs:162-169`).
- TNB resolution from the **live** exact state (not the predicted trail):
  `resolve_node` (`flight.rs:236-257`) using `tnb_basis` (`flight.rs:44-71`) and
  `relative_burn_state` (`flight.rs:266-282`). This is deliberately more accurate than
  v1's chord-velocity trail resolution (`docs/13-decisions-log.md` D022).
- Finite burn executor `run_until` (`flight.rs:303-459`):
  - active burn: step to `min(end, target)`; `DV_REACHED` or `end` ⇒ `thrust_off`,
    mark executed (`flight.rs:316-340`).
  - no engine: instant impulse at the node (`flight.rs:368-391`).
  - engine: `duration = engine_accel`, `start = node.burn_time − duration/2`, clamp to
    now, coast to start, `resolve_node`, `sim.set_thrust(normalize(dv), accel,
    |dv|)` (`flight.rs:393-451`).
- Prediction: clones the sim, runs `run_until` over the plan with fixed inertial burn
  directions, samples points + markers, background worker drops stale ids
  (`prediction.rs:122-196,213-268`).
- **No attitude module, no SAS target resolution, no ignition gate, no throttle
  physics, no RCS physics.**

### 3.3 app/UI (`crates/app`, `crates/ui`)

- `GameState` (`app/src/game.rs:41-58`): `throttle: f64`, `rcs: bool` — the only
  control-ish fields; both purely UI-side.
- `advance(real_dt)` (`game.rs:178-256`): returns early when paused; forces `rate = 1`
  when `active_burn` is running (`:190-192`); clamps `target` to `warp_target`
  (`:198-202`); calls `flight::run_until`; handles death/warp-arrival; history push;
  prediction refresh every 2 s.
- `update_manual_thrust` (`game.rs:258-282`): if throttle > 0, thrust along
  **normalize(v_ship − v_central)** (prograde relative to the nearest body) at
  `engine_accel·throttle`; no attitude. This is the "manual throttle" placeholder.
- `handle_command` (`game.rs:284-389`): warp up/down, pause, add/remove/select node,
  edit T/N/B and time, `WarpToNext` (sets `warp_target = node.burn_time`, half-ladder
  rate), frame, `SetThrottle`, `ToggleRcs`, track ship.
- HUD (`ui/src/hud.rs`): clock, warp buttons, frame combo, telemetry grid (central,
  speed, altitude, skin temp, dv_used, Ap/Pe/AN/DN, prediction status, impact), throttle
  slider (`:115-123`), RCS checkbox (`:130-133`), plan node list + T/N/B editor
  (`:140-224`).
- UI commands (`ui/src/model.rs:31-56`) have no `SetSasMode`, no `AutoBurn`.
- `GameHud` (`ui/src/model.rs:66-93`) has no attitude, alignment, burn phase, ignition
  countdown, or burn-dv remaining.
- Documented as a known deviation: `docs/13-decisions-log.md:241` "RCS toggle/throttle
  UI exists but RCS translation and attitude control are not wired to physics; manual
  throttle accelerates along prograde (simplified)"; `docs/17-m4-m5-report.md:82`
  "A.S.S. attitude ❌ unimplemented (D024)".

### 3.4 Gap table (old behaviour → v2 status)

| Capability | Old | v2 | Consequence |
|---|---|---|---|
| physical attitude state | ✓ `att_fwd/up/right`, `angvel`, `moi` | ✗ | no navball, no slew, no pointing gameplay |
| reaction wheel / torque | ✓ PD, `torque_max`, rate cap | ✗ (only `torque` in JSON, dropped) | A.S.S. cannot exist |
| SAS target modes (7) | ✓ local orbital frame / node | ✗ | |
| manual burn follows nose | ✓ `att_fwd` | ✗ prograde only (`game.rs:266-281`) | throttle is a "prograde booster" |
| RCS translation physics | ✓ 6 axes, local orbital frame | ✗ boolean only | RCS checkbox does nothing |
| RCS attitude torque | ✗ reserved | ✗ | |
| engine accel / mass | constant wet mass, `T/m` | same (`ShipVisual::engine_accel`) | parity |
| burn duration / centered burn | `dv·m/T`, midpoint on node | same (`flight.rs:393-451`) | parity |
| node ignition lead / warp interception | warp lands exactly on `bstart` | `WarpToNext` targets the node time (`game.rs:345-370`) ⇒ burn starts late, mean force after node | centered-burn fidelity lost |
| already-due node | fires immediately, full duration | **skipped** (`next_unexecuted(after)`) | past-due node never fires silently |
| scheduled burn attitude gate | none (inertial dir) | none (inertial dir) | physically wrong, but parity |
| ignition/cutoff state machine | `burning/burn_kind/burn_result`, dv_used | `ActiveBurn` + `DV_REACHED` | mostly parity |
| throttle forces time flow | burn/RCS clamps warp ≥ 1× | throttle does nothing while paused | manual flight unusable until unpaused |
| burn warp cap | `[1, burn_warp_max]` + index clamp | only rate=1 while `active_burn` (`game.rs:190-192`); no `burn_warp_max`, no index clamp | warp can jump after burn |
| AUTO BURN | ✓ 2-phase machine + UI state | ✗ | |
| prediction rebase during manual burn | every frame | every 2 s / dirty flag | lags |
| save/restore burn+attitude | partial (bugs) | plan only (`data/src/save.rs:60`) | no mid-burn resume |

### 3.5 Concrete changes needed

**(a) C ABI / kernel** — recommended: keep the kernel translational (6 doubles) and do
NOT add attitude to the RK state (prediction cost + determinism). Minimal additions if
the kernel is to own any of it:

- Optional `pc_sim_thrust_state(s, dir[3], *accel, *dv_delivered, *active)` — cheap
  introspection for HUD/cutoff assertions. (Can be worked around in Rust.)
- Optional `pc_body_desc` additions `torque`, `rcs_thrust` **only if** the kernel ever
  owns attitude; otherwise leave the ABI alone.
- Keep `pc_sim_set_thrust` constant-direction semantics but document/rename as
  "inertial-fixed thrust for the next step interval"; a real-time autopilot must call it
  between slices.
- If full quaternion-in-kernel is ever chosen (not recommended): state 6→13 doubles
  (`pos,vel,q[4],ω[3]`), add `pc_sim_set_sas(mode, dir)`, torque/rcs to the ship
  descriptor, attitude events; expect ~2× derivative cost and a larger prediction
  clone; all existing golden tests would need attitude=identity defaults.

**(b) sim crate**
- New `crates/sim/src/attitude.rs`:
  - `pub struct Quat` (or `[f64;4]` w,x,y,z) + `mul`, `normalize`, `rotate`, `slerp`-free
    shortest-arc helpers; `nose()` = `q·(0,0,1)`.
  - `pub enum SasMode { Off, Prograde, Retrograde, Normal, Antinormal, RadialIn,
    RadialOut, Node, Inertial(V3) }`.
  - `pub struct Attitude { q, omega: V3, moi: f64, torque_max: f64, max_rate: f64,
    mode: SasMode, target: Option<V3>, angle_error: f64, aligned: bool }` with
    `step(&mut self, sim: &Simulation, real_dt: f64, plan: &Plan) -> AttitudeTelemetry`.
  - `pub fn resolve_target(sim, mode, plan) -> Option<V3>` reusing
    `flight::relative_burn_state`/`central_body` (`flight.rs:259-282`,
    `sim/src/lib.rs:414-436`) so SAS = local orbital frame exactly like the old game.
  - Controller equations: copy old PD but in quaternion/ω form:
    `e = atan2(|nose×t̂|, nose·t̂)`, `axis = normalize(nose×t̂)` (with the anti-parallel
    special case), `ω_des = axis·(e/TAU)`, `τ = I(ω_des−ω)` clamped to `torque_max`,
    `ω += τ/I·dt`, `|ω| ≤ max_rate`, `q ← q ⊗ exp(½ω dt)` then `normalize`. `TAU=1.2`,
    `max_rate=0.6` defaults from the old game (`physics.c:560-561`); `I = 0.2·m·r²`
    (`physics.c:497`) or a new `moi` config field.
- New burn/ignition module (or extend `flight.rs`):
  - `pub struct BurnPhase { Idle, WarpToIgnition, Aligning {deadline}, Burning {..},
    Cutoff }` and `pub struct IgnitionPolicy { align_tol: 0.5° (0.0087 rad),
    align_cutoff: 2°, lead_margin_s: 1.0 }`.
  - `run_until` gets an **attitude-aware variant** (e.g.
    `run_until_with_attitude(sim, flight, attitude, target)`) used only by the live app;
    the existing `run_until` stays the deterministic, attitude-free predictor. It must
    slice steps while burning to an attitude cadence (e.g. 0.1 s of sim time, or
    `min(0.1·warp, (end−t))`) and re-aim `sim.set_thrust(nose, accel, dv_left)` each
    slice.
  - Manual burn: while throttle > 0 and engine: `set_thrust(attitude.nose(),
    engine_accel·throttle, 0)`; a manual burn forces the sim to advance at ≥1×.
  - Ignition gate: at `bstart = node.burn_time − t_burn/2`, if not aligned, coast in
    real time (no thrust) until `angle_error ≤ align_tol`, then start; shift the burn
    end by the residual (or accept the shifted mean-force point). Cutoff on
    `DV_REACHED`, `t ≥ end`, or `angle_error > align_cutoff`.
  - Keep node executed-flag semantics: mark executed at ignition (old
    `physics.c:1625`), never re-fire.
- `Simulation`/`Sim` wrappers: no new kernel calls needed for the recommended design.
- `PlanNode`: add `attitude_gate: bool` (default true), `ignition_lead_s` (derived).
- Save (`data/src/save.rs`): persist `attitude {q,w}`, `sas_mode`, `throttle`,
  `active_burn {node_id, start, end, dir, dv_target, dv_delivered}` so a reload resumes
  mid-burn (old game cannot).

**(c) app / UI**
- `GameState`: add `attitude: Attitude`, `sas: SasMode` (or inside Attitude),
  `auto_burn: AutoBurnState`, keep `throttle`/`rcs`.
- `advance`: step attitude on the **real-time** clock (`real_dt`, clamped 0.1 s) every
  frame even when paused (old `main.c:5811-5846`); when a burn is active force
  `rate ≥ 1` and `rate ≤ burn_warp_max` (`sim.view().burn_warp_max`,
  `data/src/config.rs:126-127,155-157`), clamp `warp_index` too (old
  `main.c:5963-5979`); intercept the ignition start for scheduled nodes (old
  `main.c:5980-5995`); then `run_until_with_attitude`.
- `update_manual_thrust` → use `attitude.nose()`, not prograde.
- `WarpToNext` → warp to `burn_start − slew_lead` (not the node time); new
  `Command::AutoBurn` running: warp → align → ignite → burn (warp ≤ max) → cutoff →
  warp 0.
- New `Command::SetSasMode(SasMode)` (and `Command::SasOff`); `ToggleRcs` keeps
  translation semantics, add `ToggleAttitudeRcs` or fold into SAS.
- `GameHud`: add `sas_mode`, `attitude_error_deg`, `angular_rate`, `aligned`,
  `burn_phase`, `burn_dv_target`, `burn_dv_delivered`, `ignition_countdown`,
  `auto_burn_phase`, `rcs_translation_axes: [i8;3]`.
- HUD: SAS mode row (7 + Off), "steer" readout (old `ui.cpp:1795-1806`), alignment
  lamp, burn countdown; a minimal navball (nose body axes projected in the current
  frame) is the natural successor of the old RCS gizmo.
- Prediction: keep attitude out. Document that the predicted plan assumes perfect
  pointing; expose the predicted-vs-live burn deviation in a test, not in gameplay.

**(d) data / config**
- `ShipDef.torque` / `rcs_thrust` already parsed (`data/src/config.rs:189-191,300-307`
  analogue) — surface `torque` and `rcs_thrust` in `ShipVisual` (`sim/src/lib.rs:60-88`
  currently drops `torque`, keeps `rcs_thrust`), add `moi` (or compute
  `0.2·m·r²` as the old game does) and `max_rate`.
- Add `view.burn_warp_max` already exists; add `view.sas_tau`, alignment tolerances if
  they should be configurable.
- `seed`/golden scenarios: keep attitude disabled (perfect pointing) for the golden
  trajectory tests so current numbers stay valid.

---

## 4. Recommended faithful-but-simplified design

### 4.1 Full quaternion + wheel/RCS vs instantaneous pointing

| | Instantaneous pointing (command → direction immediately, no state) | Quaternion + ω + wheel + optional RCS torque |
|---|---|---|
| fidelity to KSP/Principia feel | low (no slew, no navball physics) | high (finite slew, alignment matters) |
| code size | ~30 lines (resolve target, use as thrust dir) | ~250-400 lines (`attitude.rs` + tests) |
| coupling with kernel | none | none if kept outside the RK state (recommended) |
| failure modes | cheat: burns always perfectly aimed, AUTO BURN trivial | alignment bugs, warp-time coupling, controller tuning |
| gameplay acceptance tests | weak | strong, measurable |
| upgrade path | must be replaced later | final |

**Recommendation: implement the quaternion + reaction-wheel model** (RCS torque as an
optional second actuator), because the whole point of the flight loop is "point the
ship, then burn", and it is what the old game already validated (with vectors) — a
quaternion rewrite is small and fixes drift. Keep it **outside** the C kernel: the
kernel stays a 6-double translational integrator, predictions stay deterministic and
cheap, and attitude is stepped by the app on a real-time clock exactly like the old
game (`main.c:5811-5846`). If schedule is tight, ship instantaneous pointing behind the
same `Attitude` trait first, with the finite-slew implementation as M+1; the UI/target
code is shared.

### 4.2 What to copy from the old game

1. **SAS target set and resolution**: the 7 `BURN_DIR_*` modes resolved in the local
   orbital frame of the current parent (`physics.c:513-551`), `NODE` = next unexecuted
   node's resolved HCI Δv.
2. **Controller law and constants**: `TAU=1.2 s`, `MAX_RATE=0.6 rad/s`, torque clamp,
   residual-spin damping when no target, anti-parallel special case
   (`physics.c:558-633`).
3. **Actuator model**: engine `a=T/m_wet` along the nose for manual burns; RCS
   translation `F_rcs/m`; no propellant consumption; `dv_used` as the gauge
   (`physics.h:21-24`, `physics.c:860-919,1354-1392`).
4. **Burn math**: `t_burn = |Δv|·m/T`; centered burn with the node at the mean-force
   midpoint; ignition at `node_time − t_burn/2`; cutoff at the planned end / Δv target
   (`physics.c:402-431,1745-1761`).
5. **Burn state fields**: `burning/burn_kind/burn_start/burn_start_mass/
   burn_duration/burn_target_dv/burn_dir/burn_result` map 1:1 onto a v2
   `BurnPhase`/`ActiveBurn` struct.
6. **Warp policy**: burn/RCS clamps rate to `[1, burn_warp_max]`, clamps the ladder
   index, intercepts the ignition start, and forces 0 at overlays/cutoff
   (`main.c:5950-5995`).
7. **AUTO BURN sequencing** (warp → SAS=NODE → FIRE mode → clear stale result →
   throttle display only → shutdown at completion) (`main.c:4958-5004,5902-5949`).
8. **Manual burn + throttle semantics** (throttle starts/stops a manual burn, burn
   follows the nose, prediction rebased while burning) (`main.c:5794-5809`).
9. **Orientational aids**: A.S.S. panel layout/status text, RCS 6-axis pad, engine
   telemetry (`ui.cpp:1749-1818`, HUD engine block in
   `docs/research/principia-ui-old-notes.md:498-510`).

### 4.3 What to redesign

1. **Quaternion + ω** instead of 3 basis vectors (single normalisation, no orthogonality
   drift, standard attitude math); nose axis fixed in the body frame (+Z).
2. **RCS translation in the BODY frame** (once attitude exists) with a config toggle for
   the old local-orbital-frame mapping; optional RCS torque for attitude authority.
3. **Ignition gate**: scheduled burns may only start inside `align_tol` of `burn_dir`;
   abort (or hold) outside `align_cutoff`; this is the KSP-like realism the old game
   lacks. Compute and show `ignition_lead = slew_time(nose→burn_dir) + margin`.
4. **Warp target = ignition start − lead** (old warps to `bstart` and relies on ignoring
   attitude); AUTO BURN waits for alignment at ≥1×.
5. **Attitude time base**: real-time (like old) so aiming works while paused; document
   that warp does not compress the slew, and cap warp at 1× during the final slew.
6. **Prediction stays attitude-free** on purpose: plan line = ideal centered burn with
   perfect pointing; live execution may differ by the alignment residual. Do not put
   attitude in the prediction kernel.
7. **A.S.S. OFF/Hold + Inertial target**: add `Off` (damping only) and an inertially
   fixed target (needed to hold a scheduled burn direction realistically); the old game
   has neither.
8. **No rewinds before attitude/save is complete**; if rewind comes back, snapshot the
   whole `ShipState`+attitude (old `physics.c:2238-2242` only restores bodies).

### 4.4 Burn / ignition / cutoff / warp sequence (recommended)

```
AUTO BURN / node fire:
 1. resolve node Δv from the live state (TNB→HCI)                    [as v2 resolve_node]
 2. t_burn = |Δv|·m/T ; bstart = node.burn_time − t_burn/2          [old physics.c:402-431]
 3. slew_lead = angular distance(nose, dir)/ω_eff + margin          [new]
 4. warp target = bstart − slew_lead ; warp rate ladder; while |t−target| large use
    the ladder, final frame clamped to the target (no overshoot)     [old main.c:5878-5901]
 5. at target: SAS = Inertial(dir) (or Node); hold warp ≥ 1×;
    attitude integrates on the real-time clock                       [old main.c:5811-5846]
 6. when angle_error ≤ align_tol (e.g. 0.5°): set_thrust(dir, T/m, |Δv|_remaining);
    mark node executed (at ignition, idempotent)                     [old physics.c:1625]
 7. burn: rate clamped to [1, burn_warp_max]; step in attitude-sized slices; keep the
    thrust direction inertial (no re-aim)                            [old main.c:5950-5979]
 8. cutoff on DV_REACHED / planned end / angle_error > align_cutoff; thrust_off;
    burn_result = completed; feedback "BURN complete" + rebase prediction
 9. AUTO BURN shutdown: throttle 0, warp 0, prediction dirty          [old main.c:5936-5946]

MANUAL burn:
 throttle > 0 → start manual burn (burn_dir = nose snapshot);
 each attitude slice: set_thrust(nose, T/m·throttle, 0);
 throttle = 0 → stop; force warp ≥ 1 while burning; rebase prediction each frame.
```

Notes: keep `dv_used` accounting in the slice loop (the kernel already accumulates it
per accepted step, `integrator.c:249-253`); `burn_start_mass` = current wet mass (constant
in this model, but keep the field for a future propellant model); `burn_target_dv` is the
cutoff; a failed alignment leaves the node armed (do not mark executed before ignition —
divergence from the old game, which marks executed at the burn start; the v2 requirement
is "no phantom/no silent skip", so mark executed only when thrust actually starts, and
keep re-trying while the user waits).

### 4.5 A.S.S. modes → gameplay mapping

| Mode | Direction (local orbital frame around parent) | Gameplay use |
|---|---|---|
| Prograde / Retrograde | `±v̂` | raise/lower Ap; default manual-flight mode (old default PROGRADE) |
| Radial in / out | `±r̂` | raise/lower Pe; deorbit/landing fine tune |
| Normal / anti-normal | `±ĥ` | plane changes / inclination |
| Node | `normalize(next unexecuted node's resolved HCI Δv)` | manual flying toward a planned node; AUTO BURN's default |
| Inertial(dir) | fixed HCI unit vector (new) | hold the scheduled burn direction; navball "target" |
| Off | none (spin damping only) | free rotation / RCS practice |

RCS pad (if implemented): 6 axes in the body frame (new) or local orbital frame (old
compatibility), `±1` per axis, opposite keys cancel, `F_rcs/m`; above warp 1 the old
game disables it (`main.c:5725`) — keep that gate.

---

## 5. Tests / acceptance for attitude + burn gameplay

Existing v2 baselines to keep green (attitude disabled / perfect pointing):
`crates/sim/tests/flight_m5.rs:196-242` (finite burn: `dv_used = 304.138 ± 0.5 m/s`,
prediction-vs-live < 1000 m), `:96-139` (plan == live), `crates/app/src/game.rs:504-535`
(auto-warp executes a node, `dv_used = 100 ± 0.5`), `crates/sim/tests/golden_m1.rs`
(burn delivered Δv < 0.5 m/s vs v1), `crates/astro/tests/golden_vectors.rs:157-...`
(`03_node_burn` TNB resolution).

New tests:

| # | Test | Assertion |
|---|---|---|
| A1 | SAS target resolution for all 7 modes at a known state | exact vectors; `NODE` = normalized resolved Δv; no target ⇒ `None` |
| A2 | 180° flip regression (old bug `physics.c:583-597`) | from prograde, select RETROGRADE, converge `angle_error < 0.5°` within 8 s; never "stuck prograde" |
| A3 | Slew law / limits | `|ω| ≤ max_rate`, implied torque ≤ `torque_max`, 180° flip from rest completes in 6.4 s ± 15 % (ship config), no overshoot > 1° |
| A4 | No-target damping | residual `|ω|` decays with time constant ~2 s; attitude stays fixed |
| A5 | Manual burn follows nose | throttle=1, SAS=prograde for 10 s at warp 1 ⇒ `dv_used ≈ 10·a·throttle`, final velocity direction within 1° of the nose history; Ap rises vs a coast |
| A6 | Ignition gate | node burn with nose 30° off ⇒ no thrust before `angle_error < align_tol`; once aligned, delivered `|Δv|` within 0.5 m/s (`DV_REACHED`) |
| A7 | Centered burn fidelity | node at T; with perfect alignment live final state vs ideal prediction < 1000 m (existing tolerance), mean-force time within ±0.5 s of T |
| A8 | AUTO BURN end-to-end | arm → warp stops at `bstart − lead` → align → burn → cutoff → warp 0, throttle 0; node executed exactly once; `burn_result` set; no phantom second burn on repeated warp; no stale-result cancel |
| A9 | Warp invariants | during burn `rate ∈ [1, burn_warp_max]`, `warp_index` clamped, sim time monotonic, no overshoot of `warp_target`, no rate jump after cutoff |
| A10 | Past-due node | a node whose `burn_time < now` still fires immediately (old `physics.c:1730-1744`), not silently skipped |
| A11 | RCS translation | `dv_used` rate = `F_rcs/m`; opposite keys cancel; RCS disabled at warp > 1 (or explicitly gated) |
| A12 | Determinism | fixed `real_dt` sequence + fixed inputs ⇒ identical `q,ω,dv_used` (≤1e-12); attitude never affects predictions (`predict` unchanged by attitude state) |
| A13 | Save/restore mid-burn | serialize at 50 % of a burn, reload, finish: final orbit within tolerance of an uninterrupted run; node not re-fired |
| A14 | Golden regression | attitude-off golden scenarios bit-identical to current outputs (no kernel change) |

Numeric tolerances: alignment ≤ 0.5° for ignition, cutoff Δv ≤ 0.5 m/s (or 0.1 %),
predicted-vs-live position ≤ 1000 m, `|ω|` cap and torque cap exact by construction,
sim-time monotonicity exact.

---

## 6. Pitfalls register (old → v2)

1. **Anti-parallel SAS bug** (`physics.c:583-597`): reproduce the fix; test A2 guards it.
2. **Scheduled burn ignores attitude**: accept as reference behaviour? For the v2 flight
   loop we recommend gating ignition (A6) and keeping the direction inertial — document
   the divergence from the old game.
3. **Stale burn result / AUTO BURN cancel** (`main.c:4979-4984,5914-5917`): model burn
   phases with explicit `Idle/Aligning/Igniting/Burning/Cutoff` instead of a single
   `burn_result` flag; test A8.
4. **AUTO BURN state not reset on teardown** (`docs/06-main-render-ui.md:438`): reset
   the machine on `GameState` creation.
5. **Past-due nodes silently skipped in v2** (`flight.rs:162-169`): fix per A10.
6. **`WarpToNext` targets the node time, not the ignition start** (`game.rs:345-370`):
   fix to `bstart − lead` (A7/A8).
7. **Manual throttle does not force time flow in v2** (`game.rs:180-183`): a manual burn
   must force rate ≥ 1 like the old burn clamp.
8. **No burn warp cap in v2** (`game.rs:190-192`): add `burn_warp_max` clamp + index
   clamp (A9).
9. **RCS checkbox is dead UI** (`hud.rs:130-133`, `game.rs:379-382`): either wire it or
   remove it until the physics exists.
10. **`isp`/`fuel` parsed but unused** (`data/src/config.rs:183-191`): keep, document as
    reserved; do not read `isp` for the burn model until propellant is implemented.
11. **Attitude must not enter the predictor** or golden numbers drift: keep the
    predictor's `run_until` attitude-free.
12. **Quaternion normalisation every step** (drift control) and the 180° special case
    in the controller are mandatory.

---

## Appendix A — equations quick reference

```
Engine accel (constant mass, unlimited propellant):
    a_engine = T / m_wet                                   [physics.c:405-414]

Burn duration (centered = non-centered):
    t_burn = |Δv| · m_wet / T                              [physics.c:402-431]

Centered burn window:
    bstart = node_t − t_burn/2 ; ignition node_t is mean-force point
    cutoff: t ≥ bstart + t_burn                            [physics.c:1745-1761]

Reaction wheel (old):
    I = 0.2 · m · r²   (floor 1 kg·m²)                      [physics.c:497]
    e = atan2(|f×t|, f·t) ; axis = normalize(f×t)
    ω_des = axis · e/TAU        (TAU = 1.2 s)              [physics.c:560,603]
    τ = I·(ω_des − ω) ; |τ| ≤ torque_max ; ω += τ/I·dt     [physics.c:604-609]
    |ω| ≤ MAX_RATE = 0.6 rad/s                             [physics.c:561,615-616]
    q ← normalize(q ⊗ exp(½·ω·dt))                         (quaternion redesign)
    no target: ω *= exp(−dt/2)                             [physics.c:611-613]

RCS translation (old):
    a_rcs = (F_rcs/m) · (x·v̂ + y·ĥ + z·r̂)                  [physics.c:884-919]

Burn Δv accounting:
    dv_used += (T/burn_start_mass)·h   (engine, per accepted step)
    dv_used += (F_rcs/m)·h·|cmd|       (RCS)                [physics.c:1354-1392]

Warp policy during burn:
    rate ∈ [1, burn_warp_max] ; warp_index clamped ; land exactly on bstart
                                                           [main.c:5950-5999]
```

## Appendix B — v2 target data/API sketch (no implementation code)

```rust
// crates/sim/src/attitude.rs
pub enum SasMode { Off, Prograde, Retrograde, Normal, Antinormal,
                   RadialIn, RadialOut, Node, Inertial([f64;3]) }
pub struct Attitude {
    pub q: [f64; 4],            // w,x,y,z body->HCI
    pub omega: [f64; 3],        // HCI rad/s
    pub moi: f64, pub torque_max: f64, pub max_rate: f64,
    pub mode: SasMode, pub target: Option<[f64; 3]>,
    pub angle_error: f64, pub aligned: bool,
}
impl Attitude {
    pub fn nose(&self) -> [f64; 3];
    pub fn set_mode(&mut self, m: SasMode);
    pub fn step(&mut self, sim: &Simulation, real_dt: f64, plan: &Plan) -> AttitudeTelemetry;
}

// crates/sim/src/flight.rs
pub enum BurnPhase { Idle, WarpToIgnition, Aligning { deadline: f64 },
                     Burning { node: usize, end: f64, dv_target: f64 },
                     Cutoff }
pub struct IgnitionPolicy { pub align_tol: f64, pub align_cutoff: f64,
                            pub lead_margin_s: f64 }
pub fn run_until_with_attitude(sim: &Simulation, flight: &mut Flight,
                               att: &mut Attitude, target: f64) -> SimResult<RunOutcome>;

// crates/ui/src/model.rs
pub enum Command { /* existing */ SetSasMode(SasMode), AutoBurn, ToggleAttitudeRcs }
pub struct GameHud { /* existing */ sas_mode: SasMode, angle_error_deg: f64,
                     angular_rate: f64, aligned: bool, burn_phase: BurnPhase,
                     burn_dv_target: f64, burn_dv_delivered: f64,
                     ignition_countdown: f64, auto_burn_phase: u8,
                     rcs_translation: [i8; 3] }
```

C ABI: unchanged for the recommended design. If the kernel ever owns attitude:
`pc_ship_state` gains `att[4]`, `angvel[3]`; `pc_sim_set_sas(mode, dir)`; `pc_body_desc`
gains `torque`, `rcs_thrust`; that is a breaking ABI change (`PC_ABI_VERSION`), so it is
deferred.
