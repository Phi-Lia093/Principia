# MechJeb2 — Smart A.S.S. / Attitude / Node Execution / Thrust / Warp — Reference Notes

Source: `D:\toolchains\MechJeb2-reference`, commit `2863190` (merge PR #2886, "loc/older-es-fr-ru").
Read-only analysis; no repo files were modified.

**Important structural finding:** in this commit the control *logic* still lives in `MechJeb2/*.cs`, but the
*window layout* no longer lives in `MechJeb2/MechJebModule*Window.cs`. Those files are now thin `DisplayModule`
shells (title, icon, open state, saved window rect), and every widget is built in the in-repo KodeKit/uGUI
front-end under `MechJeb2.UI/src/*View.cs` (`SmartASSView.cs`, `NodeEditorView.cs`, `ManeuverPlannerView.cs`,
`WarpHelperView.cs`, `AttitudeAdjustmentView.cs`, `AttitudeControllerPanels.cs`). See the split explained in
`MechJeb2/DisplayModule.cs:16-19` (`LogicModuleName`) and `MechJeb2/MechJebModuleSmartASSWindow.cs:5-20`.
All UI statements below are therefore cited from the `*View.cs` files, and all control-logic statements from
`MechJeb2/`.

Conventions used in these notes:
- "MJ axis order" = `(pitch, roll, yaw)` — this is the component order of `Vector3d AxisControl`,
  `ActuationControl` and `OmegaTarget` after storage, even though the setter *arguments* are `(pitch, yaw, roll)`.
  See `MechJeb2/MechJebModuleAttitudeController.cs:52-54,173-179` (footgun worth reproducing carefully).
- `fixedDeltaTime` = KSP physics tick (`TimeWarp.fixedDeltaTime`), normally 0.02 s, 1/2/3/4× under physics warp.
- "rails / on-rails warp" = KSP `TimeWarp.Modes.HIGH` (vessel not physically simulated); "physics warp" =
  `TimeWarp.Modes.LOW`. `MuUtils.PhysicsRunning()` is exactly `LOW || CurrentRateIndex == 0`
  (`MechJeb2/MuUtils.cs:93`).

---

# 0. Architecture at a glance

- `MechJebCore` owns one instance of each module as a field (`MechJeb2/MechJebCore.cs:37-58`), including
  `Attitude` (`:39`), `Thrust` (`:41`), `Warp` (`:43`), `RCS` (`:44`), `Node` (`:47`), `SmartASS` (`:57`),
  `VesselState` (`:60`).
- Every module is a `ComputerModule` with:
  - a `UserPool Users` — the pool is how "engaged" is expressed; adding any user sets `Enabled = true`,
    removing the last user sets `Enabled = false` (`MechJeb2/ComputerModule.cs:86-96,349-381`).
  - an integer `Priority` (`MechJeb2/ComputerModule.cs:27-28`); `CompareTo` sorts ascending by priority
    (`:41`), and `GetComputerModules<T>()` caches `OrderBy(m => m)` (`MechJeb2/MechJebCore.cs:349-355`).
    Used priorities: Warp 100 (`MechJeb2/MechJebModuleWarpController.cs:16`),
    Thrust 200 (`MechJeb2/MechJebModuleThrustController.cs:25`), RCS 600
    (`MechJeb2/MechJebModuleRCSController.cs:66`), Attitude 800
    (`MechJeb2/MechJebModuleAttitudeController.cs:137`). SmartASS/Node/ManeuverPlanner are 0 (default).
- Tick model (this is the "loop" a standalone must reproduce):
  1. **FixedUpdate** (physics tick): `VesselState.Update()` runs first (`MechJeb2/MechJebCore.cs:590-592`), then
     every enabled module's `OnFixedUpdate()` in ascending priority, `Staging` last
     (`MechJeb2/MechJebCore.cs:604-638`).
  2. **Drive** (`OnFlyByWire(FlightCtrlState s)`, once per physics tick after the vessel computed its controls):
     `VesselState.Update()` again (idempotent per tick) then every enabled module's `Drive(s)` in ascending
     priority (`MechJeb2/MechJebCore.cs:1237-1250,1288-1317`). Higher priority = later = wins on the shared
     `s.pitch/roll/yaw/mainThrottle/X/Y/Z` fields. NaN/range scrubbing afterwards
     (`MechJeb2/MechJebCore.cs:1319-1338`).
  3. **Update** (render frame): every enabled module's `OnUpdate()`
     (`MechJeb2/MechJebCore.cs:773-786`).
- The "control buses" are three shared resources with user pools:
  attitude (`Core.Attitude`), throttle (`Core.Thrust`), RCS group/translation (`Core.RCS`, which has *two* pools,
  `Users` for "keep RCS group on / attitude RCS" and `VelocityUsers` for translation PID:
  `MechJeb2/MechJebModuleRCSController.cs:71-80`), plus the warp controller (a singleton service, not pooled).
- SmartASS, node executor, docking, landing, ascent etc. are all *users* of these buses; when one takes a bus,
  another sees "someone else is in control" and steps aside (`MechJeb2/MechJebModuleSmartASS.cs:141-177`).

---

# 1. Gameplay loop implied by the modules

The intended loop, as encoded by SmartASS + ManeuverPlanner + NodeExecutor + WarpHelper + WarpController:

1. **Plan.** The player picks an operation from the Maneuver Planner (circularize, change Ap/Pe, plane change,
   transfer, …), which turns it into `ManeuverParameters(dV, UT)` and places a KSP `ManeuverNode`
   (`MechJeb2/MechJebModuleManeuverPlanner.cs:151-164`; operation list `:18-22`; e.g. circularize
   `MechJeb2/Maneuver/OperationCircularize.cs:23-29`). "Create and execute" places the node and immediately
   hands it to the executor (`MechJeb2/MechJebModuleManeuverPlanner.cs:128-144`).
2. **Edit.** The Maneuver Node Editor edits the node in its own orbital frame: three components
   Prograde / Radial+ / Normal+ (`MechJeb2/MechJebModuleNodeEditor.cs:12-24,44-50,83-87`), plus time shift,
   snap-to-apsis/AN/DN, and merge-next-node (`:52-60,89-97,122-174`). The frame is the node's
   `DeltaVToManeuverNodeCoordinates` frame, i.e. (radial, normal, prograde) — note the field write order in
   `MechJeb2/MechJebModuleNodeEditor.cs:85` is `Vector3d(radialPlus, normalPlus, prograde)`.
3. **Warp to the node** (either automatically or by hand):
   - auto: executor states `INITIAL_WARP` → `WARPING` (see §4.4);
   - manual: Warp Helper with `Target = maneuver node`, optional lead time
     (`MechJeb2/MechJebModuleWarpHelper.cs:55-59,197-207`).
4. **Point at the burn.** Either the executor (`SetAttitude` → `AttitudeTo(...INERTIAL_COT...)`,
   `MechJeb2/MechJebModuleNodeExecutor.cs:493-494`) or the player's SmartASS `NODE` target
   (`MechJeb2/MechJebModuleSmartASS.cs:209-212`), which is the same `MANEUVER_NODE` reference frame.
5. **Ignite** at `node.UT − halfBurnTime` (stock: `node.UT` is the *centre* of the burn;
   `MechJeb2/MechJebModuleNodeExecutor.cs:635-648,674-798`), throttle driven as a Δv-budget taper
   (`MechJeb2/MechJebModuleThrustController.cs:300-323`).
6. **Adjust during the burn**: nothing re-plans. The executor keeps re-reading the *remaining* node Δv
   (`GetBurnVector(orbit).magnitude`) every tick and keeps the throttle proportional to it
   (`MechJeb2/MechJebModuleNodeExecutor.cs:467-490,650-656`). There is no closed-loop correction of the
   planned burn and no re-centering of the burn window; a late ignition stays late.
7. **Cut off / next node.** Engine burns end by the remaining Δv collapsing (throttle floor 0.01) and then the
   node is discarded once the burn axis drifts >90° from the node direction; RCS burns end at 0.1 m/s residual or
   a 1 s stall. `ALL_NODES` mode then re-inits on the next node; otherwise the executor aborts
   (throttle off, attitude released, warp to 1×) (`MechJeb2/MechJebModuleNodeExecutor.cs:496-570`).
8. **Circularization** is *not* an executor feature. It is a planner operation that creates a node
   (`MechJeb2/Maneuver/OperationCircularize.cs:23-29`), executed like any other node. Likewise the executor is
   node-agnostic: it only ever flies `maneuverNodes[0]`.

So the game loop is: **edit/plan an impulse node → time-warp to a lead window → point → finite burn centered on
the node → discard node → repeat**, with Smart A.S.S. as the manual "point at X" primitive and Warp Helper as the
manual "warp to X" primitive. Burns are effectively blind/open-loop w.r.t. the plan; only the Δv counter is closed
loop.

---

# 2. Smart A.S.S. panel

## 2.1 Module / window / persistence

- Logic module `MechJebModuleSmartASS : ComputerModule`, constructed `Enabled = true` (runs all flight)
  (`MechJeb2/MechJebModuleSmartASS.cs:10,131`). The window is a separate `DisplayModule` whose
  `LogicModuleName = nameof(MechJebModuleSmartASS)` (`MechJeb2/MechJebModuleSmartASSWindow.cs:6-20`).
- Persisted (ConfigNode attribute `Persistent(pass = Pass.LOCAL)` = per-vessel):
  `mode` (default `ORBITAL`), `target` (default `OFF`), `srfHdg=90`, `srfPit=90`, `srfRol=0`,
  `srfVelYaw=0`, `srfVelPit=0`, `srfVelRol=0`, `rol=0`, `advReference=SUN`, `advDirection=DOWN`,
  `forceRol=false`, `forcePitch=true`, `forceYaw=true`, `smoothControl=false`, `degreesPerSecond=10` (min 0)
  — `MechJeb2/MechJebModuleSmartASS.cs:63-112`. Persisted global: `autoDisableSmartASS=true`
  (`:105-106`).
- On load, a non-OFF saved target is re-engaged without resetting the PID: `if (target != Target.OFF) Engage(false)`
  (`MechJeb2/MechJebModuleSmartASS.cs:133-138`).
- Window open state/position are persisted by `DisplayModule` (`Vector4 WindowVector`, global)
  (`MechJeb2/DisplayModule.cs:59-69`).

## 2.2 Modes

`enum Mode { ORBITAL, SURFACE, TARGET, ADVANCED, AUTO }` (`MechJeb2/MechJebModuleSmartASS.cs:12-19`).
Mode only selects *which target buttons the window shows* — it does not change the control law
(`MechJeb2.UI/src/SmartASSView.cs:194-196`: "navigation: the mode only changes which targets the window shows").
The mode tab bar offers only the first four (`MechJeb2.UI/src/SmartASSView.cs:181`); `AUTO` has no panel
(every `LazyPanel` checks one of the four modes, `:199,211,223,239`) and is effectively vestigial/reachable only
from saved state or code. There are two label sets: 3-letter pills `#MechJeb_SmartASS_button1..5`
("OBT/SURF/TGT/ADV/AUTO", `MechJeb2/MechJebModuleSmartASS.cs:52`; cfg `Localization/en-us.cfg:806-810`) and the
long script names `#MechJeb_SmartASS_button6..10` ("Orbit/Surface/Target/Advanced/Auto",
`MechJeb2/MechJebModuleSmartASS.cs:54`; cfg `Localization/en-us.cfg:811-815`).

## 2.3 Targets — full table (enum order is the persisted order)

`enum Target` (`MechJeb2/MechJebModuleSmartASS.cs:21-46`), 23 values. Pill text = `#MechJeb_SmartASS_button{11+index}`
(`MechJeb2/MechJebModuleSmartASS.cs:56, UI src/SmartASSView.cs:33`), script name =
`#MechJeb_SmartASS_button{34+index}` (`:58`), cfg lines `Localization/en-us.cfg:816-838` and `:839-861`.

| # | Target | Pill (cfg) | Script name | Mode tab (`Target2Mode`, :48) | Reference frame | Local direction in frame |
|---|---|---|---|---|---|---|
| 0 | OFF | OFF | Off | ORBITAL | — (deactivates) | — |
| 1 | KILLROT | KILL\nROT | Kill Rotation | ORBITAL | INERTIAL | attitude = `LookRotation(vessel.up, −vessel.forward)` |
| 2 | NODE | NODE | Node | ORBITAL | MANEUVER_NODE | forward |
| 3 | SURFACE | SURF | Surface | SURFACE | SURFACE_NORTH | explicit hdg/pitch/roll quaternion, no engage on click |
| 4 | PROGRADE | PRO\nGRAD | Prograde | ORBITAL | ORBIT | forward |
| 5 | RETROGRADE | RETR\nGRAD | Retrograde | ORBITAL | ORBIT | back |
| 6 | NORMAL_PLUS | NML\n+ | Normal+ | ORBITAL | ORBIT | left |
| 7 | NORMAL_MINUS | NML\n- | Normal- | ORBITAL | ORBIT | right |
| 8 | RADIAL_PLUS | RAD\n+ | Radial+ | ORBITAL | ORBIT | up |
| 9 | RADIAL_MINUS | RAD\n- | Radial- | ORBITAL | ORBIT | down |
| 10 | RELATIVE_PLUS | RVEL\n+ | Relative Velocity+ | TARGET | RELATIVE_VELOCITY | forward |
| 11 | RELATIVE_MINUS | RVEL\n- | Relative Velocity- | TARGET | RELATIVE_VELOCITY | back |
| 12 | TARGET_PLUS | TGT\n+ | Target+ | TARGET | TARGET | forward |
| 13 | TARGET_MINUS | TGT\n- | Target- | TARGET | TARGET | back |
| 14 | PARALLEL_PLUS | PAR\n+ | Parallel+ | TARGET | TARGET_ORIENTATION | forward |
| 15 | PARALLEL_MINUS | PAR\n- | Parallel- | TARGET | TARGET_ORIENTATION | back |
| 16 | ADVANCED | ADV | Advanced | ADVANCED | `advReference` (user) | `Vector6.Directions[advDirection]` (user) |
| 17 | AUTO | AUTO | Auto | AUTO | — | — |
| 18 | SURFACE_PROGRADE | SVEL\n+ | Surface Velocity+ | SURFACE | SURFACE_VELOCITY | explicit quaternion (see §2.4d) |
| 19 | SURFACE_RETROGRADE | SVEL\n- | Surface Velocity- | SURFACE | SURFACE_VELOCITY | explicit quaternion +180° pitch/roll |
| 20 | HORIZONTAL_PLUS | HVEL\n+ | Horizontal Velocity+ | SURFACE | SURFACE_HORIZONTAL | forward |
| 21 | HORIZONTAL_MINUS | HVEL\n- | Horizontal Velocity- | SURFACE | SURFACE_HORIZONTAL | back |
| 22 | VERTICAL_PLUS | UP | Up | SURFACE | SURFACE_NORTH | up |

`Target2Mode`/`TargetIsMode` arrays: `MechJeb2/MechJebModuleSmartASS.cs:48-50`. Tooltips per pill exist in cfg
(`Localization/en-us.cfg:1565-1584`), e.g. `#MechJeb_SmartASS_button15_tooltip = Point along the orbital velocity.`

## 2.4 Engage / disengage / auto-disable state machine

`Engage(bool resetPID = true)` (`MechJeb2/MechJebModuleSmartASS.cs:194-353`) does, for the current target:

1. **OFF** → `Core.Attitude.AttitudeDeactivate()` which clears *every* attitude user and KILLROT
   (`:201-203`, `MechJeb2/MechJebModuleAttitudeController.cs:401-406`), then returns.
2. **KILLROT** → set `Core.Attitude.AttitudeKillRot = true`; target attitude = current attitude
   (`Quaternion.LookRotation(vessel.up, -vessel.forward)` = "keep the DCoM-relative attitude"), reference
   `INERTIAL` (`:204-208`). The attitude controller then re-aims at the *live* attitude each tick
   (`MechJeb2/MechJebModuleAttitudeController.cs:487-492`), which is what makes it a rate damper.
3. Otherwise compute a `direction` in a `reference` **or** an explicit `attitude` (table above, `:209-297`).
4. If `forceRol && direction != 0`: replace the direction target by an explicit attitude
   `Quaternion.LookRotation(direction, world_up) * AngleAxis(−rol, forward)` and clear direction
   (`:299-303`). (Roll is therefore "forced" by constructing a full attitude, not by an extra roll loop.)
5. Store `targetDirection`, `targetAttitude`, `targetReference` (`:305-308`).
6. Call `Core.Attitude.AttitudeTo(direction|attitude, reference, this)` (`:336-348`) — this adds SmartASS to
   `Attitude.Users` (i.e. engages the controller), sets the reference + target quaternion and sets
   `AxisControl` (all three axes by default).
7. If the target is a surface-angle target (`ShowsSurfaceAngles`), re-apply `SetAxisControl(forcePitch,
   forceYaw, forceRol)` (`:188-192,350`) because `AttitudeTo` reset the axis mask.
8. `if (resetPID) Core.Attitude.Controller.Reset()` (`:352`). UI `+/-/--/++` buttons and the kOS setters call
   `Engage(false)` so the PID keeps its state while nudging angles (`MechJeb2.UI/src/SmartASSView.cs:90-94`;
   `MechJebKos/SmartASSBinding.cs:141-146`).

Per-tick housekeeping (`OnFixedUpdate`, `MechJeb2/MechJebModuleSmartASS.cs:355-427`):
- If `target != OFF` but SmartASS is no longer in `Attitude.Users` (lost target/node, another autopilot cleared
  the pool), the target is reset to `OFF` (`:359-362`).
- `CheckOtherUsers()` (`:164-177`): if any *other* module is in `Attitude.Users`, SmartASS reports
  `OtherUsersControlAttitude` (the window shows an AUTO bar) and — if `autoDisableSmartASS` — sets
  `target = OFF` and removes itself, so it does not spring back to life when the other autopilot finishes
  (`:141-177`).
- If other users *left* while SmartASS still has a target, it re-engages automatically (`:366-370`).
- `AttitudeHeldByOthers()` is a "right now, without side effects" variant (`:150-160`).

## 2.5 Reference frames — exact construction and singularities

`AttitudeGetReferenceRotation(reference)` returns a rotation R_such that world vector = R * local vector
(`MechJeb2/MechJebModuleAttitudeController.cs:200-282`). Vessel-state inputs (all in `VesselState.Update`,
`MechJeb2/VesselState.cs:629-668`):

- `Up` = normalized orbital position from the body centre (`VesselState.cs:644`)
- `OrbitalVelocity` = `vessel.obt_velocity` (`:633`)
- `SurfaceVelocity` = orbital velocity − body rotation velocity at CoM (`:656`)
- `North`/`East` = `vessel.north` / `vessel.east` (`:649-650`)
- `Forward` = `vessel.GetTransform().up` (KSP control-point forward is transform.up) (`:651`)
- `RotationSurface` = `Quaternion.LookRotation(North, Up)` (`:652`)
- `RadialPlus` = `Exclude(OrbitalVelocity, Up)` = Up minus its velocity component, normalized (`:666`)
- `NormalPlus` = `−Cross(RadialPlus, OrbitalVelocity.normalized)` (`:668`)
- `ThrustForward` = normalized net thrust direction (`:367`, computed in engineering analysis)

(Note on `Vector3d.Exclude(a, b)`: KSP semantics are "component of **b** perpendicular to **a**", which is why
`Exclude(OrbitalVelocity, Up)` is radial and `Exclude(Up, OrbitalVelocity)` is horizontal — both usages in
`VesselState.cs:660-668` are consistent with that.)

| Reference | R formula | Source |
|---|---|---|
| INERTIAL | identity | :217-219 (no case) |
| INERTIAL_COT | `FromToRotation(ThrustForward, Forward)` (rotation that maps thrust axis to control forward) | :219-221 |
| ORBIT | `LookRotation(OrbitalVelocity, Up)` | :222-224 |
| ORBIT_HORIZONTAL | `LookRotation(Exclude(Up, OrbitalVelocity), Up)` | :225-227 |
| SURFACE_NORTH | `RotationSurface = LookRotation(North, Up)` | :228-230 |
| SURFACE_NORTH_COT | `FromToRotation(ThrustForward, Forward) * RotationSurface` | :231-234 |
| SURFACE_VELOCITY | `LookRotation(SurfaceVelocity, Up)` | :235-237 |
| TARGET | `fwd = normalize(targetPos − vesselPos)`; `up = Cross(fwd, NormalPlus)`; `LookRotation(fwd, up)` | :238-243 |
| RELATIVE_VELOCITY | `fwd = normalize(RelativeVelocity)`; `up = Cross(fwd, NormalPlus)`; `LookRotation` | :244-249 |
| TARGET_ORIENTATION | if `Target.CanAlign`: `LookRotation(target.forward, target.up)`; else `LookRotation(target.up, target.right)` (target = target part's transform) | :250-256 |
| MANEUVER_NODE | `fwd = node.GetBurnVector(Orbit)`; `up = Cross(fwd, NormalPlus)`; `LookRotation` | :257-262 |
| MANEUVER_NODE_COT | as MANEUVER_NODE, then `FromToRotation(ThrustForward, Forward) *` | :263-269 |
| SUN | `up = CoM − Sun.position`; `fwd = Cross(−baseOrbit.GetOrbitNormal(), up)` where baseOrbit = main body's orbit (or vessel's if orbiting the Sun) | :270-275 |
| SURFACE_HORIZONTAL | `LookRotation(Exclude(Up, SurfaceVelocity), Up)` | :276-278 |

Note `RelativeVelocity` = `Vessel.orbit.GetVel() − TargetOrbit.GetVel()` (`MechJeb2/MechJebModuleTargetController.cs:186`),
and `MANEUVER_NODE` needs `patchedConicSolver.maneuverNodes.Count > 0`
(`MechJeb2/MechJebModuleAttitudeController.cs:192-194`).

Singularity handling (critical to reproduce):
- `ReferenceAvailable()` gates TARGET/TARGET_ORIENTATION/RELATIVE_VELOCITY/MANEUVER_NODE; if unavailable, the
  controller calls `AttitudeDeactivate()` and returns identity (`MechJeb2/MechJebModuleAttitudeController.cs:181-209`).
- `Frame(reference, fwd, up)` (`:295-315`) keeps a **per-reference "last good frame"** array (`:284-293`):
  - zero `fwd` → return last frame for that reference;
  - `Cross(fwd, up)` ~ 0 (up parallel to fwd) → use the last frame's `up`;
  - still degenerate → use the last frame's `right`;
  - otherwise cache `LookRotation(fwd, up)`.
- `DirectionTracker`-based controllers additionally clamp per-axis Euler errors to ±π
  (`MechJeb2/AttitudeControllers/DirectionTracker.cs:33-35,54-56`).
- `BetterController.NoseError` explicitly handles "target behind the nose" by freezing the swing axis when the
  nose error exceeds 175° (`MechJeb2/AttitudeControllers/BetterController.cs:44-45,432-451`).
- `AttitudeTo(direction,...)` derives the roll hint from the *previous* target's `up` (`MechJeb2/MechJebModuleAttitudeController.cs:336-347`),
  so direction targets are roll-stable across ticks even as the direction drifts.

## 2.6 What each target actually commands (for reimplementation)

Given `R = AttitudeGetReferenceRotation(reference)`, the commanded world attitude is
`Q_cmd = R * Q_local` where `Q_local = LookRotation(direction_local, up_local)`; the controller's target pointing
vector is `R * Q_local * forward` (`MechJeb2/MechJebModuleAttitudeController.cs:409-420,457-460`).

- Orbital targets only ever use local directions `forward|back|left|right|up|down` against R = ORBIT,
  where ORBIT's forward is prograde, "up" is radial-out, "left" is normal+ (enum comment
  `MechJeb2/MechJebModuleAttitudeController.cs:15`; `NORMAL_PLUS`=left etc.
  `MechJeb2/MechJebModuleSmartASS.cs:227-242`). Derivation of normal±: with
  `LookRotation(fwd=v, up=Up)`, right = `Cross(up, fwd)` (Unity), so left = `−Cross(Up, v)` =
  `−Cross(RadialPlus, v)` = `NormalPlus` (`MechJeb2/VesselState.cs:668`) — i.e. the code is self-consistent.
- The surface-angle targets (`SURFACE`, `SURFACE_PROGRADE`, `SURFACE_RETROGRADE`) command a whole quaternion:
  - `SURFACE`: `Q = Yaw(srfHdg, up) * Pitch(−srfPit, right) * Roll(−srfRol, forward)` in SURFACE_NORTH
    (`MechJeb2/MechJebModuleSmartASS.cs:213-218`);
  - `SURFACE_PROGRADE`: `Q = Roll(−srfVelRol) * Pitch(−srfVelPit) * Yaw(srfVelYaw)` in SURFACE_VELOCITY
    (`:271-276`); RETROGRADE adds +180° to roll and pitch (`:277-282`).
  - Semantics: the quaternion is a *delta* from the reference frame's forward (so the angles are "offset from
    prograde/surface velocity"), which is why the UI's "CUR" buttons read `VesselState.Roll / AoA / −AoS`
    (`MechJeb2.UI/src/SmartASSView.cs:133-138`).
- `KILLROT` = zero-rate hold, not zero-attitude: target = current attitude in INERTIAL, re-sampled every tick
  (`MechJeb2/MechJebModuleSmartASS.cs:204-208`, `MechJeb2/MechJebModuleAttitudeController.cs:487-492`).
- `forceRol` (`#MechJeb_SmartASS_checkbox3` "Force roll", cfg `Localization/en-us.cfg:873`) turns a
  direction target into a full attitude with the nose at `direction` and roll = `rol` degrees about the target
  forward (`MechJeb2/MechJebModuleSmartASS.cs:299-303`).
- `forcePitch`/`forceYaw`/`forceRol` are axis masks only for the surface-angle targets; they are applied after
  every `AttitudeTo` by `ApplySurfaceState()` (`:188-192,350,424-425`).

## 2.7 "Smooth control" (surface targets only)

Enabled only when `mode == SURFACE && target ∈ {SURFACE, SURFACE_PROGRADE, SURFACE_RETROGRADE}`
(`MechJeb2/MechJebModuleSmartASS.cs:179-184`). On engage, the current *commanded* direction/attitude is seeded
from the vessel's actual orientation in that reference frame, so the first command does not jump
(`:310-340`). Each fixed tick, the commanded direction/attitude is moved toward the target by at most
`degreesPerSecond * fixedDeltaTime` degrees (slerp with `step = clamp01(delta/angularDistance)`, snapping when
within 0.01°), and that interpolated value is fed to `AttitudeTo` (`:384-426`). This is a *command* slew limiter,
independent of the controller's own rate limits. UI: `Smooth Control:` toggle + field + `°/s`
(`MechJeb2.UI/src/SmartASSView.cs:142-148`) — note this row's labels are hard-coded English, not localized
except the `EXECUTE` button key.

## 2.8 UI layout (Smart A.S.S. window), widget by widget

From `MechJeb2.UI/src/SmartASSView.cs` (KodeKit), min width 180 (`:25`).

Top row — one uniform 3-column grid of target "tiles" (`:188-192`):
- `OFF` (tile, key `#MechJeb_SmartASS_button11`), `KILL\nROT` (`button12`), `NODE` (`button13`, only shown when
  `vessel.patchedConicsUnlocked()` `:36,192`).
- Tiles are buttons labelled by the pill key, selected-state role when active (`:177`), and several carry a
  navball-marker glyph (§2.3 table order: normal+, radial-in, prograde, radial-out, normal−, retrograde in the
  OBT compass; surface prograde/retrograde in SURF; none in TGT) (`:155-179,202-207`).

Then `Mode:` header (`#MechJeb_SmartASS_label1`) and a 4-tab segmented control
`OBT / SURF / TGT / ADV` (`:194-196`).

- **ORBITAL** panel: a 6-cell "compass" cross laid out like the navball — N = `NORMAL+`, W = `RADIAL−`,
  centre = `PROGRADE`, E = `RADIAL+`, S = `NORMAL−`, SE = `RETROGRADE` (`:199-209`).
  Then the ForceRoll row: `[x] Force roll : [rol] °` (`:48-61`).
- **SURFACE** panel: 3×3 grid of `SURFACE_PROGRADE`, `SURFACE_RETROGRADE`, `SURFACE` (this tile does **not**
  engage on click, `:216`), `HORIZONTAL+`, `HORIZONTAL−`, `VERTICAL+` (`:211-221`); then
  - HDG/PIT/ROL rows for `target == SURFACE` (`:119-129`), and
  - ROL/PIT/YAW rows (relative to surface velocity) for SVEL± (`:131-139`).
  Each angle row = `[force-axis checkbox] LABEL [field] ° [--][−][+][++] [extra buttons]`
  (`:74-104`): the checkbox is `forceYaw`/`forcePitch`/`forceRol`; `--`/`++` step by 10
  (`LARGE_INCREMENT = 10`, `MechJeb2/MechJebModuleSmartASS.cs:119`), `−`/`+` step by 1 or 5 when
  `MODIFIER_KEY` is held (`MechJeb2.UI/src/SmartASSView.cs:88-98`); extras are `0`, `90`, `180`, or `CUR`
  (reads the live `Roll`, `AoA`, `−AoS`) (`:123-138`). All of these re-engage with `Engage(false)`.
  - Then the smooth-control row and `EXECUTE` (`#MechJeb_SmartASS_button58`) (`:142-148`).
- **TARGET** panel: 3×3 `TGT+`, `RVEL+`, `PAR+` / `TGT−`, `RVEL−`, `PAR−`, then ForceRoll; if no target it shows
  `Please select a target` (`#MechJeb_SmartASS_label2`) and hides the grid (`:223-237`).
- **ADVANCED** panel: `Reference:` header (`label3`) + combo box over **raw enum names** of `AttitudeReference`
  (`INERTIAL, INERTIAL_COT, ORBIT, ORBIT_HORIZONTAL, SURFACE_NORTH, SURFACE_NORTH_COT, SURFACE_VELOCITY, TARGET,
  RELATIVE_VELOCITY, TARGET_ORIENTATION, MANEUVER_NODE, MANEUVER_NODE_COT, SUN, SURFACE_HORIZONTAL`,
  `MechJeb2/MechJebModuleAttitudeController.cs:11-27`; `MechJeb2/MechJebModuleSmartASS.cs:60-61`);
  `Direction:` header (`label4`) + combo over raw `Vector6.Direction` names
  `FORWARD, BACK, UP, DOWN, RIGHT, LEFT` (`MechJeb2/Vector6.cs:11-13`); ForceRoll; `EXECUTE` which sets
  `target = ADVANCED` and engages (`MechJeb2.UI/src/SmartASSView.cs:239-251`). The ADV combos do not auto-engage.
- **AUTO state**: when another module holds the attitude bus, the body stays visible but non-interactable and a
  warning status bar shows a badge `AUTO` (`#MechJeb_SmartASS_button57`) plus either
  `<<1>> is in control` (`#MechJeb_NewUI_InControl`, cfg `Localization/en-us.cfg:1612`) or
  `Another autopilot is in control` (`#MechJeb_NewUI_OtherInControl`, cfg `:1613`), where `<<1>>` is the user's
  window name (`MechJeb2.UI/src/GuidanceUi.cs:185-201,218-232`; `MechJeb2.UI/src/SmartASSView.cs:253-255`).

Window title: `Smart A.S.S.` (`#MechJeb_SmartASS_title`, cfg `Localization/en-us.cfg:802`); in "edu mode"
`Smart A.C.S.` (`#MechJeb_SmartACS_title`, cfg `:804`) (`MechJeb2/MechJebModuleSmartASSWindow.cs:14-19`).

## 2.9 Status / error text in SmartASS

SmartASS itself has almost no status text — its "state" *is* the target button that is lit plus the AUTO bar:
- AUTO bar (above), the only in-window status/error surface.
- `Steering error` info item (`#MechJeb_SteeringError`, `MechJeb2/MechJebModuleAttitudeController.cs:42-44`;
  value = `AttitudeAngleFromTarget()`, `:409-412,424`) — this is how the player sees "am I on target".
- The legacy IMGUI SmartASS had richer status/tooltips, but in this commit only these keys remain
  (`#MechJeb_SmartASS_button*_tooltip`, `Localization/en-us.cfg:1565-1584`).
- Action-group failure text: `#MechJeb_LogError_msg1`
  ("MechJeb couldn't find MechJebModuleSmartASS for orbital control via action group.")
  (`MechJeb2/MechJebCore.cs:178-183`; cfg `Localization/en-us.cfg:17`).

## 2.10 Keyboard / action-group integration

There are no hard-coded key handlers for SmartASS. Integration is via KSP **action groups** (`[KSPAction]`
attributes on `MechJebCore` methods), which the player binds to keys/custom action groups in KSP's UI:

- `#MechJeb_OrbitPrograde`, `OrbitRetrograde`, `OrbitNormal`, `OrbitAntinormal`, `OrbitRadialIn`,
  `OrbitRadialOut`, `OrbitKillRotation`, `DeactivateSmartACS` (`MechJeb2/MechJebCore.cs:110-132`; cfg
  `Localization/en-us.cfg:1516-1523`).
- Each handler calls `EngageSmartASSOrbitalControl(target)` (`MechJeb2/MechJebCore.cs:158-184`), which forces the
  master core's `SmartASS.mode = ORBITAL`, sets `target`, then `Engage()` (`:173-176`). Note this means the action
  groups cannot select surface/target/advanced directions.
- There are also action groups for Land somewhere / Land at KSC / PANIC / Translatron (`:134-215`).
- Window keyboard shortcuts are a *separate*, opt-in system: every menu window is a toggle action in KodeKit's
  shared shortcut registry, persisted in MJ global settings; **no chord is bound by default**
  (`MechJeb2.UI/src/WindowShortcuts.cs:11-20,131-138`). Window toggles use ids `window:<ModuleTypeName>`
  (`:32-33`).
- Scripting: kOS exposes the same object (`MechJebKos/SmartASSBinding.cs`), with guards that mirror the window:
  `TARGET` set engages; `ENGAGE` re-engages; changing an angle while steering re-engages immediately;
  `AUTODISABLE`; `SMOOTHCONTROL` only valid for the three surface targets; throws
  "Another MechJeb module controls the attitude (SmartASS shows AUTO); SmartASS can't engage now."
  (`MechJebKos/SmartASSBinding.cs:27-29,148-211`). Mode is derived from the target via `Target2Mode`
  (`:175`), and the target→reference map is spelled out at `:191-211` (NODE→MANEUVER_NODE,
  RELATIVE±→RELATIVE_VELOCITY, TARGET±→TARGET, PARALLEL±→TARGET_ORIENTATION, ADVANCED→advReference,
  everything else ORBIT).

---

# 3. Attitude controller

## 3.1 Structure, timing, priorities

`MechJebModuleAttitudeController : ComputerModule` (Priority 800, so it runs **last** in `Drive` and therefore
owns `s.pitch/roll/yaw` unless the player overrides) (`MechJeb2/MechJebModuleAttitudeController.cs:137`).

State (`:52-60,110-132`):
- `AxisControl` (pitch, roll, yaw) — which axes the controller is allowed to *command*.
- `ActuationControl` (pitch, roll, yaw) — which axes it is allowed to *actuate* (used to hold control neutral
  before liftoff, `:360-367`).
- `OmegaTarget` — optional direct rate setpoints per axis (NaN = inactive). Used by the spin-up controller
  (`MechJeb2/MechJebModuleSpinupController.cs:99`) and by kill-roll in `AttitudeTo(direction)`
  (`MechJeb2/MechJebModuleAttitudeController.cs:346`).
- `AttitudeReference` + `AttitudeTarget` (quaternion in that reference) → `RequestedAttitude = R * AttitudeTarget`
  (`:457-460`).
- `AttitudeKillRot` flag, `SteeringError` moving average (10 samples, `MechJeb2/MuUtils.cs:126-171`),
  `AttitudeError`, `Torque`, `Inertia`.

Timing:
- `OnFixedUpdate` (`:422-440`): updates `SteeringError/AttitudeError`, `Torque = VesselState.TorqueAvailable`
  (+ `VesselState.TorqueDifferentialThrottle * mainThrottle/2` when differential throttle succeeded, `:426-429`),
  and the "angular distance to stop" vector
  `Inertia = 0.5 * sign(h) ⊙ (h ⊙ h) / (Torque ⊙ MoI)` (`:432-438`), then `Controller.OnFixedUpdate()`.
- `OnUpdate` (`:442-455`): on any attitude/reference change (`_attitudeChanged`, set in the `AttitudeTarget`
  setter when the new pointing is >10° away, `:117-124`), reset the controller (except `BetterController`, which
  handles it internally) and (in `OnUpdate`) clear `AttitudeKillRot` if the reference is not inertial
  (`:446`). Then `Controller.OnUpdate()`.
- `Drive` (`:457-475`): recompute `RequestedAttitude`; `Controller.DrivePre(s, out act, out deltaEuler)`;
  `act *= ActuationControl`; `SetFlightCtrlState(act, deltaEuler, s, driveLimit = 1)`; then feed
  `act` (now read back from `s`) into `Core.Thrust.DifferentialThrottleDemandedTorque = −act ⊙ (Torque_diff *
  mainThrottle/2)` when differential throttle is active (`:472-474`).
- `SetFlightCtrlState` (`:477-543`) is the whole "output layer":
  - detect player input with 0.1 tolerance against trims for pitch/yaw/roll (`:479-481`);
  - disable stock KSP SAS unless in high warp at rate index 0 (`:484-485`);
  - if `AttitudeKillRot`, and the control point changed or the player is rotating, re-aim at the current attitude
    (`:487-492`);
  - if the player commands pitch or yaw, **hand both pitch and yaw to the player** (write nothing) and reset those
    controller axes; if the player commands roll, write nothing on roll (`:495-512`);
  - otherwise write `s.pitch = clamp(act.x)`, `s.roll = clamp(act.y)`, `s.yaw = clamp(act.z)` (MJ axis order,
    `:504-512`);
  - RCS-auto bookkeeping (`:514-542`): if all absolute Euler errors < 0.4° for 50 consecutive ticks, release the
    RCS controller user; if any error > 1°, reset that counter; if `RCSAuto` and any error > 3° and the thrust
    limiter isn't `UNSTABLE_IGNITION` and `_attitudeRCSControl` is on, add itself as an RCS user so the RCS
    thrusters' attitude torque is enabled (`:522-542`).

`AttitudeTo` overloads:
- `AttitudeTo(QuaternionD attitude, reference, controller, axisCtrlPitch, axisCtrlYaw, axisCtrlRoll)`
  (`:322-334`) — clears `AttitudeKillRot` unless the caller is SmartASS in KILLROT mode (`:325-327`), adds the
  user to `Users`, sets reference/target, clears `OmegaTarget`, sets the axis mask.
- `AttitudeTo(Vector3d direction, reference, controller, killRollRotation = true)` (`:336-347`) — preserves the
  roll of the previous target by deriving `up` from it (or from `−vessel.forward` if not enabled / frame
  unavailable), orthogonalizes, builds the quaternion; then, if `killRollRotation`, sets
  `OmegaTarget(roll: 0)` — i.e. **direction targets actively hold roll rate at zero**, they do not just leave roll
  uncommanded.
- `AttitudeTo(heading, pitch, roll, controller, …, fixCOT=false)` (`:349-357`) — the KSP heading convention
  `Q = Yaw(hdg, up) * Pitch(−pitch, right) * Roll(−roll, forward)` in `SURFACE_NORTH` (or `_COT`).
- `AttitudeToVerticalLaunch`, `LimitedAttitudeTo(direction, forceRoll, roll, aoaLimiter)` (`:360-399`) — used by
  ascent; the AoA limiter is a caller-supplied `Func<Vector3d,Vector3d>`.

## 3.2 The four control laws

`MechJeb2/MechJebModuleAttitudeController.cs:139-144` registers, in this order (index = `ActiveController`):
0 `MJAttitudeController`, 1 `KosAttitudeController`, 2 `HybridController`, 3 `BetterController`.
Persisted default `ActiveController = 3` → **BetterController is the default**
(`:59-60`; UI order matches `MechJeb2.UI/src/AttitudeAdjustmentView.cs:24-27`, short names
`{"MJ","kOS","Hybrid","Better"}` `:88`). `SetActiveController` clamps, calls `OnStart`, and if enabled also
`Reset()` + `OnModuleEnabled()` (`:62-74`). All four implement
`DrivePre(FlightCtrlState s, out Vector3d act, out Vector3d deltaEuler)` (`MechJeb2/AttitudeControllers/BaseAttitudeController.cs:55`).

### 3.2a BetterController (default) — complete law

Files: `MechJeb2/AttitudeControllers/BetterController.cs`, `DirectionTracker.cs`.

Defaults (all persisted, editable in the UI): `PosKp=2.03`, `PosTi=1.97` (integral time; 0 disables), `PosTd=0`, `PosN=1`, `PosB=1`,
`PosC=1`, `PosDeadband=0`; `VelKp=7.98`, `VelTi=0`, `VelTd=0`, `VelN=1`, `VelB=VelC=1`, `VelDeadband=0`;
`MaxStoppingTime=2 s`, `MinFlipTime=120 s` (divides π), `MaxStoppingAngle=13.5°`, `RollControlRange=5°`,
`RollFadeAngle=45°`, `Soften=0.6`, `SmoothTorque=0.10`, `UseControlRange/UseFlipTime/UseStoppingTime=true`,
`UseNosePointing=true` (`:12-45,52-181`; `Defaults()` `:192-233`; settings version 17, `:12,236-241`).

Per physics tick (`UpdatePredictionPI`, `:262-426`):

1. Current attitude `Q_cur = vessel.ReferenceTransform.rotation * Euler(−90,0,0)` — the `Euler(−90)` converts
   KSP's "forward is transform.up" into a normal `forward=+Z` frame (`:264-265`; the same trick is explained at
   `HybridController.cs:66-70`).
2. Error:
   - with `UseNosePointing` (default): `NoseError(QuaternionD.Inverse(Q_cur) * Q_cmd)` (`:270-274,428-451`)
     returns `(pitch_err, roll_err, yaw_err)` in **MJ axis order** (x=pitch, y=roll, z=yaw), where the first two
     are the shortest rotation axis×angle that brings the nose onto the target nose (`phi = acos(target.z)`,
     `axis = normalize(−t.y, t.x, 0)`), and the third is the residual turn about the nose
     `roll = clampPi(2·atan2(q.z, q.w))`. Above 175° nose error the swing axis is frozen (`:44-45,439-446`).
   - without nose pointing: `DirectionTracker` integrates the vessel's own rotation and returns a *desired
     absolute pointing* plus error (`DirectionTracker.cs:19-61`); the tracker's error is per-axis
     `(pitch, roll, −yaw)` Euler differences clamped to ±π.
3. Torque used for normalization is low-pass filtered (first-order, `SmoothTorque`) and forced to zero on axes
   where instantaneous torque is 0 (`:276-282`).
4. `warpFactor = VesselState.DeltaT / 0.02`; `posKp = PosKp / warpFactor` — this is the entire physics-warp
   compensation (`:284-285,320`). `maxAlpha_i = controlTorque_i / MOI_i` (0 → 1) (`:305-308`).
5. Per axis, if `OmegaTarget[i]` is finite: `targetOmega_i = OmegaTarget[i]`, error for that axis ignored
   (`:312-316`). Otherwise:
   - `effLD = Soften² · maxAlpha / (2·posKp²)` (`:319-321`);
   - `maxOmega = max(maxAlpha·MaxStoppingTime, sqrt(2·maxAlpha·Deg2Rad(MaxStoppingAngle)))`, and if
     `UseFlipTime`, `max(maxOmega, π/MinFlipTime)` (`:324-332`);
   - **far from target** (`|err| > 2·effLD`): reset position PID, use the bang-bang profile
     `targetOmega = Soften · sqrt(2·maxAlpha·(|err| − effLD)) · sign(err)`, clamped to ±maxOmega (`:362-368`);
   - **near target**: position PID on `(desired − current)` with
     `MinOutput/MaxOutput = ±maxOmega`, `Kp=posKp`, `Ti=PosTi`, `Td=PosTd`, `N=PosN`, `B=PosB`, `C=PosC`,
     `Ts=VesselState.DeltaT`, `IntegralDeadband = PosDeadband·(maxOmega or maxAlpha·MaxStoppingTime)`,
     smoothing in/out, Clegg flag off (`:334-360`). Integrator is *held* (frozen) while the error is moving faster
     than the proportional term asks, and while roll is still to be flown beyond `RollControlRange`
     (`:350-358`);
   - nose-pointing roll shaping: `targetOmega_roll *= _rollWeight`, where `_rollWeight = clamp01((RollFadeAngle −
     phi)/(RollFadeAngle − RollControlRange))` (1 inside 5°, 0 beyond 45°) (`:289-299,372-377`);
     roll rate is additionally capped at `NOSE_ROLL_TURN(=0.5) · min(maxAlpha_pitch, maxAlpha_yaw) /
     max(noseRate, 1e-6)` so it cannot turn the pitch/yaw targets faster than pitch/yaw can follow (`:380-383`).
6. Velocity loop: PID on `(targetOmega − omega)` with `Kp=VelKp`, `Ti=VelTi`, `Td=VelTd`, `Ts=DeltaT`,
   `MinOutput/MaxOutput = ±maxAlpha`, `IntegralDeadband = VelDeadband·maxAlpha` (`:396-410`).
7. `targetTorque = MOI ⊙ targetAlpha`; `actuation = −targetTorque ⊘ controlTorque` — the negation is because of
   KSP's actuation sign convention (`:412-415`). Zero the axis if `ActuationControl` or `AxisControl` is 0 or torque
   is 0, also resetting that axis' PIDs (`:417-421`). Values below `EPS = 2.22e-16` or NaN are zeroed
   (`:255-257,423-424`; `MechJebLib/Utils/Statics.cs:28`).
8. `deltaEuler = error ⊙ AxisControl` in degrees (for diagnostics) (`:253`).

The "I-term" / anti-windup / derivative filter live in `MechJebLib.Control.PIDLoop2` (referenced but out of scope
here; its usage pattern is the standard parallel PID with filtered derivative, set via
`Kp/Ti/Td/N/B/C/IntegralDeadband/SmoothIn/SmoothOut/Clegg/Min·MaxIntegral/Min·MaxOutput/Ts`).

### 3.2b MJAttitudeController (legacy, index 0)

`MechJeb2/AttitudeControllers/MJAttitudeController.cs`. Gains are derived from a time constant `Tf` per axis
(default 0.3 s, clamp 0.1–0.5 s, auto-tuned) (`:22-50`):

- `invTf = 1/Tf`;
  `Kd = KdFactor · invTf`;
  `Kp = (1/(KpFactor·√2)) · Kd · invTf`;
  `Ki = (1/(KiFactor·√2)) · Kp · invTf`;
  clamp `INTAccum` to ±5 (`:136-149`). Defaults `KpFactor=3, KiFactor=6, KdFactor=0.5, Deadband=1e-4,
  KWlimit=0.15` (`:37-50`).
- Auto-tune: `Tf = 0.05 · (MoI/torque) ⊙ (1 + 2·TorqueReactionSpeed)`, clamped to `[2·fixedDeltaTime, TfMax]`
  then `[TfMin, TfMax]` (`:151-172`).
- Error computation: `tgtLocalUp = inverse(vesselRot)·RequestedAttitude·forward`; `turnAngle = angle(up,
  tgtLocalUp)`; `rotDirection = normalize(tgtLocalUp.xz)·turnAngle`; lowest-roll target
  `targetDeRotated = AngleAxis(turnAngle, Cross(RequestedAttitude·forward, vessel.up)) · RequestedAttitude`;
  `rollError = signed angle(vessel.right, targetDeRotated·right)`.
  Then `_error = (−rotDir.y, rollError, rotDir.x)` (pitch, roll, yaw) (`:189-217`).
- Adds `Ac.Inertia` (the "distance to stop" term) to the error, clamps each axis to ±π, scales both error and
  `omega = vessel.angularVelocity` by `normFactor = MoI ⊘ Torque` (`:219-235`).
- `OmegaTarget`: sets error[i]=0 and `omega[i] −= OmegaTarget[i]·normFactor[i]` (`:239-246`).
- Rate limit `wlimit = sqrt(normFactor · π · KWlimit)` (`:252-255`).
- PID: derivative = `Kd·omega`; `wlimit_d = Kd·wlimit`; integral (anti-windup: if |derivative| ≥ 0.6·max,
  decay `INTAccum` by ×0.9 instead of integrating); `action = clamp(Kp·err + INT, ±wlimit_d) + Kd·omega`,
  final clamp to [−1,1] (`:385-412`).
- Per-axis deadband on the *output* (`Deadband = 1e-4`) (`:259-262`), then first-order low-pass
  `act += (pid − lastAct)/(Tf/dt + 1)` (`:264-277`).

### 3.2c HybridController (index 2) and KosAttitudeController (index 1)

Both are the same two-stage cascade, differing only in the angle computation:

- Error: HYBRID computes `phi` from the Euler angles of `Q_cur⁻¹Q_cmd` with the law of cosines
  `phiTotal = acos(cos(pitch)·cos(yaw))`, then takes the great-circle initial direction
  `(sin(pitch), cos(pitch)·sin(−yaw), 0)·phiTotal`, assembles `(phi_pitch, roll, phi_yaw)` and clamps each to ±π
  (`MechJeb2/AttitudeControllers/HybridController.cs:63-102`); KOS computes the three angles directly with
  `Vector3d.Exclude` projections and sign tests (`MechJeb2/AttitudeControllers/KosAttitudeController.cs:85-111`).
  HYBRID subtracts `Ac.Inertia` (`:98-99`); KOS does not.
- `AxisControl` masks the error (`Hybrid:96`, `Kos:123`). Roll is zeroed and its integrator reset while
  `phiControlled > RollControlRange (5°)` (`Hybrid:119-123`, `Kos:134-138`).
- Stage 1: rate PI (`KosPIDLoop`, `Kp=1, Ki=0.1`, `extraUnwind`) from `(phi, 0)` to a target rate, output limited
  to ±`maxOmega = torque·MaxStoppingTime/MoI` (2 s default) (`Hybrid:110-117`, `Kos:125-132`).
- Stage 2: `TorquePI` — a `KosPIDLoop` whose gains are *recomputed from the inertia every tick*:
  `Ki = Kp = 4·MoI`, output limited to the available torque (`MechJeb2/AttitudeControllers/TorquePI.cs:9-14`;
  `KosPIDLoop.cs:92-167`). Note this loop's `input` is `_omega = −vessel.angularVelocity`, hence
  `_targetOmega = −OmegaTarget` (`Hybrid:104-107,127-131`).
- Actuation: `actuation = targetTorque / controlTorque` (`Hybrid:148-158`; KOS clamps the change per tick with
  `clamp = 2·max(|actuation|, 0.005)` — a crude slew limit, `KosAttitudeController.cs:163-175`).

## 3.3 Actuator allocation — what the controller actually outputs

The controller never allocates torque directly. It writes a normalized **control demand** in `[−1,1]` per axis
(`s.pitch`, `s.roll`, `s.yaw`) and KSP's `FlightCtrlState` machinery distributes it over reaction wheels, RCS
thrusters, gimballed engines and control surfaces according to part authority. Everything MJ knows about the plant
is `VesselState.TorqueAvailable` (sum over all sources, used as the denominator) and `VesselState.MoI`.
- Sources tracked separately for diagnostics/flags: `TorqueReactionWheel`, `TorqueControlSurface`, `TorqueGimbal`,
  `TorqueOthers` (all `Vector6`, reset and filled in `VesselState.AnalyzeParts`,
  `MechJeb2/VesselState.cs:944-963`).
- Extra torque from **differential throttle** is added into the controller's `Torque` before normalization
  (`MechJeb2/MechJebModuleAttitudeController.cs:426-429`) and the demanded torque is fed back to the thrust
  controller each tick (`:472-474`) — see §4.3.
- RCS attitude torque is *not* automatically available: the RCS controller's `Users` pool holds the RCS group on
  and only RCS users get attitude authority, so the attitude controller joins that pool while `RCSAuto` is on and
  the error is large (`MechJeb2/MechJebModuleAttitudeController.cs:514-542`; pool mechanics
  `MechJeb2/MechJebModuleRCSController.cs:71-106,120-137,184-189`).
- The thrust controller can *take away* RCS rotation authority ("Use RCS for rotation" off) or leave pitch/yaw to
  engine gimbals ("Gimbals before RCS") by flipping `ModuleRCS.enablePitch/Yaw/Roll` on all thrusters
  (`MechJeb2/MechJebModuleThrustController.cs:1043-1122`).
- Slew/rate limiting: the only explicit rate limiter is inside the control laws (`maxOmega` in
  Better/Hybrid/Kos, the `wlimit` in MJ, KOS's per-tick actuation change clamp). There is no global
  "max attitude rate" in RCS units.

## 3.4 Saturation, deadband, no-torque, time-warp behaviour

- Saturation is implicit: output is clamped to ±1 in `SetFlightCtrlState` (`:506,510-511`) and by the control
  laws' own `MinOutput/MaxOutput` (±maxAlpha for the velocity loop, ±maxOmega for the position loop).
- Deadbands: MJ controller per-axis output deadband `1e-4` (`MJAttitudeController.cs:259-262`); Better/Hybrid/Kos
  default `PosDeadband = VelDeadband = 0` (`BetterController.cs:62,101`).
- **No torque**: if `Torque` is 0 on an axis, every law special-cases it — MJ scales by `MoI/Torque` with
  `InvertNoNaN` (`MJAttitudeController.cs:226`) and Better forces `maxAlpha = 1` when torque is 0
  (`BetterController.cs:307-308`) and zeroes actuation when `controlTorque == 0` (`:417-421`); the whole
  actuation is also gated on `ActuationControl` (`MechJeb2/MechJebModuleAttitudeController.cs:464`) and on the
  `Users` pool being non-empty (module Enabled). If no torque at all is available the vessel simply does not turn,
  there is no error message.
- **Time warp**: under rails warp the physics tick does not run, so `Drive` is not called and the vessel cannot
  be steered at all (see §5.6). Under physics warp `TimeWarp.fixedDeltaTime` > 0.02 enters the laws:
  `BetterController` divides `posKp` by `DeltaT/0.02` (`:284-285,320`); `MJAttitudeController` clamps `Tf` to
  `≥ 2·fixedDeltaTime` (`:167`); all PIDs use `Ts = DeltaT` (`BetterController.cs:342,402`). The stock SAS is
  suppressed by MJ every physics tick unless in high warp with rate index 0
  (`MechJeb2/MechJebModuleAttitudeController.cs:484-485`), and MJ turns SAS *on* during rails warp for
  PersistentRotation compatibility (§5.3).
- `AttitudeKillRot` is cleared whenever a non-inertial reference is used or another controller gets the bus
  (`MechJeb2/MechJebModuleAttitudeController.cs:325-327,446`).

## 3.5 What a standalone implementation should keep vs drop

Keep (the essence of "MJ attitude"):
- The concept of a **reference-frame provider** that yields a rotation R per named frame, with the singularity
  fallbacks (last-good-frame per reference) — this is the single most reusable idea
  (`MechJeb2/MechJebModuleAttitudeController.cs:284-315`).
- The **requested-attitude** model: target = `R * Q_local`, error measured as the rotation from current to target
  (quaternion), decomposed into (nose error, roll error).
- The **cascade**: position error → angular-rate target (with a stopping-distance bang-bang profile far away,
  a position PID near) → angular-acceleration/torque PID → normalized actuator demand ÷ available torque.
  `maxOmega = max(α·T_stop, sqrt(2α·θ_stop))` is a compact, tunable, model-based slew limiter
  (`BetterController.cs:326-332`).
- Integral freeze during large/rapidly-moving errors and roll gated by a "roll control range" (avoids roll
  fighting pitch/yaw) (`BetterController.cs:289-299,350-383`).
- Kill-rot as "target = current attitude, re-sampled", not as a separate rate damper.
- Axis masks (`AxisControl`, `ActuationControl`) and a "holding roll at zero rate" mode for direction targets.
- Per-axis deadbands on output, output clamping to the actuator limit, and a first-order torque limiter
  (MJ's low-pass or Better's `SmoothTorque`).
- The **user pool / engagement** pattern: modules claim the controller and step aside politely; "AUTO" is a
  derived state, not a mode.

Drop or replace:
- The four interchangeable controllers. Keep one (BetterController's law) and delete the others; MJ's `Tf`
  auto-tuning and KOS/HYBRID are historical.
- KSP-specific: `FlightCtrlState` axis normalization, `ActionGroups.SetGroup(SAS,...)`, RCS group plumbing,
  `ModuleRCS.enablePitch/Yaw/Roll` hacking, `TorqueReactionSpeed` (marked "FIXME: probably buggy",
  `MechJeb2/VesselState.cs:389`), `Vessel.ReferenceTransform`/`Euler(−90)` conventions. In a pure orbital game
  the vessel attitude can be a plain quaternion and torque a 3-vector or diagonal MoI.
- `MoI` as a diagonal vector is fine (KSP's `Vessel.MOI` is diagonal); for asymmetric crafts use a full tensor.
- Persisting per-axis PID state across saves/loading (MJ persists the controllers' config only, not integrator
  state; `MechJeb2/AttitudeControllers/BaseAttitudeController.cs:24-37`).

---

# 4. Thrust control and node execution

## 4.1 Thrust controller — role and tick model

`MechJebModuleThrustController` (Priority 200) (`MechJeb2/MechJebModuleThrustController.cs:25`) is two things:

1. An **always-on limiter service**: it adds *itself* permanently to `Users` so the module is always Enabled and
   the limiters / auto-RCS-ullage run even when the player flies manually (`:247-259` comments, `:489-490`).
   Consequence: "a consumer is driving the throttle" is tested as `Users.Count > 1`, not `> 0` (`:486-490`).
2. A **throttle actuator** for autopilots: `TargetThrottle` (a request) → `s.mainThrottle` (applied), then the
   limiter pipeline clamps it and writes the RCS-group/ullage side effects.

`Drive` pipeline (`:357-635`):
1. Detect player rotation/translation input with 0.1 deadband; hold a 2-tick "recently rotated" flag (`:359-374`).
2. If the Translatron mode (`TMode`) is active, run its velocity-hold PID (`:378-484`); see §4.2.
3. `if (Users.Count > 1) s.mainThrottle = TargetThrottle` (`:489-490`); `PanicCut` forces 0 (`:492-494`).
4. Reset `ThrottleLimit = 1`, `ThrottleFixedLimit = 1`, `Limiter = NONE` (`:498-501`).
5. Apply limiters in a strict order, each lowering the limit (or setting a *fixed* limit) with a
   `LimitMode` tag (`:503-597`):
   throttle% → dynamic pressure → overheat → acceleration → electric → flameout → min-throttle authority →
   auto-RCS ullage → unstable ignition (`enum LimitMode` `:188-192`).
   - `ThrottleLimit` = transient limit actually applied; `ThrottleFixedLimit` = persistent/user limit that
     *consumers* (node executor burn-time math!) must use (`:325-355`).
   - Max-Q: full throttle below limit, then `1 − 15·(Q/Qmax − 1)` clamped, i.e. hard falloff (`:697-710`).
   - Acceleration: `throttle = (a_max − a_min)/(a_maxThrust − a_minThrust)` clamped to `[0.01, 1]` — the floor
     exists so an engine isn't shut down/ignited repeatedly (`:996-1011`).
   - Temperature: linear ramp in the last 5% of max temp (`:712-722`).
   - Electric: 0 below `lo`, 1 above `hi`, linear between, as fractions of max battery (`:979-994`).
   - Flameout: per intake-fed resource, `throttle ≤ provided/(margin·requiredAtMaxThrottle)`, 0 if already
     starved; can also open/close intakes by symmetry group (`:763-949`).
   - Min throttle authority: if any limiter set a non-zero limit, raise it to `MinThrottle` (default 0.05)
     (`:565-576`).
   - Auto-RCS ullage (RealFuels): RCS translated until ullage ≥ 0.996 (`:1148-1187`).
   - Unstable ignition: if `LowestUllage < 0.996`, throttle → 0 and post
     `#MechJeb_Ascent_srcmsg1` ("[MechJeb]: Killing throttle to prevent unstable ignition") repeatedly (`:584-597`,
     `:249-252`).
6. Clamp/NaN-guard; `s.mainThrottle = min(s.mainThrottle, ThrottleLimit)`, clamp01 (`:611-623`).
7. If nothing else set a translation command, `s.Z = −mainThrottle` when `Core.RCS.rcsThrottle` and the vessel
   has RCS main-throttle thrust (`:626`).
8. When the attitude controller is disabled, derive the differential-throttle torque demand from the raw control
   input (`:630-634`).

`ThrustOff()` zeroes `LastThrottle`, `TargetThrottle`, `s.mainThrottle` and `TMode` (`:268-278`).

## 4.2 The finite-burn throttle law: `ThrustForDv` (the piece to reimplement)

`MechJeb2/MechJebModuleThrustController.cs:300-323`:

```
T_engine_response = VesselState.MaxEngineResponseTime           // slowest engine spool time
a_max     = max thrust along burn axis / mass                  // MaxThrustAccelerationAlong(axis)
dv_spool  = current thrust along axis / mass * T_engine_response   // Δv still to come from spool-down
a_desired = (dv_left − dv_spool) / (time_constant + T_engine_response)
throttle  = clamp(a_desired / a_max, 0.01, 1.0)                // 0.01 floor
   ... and if a_max <= 0: throttle = 1.00 if a_desired > 0 else 0.01
```
Callers pass `time_constant`:
- Node executor: `0.5 s` normally, `2 s` when `dv_left ≤ 10 m/s` **or** when the current min acceleration along
  the axis is ≤ 25% of max acceleration (`MechJeb2/MechJebModuleNodeExecutor.cs:482-489`).
This is a *proportional dV-budget controller*: throttle ∝ remaining Δv (minus spool-down), so the last
`time_constant` seconds of the burn taper linearly to zero, and the engine spool-up is compensated by both the
`+T_response` in the denominator and the `dv_spool` term. It is the reason MJ burns are "centered": full
throttle in the middle, taper at the end, and the ignition is advanced by half the predicted burn time.

Velocity hold (Translatron `TMode`, used by landing/launch, not by node execution) (`:378-484`):
`TMode ∈ {OFF, KEEP_ORBITAL, KEEP_SURFACE, KEEP_VERTICAL, DIRECT}` (`:211-233`). It computes a speed error
`tErr = (TransSpdAct − speed)/maxAccel`, runs `PIDController(0.05, 1e-6, 0.05)` on it and **integrates the
output into the throttle** (`Thrust += pid`, clamped to [0,1]) (`:439-466`); `DIRECT` uses
`throttle = TransSpdAct/100` (`:454-457`). `KEEP_VERTICAL + TransKillH` is a special "kill horizontal velocity"
mode that aims the *thrust vector* (not the control forward) and may go full throttle (`:378-483`).

## 4.3 Actuator selection / differential throttle / RCS interplay

- **Engine selection** is not MJ's: the player stages; the thrust controller only consumes
  `VesselState` aggregates (`ThrustVectorMaxThrottle`, `MaxThrustAcceleration`, `Mass`, `MaxEngineResponseTime`,
  `VesselState.cs:500-516,1311`). Staging automation is a separate module (`MechJebModuleStagingController`,
  not analysed here).
- **Differential throttle** (`MechJeb2/MechJebModuleThrustController.cs:107-133,1192-1331`): if enabled, a
  quadratic program (alglib `minqp` dense-gen-IPM) solves for per-engine thrust ratios `x_i` minimizing
  `Σ_i (x_i·T_i − τ)²/(tauScale²) + (x_i·F_i − f)²/(forceScale²)` — i.e. it fits the demanded torque τ and a
  desired net force — subject to `0 ≤ x_i ≤ mainThrottle`. It writes `ModuleEngines.thrustPercentage` and saves
  the players' original values to restore on disable/save (`:1300-1331`, snapshot hook `:682-695`). Results:
  `SUCCESS / ALL_ENGINES_OFF / MORE_ENGINES_REQUIRED / SOLVER_FAILED` (`:14-20`) displayed as
  `#MechJeb_Utilities_label3..5` ("Differential throttle failed\nMore engines required", etc.,
  `Localization/en-us.cfg` — see `MechJeb2.UI/src/UtilitiesView.cs:160-167`). Needs ≥ 2 engines, at least one
  non-throttle-locked, and non-zero torque and force scales (`:1231-1248`).
- The attitude controller feeds `DifferentialThrottleDemandedTorque` and expects the extra torque to be counted
  at half its actual value (the `/2` on both sides, `MechJeb2/MechJebModuleAttitudeController.cs:426-429,472-474`).
- **RCS attitude vs translation**: RCS is used for attitude only while the RCS controller's `Users` pool holds the
  group (see §3.3); translation uses the separate velocity PID with per-direction allocation
  (`MechJeb2/MechJebModuleRCSController.cs:250-282`), and the thrust controller can forward main throttle to
  RCS translation (`s.Z = −mainThrottle`, `:626`) or run RCS-only burns via the node executor (`s.Z = −1`,
  `MechJeb2/MechJebModuleNodeExecutor.cs:259-264`).
- RCS translation control law: `worldVelocityDelta` → vessel-local; for each of the 6 thrust directions take
  `dirAvail` from `VesselState.RCSThrustAvailable`, turn the component into a normalized command
  `dirDv/(dirAvail·dt/mass)`, sum positives, run a P+I loop (`Kp = 0.53/(3√2·Tf²)`, `Ki = Kp/(12√2·Tf)`, default
  `Tf = 1 s`) and map `(x,z,y)→(s.X,s.Y,s.Z)` with y/z swapped (`MechJeb2/MechJebModuleRCSController.cs:146-167,250-282`).
  Also useful: `rcsAccelFactor() = min(Kp, 0.5)` and `rcsPositionGain() = 0.3/max(Tf,0.02)` for docking (`:172-182`).

## 4.4 Node executor — the state machine

`MechJeb2/MechJebModuleNodeExecutor.cs`. Settings (all persisted global):
`Autowarp=true` (`:13-14`), `LeadTime=3 s` (`:46-48`), `InitialWarpLeadTime=600 s` (`:50-52`),
`AlignedToleranceDegrees=1°` (`:54-56`), `WarpAlignedToleranceDegrees=10°` (`:58-60`),
`KillRollRotation=true` (`:67-68`), `RCSOnly` (player setting, `:62-64`). Modes
`{ONE_NODE, ALL_NODES}` (`:222`), states `{INITIAL_WARP, ALIGNING, WARPING, LEAD, BURN, IDLE}` (`:224`).

Entry: `ExecuteOneNode`/`ExecuteAllNodes` add the caller to `Users`, set the mode, `Init()`
(`:142-177`). `Init()` clears any player warp stop, caches `_node`, `_nodeUT`, `_dvLeft = |GetBurnVector|`,
adds itself as a **Thrust** and **Attitude** user (taking both buses), sets `_inControl = true`, enters
`INITIAL_WARP` (`:165-177`).

`OnFixedUpdate` (`:296-344`), each tick:
1. Abort if patched conics/nodes are gone (`:298-310`).
2. If the first node is no longer the one being flown (a node was inserted/deleted), either abort (ONE_NODE) or
   re-`Init` (ALL_NODES) (`:312-323`).
3. Refresh `_dvLeft` (stock: `|node.GetBurnVector(Orbit)|`; Principia: integrate the accelerometer,
   `:650-668`), refresh the **inertially de-rotated burn direction** `_direction`
   (`NextDirection`, `:618-633` — it is stored de-rotated by `Planetarium.rotation` and re-rotated for use by
   `_worldDirection = Planetarium.rotation * _direction`, `:233`), compute
   `_ignitionUT = CalculateIgnitionUT()` and `_timeToBurn = _ignitionUT − now` (`:336-344`).
4. `DetermineState` (`:352-380`), in this priority order:
   - stay `IDLE`;
   - `BURN` if already burning, **or** `now ≥ ignitionUT && Aligned()` (aligned to 1°);
   - `LEAD` if `now ≥ ignitionUT − LeadTime` (physics, 3 s before ignition);
   - `ALIGNING` if autowarp is off;
   - `WARPING` if aligned — while physics is running this requires `AlignedAndSettled()` (≤1° **and**
     |ω| < 0.001 rad/s, ignoring roll if `KillRollRotation` is off, `:574-576`), while on rails it only requires
     the stored direction be within `WarpAlignedToleranceDegrees` (10°) (`:371`);
   - `INITIAL_WARP` if `timeToBurn > InitialWarpLeadTime` (i.e. > 600 s + half burn to go);
   - else `ALIGNING` (drop out of warp and steer).
5. `TransitionTo` runs `OnEnter*` handlers, all of which cut the throttle (`:382-394,410-465`).

`TickState` (`:396-408`): first `SetAxisControl(false,false,false)` (no attitude control by default), then per
state:
- `INITIAL_WARP`: `Core.Warp.AutopilotWarpToUT(ignitionUT − InitialWarpLeadTime)` (`:402,412`).
- `ALIGNING`: throttle off; if autowarp && not physics-running → `MinimumWarp()` (drop to 1×, because you cannot
  steer on rails); else `SetAttitude()` (`:414-432`).
- `WARPING`: `SetAttitude()` and warp to `ignitionUT − LeadTime` (`:436-440`).
- `LEAD`: throttle off; if not physics-running → `MinimumWarp()`; `SetAttitude()`; refresh `_dvLeft`
  (ullage/RCS may already have changed the orbit) (`:442-455`).
- `BURN`: if not physics-running → `MinimumWarp()`; `SetAttitude()`; refresh `_dvLeft`; `ShouldTerminate()`;
  then `Core.Thrust.ThrustForDv(_dvLeft, T_c, BurnAxis())` (`:467-490`).

`SetAttitude()` = `AttitudeTo(_worldDirection, RCSOnly ? INERTIAL : INERTIAL_COT, this, KillRollRotation)`
(`:493-494`) — note the burn points the *thrust axis* at the burn vector (COT reference), or the control forward
for RCS burns/differential throttle/no engine thrust (`BurnAxis()`, `:596-597`).

## 4.5 Burn timing math (stock KSP semantics)

`BurnTime(dv, out halfBurnTime, out spoolupTime)` (`:674-798`):
- RCS-only / RCS-thrust vessels: constant mass, `t = dv/(F_forward/m)`; `half = t/2`; `spool = 0`
  (`:679-689`).
- Otherwise iterate the stage-stats vacuum segments from the last (current) stage backwards (`:713-772`):
  - per segment: `stageBurnDv = min(segment.ΔV, dvLeft)`; fraction `f = stageBurnDv/segment.ΔV`;
    final mass `m1b = m0 / exp(ln(m0/m1)·f)`; `a_avg = T/((m0+m1b)/2)`;
    current stage's `a_avg *= ThrottleFixedLimit`; accumulate
    `burnTime += stageBurnDv/a_avg`, and `halfBurnTime += min(halfDvLeft, stageBurnDv)/a_avg`
    (`:740-768`) — i.e. **half the burn time is computed as the time to burn the first half of the Δv**, which is
    the correct "burn centred on the node" lead for a varying-acceleration burn (not simply `burnTime/2`).
  - autostage pre-delays are added to both `burnTime` and `halfBurnTime` (`:723-735`).
  - spool-up times are summed and, if `burnTime < 0.5·spool`, doubled to `2·burnTime`; then
    `burnTime += spool`, `halfBurnTime += spool` (`:786-795`).
  - non-finite results are forced to 0 (`:774-783`).
- `CalculateIgnitionUT()` = `node.UT − halfBurnTime` for stock (node UT is the **centre** of the burn,
  `:635-648`), = `node.UT − spoolup` under Principia (node UT is the burn **start**).
- `BurnLeadTime(dv) = halfBurnTime + LeadTime` (`:135-140`) — "how long before the node the executor needs to be
  on it".
- `FlipTime()` for planning a turn-around: uses reaction-wheel(+RCS if group on) torque,
  `α = min(torque.x/MoI.x, torque.z/MoI.z)`, `rate = max(2α, π/120)`, `flip = π/rate + rate/α` (`:111-125`).
- Info items: `#MechJeb_NodeBurnLength` = `TimeToDHMS(BurnTime(dv))` (`:71-91`);
  `#MechJeb_NodeBurnCountdown` = `TimeToDHMS(node.UT − halfBurnTime − now)` (`:93-109`).

## 4.6 Termination, tolerance, error handling

`ShouldTerminate` / `ShouldTerminateStock` (`:531-570`):
- RCS burn (`RCSOnly`, or the vessel thrusts only through RCS on main throttle and no engine has fired yet):
  complete when `dvLeft < 0.1 m/s`, or when the lowest-seen `dvLeft` has not improved by 0.01 m/s for 1 s
  (`_burnProgressSeen` prevents declaring a stall before thrust has actually built) — then remove the node
  (`:531-554`).
- Engine burn: **only** angle-based — keep burning while `AngleFromNode() < 90°`; otherwise remove the node and
  abort (`:556-567`). There is no Δv tolerance threshold for engine burns; the Δv budget taper
  (`ThrustForDv`) is what ends them, and the node is discarded when the residual burn direction is >90° away.
- Principia path: terminate when the decremented `_dvLeft ≤ 0` (`:496-506`).
- `CompleteBurn` removes the node and either `Init()`s the next one (ALL_NODES) or aborts (`:519-529`).
- `Abort` (`:183-198`): if it had taken control, warp to 1×, throttle off, release attitude; clear users;
  state IDLE. `OnModuleDisabled` does the same and releases the Thrust/RCS users (`:207-220`).
- "Error handling" is mostly *abort, not recover*: no re-planning, no automatic correction of a late/early
  ignition. Warp is dropped to 1× whenever physics is needed but not running (`:425-429,446-450,469-473`).
- Node removed externally while burning: stock treats the *new* first node as the one to fly (or aborts in
  ONE_NODE, `:314-323`); Principia distinguishes "node deleted" (abort) from "node consumed by time" (keep
  burning on the stored direction, `:304-310`).

## 4.7 Warp interaction (summary; details §5)

- Executor never sets rate directly: it calls `Core.Warp.AutopilotWarpToUT(UT)` with a *target UT*, plus
  `MinimumWarp()` to drop to 1× when it needs physics.
- Warp stops automatically at `ignitionUT − LeadTime` (the warp target), leaving `LeadTime` = 3 s of physics
  alignment/ullage before ignition (`:46-48,439`).
- Alignment while warping is open-loop: `SetAttitude()` is still called under rails, but with no physics the
  vessel doesn't move; `DetermineState` verifies the error against the stored direction before re-warping and
  drops to ALIGNING if >10° (`:371-379`).
- Executor clears a player-initiated warp stop on `Init` so a new execution warps again (`:167-168`).

## 4.8 Circularization

Not implemented by the executor. The planner's `circularize` operation computes
`Δv = OrbitalManeuverCalculator.DeltaVToCircularize(o, UT)` at a selectable time reference
(Ap/Pe/X-from-now/altitude) and places one node (`MechJeb2/Maneuver/OperationCircularize.cs:14-29`;
operation title `#MechJeb_Maneu_circularize_title` = "circularize", `Localization/en-us.cfg:239`). It is then
executed as an ordinary node.

## 4.9 What to keep vs drop

Keep:
- The **Δv-budget throttle law** (`ThrustForDv`) with a `time_constant` and spool compensation — trivial to port,
  and it produces the characteristic MJ burn shape (fast ignition, flat middle, linear taper).
- **Burn centering by half-burn-time lead**: compute the time to burn *half* the Δv with the mass/thrust profile,
  ignite that long before the node's time. Include spool-up in the lead.
- The **five-state machine** (coarse warp → align → fine warp → lead → burn) with "no steering on rails, so drop
  out of warp when you need to steer".
- Explicit alignment tolerance (1°) + warp alignment tolerance (10°) + settled check (|ω| small).
- Δv remaining recomputed every tick from the current vs. planned velocity (in a non-patched-conics engine:
  `|v_target − v_current|` at the burn point, or integrate burned Δv and subtract from the planned budget).
- All-users-are-pools engagement; abort = warp 1× + throttle 0 + release attitude.
- Action-group surface: prograde/retrograde/normal±/radial±/kill-rot/off as named commands.

Drop:
- `RCSOnly`, ullage/RealFuels, Principia branches, stock `ManeuverNode` removal, `patchedConicSolver`,
  `AutowarpInhibited`/override plumbing (`:16-44`) — keep a simple per-autopilot autowarp flag instead.
- The weird engine-burn termination (>90° from node) — in a real finite-burn game, terminate on
  `dv_remaining ≤ tol` (e.g. 0.05 m/s) or on reaching the planned cutoff time, and compute the burn plan
  yourself so you don't need KSP's node semantics.
- Differential throttle QP (a curiosity; keep only if the game models multi-engine torque).

---

# 5. Warp controller

## 5.1 What it is

`MechJebModuleWarpController : ComputerModule`, Priority 100, `Enabled = true` from construction — a singleton
service that owns KSP `TimeWarp` (`MechJeb2/MechJebModuleWarpController.cs:12-18`). Public state:
`warpToUT` (target UT while a UT-warp is active), `WarpPaused`, `activateSASOnWarp` (default true),
`useQuickWarp` (`:24-31`). Two APIs:
- `WarpToUT(UT, maxRate)` — one-shot, for other mods; clears the "stopped" latch (`:183-193`).
- `AutopilotWarpToUT(UT, maxRate)` — called every tick by autopilots; respects a player-initiated stop
  (`:195-255`).

## 5.2 Rate selection math

`AutopilotWarpToUT` (`:200-255`):
1. If `UT ≤ now` → clear warp and return (`:202-206`).
2. If a player stop is latched and `now < stoppedUT` → do nothing (respect the player) (`:208-211`).
3. `maxRate` defaults to the last KSP warp rate.
4. Desired rate:
   - **quick warp** (`useQuickWarp`): pick the largest `warpRates[i]` such that
     `i · fixedDeltaTime · warpRates[i] ≤ remaining` (also capped by `Orbit.EndUT` if the patch ends first),
     then `+0.1` so the discrete-rate chooser rounds down to it (`:217-237`);
   - **normal**: `desiredRate = 1.0 * (UT − (now + fixedDeltaTime·CurrentRateIndex))` — the exact float rate that
     would arrive at `UT` in one tick; then `clamp(desiredRate, 1, maxRate)` (`:239-241`).
5. Then either:
   - **atmosphere/altitude gate**: if not landed and `AltitudeASL < warpRates.GetAltitudeLimit(1, body)`, use
     **physics warp** at `min(desiredRate, 2)` (`:243-248`), else
   - **regular (rails) warp** at `desiredRate` (`:250-252`).
6. `warpToUT = UT` (`:254`).

`RegularAtRate`/`PhysicsAtRate` (`:266-307`) then choose the **highest discrete rate index** whose rate is
`≤ maxRate` (decrease if current is too high; increase only if the next level is still ≤ maxRate). Increase
guards (`:350-385`): can't exceed the altitude limit for the *next* level
(`TimeWarp.fetch.GetAltitudeLimit(index+1, body) > altitude` → refuse), the previous rate change must have
completed (`warpRates[idx] == TimeWarp.CurrentRate`), and at least 2 s of vessel time since the last increase.
So MJ ramps the warp ladder one level per ≥2 s, toward the computed float target, and never overshoots the
"arrive in one tick" ideal.

## 5.3 Rails vs physics warp

- `CheckRegularWarp()` (`:315-332`): if in physics-warp mode and above `RealMaxAtmosphereAltitude()`, switch KSP
  to `TimeWarp.Modes.HIGH` and set rate 0 instantly.
- `CheckPhysicsWarp()` (`:336-348`): switch to `Modes.LOW` and rate 0.
- `SetTimeWarpRate` (`:145-181`): refuses increases while `WarpPaused` (posting
  `#MechJeb_WarpHelper_scrmsg` "MJ : Warp paused - resume in the Warp Helper menu" at most every 5 s,
  cfg `Localization/en-us.cfg:1031`), always allows decreases; turns KSP SAS **on** when entering rails warp
  (saving the player's SAS state, restored at 1×, `:166-178,130-138`) for PersistentRotation compatibility;
  only the active vessel's core owns warp (`OwnsWarp`, `:309-311`).
- `MinimumWarp()` sets `warpToUT = 0` and rate index 0, with a guard against calling `SetRate(0)` when already at
  0 (Kraken note) (`:407-415`).

## 5.4 Stop / pause / override semantics (subtle, worth copying conceptually)

- `GameEvents.onTimeWarpRateChanged` is used to detect *external* stops: MJ tags its own changes with
  `_settingRate`; an external drop to index 0 while a UT warp is active latches `_stoppedUT = warpToUT` and clears
  `warpToUT`; an external *increase* clears the latch ("player warped again, MJ may manage") (`:85-111`).
- `StoppedByOther` (`:60-61`) is what the Warp Helper polls to end its own warp (`MechJeb2/MechJebModuleWarpHelper.cs:170-175`).
- Rate-warp requests (landing/ascent/rover) are detected to have stopped by a "last requested tick" counter
  (`_lastRateRequestTick`, allowance of 2 ticks) (`:49-58,258-263`).
- `PauseWarp`/`ResumeWarp` (`:125-142`) block MJ from *raising* warp while still allowing it to lower it — so
  autopilots that need 1× still work.
- `OnFixedUpdate` re-issues `AutopilotWarpToUT(warpToUT)` every tick while a UT warp is active (`:113-123`).

## 5.5 Warp Helper (manual warp-to-event)

`MechJeb2/MechJebModuleWarpHelper.cs`. `WarpTarget ∈ { Periapsis, Apoapsis, Node, SoI, Time, PhaseAngleT,
HoverslamBurn, AtmosphericEntry }` (`:13`), combo strings `#MechJeb_WarpHelper_Combobox_text1..8`
("periapsis", "apoapsis", "maneuver node", "SoI transition", "Time", "Phase angle", "hoverslam burn",
"atmospheric entry") (`:15`; cfg `Localization/en-us.cfg:1013-1020`).

`StartWarp()` resolves `targetUT` once per target (`:34-148`):
- Periapsis/Apoapsis: `Orbit.NextPeriapsisTime/NextApoapsisTime(now)`; apoapsis invalid for hyperbolic
  (`:41-48`).
- Node: `maneuverNodes[0].UT` (`:55-59`).
- SoI: `Orbit.EndUT` unless patch is FINAL (`:50-53`).
- Time: `now + timeOffset` (`:61-63`).
- Phase angle: `ΔanglePerSec = 360/T_target − 360/T_ref`, where the reference orbit is the vessel's if same
  body, else the body's parent orbit; target UT = now + |Δangle/ΔanglePerSec| with 360° wrapping
  (`:65-101`); invalid if periods equal or no comparable orbit.
- Atmospheric entry: `orbit.NextTimeOfRadius(now, R + RealMaxAtmosphereAltitude)` (`:103-121`).
- Hoverslam: the hoverslam simulation's `IgnitionUT` (`:123-135`).

`OnFixedUpdate` (`:157-208`): if warping, each tick warp to `targetUT − leadTime`; if
`target < now + 1` → `MinimumWarp(true)` and stop. It follows the hoverslam target live and stops on
`Core.Warp.StoppedByOther`. `AbortWarp()` → `MinimumWarp(true)` (`:151-155`).
UI: `Warp to:` combo, `Warp for:` offset (Time target), `Phase Angle:` field, `Lead time`, `Quick warp`
checkbox, `Resume/Pause MJ Warp` + `Abort`/`Warp` buttons, and the status line
`Warping to [lead] before <target>.` (`MechJeb2.UI/src/WarpHelperView.cs:56-116`; title
`#MechJeb_WarpHelper_title` = "Warp Helper", cfg `Localization/en-us.cfg:1011`; labels
`#MechJeb_WarpHelper_label1..6`, cfg `:1022-1027`; buttons cfg `:1033-1036`).

## 5.6 Behaviour of attitude and thrust under warp

- **Rails warp** (`Modes.HIGH`, rate index > 0): no physics tick ⇒ `Drive` is not called ⇒ no steering, no
  throttle command, no node-executor throttle. The attitude controller's "disable SAS" write also doesn't run;
  instead the warp controller turns SAS on (`MechJeb2/MechJebModuleWarpController.cs:166-170`), and the stock game
  keeps the attitude through PersistentRotation or SAS. Modules that need real control call
  `MinimumWarp()` when they detect `!MuUtils.PhysicsRunning()` (node executor `:425-429,446-450,469-473`;
  warp helper's `target < now+1`).
- **Physics warp** (`Modes.LOW`, rates ≥2×): `Drive` runs, control laws work but with `DeltaT` = 2–4×0.02; the
  Better controller divides position gain by `DeltaT/0.02` (`BetterController.cs:284-285,320`); MJ clamps its
  `Tf` to `2·DeltaT` (`MJAttitudeController.cs:167`) and PID `Ts` follows `DeltaT`
  (`BetterController.cs:342,402`); the thrust controller's dV math uses `TimeWarp.fixedDeltaTime` implicitly via
  masses only, so it is insensitive; the node executor's Principia path integrates Δv with `fixedDeltaTime`
  (`MechJeb2/MechJebModuleNodeExecutor.cs:666`).
- The executor's warp cadence means the player experiences: long rails warp → 1× for the last 600 s? no — see
  the state flow: `INITIAL_WARP` warps to `ignition − 600 s`; then `ALIGNING`/`WARPING` alternate; `WARPING`
  warps to `ignition − LeadTime` (3 s). So the vessel arrives at 1× about 3 s before ignition.

## 5.7 Keep vs drop

Keep: a **UT-target warp service** with `warpToUT` re-driven every tick; the "float rate = time-to-target"
heuristic; `LeadTime`; a discrete warp ladder; the "pause blocks increases but not decreases" rule; the
player-stop latch; per-event warp targets (periapsis/apoapsis/node/SoI/phase angle); the "cannot steer on rails"
rule that drops to 1× whenever alignment/physics is needed.
Drop/abstract: KSP's `TimeWarp.fetch.warpRates` arrays and altitude limits (replace with your own ladder),
`TimeWarp.SetRate` instant/not-instant notion, SAS/PersistentRotation hack, `warpRates` index semantics,
Kraken workaround, external rate-change event detection (replace with an explicit "user command" signal).

---

# 6. Data model / UI state needed to reproduce this in a non-KSP game

## 6.1 Persistent (per-save / per-craft) state

| Where | Field | Type / default | Source |
|---|---|---|---|
| SmartASS (LOCAL) | mode | `ORBITAL` | `MechJeb2/MechJebModuleSmartASS.cs:63-64` |
| | target | `OFF` | `:66-67` |
| | srfHdg / srfPit / srfRol | 90 / 90 / 0 | `:69-76` |
| | srfVelYaw / srfVelPit / srfVelRol | 0 / 0 / 0 | `:78-85` |
| | rol | 0 | `:87-88` |
| | advReference / advDirection | `SUN` / `DOWN` | `:90-94` |
| | forceRol / forcePitch / forceYaw | false / true / true | `:96-103` |
| | smoothControl / degreesPerSecond | false / 10 °/s | `:108-112` |
| SmartASS (GLOBAL) | autoDisableSmartASS | true | `:105-106` |
| Attitude (GLOBAL) | ActiveController | 3 (Better) | `MechJeb2/MechJebModuleAttitudeController.cs:59-60` |
| | per-controller settings | see §3.2 | `MechJeb2/AttitudeControllers/*` (`Persistent` attrs) |
| | SteeringError | moving average | `MechJeb2/MechJebModuleAttitudeController.cs:41-44` |
| Thrust (GLOBAL/LOCAL/TYPE) | LimitDynamicPressure, MaxDynamicPressure=20000, LimitToPreventOverheats, LimitToPreventFlameout, LimitToPreventUnstableIgnition, AutoRCSUllaging=true, FlameoutSafetyPct=5, ManageIntakes, LimitAcceleration, MaxAcceleration=40, LimitThrottle, MaxThrottle=1, LimiterMinThrottle, MinThrottle=0.05, DifferentialThrottle, ElectricThrottle + lo/hi | `MechJeb2/MechJebModuleThrustController.cs:40-158` |
| Node executor (GLOBAL) | Autowarp=true, LeadTime=3, InitialWarpLeadTime=600, AlignedToleranceDegrees=1, WarpAlignedToleranceDegrees=10, KillRollRotation=true (+ RCSOnly session) | `MechJeb2/MechJebModuleNodeExecutor.cs:13-68` |
| Warp (GLOBAL) | activateSASOnWarp=true, useQuickWarp=false | `MechJeb2/MechJebModuleWarpController.cs:27-31` |
| Warp helper (GLOBAL) | warpTarget=Periapsis, leadTime=0, timeOffset, phaseAngle=0 | `MechJeb2/MechJebModuleWarpHelper.cs:17-29` |
| Node editor (GLOBAL) | per-axis step sizes (default 1 m/s), `timeOffset` shift, `snap` target (Pe/Ap/AN/DN) — the conics display mode is a game setting written directly by the view (`MechJeb2.UI/src/NodeEditorView.cs:243-251`) | `MechJeb2/MechJebModuleNodeEditor.cs:16-40` |
| Window modules (GLOBAL) | rect, showInFlight/showInEditor, isOverlay, locked, enabled flags | `MechJeb2/DisplayModule.cs:59-127,139-203` |

Window-open state is also part of which module is "active" in the menu: `DisplayModule.IsActive()` polls whether
the module is a recursive user of Attitude/Thrust/Rover/Node/RCS (`MechJeb2/DisplayModule.cs:207-234`).

## 6.2 Per-tick derived state (the "vessel state" contract the controllers consume)

Needed by attitude: `R` per reference frame (formulas §2.5), `MoI` (3-vector), `available torque` (3-vector),
`angular velocity` (3-vector), `vessel attitude quaternion` + control-point forward, `DeltaT`,
`thrust axis` (for COT references), `differential-throttle torque`.
Needed by thrust: `mass`, `max thrust along axis`, `min thrust`, `current thrust`, `max engine response time`,
`throttle fixed limit`, plus engine/stage stats for burn-time (`ΔV, thrust, start/end mass, spool-up, KSP stage`
per segment — `MechJeb2/MechJebModuleNodeExecutor.cs:714-772` refers to `FuelStats` fields).
Needed by node executor: `now` (UT), `node.UT`, burn vector or planned Δv, `physics running?`,
`warp rate`, `patched conics available?`.
Needed by warp: `orbit period, next Pe/Ap time, EndUT, phase angle with target`, `atmosphere altitude limit`,
`landed?`, `altitude`, warp-rate ladder, current rate index, warp mode.
Needed by RCS translation: per-direction available thrust `Vector6` (`MechJeb2/Vector6.cs:1-14`).

## 6.3 UI state inventory (what a panel must hold/render)

Smart A.S.S.: `mode`, `target`, the 3 surface angles + 3 surface-velocity angles + `rol`, forcePitch/Yaw/Rol,
smoothControl, degreesPerSecond, advReference/advDirection, and the derived: is-a-target-usable
(patched conics for NODE, target exists for TGT/SVEL/REL/PAR), another module in control (→ AUTO bar + who),
current steering error (for a readout).
Node executor: state string, next-node Δv, burn length/countdown, autowarp, lead time, RCS burn, kill-rotation.
Warp: current rate, target UT, "warping to …" text, paused, stopped-by-other.
Attitude controller: active law, per-law tunables, live diagnostics (axis control mask, torque, MoI,
angular velocity, angular momentum, fixedDeltaTime, steering error).

## 6.4 KSP-only pieces to abstract away

- `patchedConicSolver.maneuverNodes` + `ManeuverNode.GetBurnVector(Orbit)` + `PlaceManeuverNode` + node removal
  (`MechJeb2/MechJebModuleNodeExecutor.cs:521,558-567,622-633`). Replace with your own burn plan object
  (burn UT, Δv vector in an inertial frame, remaining Δv) and an explicit "delete on completion".
- `Planetarium.rotation` de-rotation of the stored burn direction (`:233,618-633`) — in a non-rotating-world
  game you can store the direction in your inertial frame directly.
- `TimeWarp.Modes` / `CurrentRateIndex` / `warpRates` / `GetAltitudeLimit` / `TimeWarp.fixedDeltaTime`.
- `FlightCtrlState` (`s.pitch/roll/yaw/mainThrottle/X/Y/Z`, with trims) and `OnFlyByWire` ordering.
- `Vessel.ActionGroups` SAS + RCS groups, `ModuleRCS.enablePitch/Yaw/Roll`, `ModuleEngines.thrustPercentage`,
  RealFuels ullage, `KSPActionGroup`, `[KSPAction]` attributes, `[Persistent]`/ConfigNode.
- `Vessel.ReferenceTransform` and the `Euler(−90,0,0)` conversion (KSP's "forward is up"); in your engine keep a
  single convention.
- Science/R&D `TechLocked`/`UnlockCheck` (`MechJeb2/ComputerModule.cs:230-287`) — a simple tech gate if desired.
- Multiple MechJebCore instances / master-core concept (`MechJeb2/MechJebCore.cs:536-549`) — a single controller
  manager per player craft suffices.
- `#MechJeb_NewUI_*` and `Localizer` machinery: keep the *keys* and English strings, drop the loader.

---

# 7. Risks / simplifications and recommended design

## 7.1 Recommended architecture for a pure orbital game

1. **Fixed simulation tick** (e.g. 20–50 Hz) with an explicit `dt`; everything below is tick-driven, not
   frame-driven. Reproduce MJ's ordering: world/vessel state → module `onFixedUpdate` → module `drive` (one
   shared control object) → integrator.
2. **One attitude controller**, BetterController's law (cascade: pose error → rate target → torque → normalized
   actuator demand), with:
   - a `Frame` provider with per-frame last-good-frame fallbacks;
   - nose-error/roll-error decomposition instead of Euler angles;
   - `maxOmega = max(α·T_stop, sqrt(2α·θ_stop))` and far/near profile split;
   - roll gating by pointing error (fade 45° → full 5°), integral freeze rules;
   - output deadband + first-order torque filter; actuation from a real torque budget (reaction wheels + RCS +
     gimbal), not a normalized KSP axis.
   Optional simplification: use quaternion-error vector `e = axis·angle` directly (no DirectionTracker, no nose
   split) with a PD + rate loop; you lose most of BetterController's "arrive without overshoot on big slews" but
   keep 90% of the behaviour. If you do that, keep the stopping-profile rate limiter and the roll gate.
3. **One thrust controller** with `throttleFromDv(dv_left, tau)` exactly as §4.2, plus:
   - a mass/thrust/Isp model to compute burn time and half-burn time;
   - explicit `dv_remaining` (planned − burned) instead of KSP node semantics;
   - acceleration/throttle limits if the game models them.
4. **One node executor state machine** (`IDLE → INITIAL_WARP → ALIGNING ⇄ WARPING → LEAD → BURN`) with
   configurable `LeadTime`, alignment tolerances, autowarp, and explicit abort. Terminate on
   `dv_remaining ≤ tol` (suggest 0.05–0.1 m/s) and optionally compute a *centered* burn by igniting at
   `burn_UT − T_half(Δv)` where `burn_UT` is the *impulse-equivalent* time (midpoint of the finite burn).
5. **One warp service** with a UT target, a rate ladder, a lead time, a pause/stop latch, and the rule "you may
   not steer or thrust on rails, so drop to 1× before any control window".
6. **Smart A.S.S. panel** as a pure command selector over the frame provider: mode tabs that only change which
   target buttons are visible; target buttons that set (frame, direction|attitude) and engage; explicit
   pitch/roll/yaw offsets for surface/surface-velocity; force-roll; smooth-command slew for surface angles;
   "AUTO" derived from "someone else holds the controller". Keep the pill labels
   (`OBT/SURF/TGT/ADV`, `PRO\nGRAD`, `NML\n+`, …) — they are the game's most recognisable UI and are all in
   `Localization/en-us.cfg:806-861`.
7. **Blind burn is acceptable** for the first version: no closed-loop re-planning, just Δv accounting. If you
   want more gamey behaviour, add mid-burn correction (recompute the required Δv vector each tick and steer along
   it) — MJ deliberately does not, and that keeps MJ burns "honest".

## 7.2 Simplification ladder (what to cut in what order)

- **Tier 0 (must):** frame provider (ORBIT, SURFACE_NORTH, SURFACE_VELOCITY, TARGET, RELATIVE_VELOCITY,
  MANEUVER_NODE, plus last-good fallbacks), attitude target = quaternion, a PID/PD quaternion attitude law with
  rate limiter, `throttleFromDv`, burn-time/half-burn computation, executor state machine, UT warp with lead,
  panel with OBT/SURF/TGT modes and 12 core targets, kill-rot, force-roll, abort.
- **Tier 1 (fidelity):** nose-pointing split + stopping-distance profile; roll gate; integral freeze; settled
  alignment check; RCS-auto torque enabling; per-axis deadbands; smooth surface-angle command slew; ADV mode with
  all 14 frames and 6 directions; warp helper events (Pe/Ap/node/SoI/phase angle); burn countdown/burn length
  readouts.
- **Tier 2 (KSP-only, omit):** differential throttle QP; RCS ullage; Principia branches; stock SAS/RCS action
  groups; engine gimbal-vs-RCS juggling; KSP `ThrustForDv` vs `TMode` velocity-hold (only needed for landing);
  PersistentRotation/SAS hack; multi-core master election; TechLocked; 4 selectable controllers (keep only one,
  plus maybe a "legacy PID" toggle for debugging).
- **Tier 3 (nice to have):** mini "Maneuver Planner" operations (circularize, change Ap/Pe, plane change) that
  produce a node; node editor with prograde/radial/normal components and snap-to-apsis; execute-all-nodes.

## 7.3 Pitfalls / bugs to avoid when reimplementing

- **Axis order**: MJ stores `(pitch, roll, yaw)` but its setters take `(pitch, yaw, roll)`
  (`MechJeb2/MechJebModuleAttitudeController.cs:173-179`). Pick one order and assert it; the SmartASS force
  toggles are (pitch, yaw, roll) arguments (`MechJeb2/MechJebModuleSmartASS.cs:191`).
- **Node time semantics**: stock `node.UT` is the *centre* of the finite burn and the ignition is
  `UT − halfBurnTime`; other engine models may define node time as ignition. Document yours
  (`MechJeb2/MechJebModuleNodeExecutor.cs:635-648`).
- **Half burn ≠ burn/2** when acceleration varies with mass or staging: integrate Δv over the first half of the
  burn (`:765-766`).
- **Spool-up** shifts both ignition and cutoff; MJ adds it to `burnTime` and `halfBurnTime` and doubles it for
  very short burns (`:786-795`).
- **Direction targets must hold roll**: `AttitudeTo(direction)` sets `OmegaTarget(roll: 0)`
  (`MechJeb2/MechJebModuleAttitudeController.cs:345-346`); otherwise the vessel rolls freely and the burn drifts.
- **COT vs control forward**: when the thrust axis is offset from the control forward, point the *thrust* at the
  burn direction (`INERTIAL_COT`) and measure alignment on the thrust axis, not the control forward
  (`MechJeb2/MechJebModuleNodeExecutor.cs:493-494,596-597`).
- **Don't steer on rails** and don't trust the alignment state across a warp: re-check after dropping to 1×
  (`:371-379,425-429`).
- **NaN guards**: MJ clamps controls after every drive (`MechJeb2/MechJebCore.cs:1319-1338`) and has
  `InvertNoNaN`/`SafeAcos`/clamped `acos` everywhere in the attitude math; a single NaN in torque/MoI will lock
  up a controller otherwise.
- **Controller reset points**: reset PID when the target changes by more than 10° or the reference changes
  (`MechJeb2/MechJebModuleAttitudeController.cs:110-125,442-455`), on explicit re-engage, and when the player
  takes an axis (`:495-502`).
- **Integrator windup during big slews** is why BetterController freezes the position integral while the error
  moves fast and while roll is out of range (`BetterController.cs:350-358`). Without this, big slews overshoot.
- **Roll before translation**: if you model RCS translation, note MJ maps `(x,z,y)→(s.X,s.Y,s.Z)` — a deliberate
  y/z swap due to KSP's RCS axis convention (`MechJeb2/MechJebModuleRCSController.cs:279-281`).
- **Player authority**: MJ gives pitch+yaw back to the player together (one axis of manual input disables both) and
  roll separately (`MechJeb2/MechJebModuleAttitudeController.cs:495-512`) — a good UX rule to copy.
- **State spam**: `OtherUsersControlAttitude` is a per-tick derived flag, not a mode; the UI reads it before
  drawing (`MechJeb2.UI/src/SmartASSView.cs:28-31`). Keep "who controls what" derived, never stored.

---

# Appendix A — formula quick reference

Attitude (default BetterController), per axis i ∈ {pitch, roll, yaw}:
```
α_i        = τ_avail_i / I_i                     (max angular acceleration; 1 if τ=0)
warpFactor = dt / 0.02 ;  posKp = PosKp / warpFactor
effLD      = Soften² · α / (2·posKp²)
ω_max      = max(α·T_stop, sqrt(2·α·max(θ_stop,0)))          [· also ≥ π/T_flip if enabled]
if |e| > 2·effLD:  ω_cmd = Soften·sqrt(2·α·(|e|−effLD))·sign(e)      (bang-bang)
else:              ω_cmd = posPID(e, ω_max)                            (position PID)
ω_cmd_roll *= rollWeight(phi)   ;  |ω_cmd_roll| ≤ 0.5·min(α_pitch,α_yaw)/|ω_cmd_nose|
α_cmd_i    = velPID(ω_cmd_i, ω_measured_i, ±α_i)
τ_cmd_i    = I_i · α_cmd_i
actuation_i = −τ_cmd_i / τ_avail_i     ∈ [−1,1]
```
with `e` = nose/roll error in MJ axis order and `phi` the controlled pointing error.

Legacy MJ PID (per axis, `τ = Tf`):
```
Kd = KdFactor/τ ;  Kp = Kd·(1/(KpFactor·√2))/τ ;  Ki = Kp·(1/(KiFactor·√2))/τ
err = e + Inertia ;  clamp err to ±π ;  scale err,ω by I/τ_avail
ω_limit = sqrt((I/τ_avail)·π·KWlimit)
action = clamp(Kp·err + ∫, ±Kd·ω_limit) + Kd·ω ;  then deadband, then LP filter 1/(τ/dt+1)
```

Throttle from Δv:
```
a_max = F_max_along_axis / m
dv_spool = a_current_along_axis · T_response
throttle = clamp( (dv_left − dv_spool) / ((τ_c + T_response)·a_max), 0.01, 1 )
τ_c = 0.5 s, or 2 s when dv_left ≤ 10 or min accel ≤ 25% of max
```

Burn timing:
```
for stages from current back:
   f = min(seg.ΔV, dv_left)/seg.ΔV
   m1b = m0 / exp(ln(m0/m1)·f)
   a = T / ((m0+m1b)/2)              (× throttleFixedLimit on the current stage)
   burn     += segΔV/a
   halfBurn += min(halfΔvLeft, segΔV)/a
spool-up: if burn < spool/2 → spool = 2·burn ; burn += spool ; halfBurn += spool
ignitionUT = nodeUT − halfBurn                        (stock, nodeUT = burn centre)
countdown  = nodeUT − halfBurn − now
```

Warp:
```
remaining = UT − (now + dt·rateIndex)
quick:   desired = max{ warpRates[i] : i·dt·warpRates[i] ≤ remaining } + 0.1
normal:  desired = clamp(1.0·(UT − now − dt·rateIndex), 1, maxRate)
then choose the highest warp level with rate ≤ desired; increase guards: altitude limit, change complete, ≥2 s
```

Alignment:
```
Aligned()            = angle(burnAxis, storedBurnDir) < 1°
AlignedAndSettled()  = Aligned() ∧ |ω_(pitch,yaw[,roll])| < 0.001 rad/s
warp-aligned (rails) = angle < 10°
```

---

# Appendix B — localization keys cited (English values, `Localization/en-us.cfg`)

Smart A.S.S.: title 802 (`Smart A.S.S.`), edu 804 (`Smart A.C.S.`); mode pills 806-810
(OBT/SURF/TGT/ADV/AUTO); script modes 811-815; target pills 816-838; target script names 839-861;
`button57` = AUTO 862; `button58` = EXECUTE 863; `label1` = "Mode:" 866; `label2` = "Please select a target" 867;
`label3` = "Reference:" 868; `label4` = "Direction:" 869; `checkbox1/2` = "Disable SmartACS/SmartASS
automatically" 871-872; `checkbox3` = "Force roll" 873; per-pill tooltips 1565-1584.
Status: `#MechJeb_NewUI_InControl` 1612, `#MechJeb_NewUI_OtherInControl` 1613.
Maneuver/exec: `#MechJeb_Maneu_Autowarp` 28 ("Auto-warp"), `#MechJeb_Maneu_Tolerance` 30 (unused in code —
the tolerance is now the executor's `AlignedToleranceDegrees`), `#MechJeb_Maneu_Lead_time` 32,
`#MechJeb_Maneu_circularize_title` 239; Node editor buttons 575-581, `checkbox1` Auto-warp 583,
`Label1` "No maneuver node: create one in the Maneuver Planner." 565.
Warp Helper: title 1011, targets 1013-1020, labels 1022-1027, `checkbox1` Quick warp 1029, pause message 1031,
buttons 1033-1036.
Thrust / Utilities (the throttle-limiter surface; no separate "thrust window" content — it is the Utilities
window, `MechJeb2/MechJebModuleThrustWindow.cs:8-45`): `#MechJeb_NewUI_ThrottleLimits` = "Throttle limits",
`#MechJeb_LimitThrottle` = "Limit throttle" 1451, `#MechJeb_LowerThrottleLimit` = "Lower throttle limit" 1452,
`#MechJeb_LimitAcceleration` = "Limit Acceleration" 1499, `#MechJeb_LimittoMaxQ` = "Limit to Max Q" 1445,
`#MechJeb_PreventEngineOverheats` = "Prevent engine overheats" 1446,
`#MechJeb_PreventUnstableIgnition` = "Prevent unstable ignition" 1448,
`#MechJeb_UseRCStoullage` = "Use RCS to ullage" 1449,
`#MechJeb_DifferentialThrottle` = "Differential throttle" 1453, `#MechJeb_ElectricLimit` = "Electric limit" 1454,
`#MechJeb_Utilities_label2` = "Jet safety margin" 997, `#MechJeb_Utilities_label3..5` = the three
"Differential throttle failed…" messages 998-1000, `#MechJeb_NewUI_MeterThrottle`/`MeterAcceleration` (meters),
`#MechJeb_NewUI_Jets` = "Jet engines"; UI wiring `MechJeb2.UI/src/UtilitiesView.cs:26-51,91-115`.
Node execution buttons/palette: "Execute next node" 578 / "Execute all nodes" 579 / "Abort node execution" 580 /
`#MechJeb_NodeEd_checkbox1` Auto-warp 583; new-UI palette `#MechJeb_NewUI_PaletteNodeOne` "Execute next node",
`...NodeAll`, `...NodeAbort`, `#MechJeb_NewUI_RcsBurn` "RCS burn" (+ tooltip "Fly the burns with RCS translation
only, the engines off."), `#MechJeb_NewUI_AddOneBurnOnly` / `AddTooFar` (Add-to-last errors); see
`MechJeb2.UI/src/MechJebCommands.cs:216-340`, `MechJeb2.UI/src/ManeuverPlannerView.cs:284-311`,
`MechJeb2.UI/src/NodeUi.cs:23-54`, and `Localization/en-us.cfg` (grep `MechJeb_NewUI_PaletteNode`).
Action groups: `#MechJeb_OrbitPrograde/Retrograde/Normal/Antinormal/RadialIn/RadialOut/KillRotation/
DeactivateSmartACS` 1516-1523.
Attitude UI: `#MechJeb_AttitudeAdjust_*` labels/checkbox names (see `MechJeb2.UI/src/AttitudeAdjustmentView.cs`
and `Localization/en-us.cfg` ~§"Attitude Adjustment"); controller panel keys
`#MechJeb_AttitudeController_*` and `#MechJeb_NewUI_SectionController` = "Controller".
Other locales: `Localization/es-es.cfg`, `fr-fr.cfg`, `ru.cfg`, `zh-cn.cfg` mirror the same keys; `KodeKit-*.cfg`
hold generic UI strings.

---

# Appendix C — file map (what to read for what)

| Concern | File(s) |
|---|---|
| SmartASS logic | `MechJeb2/MechJebModuleSmartASS.cs` |
| SmartASS window shell | `MechJeb2/MechJebModuleSmartASSWindow.cs`, `MechJeb2/DisplayModule.cs` |
| SmartASS layout | `MechJeb2.UI/src/SmartASSView.cs`, `MechJeb2.UI/src/GuidanceUi.cs` |
| Attitude module / frames / output layer | `MechJeb2/MechJebModuleAttitudeController.cs` |
| Control laws | `MechJeb2/AttitudeControllers/{BaseAttitudeController,MJAttitudeController,BetterController,HybridController,KosAttitudeController,DirectionTracker,TorquePI,KosPIDLoop}.cs` |
| Attitude UI | `MechJeb2.UI/src/AttitudeAdjustmentView.cs`, `AttitudeControllerPanels.cs` |
| Thrust control | `MechJeb2/MechJebModuleThrustController.cs`, `MechJeb2/PIDController.cs` |
| Thrust UI | `MechJeb2/MechJebModuleThrustWindow.cs`, `MechJeb2.UI/src/UtilitiesView.cs` |
| Node execution | `MechJeb2/MechJebModuleNodeExecutor.cs`, `MechJeb2/MechJebModuleNodeEditor.cs` |
| Node UI | `MechJeb2.UI/src/NodeEditorView.cs`, `NodeUi.cs`, `ManeuverPlannerView.cs` |
| Planner operations | `MechJeb2/MechJebModuleManeuverPlanner.cs`, `MechJeb2/Maneuver/*.cs`, `MechJeb2/OrbitalManeuverCalculator.cs` |
| Warp | `MechJeb2/MechJebModuleWarpController.cs`, `MechJeb2/MechJebModuleWarpHelper.cs`, `MechJeb2/MuUtils.cs` |
| Warp UI | `MechJeb2.UI/src/WarpHelperView.cs` |
| Vessel state / plant model | `MechJeb2/VesselState.cs` (frames `:629-668`, torques/MoI `:944-963,1489-1490`, thrust accel `:500-516`) |
| Module framework | `MechJeb2/ComputerModule.cs` (UserPool, Priority), `MechJeb2/MechJebCore.cs` (tick order) |
| RCS translation | `MechJeb2/MechJebModuleRCSController.cs` |
| Roll spin-up (OmegaTarget use) | `MechJeb2/MechJebModuleSpinupController.cs` |
| Localization | `Localization/en-us.cfg` (+ es/fr/ru/zh), `Localization/KodeKit-*.cfg` |
