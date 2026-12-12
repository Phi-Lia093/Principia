# Principia: how trajectories/predictions are computed, cached, updated and rendered during time warp

Reference checkout: `D:\toolchains\Principia-reference`, commit
`6fbcaa968d353550232c8c202fcad09aac902679` ("Merge pull request #4779 from
pleroy/SubsetSanity"). Read-only analysis; no repo files modified.

All citations are `path:line` relative to that checkout. C++20 + absl + protobuf;
template implementations live in `*_body.hpp`, not `.cpp`.

Glossary of the frames/types that recur below:

| name | meaning |
|---|---|
| `Barycentric` | inertial N-body frame (an `Ephemeris<Barycentric>` integrates it) |
| `Navigation` | the current *plotting* frame (rotating/pulsating, body-centred, …) |
| `World` / `AliceSun` | KSP's non-rotating game frame (Unity doubles) |
| `Camera` | pinhole camera frame used by `Perspective` |
| `Instant` | absolute time (int64-based, exact); durations via `Time` |
| `DegreesOfFreedom` | `DirectSum<Position, Velocity>` (`physics/degrees_of_freedom.hpp:17-25`) |
| `DiscreteTrajectory` | vessel/plan trajectory: list of segments of Hermite3-interpolated points |
| `ContinuousTrajectory` | celestial trajectory: piecewise degree-3..17 polynomials |

---

## 1. End-to-end pipeline: live state → prediction → planetarium plot → render

### 1.1 Ownership and lifetime map

```
Plugin (singleton, owns everything)
├── Ephemeris<Barycentric>                        plugin.hpp:557, ephemeris.hpp:66-561
│   ├── bodies (MassiveBody)                       ephemeris.hpp:520
│   └── ContinuousTrajectory per body (Chebyshev)  ephemeris.hpp:529-533
├── Celestial per CityHash (wraps body + trajectory) plugin.hpp:554
├── Vessel per GUID                                plugin.hpp:550
│   ├── trajectory_ (DiscreteTrajectory<Barycentric>) vessel.hpp:463
│   │   └── segments: history… → backstory_ → psychohistory_ → prediction_  vessel.hpp:483-491
│   ├── flight_plans_ (lazily deserialized)         vessel.hpp:496
│   ├── prognosticator_  (RecurringThread, 20 ms)   vessel.hpp:493-494
│   ├── reanimator_      (past reconstruction)      vessel.hpp:473
│   ├── orbit_analyser_  (async analysis)           vessel.hpp:499
│   └── payloads_        (per-plotting-frame data)  vessel.hpp:300-313, 503
├── Renderer (plotting frame + optional target)     plugin.hpp:580, renderer.hpp:59-221
├── ThreadPool<absl::Status> vessel_thread_pool_    plugin.hpp:566
└── Planetarium (NOT owned; created per rendered frame) interface_planetarium.cpp:45-119
```

* `Vessel::trajectory_` is *split into segments*: the comment at
  `vessel.hpp:459-463` says "history segments ending at the backstory and (most
  of the time) the psychohistory and prediction. The prediction is periodically
  recomputed by the prognosticator." Only `prediction_` is replaced wholesale;
  history grows by appending (`vessel.cpp:343-388`).
* `FlightPlan` owns a *second, independent* `DiscreteTrajectory` whose segments
  alternate coast/burn, plus one coast `OrbitAnalyser` per coast
  (`flight_plan.hpp:241-268`). It is *not* the same object as the vessel
  prediction: the plan is the "what if I execute these burns" chain; the
  prediction is "where do I coast from the current actual state".
* `Planetarium` is a *cheap, per-frame* object holding only
  `Parameters{sphere_radius_multiplier, angular_resolution, field_of_view}`,
  a `Perspective<Navigation, Camera>`, pointers to the ephemeris/plotting frame,
  and a lambda converting `Navigation` positions to KSP `ScaledSpace`
  (`planetarium.hpp:54-85, 170-174`). It caches nothing. It is created and
  destroyed on every rendered frame from C# (`gl_lines.cs:38-79`,
  `ksp_plugin_adapter.cs:2456-2466`).

### 1.2 The flow, in order

1. **Live state enters the plugin** (KSP/Unity main thread, fixed 20 ms game tick).
   `Precalc` calls `plugin_.AdvanceTime(universal_time, Planetarium.InverseRotAngle)`
   (`ksp_plugin_adapter.cs:1790-1793`), then for every *packed* vessel starts
   `FutureCatchUpVessel` (async) (`ksp_plugin_adapter.cs:1800-1806`).
   `AdvanceTime` sets `current_time_`, `Prolong`s the ephemeris to `current_time_`,
   recomputes the planetarium rotation, clears loaded vessels
   (`plugin.cpp:782-795`).
2. **Actual trajectories advance.** In the `WaitForFixedUpdate` coroutine:
   parts/collisions are reported, then `CatchUpLaggingVessels` runs every pile-up
   in the thread pool and *waits* for all futures (`plugin.cpp:797-827`),
   then `UpdatePredictions()` runs (`ksp_plugin_adapter.cs:1652-1665`).
   The loaded active vessel is integrated with the game physics + intrinsic
   forces; packed vessels were already integrated asynchronously and are awaited
   in the `Early` timing stage (`ksp_plugin_adapter.cs:1830-1858`).
3. **Prediction is refreshed asynchronously** (only if the map is open — see
   §2.4). `Plugin::UpdatePrediction(guids)` → `Vessel::RefreshPrediction()` →
   `RecurringThread::Put(params)` + `Start()` + non-blocking `Get()`
   (`plugin.cpp:944-972`, `vessel.cpp:531-557`). A background thread runs
   `FlowPrognostication` (`vessel.cpp:1236-1270`), and the *result is attached on
   the main thread* either in `Vessel::AdvanceTime` or in `RefreshPrediction`
   (`vessel.cpp:378-383, 554-556`), replacing the `prediction_` segment
   (`vessel.cpp:1326-1346`).
4. **Plot request.** In `LateUpdate`, a `RenderingActions` component is attached
   to the planetarium camera and `pre_cull` renders trajectories
   (`ksp_plugin_adapter.cs:1113-1134`, `rendering_actions.cs:13-17`). Each frame
   creates a `DisposablePlanetarium` and calls `plotter_.PlotTrajectories(...)`
   (`ksp_plugin_adapter.cs:2455-2466`). Plot calls fetch the *currently attached*
   prediction/psychohistory/plan segments, build a time-restricted view, and ask
   `Planetarium` for vertices (`interface_planetarium.cpp:132-436`).
5. **Vertices → GPU.** The C# copies the vertex array into a `Mesh` and draws it
   with `Graphics.DrawMesh` as `LineStrip`/`Lines` (`plotter.cs:253-308`).

### 1.3 Data types at the API boundary

* Interface functions are C ABI `__cdecl`, wrapped in `journal::Method<Profile>`
  (`journal/method.hpp:42-81`); declarations live in a build-generated
  `ksp_plugin/interface.generated.h` (`interface.hpp:89`).
* Plot output is `ScaledSpacePoint` = three `float`s (`planetarium.hpp:40-47`),
  i.e. **precision is dropped only at the very last step**; all propagation,
  caching and sampling is double/quantity-typed.
* The caller supplies the vertex buffer and its capacity; the plugin reports the
  used count (`interface_planetarium.cpp:132-175`).

---

## 2. Threading / timing model

### 2.1 Which work runs where

| work | thread | evidence |
|---|---|---|
| `Plugin::AdvanceTime`, ephemeris `Prolong` | Unity main thread | `plugin.cpp:782-795`; `ksp_plugin_adapter.cs:1793` |
| pile-up integration (`DeformAndAdvanceTime`) | `vessel_thread_pool_`, size `2 × hardware_concurrency` | `plugin.cpp:137-138, 797-827`; `pile_up.cpp:111-121` |
| waiting for pile-up futures | main thread (blocking) | `plugin.cpp:812-816`; `ksp_plugin_adapter.cs:1837-1850` |
| prediction (`FlowPrognostication`) | per-vessel `RecurringThread`, ≤ 50 Hz | `vessel.cpp:97-101`; `base/recurring_thread.hpp:37-40`; `base/recurring_thread_body.hpp:42-52` |
| past reconstruction (reanimation) | per-vessel `Reanimator` thread; results queued and merged on main thread | `vessel.hpp:471-481`; `vessel.cpp:390-436, 1218-1235` |
| ephemeris prolongation for the flight plan | dedicated `std::jthread` | `flight_plan.cpp:658-689` |
| orbit analysis | own `std::jthread`, 1024 progress chunks | `orbit_analyser.hpp:279-292`; `orbit_analyser.cpp` (`progress_bar_steps = 0x1p10`) |
| flight-plan segment computation / edit | **main thread, synchronous** | `interface_flight_plan.cpp:421-432` → `flight_plan.cpp:164-187` |
| planetarium sampling (vertices) | main thread (render callback) | `ksp_plugin_adapter.cs:1122-1128` |

Thread-safety contract of the ephemeris: "the integration functions (Prolong,
FlowWithFixedStep, FlowWithAdaptiveStep) can be called concurrently as long as
their parameters designate distinct objects" (`ephemeris.hpp:63-65`).

### 2.2 The async channel pattern (important, easy to copy)

`RecurringThread<Input, Output>` has a **single input slot and a single output
slot**:

* `Put(input)` **overwrites** any pending input (`recurring_thread_body.hpp:72-75`);
* `Get()` is **non-blocking** and returns/consumes the last completed output
  (`recurring_thread_body.hpp:78-85`);
* the worker runs at most once per `period` (20 ms) and skips if there is no input
  (`recurring_thread_body.hpp:42-52, 88-109`).

Consequences (these are exactly the anti-stutter properties):

* a burst of `UpdatePrediction` calls during warp collapses to one computation;
* the main thread never waits for a prediction: `RefreshPrediction` puts the new
  seed, then takes whatever is available; if nothing is available the **previous
  prediction is kept** and re-attached (`vessel.cpp:378-383`).
* when the previous prediction is re-attached it is *clipped to start after the
  new psychohistory end* so it can never disagree with live state
  (`vessel.cpp:1326-1335`; `upper_bound(psychohistory_back)` then `ForgetBefore`).

### 2.3 Budgets instead of a wall-clock frame budget

There is no explicit "milliseconds per frame" budget. Instead Principia bounds
*work units*:

* `FlightPlan::max_ephemeris_steps_per_frame = 1000` (`flight_plan.hpp:152`).
  It is used wherever the whole-system ephemeris may have to be prolonged
  (`flight_plan.cpp:88-90, 184-186, 248-250, 447-452, 669`) and in the vessel
  prognostication (`vessel.cpp:1248, 1257`). With the 35-minute ephemeris step
  (`integrators.cpp:45-52`) this caps a single call at ≈ 1000 × 35 min ≈ 24.3
  days of celestial motion — this is the real "budget" for N-body work per
  request.
* `max_steps_in_prediction = 1 << 24` (`plugin.cpp:86-87`) caps how far the UI may
  push prediction work; the UI's array tops out at `1 << 24`
  (`main_window.cs:612-616`).
* Prediction length is controlled by **step count** (`max_steps`), not by a time
  horizon; the UI exposes steps `{2^2 … 2^24}` and tolerances `{1 mm … 10 km}`
  (`main_window.cs:608-619`).
* Vertex count cap is the caller's buffer size = **10,000** (§3.5).
* Plotting happens only when the map is open (§2.4), so the cost is zero in
  normal flight.
* Partial results are explicitly allowed: `RecomputeSegmentsAvoidingDeadlineIfNeeded`
  retries with `max_ephemeris_steps = 0` and the comment *"Ask for 0 steps
  because this is called often on the UI thread"* (`flight_plan.cpp:455-471`).

### 2.4 When predictions are recomputed vs reused

`UpdatePredictions()` in C# **immediately returns unless `MapView.MapIsEnabled`**
(`ksp_plugin_adapter.cs:539-565`). So:

* in flight view: no prediction integration at all; the prognosticator is
  stopped for vessels that are no longer predicted (`plugin.cpp:966-971`);
* in map view: `UpdatePrediction` is called once per fixed step (≈ 50 Hz wall
  clock), which is a `Put`+`Start`; actual integration happens on the worker at
  ≤ 50 Hz and may take much longer than 20 ms;
* during warp the fixed-step *rate* stays ~50 Hz wall clock, but the game-time
  `Δt` per call becomes `Planetarium.TimeScale * Planetarium.fetch.fixedDeltaTime`
  (`ksp_plugin_adapter.cs:1381`). The prediction seed therefore jumps in game
  time; the old prediction keeps being drawn until a new one is attached.

### 2.5 Time warp specifics

There is **no warp branch in the plugin**. Warp is expressed by:

1. a larger `Δt` per `AdvanceTime`, hence more fixed ephemeris steps in
   `Plugin::AdvanceTime → ephemeris_->Prolong(current_time_)` (`plugin.cpp:792`);
2. pile-up integration: **coasting pile-ups use a fixed-step symplectic
   integrator** and only burns/forced pile-ups use the adaptive one
   (`pile_up.cpp` `PileUp::AdvanceTime`, branch on
   `intrinsic_force_ == Vector<Force, Barycentric>{}`); this is why warp is cheap
   — the cost is `Δt / 10 s` cheap steps instead of `Δt` worth of adaptive work;
3. packed vessels are advanced **asynchronously** in `Precalc`
   (`ksp_plugin_adapter.cs:1800-1806`) and awaited later
   (`ksp_plugin_adapter.cs:1837-1850`), so the game-physics part of the frame is
   not serialized behind them.

### 2.6 Journal

Every interface call is wrapped in `journal::Method<Profile>` (recorded to a
file, replayable). It is a debugging/regression tool, not part of the runtime
pipeline, but it does force **synchronous** prediction so replays are
deterministic: `principia__ActivatePlayer`/`ActivateRecorder` call
`Vessel::MakeSynchronous()` and deactivation calls `MakeAsynchronous()`
(`interface.cpp:336-367`; `vessel.cpp:1035-1041, 1503-1509`). In release builds
the default is asynchronous (`vessel.cpp:1503-1509`).

---

## 3. Trajectory representation and sampling

### 3.1 Celestial: `ContinuousTrajectory` (Chebyshev / Newhall polynomials)

* Piecewise polynomials in the **monomial basis**, each valid on a time interval;
  stored sorted by interval end (`continuous_trajectory.hpp:169-184`).
* Constructed with a fixed `step` and a `tolerance`
  (`continuous_trajectory.hpp:53-60`). For the ephemeris: step **35 min**,
  integrator `BlanesMoan2002SRKN14A`, fitting tolerance **1 mm**,
  geopotential tolerance `2^-24` (`integrators.cpp:40-52`).
* **Degree is adaptive**: `min_degree = 3`, `max_degree = 17`,
  `max_degree_age = 100` (`continuous_trajectory_body.hpp:35-37`). On each new
  approximation the degree is increased while the error estimate exceeds
  `adjusted_tolerance_`, decreased on numerical instability, reset to the minimum
  when the degree is "too old", and the tolerance itself is nudged when the
  error stops decreasing (`continuous_trajectory_body.hpp:761-853`).
* Evaluation is a binary search plus a **cached last-accessed polynomial index**
  (O(1) in the common clustered-access case; the comment claims a 7× speedup,
  `continuous_trajectory.hpp:235-248`).
* `t_max()` may lag the last appended point until a polynomial is fitted
  (`continuous_trajectory.hpp:93-98`). `last_points_` holds the not-yet-fitted
  tail (`continuous_trajectory.hpp:253-257`).
* Prolongation: `Ephemeris::Prolong(t, max_steps)` integrates at most
  `instance_time + max_steps * step`, i.e. `max_steps` fixed steps
  (`ephemeris_body.hpp:292-323`). It iterates `Solve` until `t_max()` reaches the
  desired time because a series may not be fully determined after one solve.
* Thread-safe (`continuous_trajectory.hpp:47-49`).

### 3.2 Vessel / flight plan: `DiscreteTrajectory` (cubic Hermite + downsampling)

* `DiscreteTrajectory` = ordered list of segments; each segment is an
  `absl::btree_set` of points ordered by time
  (`physics/discrete_trajectory_types.hpp:97-101`, `discrete_trajectory.hpp:220-231`).
* Each point stores `(time, DegreesOfFreedom)` **plus** an `Interpolation` =
  `Hermite3<Position, Instant>` + an upper bound on the interpolation error
  (`discrete_trajectory_types.hpp:48-77`). Hermite3 is a cubic matched to
  position *and* velocity at both ends (`numerics/hermite3.hpp:21-42`), so the
  curve is C¹ and tangents are physically meaningful.
* **Downsampling**: when appending with `DownsamplingParameters{tolerance}`,
  the new Hermite is compared to the previous one, the error bound accumulates as
  `‖h_new − h_old‖_{L∞L₂}`, and if the accumulated bound stays below `tolerance`
  the previous point is *replaced* by the new one instead of appending
  (`discrete_trajectory_segment_body.hpp:434-476`; the bound is stored in
  `downsampling_error_`, `discrete_trajectory_segment.hpp:227-229`). Default
  tolerance: **10 m** for vessel history (`integrators.cpp:23-29`), **1 mm** for
  orbit analysis (`integrators.cpp:31-35`).
* Splitting/merging is cheap and structural: `NewSegment`, `AttachSegments`,
  `DetachSegments`, `DeleteSegments`, `ForgetAfter`, `ForgetBefore`, `Merge`
  (`discrete_trajectory.hpp:88-119`). This is what makes incremental plan
  recomputation and prediction replacement O(changed) instead of O(whole).
* `DiscreteTrajectoryView` is a copyable `[begin,end)` window with
  `Restrict(t_min,t_max)`; the view can have `size()==0` yet still be evaluable
  over its whole time range because evaluation interpolates between the
  neighbouring points (`discrete_trajectory_view.hpp:66-103`).

### 3.3 What the shipping renderer actually samples: `PlotMethod4`

All shipping `PlanetariumPlot*` calls use **`PlotMethod4`**
(`interface_planetarium.cpp:166, 203, 266, 330, 394, 428`). Methods 0–3 exist but
are used only by tests (`planetarium_test.cpp:355-636`). PlotMethod4:

* Iterates the time-restricted `TrajectoryView`/`DiscreteTrajectoryView` of the
  trajectory in either direction (`reverse` for history/past).
* Starts with `Δt = final_time − previous_time` (the whole remaining span), then
  adapts (`planetarium_body.hpp:175`).
* Error metric: it computes the trajectory's projected *proper motion* (uniform
  rotation on the great circle seen from the camera,
  `planetarium_body.hpp:278-282`), subtracts the chord's projected velocity, fits
  a cubic Hermite to the **difference**, and takes the **RMS apparent angular
  displacement** over the step, normalized by `Δt`; the squared-norm integral is
  done with 4-point Gauss–Legendre (exact for degree 7; the squared norm is
  degree 6) (`planetarium_body.hpp:211-258`).
* Accept when `rms ≤ angular_resolution`; retry multiplying
  `Δt *= 0.9 * sqrt(angular_resolution / rms)` — square root because the error is
  quadratic in time; the comment says the 0.9 safety factor *"prevents
  catastrophic retries"* (`planetarium_body.hpp:191-197, 258`).
* Emits one vertex per accepted step through
  `plotting_to_scaled_space_(t, position)` (`planetarium_body.hpp:264`), which is
  `Navigation → World → ScaledSpace` with the inverse scale factor
  (`interface_planetarium.cpp:104-113`).
* Guards: if `t == previous_time` it logs *"step size is effectively zero.
  Singularity or stiff system suspected."* and returns
  (`planetarium_body.hpp:200-205`); the loop is bounded by
  `points_added < max_points` (`planetarium_body.hpp:188`).
* Each sample evaluates the trajectory **and** the plotting frame at time `t`:
  for a `Barycentric` trajectory it calls
  `plotting_frame_->ToThisFrameAtTimeSimilarly(t)` per sample
  (`planetarium_body.hpp:42-50`), which costs ephemeris/rotation evaluations per
  vertex.
* `minimal_distance` (distance of the closest vertex to the camera) is returned
  for celestial plots so the C# can cull celestial subtrees
  (`planetarium_body.hpp:267-275`; `plotter.cs:186-235`).

The legacy 2-D methods document the alternatives:

* `PlotMethod0` raw points; `PlotMethod1` coalesces to a focal-plane tolerance
  (`planetarium.cpp:52-132`);
* `PlotMethod2` projects to ℝP², clips at the focal plane and hides segments
  behind celestial spheres, with `max_plot_method_2_steps = 10'000`
  (`planetarium.cpp:27-29, 134-258`) and the same quartic-error step rule
  `Δt *= 0.9 * (tan²res/err)^{1/4}` (`planetarium.cpp:190-219`);
* `PlotMethod3` 3-D with the *sagitta* metric and `tan²` errors
  (`planetarium_body.hpp:61-146`).

PlotMethod4 is 3-D and does **no sphere hiding and no focal-plane clipping** —
occlusion is left to the GPU depth buffer. That is a deliberate
smoothing/cost trade-off.

### 3.4 Collision truncation is done *outside* the plotter

The prediction/flight-plan line is simply **cut at the first collision time**:

1. C# asks for the first collision through a push-pull `CollisionExecutor` and
   feeds it a terrain-radius callback (`ksp_plugin_adapter.cs:2597-2640`;
   `interface_collision.cpp:32-105`).
2. `Plugin::ComputeAndRenderFirstCollision` computes apsides with respect to the
   celestial, converts them to collision intervals, and bisects to
   `max_collision_error = 10 m` (`plugin.cpp:1037-1090, 89-101`;
   `physics/apsides.hpp:48-73`).
3. `ComputeApsides` finds the apsides by watching the sign change of
   `d(r²)/dt`, fitting a cubic Hermite of `r²` between the two samples and taking
   its extrema (falling back to linear interpolation on ill-conditioning);
   `max_points` caps each output set (`apsides_body.hpp:56-147`).
4. `ComputeFirstCollision` approximates the terrain with Чебышёв degree 8 and
   states the error bound holds below `max_collision_speed = 10 km/s`
   (`apsides_body.hpp:42-54`).
5. The collision time is passed back as `t_max` into `PlanetariumPlotPrediction`
   /`PlanetariumPlotFlightPlanSegment`, which call
   `view.Restrict(InfinitePast, t_max)` before sampling
   (`interface_planetarium.cpp:163-165, 200-202`).

That is why the drawn prediction stops exactly at the ground.

### 3.5 Vertex count / buffer bound = 10,000

* C# owns a fixed pinned array `new UnityEngine.Vector3[10_000]` and passes its
  size as `vertices_size` (`plotter.cs:320-330`).
* `vertices_size` is forwarded as `max_points` to `PlotMethod4`
  (`interface_planetarium.cpp:166-172`), whose loop stops at that count — the
  tail of the trajectory is silently **truncated**, not resampled.
* `DrawLineMesh` hard-fails if a count ever exceeds the buffer
  (`plotter.cs:257-262`).
* The same 10,000 figure reappears as `max_plot_method_2_steps`
  (`planetarium.cpp:28`).

### 3.6 Apsides / nodes / closest approaches

`DistinguishedPoints<Frame> = absl::btree_map<Instant, DegreesOfFreedom<Frame>>`
(`physics/apsides.hpp:35-36`). They are computed on demand from the cached
trajectories and converted to `World` by
`Renderer::RenderDistinguishedPointsInWorld` (`renderer.hpp:112-117`;
`plugin.cpp:1011-1035`). Notably, apsides are **not** cached: *"TODO(phl): We
should cache the apsides"* (`plugin.cpp:1049`).

---

## 4. Caching, incremental update, re-anchoring

### 4.1 What is cached, and for how long

| cache | lifetime / invalidation |
|---|---|
| Ephemeris `ContinuousTrajectory` per body | grows monotonically (`Prolong`); `t_min` extended backwards only by reanimation |
| `Vessel::trajectory_` history segments | appended every `AdvanceTime`; `psychohistory_` deleted and rebuilt each tick (`vessel.cpp:343-357`) |
| `Vessel::prediction_` segment | replaced wholesale on each new prognostication (`vessel.cpp:1326-1346`) |
| `Vessel::prognosticator_` output slot | single slot, consumed by `Get()` (`recurring_thread_body.hpp:78-85`) |
| reanimated past chunks | queued in `reanimated_trajectories_`, merged on main thread (`vessel.hpp:475-481`) |
| `FlightPlan` coast/burn segments | recomputed incrementally from the edited manœuvre (`flight_plan.cpp:184-186, 639-645`) |
| coast `OrbitAnalyser` results | per coast, refreshed by `RefreshAnalysis` (`orbit_analyser.hpp:218-230`) |
| `Renderer` plotting frame, `cached_planetarium_rotation_` | invalidated by `SetMainBody`/`UpdatePlanetariumRotation` (`plugin.hpp:568-571`; `plugin.cpp:1739`) |
| `Planetarium` vertices | **never cached** — resampled every frame from the cached curves |
| apsides / nodes / closest approaches | not cached (on-demand) |
| payload per plotting frame (`plottable_time_interval`) | set by the client per frame, `vessel.hpp:300-313` |

### 4.2 Flight-plan incremental update

Segments alternate, start and end with a coast:
`segments_[0]=coast, [1]=burn, [2]=coast, …`; `number_of_segments = 2·manœuvres+1`
and the last `anomalous_segments_` are marked bad (`flight_plan.hpp:245-250`).

On `Insert(i)`:

1. validate the burn fits between neighbours (`flight_plan.cpp:164-177`);
2. insert the manœuvre and a fresh coast analyser (`flight_plan.cpp:178-181`);
3. recompute initial masses of later manœuvres (`flight_plan.cpp:647-656`);
4. `PopSegmentsAffectedByManœuvre(i)` keeps `2i+1` segments and resets the last
   one (`flight_plan.cpp:639-645`);
5. `ComputeSegments(manœuvres_.begin()+i, end, max_ephemeris_steps_per_frame)`
   recomputes only from there (`flight_plan.cpp:184-186`).

`Remove`, `Replace`, `SetDesiredFinalTime`, `SetAdaptiveStepParameters` follow the
same pattern (`flight_plan.cpp:189-261`). `ComputeSegments` flows the
last coast to the manœuvre's initial time, `AddLastSegment()`, flows the burn,
`AddLastSegment()`, and finally flows the last coast to
`max(desired_final_time_, back().t_max())` (`flight_plan.cpp:525-608`). Coasting
uses `FlowWithAdaptiveStep(NoIntrinsicAcceleration, adaptive_step_parameters_)`;
burns use either `InertialIntrinsicAcceleration` or
`FrenetIntrinsicAcceleration` with the generalized integrator
(`flight_plan.cpp:473-523`). Failures mark the segment anomalous and leave all
later segments empty rather than aborting the whole plan
(`flight_plan.hpp:188-193`, `flight_plan.cpp:539-579`).

Ephemeris reachability is handled by a **background prolongator**: a
stoppable `std::jthread` loops `sleep(20 ms); ephemeris_->Prolong(desired,
1000 steps)` (each Prolong is documented as ≈ 40 ms) explicitly *"to give the
main thread a chance"* (`flight_plan.cpp:658-689`).

### 4.3 Prediction re-anchoring / consistency with live state

* The prediction is always seeded at **the last point of the psychohistory**
  (`vessel.cpp:539-542`), i.e. the actual current state — so it cannot drift from
  the live vessel.
* Before attaching, points at or before the psychohistory end are dropped
  (`upper_bound(psychohistory_back)` + `ForgetBefore`), and the old prediction
  segment is deleted (`vessel.cpp:1326-1346`). The comment notes this is required
  because the two points would otherwise have slightly different DOF (#4239).
* `RefreshPrediction(time)` truncates the fresh prediction at `time` so it does
  not overrun the target vessel's prediction when a target is selected
  (`vessel.cpp:559-562`; `plugin.cpp:952-965`).
* `Plugin::ExtendPredictionForFlightPlan` multiplies the target vessel's
  `max_steps` by 4 (capped at `1<<24`) when the plan is longer than the
  prediction (`plugin.cpp:987-1009`).
* The flight plan is anchored at the **start of the non-collapsible segment**
  (`backstory_->back()`, `vessel.cpp:445`), not at `now`, and is *rebased* when
  live history overtakes it: `RebaseFlightPlan` re-creates the plan at
  `backstory_->back()`, keeps only future burns, and returns `UNAVAILABLE` if
  `now` is inside a planned burn (`vessel.cpp:491-529`;
  `interface_flight_plan.cpp:535-546`).
* Segment boundaries are also created at physics transitions:
  `DetectCollapsibilityChange` / `EnactCollapsibilityChange` create a
  segment/checkpoint when the vessel starts or stops being in inertial motion
  (e.g. RCS/burn start), so the non-collapsible part is reconstructible
  (`vessel.hpp:136-139`; `vessel.cpp:1348-1470`).
* Optional per-plotting-frame trimming: the client can store a
  `plottable_time_interval` in `Vessel::PlottingFramePayload`, and every plot
  call restricts the view to it (`vessel.hpp:300-313`;
  `interface_planetarium.cpp:150, 196, 246, 262, 326, 376, 391`).

---

## 5. Prediction during warp and during a burn

### 5.1 Exact behaviour

* Predictions are **never recomputed synchronously in the frame** in release
  builds (`vessel.cpp:1503-1509`; `vessel.cpp:549-553`). They are computed on the
  prognosticator thread at ≤ 50 Hz (`vessel.cpp:97-101`) and applied on the main
  thread by a non-blocking consume.
* `Vessel::AdvanceTime` (per fixed step) does: detach the prediction, delete and
  rebuild the psychohistory from the parts, then *either* attach the newly
  computed prognostication *or re-attach the old prediction*
  (`vessel.cpp:343-388`).
* `FlowPrognostication` flows from the psychohistory end to
  `ephemeris_->t_max()` with the vessel's prediction parameters and
  `max_ephemeris_steps_per_frame`, and if it reached `t_max()` flows again toward
  `InfiniteFuture` with the same step budget (which prolongs the ephemeris by up
  to another 1000 × 35 min) (`vessel.cpp:1236-1270`). Statuses other than
  `CANCELLED` are swallowed and the short trajectory is used — a failed/partial
  prognostication still yields a drawable (shorter) prediction
  (`vessel.cpp:1259-1269`).
* During **warp** the prediction seed jumps by `TimeScale × fixedDeltaTime` per
  fixed step; the previously attached prediction is reused and clipped
  (`vessel.cpp:378-383, 1326-1335`). The planetarium then re-samples that curve
  every rendered frame.
* During a **burn**: the live pile-up carries an intrinsic force, so
  `PileUp::AdvanceTime` takes the **adaptive** branch with 1 m / 1 m/s
  tolerances (`pile_up.cpp` `PileUp::AdvanceTime`; `integrators.cpp:54-63`), and
  the vessel history receives dense adaptive points (which is why
  `Vessel::AdvanceTime` notes that the *history* can also have been integrated
  with an adaptive step integrator, issue #2931, `vessel.cpp:349-353`).
  The flight plan becomes stale; `RebaseFlightPlan` refuses to rebase while
  `now` is inside a planned manœuvre (`vessel.cpp:497-506`).

### 5.2 Potential stutter sources (and the mitigations present in the code)

| source | evidence | mitigation in code |
|---|---|---|
| main thread waits for **all** pile-up integrations each fixed step | `plugin.cpp:812-816`; `ksp_plugin_adapter.cs:1837-1850` | parallel pool of `2×cores` (`plugin.cpp:137-138`); fixed-step coasting (`pile_up.cpp`); packed vessels pre-started in `Precalc` (`ksp_plugin_adapter.cs:1800-1806`) |
| synchronous whole-ephemeris `Prolong` per `AdvanceTime` | `plugin.cpp:792` | fixed step 35 min, warp Δt/frame is typically ≤ 1 step; other callers are step-capped (`flight_plan.hpp:152`) |
| flight-plan edits integrate on the UI thread | `interface_flight_plan.cpp:421-432` | only from the edited manœuvre forward (`flight_plan.cpp:639-645`); step-capped; deadline-retry with 0 steps (`flight_plan.cpp:455-471`) |
| `GetSegmentAvoidingDeadlines` may recompute during drawing | `flight_plan.cpp:289-300` | comment: *"Ask for 0 steps because is this called often on the UI thread"* (`flight_plan.cpp:469-470`) |
| per-frame planetarium sampling cost | `planetarium_body.hpp:148-276` | vertex cap = buffer size (10 k); `angular_resolution` = 1 arcmin; only sampled for visible trajectories; `minimal_distance` culling (`plotter.cs:232-235`) |
| prediction integration cost | `vessel.cpp:1236-1270` | async 20 ms recurring thread; single-slot input/output; reuse-last-good; only when the map is open |
| orbit analysis / reanimation compete for cores and memory | `orbit_analyser.hpp:279-292`; `vessel.hpp:471-481` | own thread with interrupt/progress, results merged on main thread in bounded chunks |
| apsides recomputed per query | `plugin.cpp:1049` | accepted; `max_points` caps the work (`apsides_body.hpp:137-139`) |

There are no explicit comments about "stutter" in the repository; the
smoothness story is structural (cached curves + per-frame resampling + async
prediction + budgets), and the only literal mentions of deadlines/budgets are the
ones cited above.

### 5.3 Why the lines look smooth

1. The curves themselves are C¹ (cubic Hermite with both positions and
   velocities; `numerics/hermite3.hpp:21-42`) and error-bounded (Chebyshev
   Newhall with 1 mm fitting tolerance for planets; downsampling error bound for
   vessels).
2. Sampling is **screen-space adaptive**: the chord-to-curve apparent angular
   error is driven to ≈ `angular_resolution` = 1 arcmin
   (`gl_lines.cs:77`; `planetarium.cpp:31-38`), so the polyline is always at
   least as fine as a pixel-sized feature at the current zoom.
3. Vertex density increases automatically where curvature or distance demands it
   (the metric is an angle seen from the camera, so far/curved parts get more
   points), and the step never exceeds the remaining span.
4. Vertices are recomputed every frame from cached curves, so zoom/pan changes are
   immediate and never trigger propagation.
5. Double precision throughout; float only in `ScaledSpacePoint`
   (`planetarium.hpp:40-47`).

---

## 6. Numbers, constants, performance characteristics, and the API a standalone needs

### 6.1 Constant table

| quantity | value | citation |
|---|---|---|
| Ephemeris integrator/step | `BlanesMoan2002SRKN14A`, 35 min | `integrators.cpp:45-52` |
| Ephemeris fitting tolerance | 1 mm; geopotential `2^-24` | `integrators.cpp:40-43` |
| Chebyshev degree range | 3 … 17, reset after 100 approximations | `continuous_trajectory_body.hpp:35-37` |
| History integrator/step | `Quinlan1999Order8A`, 10 s | `integrators.cpp:65-71` |
| Psychohistory params | `DormandPrince1986RKN434FM`, max_steps `INT64_MAX`, 1 mm, 1 mm/s | `integrators.cpp:73-82` |
| Prediction params (default) | `DormandPrince1986RKN434FM`, max_steps **1000**, 1 m, 1 m/s | `integrators.cpp:84-92` |
| Burn params | `Fine1987RKNG34` (generalized), max_steps **1000**, 1 m, 1 m/s | `integrators.cpp:54-63` |
| UI prediction steps / tolerances | `2^2 … 2^24`; `1 mm … 10 km`; defaults 1 cm / 1024 steps | `main_window.cs:608-619` |
| Prediction step cap | `max_steps_in_prediction = 1<<24` | `plugin.cpp:86-87` |
| Ephemeris step budget per request | `max_ephemeris_steps_per_frame = 1000` (≈ 24.3 days) | `flight_plan.hpp:152`; `ephemeris_body.hpp:299-301` |
| Prognosticator period | 20 ms (≈ 50 Hz) | `vessel.cpp:97-101` |
| Flight-plan prolongator | sleep 20 ms, `Prolong` ≈ 40 ms | `flight_plan.cpp:661-671` |
| Vessel thread pool | `2 × hardware_concurrency` | `plugin.cpp:137-138` |
| Downsampling tolerance (history) | 10 m | `integrators.cpp:23-29` |
| Downsampling tolerance (orbit analysis) | 1 mm | `integrators.cpp:31-35` |
| Plot vertex cap | 10,000 (C# pinned buffer) | `plotter.cs:320-330` |
| Plot legacy step cap | `max_plot_method_2_steps = 10'000` | `planetarium.cpp:27-29` |
| Angular resolution | 1 arcmin = `2π/(360·60)`; focal 1 m; sphere radius multiplier 1.0 | `gl_lines.cs:69-79`; `interface_planetarium.cpp:95-102` |
| Plot step safety factor | 0.9 | `planetarium_body.hpp:197`; `planetarium.cpp:197` |
| Collision error | 10 m (`max_collision_error`) | `plugin.cpp:89-101` |
| Collision terrain approximation | Чебышёв degree 8; bound valid below 10 km/s | `apsides_body.hpp:42-54` |
| Map marker cap | 64 per provenance | `map_node_pool.cs:9` |
| Orbit-analysis progress chunks | 1024 (`0x1p10`) | `orbit_analyser.cpp:264-271` |
| Unlimited ephemeris steps sentinel | `INT64_MAX` | `ephemeris.hpp:80-81` |

### 6.2 API surface a standalone engine would need

Organized as the *conceptual* interface (Principia's C ABI is the shape, not the
names):

1. **World/model**
   - create bodies (gravity models, initial state, parent hierarchy);
   - `Prolong(t, max_steps)` and `t_min()/t_max()`;
   - `EvaluatePosition/Velocity/DOF(body, t)`;
   - optional async past reconstruction (`RequestReanimation`/`AwaitReanimation`).
2. **Trajectory primitives**
   - `Trajectory` interface: `t_min, t_max, EvaluatePosition, EvaluateVelocity,
     EvaluateDegreesOfFreedom` (`physics/trajectory.hpp:18-37`);
   - `DiscreteTrajectory` with `NewSegment / AttachSegments / DetachSegments /
     DeleteSegments / ForgetAfter / ForgetBefore / Merge / Append(downsampling)`;
   - `TrajectoryView` / `DiscreteTrajectoryView` with `Restrict(t_min,t_max)`.
3. **Prediction**
   - `SetPredictionAdaptiveStepParameters(vessel, {integrator, max_steps,
     length_tol, speed_tol})` and a getter (`vessel.hpp:164-168`;
     `interface_vessel.cpp:87-96, 132-142`; `plugin.cpp:910-942`);
   - `UpdatePrediction(guids)` (which vessels to keep predicted) and
     `RefreshPrediction()` / `RefreshPrediction(time)`;
   - prediction epoch/`t_max`, plus the ability to truncate it;
   - `ExtendPredictionForFlightPlan(vessel)`.
4. **Flight plan**
   - create(initial mass, initial time/DOF, desired final time, adaptive params),
     insert/remove/replace burn, set desired final time, set adaptive params,
     get actual final time, number of manœuvres/segments, anomalous count and
     status, get segment by index, avoiding-deadlines variant, rebase, duplicate/
     delete/select;
   - the per-call ephemeris-step budget.
5. **Plotting**
   - `NewPlanetarium({sphere_radius_multiplier, angular_resolution, field_of_view},
     perspective(camera pose, focal), plotting_frame, to_scaled_space)`;
   - `PlotPrediction(vessel, t_max?, buffer, capacity) → count`;
   - `PlotFlightPlanSegment(vessel, index, t_max?, …)`;
   - `PlotPsychohistory(vessel, max_history_length, t_max?, …)`;
   - `PlotCelestialPastTrajectory / FutureTrajectory(city, vessel?, …)`;
   - `PlotEquipotential(index, …)`;
   - all returning vertices in scaled space plus (for celestials) the minimal
     camera distance.
6. **Frames and transforms**
   - `BarycentricToPlotting(t)` (`SimilarMotion`), `PlottingToWorld(t, sun_pos,
     planetarium_rotation)`, `BarycentricToWorld`, `WorldToBarycentric`,
     `FrenetToWorld` (manœuvre nodes), `CameraReferenceRotation`
     (`renderer.hpp:125-188`);
   - plotting-frame constructors: body-centred non-rotating, body-centred
     body-direction, barycentric rotating, body-surface,
     rotating-pulsating (`plugin.hpp:412-429`).
7. **Derived geometry**
   - apsides `(apo, peri, max_points)`, first collision `(celestial, radius
     callback, max_points)`, nodes, closest approaches
     (`plugin.hpp:359-395`; `physics/apsides.hpp:38-93`).
8. **Time / scheduling**
   - `AdvanceTime(t, planetarium_rotation)`, `CatchUpLaggingVessels`,
     `FutureCatchUpVessel` + `WaitForVesselToCatchUp`, `CurrentTime`,
     `GameEpoch` (`plugin.hpp:292-322, 459-461`).
9. **Optional**
   - a journal-style record/replay wrapper for determinism and regression tests.

---

## 7. Recommended architecture for a Rust + C standalone game

### 7.1 Copy these ideas (they are why Principia is smooth)

1. **Two curve representations, both error-bounded.**
   - Planets: piecewise polynomial (Chebyshev/Newhall), fixed 35-minute steps,
     degree selected in 3…17 to hit a 1 mm fitting tolerance, cached
     last-polynomial index for O(1) evaluation
     (`continuous_trajectory_body.hpp:35-37, 761-853`;
     `continuous_trajectory.hpp:235-248`).
   - Ships/plans: cubic Hermite on `(position, velocity)` nodes stored in a
     B-tree per segment, with **downsampling bounded by an accumulated
     `‖h_new − h_old‖` error** (10 m for history) so you keep as few nodes as the
     tolerance allows (`discrete_trajectory_types.hpp:48-77`;
     `discrete_trajectory_segment_body.hpp:434-476`).
   - Keep the per-interval error bound in the node. It is what later lets you
     decide how finely to sample without re-integration.
2. **Segmented, splittable trajectories.** A list of segments with cheap
   attach/detach/delete (`discrete_trajectory.hpp:88-119`) turns "user edited
   burn #k" and "new prediction" into O(changed) operations instead of
   recomputing everything. Alternate coast/burn segments, exactly like
   `FlightPlan` (`flight_plan.hpp:245-250`), and recompute only from the edited
   manœuvre forward (`flight_plan.cpp:639-645`).
3. **Screen-space adaptive sampling (the PlotMethod4 algorithm).** Per step:
   evaluate both ends, project the proper motion, build the cubic Hermite of the
   *difference* between the trajectory's apparent motion and the chord's, take the
   RMS apparent angle via a 4-point Gauss–Legendre quadrature of the squared
   norm, accept when RMS ≤ angular tolerance, and retry with
   `Δt *= 0.9·sqrt(tol/err)` (`planetarium_body.hpp:148-276`). Derive the angular
   tolerance from the actual vertical FOV divided by pixel height
   (`plotter.cs:13-26`) rather than hard-coding 1 arcmin, and cap the vertex count
   (Principia uses 10,000).
4. **Reuse-last-good async prediction with a single-slot channel.** Worker thread;
   input slot overwritten by `Put`; output slot consumed non-blockingly by `Get`;
   if nothing new is ready, keep drawing the old curve, clipped to start after
   "now" (`base/recurring_thread_body.hpp:42-109`; `vessel.cpp:378-383,
   1326-1346`). Seed every prediction at the last actual state so it can never
   drift from the live ship.
5. **Budgets in work units, partial results allowed.** Cap N-body prolongation
   steps per request (1000 × 35 min in Principia), cap prediction step counts,
   cap vertices; if a plan recompute hits the cap, return the partial chain and
   mark it anomalous instead of blocking (`flight_plan.hpp:152`;
   `flight_plan.cpp:455-471, 539-579`).
6. **Fixed-step symplectic integration for coasting, adaptive only for burns.**
   This is the warp story: cost per frame becomes linear in `Δt/10 s`, not a full
   adaptive propagation (`pile_up.cpp` `PileUp::AdvanceTime`;
   `integrators.cpp:54-63`).
7. **Parallel pile-ups with a work-stealing/futures pool.** Principia uses
   `2 × cores` and starts *all* pile-up advances before waiting
   (`plugin.cpp:137-138, 797-827`); pre-starting packed vessels one stage early
   hides their latency (`ksp_plugin_adapter.cs:1800-1806, 1830-1858`).
8. **Compute only what is visible.** Predictions are refreshed only when the map
   is open (`ksp_plugin_adapter.cs:539-565`); celestial subtrees are culled by
   apparent size (`plotter.cs:232-235`); plotting is a per-frame resample of
   cached curves.
9. **3-D drawing with depth-buffer occlusion.** Principia's shipping path does no
   sphere hiding at all — the depth buffer hides planets
   (`interface_planetarium.cpp:166-172` vs `planetarium.cpp:242-252`). Much less
   code than clipping segments against spheres.
10. **Double precision, float only at upload.** `Instant` exact integer time,
    quantities for state; `ScaledSpacePoint` floats appear only in the vertex
    buffer (`planetarium.hpp:40-47`).

### 7.2 Simplify / drop

* **Reanimator + checkpointer** (backwards trajectory reconstruction from zfp
  checkpoints; `vessel.hpp:465-481`, `physics/checkpointer.hpp`): only needed to
  plot arbitrarily long *past* trajectories or to reload saves. Keep a save
  checkpoint if you need persistence, but you can drop backwards prediction.
* **The 2-D projective plotting path** (`PlotMethod0-3`,
  `planetarium.cpp:52-284`): only tests use it. Dropping it removes sphere
  occlusion math (`Perspective::VisibleSegments`), ℝP² points, focal-plane
  clipping.
* **Flight-plan optimizer / orbit analyser in the frame loop**: keep the analyser
  as an out-of-band tool; it is a separate thread with a progress counter
  (`orbit_analyser.hpp:204-292`).
* **Journal recorder/player**: nice for bug reports, not needed for the game.
* **The C#/Mono marshalling layer**: a plain Rust `extern "C"` API plus a
  `#[repr(C)]` vertex buffer is enough; keep the "caller-owned buffer + count"
  ABI so the render thread never allocates.

### 7.3 Concrete design implications for smooth lines and no stutter

**Data structures**
* `Curve` trait with `t_min/t_max/eval(t) -> (pos, vel)`; two impls:
  `ChebyshevPoly` and `HermiteSegmentChain`.
* `Trajectory { segments: Vec<SegmentRef>, ... }`, `Segment` a B-tree/`Vec` of
  nodes sorted by time; attach/detach by moving `Arc<Segment>`s so a background
  worker can build a new chain while the renderer reads the old one.
* Node = `{ t, pos, vel, err }`. Store `err` and use it when choosing the sampling
  tolerance.

**Scheduling**
* Render thread never integrates and never blocks on a worker. One
  "prediction" worker per predicted craft with an input generation counter; the
  renderer reads the latest *completed* generation (double-buffered `ArcSwap`).
* Ephemeris/N-body worker(s) with a fixed-step count budget per frame; the UI
  thread only publishes `now`.
* Plan recompute on a worker with `generation`; keep the previous plan chain on
  screen until the new one is complete (eliminates the "plan flickers/rebuilds"
  stutter that a synchronous `ComputeSegments` would cause).

**Sampling**
* Per frame, per trajectory: reset the step to the remaining span, loop with the
  PlotMethod4 error metric, stop at `vertex_cap`, stop at `t_max`. Emit one
  vertex per accepted step directly into a caller-provided `f32` buffer.
* Angular tolerance = `FOV_y / pixel_height` (per-pixel) or a few pixels; this
  makes curvature density zoom-invariant and keeps lines smooth at any zoom.
* Keep the C¹ property: always interpolate with both ends' velocities; never
  draw the node points themselves (raw points would show corners after
  downsampling).

**Warp**
* Advance actual state with fixed-step integration in the worker pool; never
  propagate the visible prediction at warp Δt on the main thread.
* Let the prediction become stale: clip it at `now`, keep drawing it; refresh on
  the worker at wall-clock cadence (≈ 20-50 ms), not every game step. This is
  exactly Principia's behaviour (`vessel.cpp:378-383`).
* Re-anchor only when `|now − anchor|` exceeds a threshold (e.g. a few seconds or
  a fraction of the prediction length); Principia re-anchors on every refresh
  because it has the async machinery, but a thresholded re-anchor plus clipping
  is sufficient and cheaper for a game.
* Bound the per-frame N-body work in *fixed steps* (not milliseconds) so warp
  spikes degrade by shortening the prediction/plan gracefully rather than by
  dropping frames.

**Acausal ordering rule of thumb distilled from Principia**

> The render frame only ever *reads* cached curves and *resamples* them.
> Anything that propagates (N-body ephemeris, prediction, plan, analysis) runs on
> a worker, publishes a generation-tagged result, and is consumed with
> "reuse-last-good, clip-to-now" semantics. Budgets are expressed in integration
> steps and vertex counts, and partial results are first-class.

---

## Appendix: quick file/function index

| concern | files |
|---|---|
| plugin orchestration, time, predictions, apsides | `ksp_plugin/plugin.{hpp,cpp}` |
| vessel state, prognosticator, reanimator | `ksp_plugin/vessel.{hpp,cpp}` |
| flight plan segments and recompute | `ksp_plugin/flight_plan.{hpp,cpp}` |
| default integrators/tolerances | `ksp_plugin/integrators.{hpp,cpp}` |
| planetarium sampling | `ksp_plugin/planetarium.{hpp,cpp,body.hpp}` |
| frames/transforms, distinguished points | `ksp_plugin/renderer.{hpp,cpp}` |
| C ABI + journaling | `ksp_plugin/interface*.cpp`, `journal/*` |
| N-body + ephemeris | `physics/ephemeris.{hpp,body.hpp}` |
| celestial polynomials | `physics/continuous_trajectory.{hpp,body.hpp}` |
| vessel/plan trajectories, downsampling | `physics/discrete_trajectory*.{hpp,body.hpp}` |
| apsides/collisions/nodes | `physics/apsides.{hpp,body.hpp}` |
| async threads/pools | `base/recurring_thread*`, `base/thread_pool*`, `base/reanimator*`, `base/stoppable_thread*` |
| KSP adapter (call cadence, render callback, 10k buffer) | `ksp_plugin_adapter/ksp_plugin_adapter.cs`, `plotter.cs`, `gl_lines.cs`, `rendering_actions.cs` |
