# Real Principia (KSP mod) in-game HUD/UI — source inventory for a 1:1 v2 reimplementation

Reference clone: `D:\toolchains\Principia-reference` @ `6fbcaa9` (shallow). Target project: `D:\Principia` (not edited).
Scope: **in-flight / map-view / tracking-station UI only**. KSP main menu, KSP settings screens, and Principia's
install-error/migration dialogs are listed only where they share the window framework.
All paths below are repo-relative; `A:` = `ksp_plugin_adapter/`, `K:` = `ksp_plugin/`, `L:` = `ksp_plugin_adapter/localization/`.
Read-only task: no file in either repo was modified; only this notes file was created.

Method: full reads of `A:main_window.cs`, `A:flight_planner.cs`, `A:burn_editor.cs`, `A:orbit_analyser.cs`,
`A:reference_frame_selector.cs`, `A:manœuvre_marker.cs`, `A:window_renderer.cs`, `A:style.cs`,
`A:differential_slider.cs`, `A:plotter.cs`, `A:graph.cs`, `A:map_node_pool.cs`, `A:time_span.cs`,
`A:interface.cs`, `A:dialog.cs`, `A:migration_monitor.cs`, `A:planetarium_camera_adjuster.cs`,
`L:en-us.cfg`, `L:celestial_strings.cfg`; targeted reads of `A:ksp_plugin_adapter.cs` (3 062 lines) and the
C++ interface files. "UI" in Principia is a pure **Unity IMGUI (OnGUI)** layer: every window is a
`GUILayout.Window` drawn from a MonoBehaviour/ScenarioModule, no prefabs, no scene objects except the
manœuvre-marker pool (Unity `MonoBehaviour` + primitive meshes) and KSP `MapNode`s.

---

## 1. Window inventory

### 1.1 Framework (all windows)

| Piece | Behaviour | Evidence |
|---|---|---|
| Scale unit | `scale_ = GameSettings.UI_SCALE * GameSettings.UI_SCALE_APPS`, `unit_ = 25 * scale_` px. All widths/heights in "units" (1 u = 25 px nominal). | `A:window_renderer.cs:8-14` |
| Skin | Per-window clone of KSP skin once; dynamic OS font; fixed heights for button/slider thumb (21*scale)/label/textArea/textField/toggle; label middle-left; toggle upper-left. | `A:window_renderer.cs:44-94` |
| Default size | `GUILayout.MinWidth(20)` units (= 500 px) unless a window passes its own options. | `A:window_renderer.cs:107-111` |
| Placement | `GUILayout.Window(id = GetHashCode())`; on first show, re-laid-out and centred at `x=(Screen.width-w)/2, y=Screen.height/3`; `must_centre` persisted. | `A:window_renderer.cs:142-171` |
| Off-screen clamp | Keeps ≥50 px of the window on screen in x and y. | `A:window_renderer.cs:181-190, 302-303` |
| Resize | Windows auto-size to content; `ScheduleShrink()` sets w/h to 0 at the next `Layout` event (no manual resize knob). | `A:window_renderer.cs:225-248` |
| Draggable | Every window calls `GUI.DragWindow()` at the end of its body. | `A:main_window.cs:320`, `A:flight_planner.cs:141`, `A:orbit_analyser.cs:390`, `A:reference_frame_selector.cs:702`, `A:dialog.cs:26`, `A:migration_monitor.cs:29` |
| Close button | `SupervisedWindowRenderer` draws a `×` button at (`width-Width(1)`, 0, 1u × 1u). Only supervised windows have it. | `A:window_renderer.cs:338-348` |
| Modality | Windows are non-modal, but while the mouse is inside a window rect a KSP control lock is taken: `(ALLBUTCAMERAS|CAMERACONTROLS) & ~ALL_SHIP_CONTROLS` — blocks everything except camera mode switching, camera controls and ship controls. Released when the pointer leaves / window hidden. | `A:window_renderer.cs:115-127, 174-177, 296-300` |
| Tooltips | Generic: any `GUI.tooltip` recorded on Repaint, shown after 500 ms as an extra `GUI.Window` at cursor+0.5u, sized 8u wide. | `A:window_renderer.cs:192-223` |
| Z-order | Windows render from the supervisor's `WindowsRendering` event, i.e. in **construction order**. Adapter constructs: FlightPlanner → CurrentOrbitAnalyser → plotting ReferenceFrameSelector → MainWindow (`A:ksp_plugin_adapter.cs:371-384`). So MainWindow is on top; per-burn "manœuvring frame" selectors are created later and are drawn above everything. | `A:window_renderer.cs:320-334`, `A:ksp_plugin_adapter.cs:371-384` |
| Window classes | `SupervisedWindowRenderer` (has supervisor + `×`), `VesselSupervisedWindowRenderer` (`RenderButton` hides window if no predicted vessel), `RequiredVesselSupervisedWindowRenderer` (`Shown() = predicted_vessel != null && show`), `UnsupervisedWindowRenderer` (no supervisor ⇒ effectively modal, no `×`). | `A:window_renderer.cs:320-416` |
| Persistence | Per window `must_centre`, `show`, `x`, `y` saved in the ScenarioNode; the 4 core windows are `[KSPField(isPersistant=true)]` members of the ScenarioModule so KSP stores them. Width/height are not persisted. | `A:window_renderer.cs:271-295`, `A:ksp_plugin_adapter.cs:283-291` |
| Global show/hide | KSP `GameEvents.onShowUI/onHideUI` and the 4 KSC-facility spawn/despawn events gate all rendering; when hidden the input lock is cleared. | `A:ksp_plugin_adapter.cs:925-944, 1103-1110` |
| Render gate | `OnGUI` invokes `WindowsRendering()` only if ≥1 subscriber; a window whose `Shown()` is true draws, else its lock is cleared. | `A:ksp_plugin_adapter.cs:1103-1110`, `A:window_renderer.cs:131-179` |

### 1.2 The windows

| # | Title | Class / instance | When shown | Size/position | Owner lifecycle |
|---|---|---|---|---|---|
| W1 | **Principia** (hard-coded) | `MainWindow : VesselSupervisedWindowRenderer` | Shown in ctor (`Show()`); toggled by KSP toolbar button; also shown by clicking a manœuvre marker | default min 20 u; first-show centred; draggable | Created once in plugin ctor; persistent `[KSPField]`; lives for the save |
| W2 | **Flight plan** (`#Principia_FlightPlan_Title`) | `FlightPlanner : RequiredVesselSupervisedWindowRenderer` | Hidden until "Flight plan..." button in W1; hidden iff no predicted vessel | default min 20 u | Created once in plugin ctor; persistent; holds the per-burn editor list |
| W3 | **Orbit analysis** / dynamic description (`#Principia_OrbitAnalyser_Title`, then `orbit_description` capitalised) | `CurrentOrbitAnalyser : OrbitAnalyser : RequiredVesselSupervisedWindowRenderer` | Hidden until "Orbit analysis..." button in W1 | `MinWidth(0)` (fit to content) | Created once; persistent |
| W4 | **Final orbit analysis…** (PlannedOrbitAnalyser) — same title logic | `PlannedOrbitAnalyser : OrbitAnalyser` | Hidden until "Analyse final trajectory..." button in W2's last coast; auto-hides if no flight plan | `MinWidth(0)` | One instance owned by W2; destroyed/recreated whenever W2's plan set or selected plan changes / plan deleted (`A:flight_planner.cs:373-375, 949`) |
| W5 | **Plotting frame selection (...)** (`#Principia_ReferenceFrameSelector_Title` + `Name()`+`NavballName()`) | `ReferenceFrameSelector<PlottingFrameParameters>` | Hidden until "Plotting frame selection (...)" button in W1 | `MinWidth(0)` | Created once in plugin ctor; persistent |
| W6 | **Manœuvring frame selection (...)** (`#Principia_BurnEditor_ManœuvringFrame`) | `ReferenceFrameSelector<NavigationFrameParameters>` | Hidden until the corresponding burn's frame button in W2 | `MinWidth(0)` | One per `BurnEditor`; created with the editor, closed (`DisposeWindow`) when the editor is closed/removed (`A:burn_editor.cs:511-513`) |
| W7/W8 | **Principia** | `Dialog` (apocalypse / bad installation) | Modal, unsupervised | default | Adapter fields; bad-install dialog shown from ctor |
| W9 | **Principia save file migration** (hard-coded, `TODO(egg): L10N`) | `MigrationMonitor` (unsupervised) | Only while the plugin reader is migrating a save; game is force-paused | width 60 u | Created in `OnLoad`, destroyed when plugin reader finishes |

Evidence: `A:main_window.cs:182`; `A:flight_planner.cs:79-80`; `A:orbit_analyser.cs:162-167, 210-215`; `A:reference_frame_selector.cs:29-33, 567-571`; `A:burn_editor.cs:103-107, 511-513`; `A:dialog.cs:18`; `A:migration_monitor.cs:16-19`; `A:ksp_plugin_adapter.cs:371-384, 1025-1030, 1072-1078`.

---

## 2. Per-window layout (top → bottom, exact order)

### 2.1 W1 MainWindow (`A:main_window.cs:184-321`)

All inside `GUILayout.VerticalScope`.

1. **Plugin warning** — `#Principia_MainWindow_PluginNotStarted` = "Plugin is not started", orange `Style.Warning`, only if `!PluginRunning()`. (`:186-190`)
2. **Release announcement** — multiline `TextArea` only when `UtcNow > next_release_date_` (2027-01-07): `#Principia_MainWindow_NewMoonAnnouncement[WithKspDeprecation]` = "Announcement: the new moon of lunation number <<1>> has come; please download the latest Principia release, <<2>>." (KSP-deprecation variant adds "please update KSP to version <<3>>…"). (`:191-207`, constants `:10-17`)
3. **Version line** — `Interface.GetVersion` → version string minus trailing 20 chars (hash) + `"-" + platform`, grey `Style.Info`. (`:208-216`)
4. **Max history length** — `DifferentialSlider` label `#Principia_MainWindow_HistoryLength` = "Max history length", no unit, range `[10, ∞)` s, log10 rate slider 3→7, formatted `d h min` (`000 d6 00 h 00 min` in stock KSP), label 5 u / field 5 u, default **7 days** = 604800 s. (`:217, 593-606, 621-622`)
5. **Target vessel row** (only if active vessel has `orbitTargeter` AND (map view OR a vessel is targeted)):
   - In map view: toggle `#Principia_MainWindow_TargetVessel_Select` = "Select target vessel..." (mutually exclusive with the celestial mode).
   - If a vessel is targeted: label `#Principia_MainWindow_TargetVessel_Name` = "Target: <<1>>" (expand), button `#Principia_MainWindow_TargetVessel_Clear` = "Clear" (2 u), button `#Principia_MainWindow_TargetVessel_SwitchTo` = "Switch to" (KSP `MapContextMenuOptions.FocusObject.onOptionSelected()` — actually switches active vessel).
   - When the row disappears the window `ScheduleShrink()`s. (`:218-261`)
6. **Plotting frame button** — `plotting_frame_selector_.RenderButton()` → `#Principia_ReferenceFrameSelector_ToggleButton` = "<<1>> selection (<<2>>)..." e.g. "Plotting frame selection (Earth-Centred Inertial)...". (`:267`; `A:reference_frame_selector.cs:551-559`)
7. **Declutter row** — label `#Principia_MainWindow_Declutter_Show` = "Show:", then two toggles: `#Principia_MainWindow_Declutter_UnpinnedMarkers` = "Unpinned markers", `#Principia_MainWindow_Declutter_UnpinnedCelestials` = "Unpinned celestials". Both are **per-plotting-frame** (sets of `PlottingFrameParameters`), persisted as child nodes `frames_that_hide_unpinned_markers_lie` / `..._celestials_lie`. (`:65-77, 100-114, 150-166, 268-304`; consume: `A:ksp_plugin_adapter.cs:293-297, 363-370`)
8. **Window buttons row** — Flight plan (`#Principia_FlightPlan_ToggleButton` = "Flight plan...", width 4 u) and Orbit analysis (`#Principia_CurrentOrbitAnalyser_ToggleButton` = "Orbit analysis..." or `..._WithDescription` = "Analysis: <<1>>..." with the one-line orbit description). (`:305-308`; `A:flight_planner.cs:32-35`; `A:orbit_analyser.cs:944-951`)
9. **Prediction settings** — one row: label `#Principia_MainWindow_PredictionSettings` = "Prediction:" (expand), then two discrete selectors:
   - `#Principia_PredictionSettings_ToleranceLabel` = "Tolerance:", values `{1e-3 … 1e4}` m named `{"1 mm","1 cm","10 cm","1 m","10 m","100 m","1 km","10 km"}`, default index 1 (**1 cm**).
   - `#Principia_PredictionSettings_Steps` = "Steps:", values `2^2 … 2^24`, displayed `"{0:0.0e0}"` (e.g. "1.0e3" for 1024), default index 4 (**1024**).
   - Selector widget: `[label][− (1 u, blank at index 0)][right-aligned TextArea 2 u][+ (1 u, blank at last)]`; `enabled` iff the vessel has adaptive-step parameters; a change writes **both** length and speed tolerance = selected tolerance, `max_steps` = selected steps, preserving `integrator_kind` (`VesselSetPredictionAdaptiveStepParameters`). Current values are read back each frame from C++ via `VesselGetPredictionAdaptiveStepParameters` and mapped to the smallest table entry ≥ actual. (`:472-569, 608-622`)
10. **"KSP Features" collapsible** — header button `#Principia_MainWindow_KspFeatures` = "KSP Features", rendered as `"↓ KSP Features ↓"` collapsed / `"↑ KSP Features ↑"` expanded. Content:
    - toggle `#Principia_MainWindow_KspFeature_DisplayPatchedConics` = "Display patched conics (do not use for flight planning!)" → `display_patched_conics`, which re-enables stock orbit/patch rendering only when the plotting frame is body-centred-inertial around the relevant body (`A:ksp_plugin_adapter.cs:2328-2399`).
    - if in map view: toggle `#Principia_MainWindow_TargetCelestial_Select` = "Select target celestial...", label `#Principia_MainWindow_TargetCelestial_Name` = "Target: <<A:1>>", button `#Principia_MainWindow_TargetCelestial_Clear` = "Clear" (2 u). (`:311-314, 323-356, 571-584`)
11. **"Logging Settings" collapsible** — header `#Principia_MainWindow_LoggingSettings` = "Logging Settings". Content (`:358-470`):
    - row: label `#Principia_MainWindow_LoggingSettings_VerboseLevel` = "Verbose level:", `←` (2 u) / `TextArea` numeric 0-4 (2 u) / `→` (2 u).
    - column header row indented one column: `Log`, `stderr`, `Flush` (`#..._LogOption`, `_StderrOption`, `_FlushOption`), each 3 u.
    - `↑`×3 row (3 u each) decrementing suppressed / stderr / buffered (lower bounds 0, 0, −1).
    - 4 severity rows 0..3: label = `Log.severity_names` = INFO / WARNING / ERROR / FATAL plus 3 **read-only** toggles (severity ≥ threshold; third `severity > buffered`).
    - `↓`×3 row, upper bounds 3/3/3.
    - row: toggle `#Principia_MainWindow_LoggingSettings_RecordJournal` = "Record journal (starts on load)" + right-aligned `#..._RecordJournalResult` = "Journaling is <<1>>" (ON/OFF), grey info style; unchecking deactivates an existing recorder.
    - Persisted keys (in addition to window geometry): `show_ksp_features`, `show_logging_settings`, `history_length`, the two hide-sets, `buffered/stderr/suppressed/verbose_logging`, `must_record_journal`; applied to glog on load. (`:150-180, 81-148`)

### 2.2 W2 FlightPlanner (`A:flight_planner.cs:82-568`)

State updates are done **only during the Layout event** (`UpdateVesselAndBurnEditors()`, `:88-90`) so that GUI elements are identical for Layout and Repaint — the burn editor list, indices, anomalous count and "tickle" flag are refreshed there (`:154-226`).

1. **Flight-plan tabs** — one per plan, label = letter from `#Principia_AlphabeticList` = "ABCDEFGHIJ" (`i`-th char), drawn as a toggle styled as a button, width 1 u, lit when selected. Clicking selects (`FlightPlanSelect`) and resets the plan-length slider, burn editors. Up to **10** plans (`max_flight_plans`, `:971`). If 0 plans → button `#Principia_FlightPlan_Create` = "Create flight plan"; if 0 < n < 10 → `"+"` button (1 u). Both create a plan at `CurrentTime() + 3600` s with the vessel's total mass (`:100-136, 127-129`).
2. If the selected plan exists:
   a. **Plan length** `DifferentialSlider`: label `#Principia_FlightPlan_PlanLength` = "Plan length", no unit, no zero-button, range `[10, ∞)` s, log10 rates 0→7, field 7 u, formatted as **duration since plan start** (`FormatPositiveTimeSpan(value − initial_time)`, `hh…` with leading zeroes and seconds), parsed back to absolute time. A change calls `FlightPlanSetDesiredFinalTime`, records deadline status, resets the optimizer. Value is re-read from C++ every frame (`value_if_different`). (`:16-27, 233-246, 726-753`)
   b. **Deadline "tickle"** — when C++ `FlightPlanGetAnomalousStatus().is_deadline_exceeded()` changes asynchronously, the final time is re-submitted ("pretend it changed") so that the C++ plan can retry. (`:216-226, 230-242`)
   c. **Adaptive-step row 1 (max steps)** — label `#Principia_FlightPlan_MaxSteps` = "Max. steps per segment:" (6 u); button `#Principia_DiscreteSelector_Min` = "min" rendered (inert, no callback) at index 0 else `−`; `TextArea` integer (3 u); `max` at last index else `+`. Table `2^6 … 2^20` (`:268-302, 937-939`). Change → `FlightPlanSetAdaptiveStepParameters` + status + optimizer reset.
   d. **Adaptive-step row 2 (tolerance)** — label `#Principia_PredictionSettings_ToleranceLabel` = "Tolerance:" (3 u); `min`/`−`; `TextArea` name from `{"1 µm","10 µm","100 µm","1 mm","1 cm","10 cm","1 m","10 m","100 m","1 km","10 km","100 km","1000 km"}` (3 u); `max`/`+`. Table `1e-6 … 1e6` m; length and speed tolerances are moved together. (`:303-345, 931-936`)
   e. **Total Δv** — label `#Principia_FlightPlan_TotalΔv` = "Total Δv : <<1>> m/s", value = Σ `BurnEditor.Δv()` formatted `"0.000"`. (`:347-351, 181`)
   f. **Status/warning block** — orange multiline label, reserved to the max height ever used (width 19 u) to prevent flicker. Text from `GetStatusMessage()`; see §2.2.1. (`:353-368, 804-911`)
   g. **Plan actions**:
      - If the plan has **0 manœuvres**: button `#Principia_FlightPlan_Delete` = "Delete flight plan" → dispose W4, `FlightPlanDelete`, reset status. (`:370-379`)
      - Else a row with `#Principia_FlightPlan_Rebase` = "Rebase" (`FlightPlanRebase(vessel, mass)`; on OK: recompute plan-length text, burn indices, return) and, if plans < 10, `#Principia_FlightPlan_Duplicate` = "Duplicate" (`FlightPlanDuplicate`). (`:381-404`)
   h. **Optimization section** — only if the **plotting frame's `Centre()` is a celestial body** (`:408-499`):
      - horizontal rule; label `#Principia_FlightPlan_Optimization` = "Optimization parameters for <<1>> flyby" (celestial string), mid-left, height 2 u.
      - `Altitude` row: label `#Principia_FlightPlan_TargetAltitude` = "Altitude", `TextField` 3 u (`FormatN(0)`, metres), unit label `#Principia_FlightPlan_AltitudeUnit` = "m" (1 u), blank 2 u; accepts values ≥ 0. Default **10 000 m**.
      - `Inclination` row: label `#Principia_FlightPlan_TargetInclination` = "Inclination", `TextField` 3 u, unit `#Principia_FlightPlan_InclinationUnit` = "°" (1 u), toggle 2 u labelled `#..._OptimizeInclinationOn` = "On" / `..._Off` = "Off"; empty text means `#Principia_FlightPlan_OptimizeInclinationNoText` = "" (shows 0 when enabled); value clamped to ±180°. Default **0° (enabled)**.
      - Any change of altitude / inclination / plotting-frame parameters recreates the optimizer driver: `FlightPlanOptimizationDriverMake(vessel, centre.Radius + altitude, inclination?, centre_city, plotting_frame_params)`; C++ builds a weighted metric `ForCelestialDistance` (w 1) + `ForΔv` (w 1e3) + optional `ForInclination` (w 1e6). (`:486-499, 757-786`; `K:interface_flight_plan.cpp:477-533`)
   i. **Upcoming manœuvre** (if any burn editors) (`:570-627`):
      - rule; if a future manœuvre exists: `#Principia_FlightPlan_UpcomingManœuvre` = "Upcoming manœuvre #<<1>>:" + right-aligned `#Principia_FlightPlan_IgnitionCountdown` = "Ignition <<1>>" with `FormatTimeSpan(current − initial)`; if the current time is inside it: `#Principia_FlightPlan_OngoingManœuvre` = "Ongoing manœuvre #<<1>>:" + `#Principia_FlightPlan_CutoffCountdown` = "Cutoff <<1>>" with `current − final`.
      - if the vessel has a stock `patchedConicSolver`: toggle `#Principia_FlightPlan_ShowManœuvreOnNavball` = "Show on navball" (persisted as `show_guidance`, `A:flight_planner.cs:39-52`) + button `#Principia_FlightPlan_WarpToManœuvre` = "Warp to manœuvre" → `TimeWarp.WarpTo(initial_time − 60)`.
      - else orange warning `#Principia_FlightPlan_Warning_AllManœuvresInThePast` = "All manœuvres are in the past" + 1 u space.
   j. **Editor focus request** — marker click sets `requested_editor_focus_index_`; on the next pass all burn editors are minimized except that one, then `ScheduleShrink()`. (`:505-511, 75-77`; `A:manœuvre_marker.cs:226-230`)
   k. **Coast + burn rows** for each i: rule, coast row i, rule, burn editor i. `final_times[i]` = next burn's `initial_time` (or +∞ for the last) so the coast slider is bounded. Event handling: `Deleted` → `FlightPlanRemove` + close/remove editor; `Minimized`/`Maximized` → shrink only; `Changed` → `ReplaceBurn(i, burn)` (C++ `FlightPlanReplace`, status, optimizer reset, editor re-`Reset`). (`:513-561, 62-73`)
   l. **Final coast** after the last burn: rule + coast row with index == count, which hosts the "Analyse final trajectory..." button. (`:562-565, 657-661`)
3. **Coast row** (`A:flight_planner.cs:629-724`):
   - Calls `FlightPlanGetCoastAnalysis(..., plot_options: null)` to describe the coast: `orbital_period = elements.nodal_period`; if a primary city is present, an orbit description (see §5) is built and the label becomes `#Principia_FlightPlan_CoastInOrbit` = "Coast in <<1>> for <<2>>"; otherwise `#Principia_FlightPlan_Coast` = "Coast for <<1>>". Duration = `(burn[i].initial_time − coast_start).FormatDuration(with_seconds:false)` where `coast_start` = plan initial time for i=0 else previous burn's final time.
   - Button `#Principia_FlightPlan_AddManœuvre` = "Add manœuvre" (5 u) → new `BurnEditor` with `initial_time` = `CurrentTime()+60` (i=0) or previous burn `final_time+60`, `minimized=false`; `FlightPlanInsert(vessel, editor.Burn(), i)`; only if C++ actually created a manœuvre is the editor inserted; status always updated.

#### 2.2.1 Flight-plan status/error message grammar (`A:flight_planner.cs:804-911`, strings `L:en-us.cfg:204-228`)

* Orange `Style.Warning` multiline; assembled from:
  - `#Principia_FlightPlan_StatusMessage_FailedError` = `computation failed with error <<1>> and message "<<2>>"`.
  - Per `absl::Status` code (codes mapped in `A:interface.cs:12-42`): aborted/resource_exhausted → `#..._MaxSteps` = "integrator reached the maximum number of steps <<1>>" (remedy `#..._MaxSegment` = "increasing 'Max. steps per segment' or avoiding collisions with a celestial"); failed_precondition → `#..._Singularity` = "integrator encountered a singularity (probably the centre of a celestial) <<1>>" (remedy `#..._AvoidingCollision`); invalid_argument → `#..._Infinite` = "manœuvre #<<1>> would result in an infinite or indeterminate velocity" (remedy `#..._Adjust` = "adjusting the duration of manœuvre #<<1>>"); out_of_range → `#..._OutRange1` = "manœuvre #<<1>> overlaps with <<2>> or <<3>>" (<<2>>/<<3>> = "the start of the flight plan"/"manœuvre #k"/"the end of the flight plan"; remedy `#..._OutRange6` = "<<1>>adjusting the initial time or reducing the duration of manœuvre #<<2>>", with `#..._OutRange7` = "extending the flight plan or " when the offender is the last one) or, without an offending manœuvre, `#..._TooShort` = "flight plan is too short" (remedy `#..._Increase` = "increasing the flight plan duration"); deadline_exceeded → `#..._DeadlineExceeded` = "flight plan exceeds the period over which celestials were computed" (remedy `#..._Tickle` = "shortening the flight plan or waiting for a few moments"); unavailable → `#..._CantRebase` = "flight plan cannot be rebased during scheduled manœuvre execution" (remedy `#..._WaitFinish` = "moving the manœuvre or waiting for it to finish"); fallback remedy `#..._ChangeFlightPlan` = "changing the flight plan".
  - `#..._TimeOut` = "after <<1>>" appended when `actual_final_time < desired final time`.
  - Final assembly: if anomalous manœuvres > 0 → `#..._StatusMessage_Last` = "The last <<1>> manœuvres could not be drawn because the <<2>>; try <<3>><<4>>." where `<<4>>` = `#..._Last2` = " or adjusting manœuvre #<<1>>" when not all are anomalous; else `#..._StatusMessage_Result` = "The <<1>>; try <<2>>.".
  - Message state machine: the **first** error after an OK status is retained until displayed (`UpdateStatus`, `:794-802`) — so a transient error is visible for one frame's worth of UI pass.

### 2.3 W3/W4 OrbitAnalyser (`A:orbit_analyser.cs:217-391`)

Layout is `VerticalScope` → (analysis block, graphs, elements, ground track). Left column width 12 u.

1. **Analysis request block** (only `CurrentOrbitAnalyser`, i.e. `should_request_analysis`):
   - `DifferentialSlider` label `#Principia_OrbitAnalyser_MissionDuration` = "Duration", no unit, range `[10, ∞)` s, log10 0→7, brief `d h min`, label 3 u field 5 u, no zero-button, default **7 days**. Each change triggers `VesselRequestAnalysis(vessel, duration)` (C++ integrates asynchronously).
   - Label `#Principia_CurrentOrbitAnalyser_Analysing` = "Analysing orbit of <<1>>..." (multiline, fixed 2-line height). For W4: `#Principia_PlannedOrbitAnalyser_Analysing` = "Analysing final planned orbit of <<1>>...".
   - Progress bar: `GUILayout.HorizontalScrollbar(value:0, size: progress_of_next_analysis, 0, 1)`.
   - Recurrence auto-fill: when `autodetect_recurrence_` and the analysis has a recurrence, `revolutions_per_cycle_`/`days_per_cycle_` are overwritten from it. (`:236-263, 250-262, 860-875, 953-956`)
   - Button text also carries the analysis summary: "Analysis: <<1>>..." / "Final orbit analysis: <<1>>..." (`:944-951, 984-991`).
   - Background refresh: while hidden the button still refreshes the analysis at ≥2 s intervals so its one-line description stays current. (`:178-208`)
2. **Graphs** (drawn only if `show_graphs_`, and only when `analysis.first_time` changed or the grid changed):
   - Time-series graphs, each `Graph(Width(10), Height(1))`: a(t), e(t), i(t), Ω(t), ω(t), h_pe(t), h_ap(t) — pixel buffers produced by C++. (`:550-575`, `A:graph.cs:11-30`)
   - Eccentricity-vector graph `Graph(Width(10), Height(10))` with caption `#Principia_OrbitAnalyser_Elements_Graphs_EccentricityVector` = "Eccentricity vector". (`:577-583, 361-367`)
   - Лидов-parameter graph `Graph(Width(10), Height(10))` with caption `#..._Graphs_ЛидовParameters` = "Лидов parameters", plus labels drawn by C++ (`lidov_graph_labels`), plus "Show grid:" (`#..._ShowGrid`) with two mutually-exclusive toggles `#..._MinEMaxI` = "Min eccentricity, max inclination" and `#..._MaxEMinI` = "Max eccentricity, min inclination" (default = Max-E/Min-I). (`:585-599, 702-742, 922`)
   - Plot options passed to C++ only when graphs are shown: width 10 u, time-series height 1 u, background XKCD Black, axis White, eccentricity-vector Cornflower, inclination Lavender, LAN LightPink, distance Sunflower, Лидов RoseRed, `lidov_grid`. (`:879-892`)
3. **Analysis description** — label with 5-line fixed height: `#Principia_OrbitAnalyser_AnalysisDescription` = "Orbit of <<1>> with respect to <<A:2>> over <<3>>:\n<<4>>" where <<4>> is the revolutions breakdown: `#..._Duration_Revolutions` = "<<1>> sidereal revolutions\n<<2>> nodal revolutions<<3>>\n<<4>> anomalistic revolutions" with `#..._Duration_GroundTrackCycles` = " (<<1>> ground track cycles)" inserted as <<3>> when cycles > 0. If no elements: orange warning `#..._Warning_NoElements1` = "could not determine elements; mission duration may be shorter than a revolution, or trajectory may not be gravitationally bound." or `..._NoElements2` (same + " to <<A:1>>"); if no primary: `#..._Warning_NoPrimary` = "<<1>> is not gravitationally bound over <<2>>". (`:284-340`)
4. **Lowest altitude** — `#Principia_OrbitAnalyser_Elements_LowestAltitude` = "Lowest altitude", value `(elements.radial_distance.min − primary.Radius).FormatAltitude()` → "N km", then an orange warning line, first match wins: `#..._Warning_CollisionWithin` = "Collision within <<1>>", `#..._Warning_CollisionRiskAfter` = "Collision risk after <<1>>", `#..._Warning_ReentryIn` = "Reentry in <<1>>", legacy `#..._Warning_Reentry` = "Reentry" (if lowest < radius + atmosphere). (`:504-535`)
5. **Mean elements** — row with label `#Principia_OrbitAnalyser_Elements_MeanElements` = "Mean orbital elements" and a **graph-icon button** (1 u, `graph.png`) toggling `show_graphs_`. (`:343-355`)
6. **Periods** — `LabeledField`s: `Sidereal period`, `Nodal period`, `Anomalistic period`, values `FormatDuration()` (`d h min s`). (`:601-611, 130-132`)
7. **Orbital elements** — one `LabeledField` per row (label left, value right-aligned, scope width 12 u), with its graph to the right when graphs are shown:
   | label key / en-us | value formatter |
   |---|---|
   | `..._Elements_SemimajorAxis` "Semimajor axis" | `mean_semimajor_axis.FormatLengthInterval()` → `1234.5±1.2 km` |
   | `..._Elements_Eccentricity` "Eccentricity" | `FormatInterval()` → `0.0012±0.0001` |
   | `..._Elements_Inclination` "Inclination" | `FormatAngleInterval()` → `23.4°±0.1°` (or "(precesses)") |
   | `..._Elements_LongitudeOfAscendingNode` "Longitude of ascending node" | `FormatAngleInterval()` |
   | `..._Elements_NodalPrecession` "Nodal precession" | `FormatAngularFrequency()` → `-1.23°/d` |
   | `..._Elements_ArgumentOfPeriapsis` "Argument of <<1>>" (<<1>> = periapsis/apogee/perihelion…) | `FormatAngleInterval()` |
   | `..._Elements_MeanPeriapsisAltitude` "Mean <<1>> altitude" | `FormatLengthInterval(primary.Radius)` (altitude) |
   | `..._Elements_MeanApoapsisAltitude` "Mean <<1>> altitude" | `FormatLengthInterval(primary.Radius)` |
   (`:613-700`; formatters `:25-72`; celestial apsis nouns `L:celestial_strings.cfg:16-19` — "perigee/apogee/perihelion/aphelion/perijove/apojiove", Chinese/Japanese-specific forms in `celestial_strings.cfg:90-121`)
8. **Ground track block** — rule; label `#Principia_OrbitAnalyser_GroundTrack` = "Ground track"; then:
   - **Recurrence row**: `#..._Recurrence_CapderouTriple` = "Recurrence: <<1>>" with `[νₒ; Dᴛₒ; Cᴛₒ]` (em dash if absent), width 8 u; right-aligned toggle `#..._Recurrence_AutoDetect` = "Auto-detect".
   - **Cycle row**: label `Cycle`, `TextField` 2 u for revolutions/cycle + label `revolutions =` (`#..._Cycle_RevolutionsEquals`, note the escaped `\u003D`), `TextField` 2 u for days/cycle + label `days`; disabled display when autodetecting.
   - `Subcycle` with `#..._Recurrence_SubcycleLengthInDays` = "<<1>> days"; `Equatorial shift` and `Grid interval` with `FormatEquatorialAngle` = "12.3° (456.7 km)".
   - **Equatorial crossings**: prefix `#..._GroundTrack_LongitudesOfEquatorialCrossings_Prefix` = "Longitudes of equatorial crossings of rev. #", `TextField` 2 u (integer revolution), suffix (empty in en-us); then `Ascending pass` / `Descending pass` with `FormatEquatorialAngleInterval` = "12.3°±0.1° (13.6 km)".
   - **Node solar times**: `#..._MeanSolarTimeOfAscendingNode` = "Mean local time of ascending node", `..._DescendingNode`, value `FormatHourAngleInterval` = "05ʰᵐ… ±…" (maps [0,2π] to 1 day, IAU style).
   (`:376-388, 744-844, 99-118`)
9. Missing values render as `—` (em dash). (`:846-857`)
10. `PlannedOrbitAnalyser` never requests analysis; it reads `FlightPlanGetCoastAnalysis(vessel, manual_rev, manual_days, ground_track_rev, index, plot_options)` and hides itself if the plan disappeared. The **index** is the coast index (0..number of manœuvres) set from W2. (`:961-1001`)

### 2.4 W5/W6 ReferenceFrameSelector (`A:reference_frame_selector.cs:573-703`)

1. Header label `#Principia_ReferenceFrameSelector_Description_Heading` = "<<1>> (<<2>>) reference frame:" (full name + abbreviation). (`:584-588`)
2. Description label (multiline, 4 u tall): target-frame text
   `#..._Description_Target` = "The target vessel, <<1>>, is fixed.\nThe plane of its orbit around <<A:2>> is horizontal.\nThe reference frame rotates with the orbit, fixing the direction of <<A:2>>." or, per frame type, a 3-line "The centre of X is fixed.\nIts equator is horizontal.\nThe reference frame does not rotate." style text (`#..._Description_BodyCentredNonRotating`, `_BodyCentredParentDirection`, `_BodySurface`, `_RotatingPulsating[OneMoon|BigSystem]`; `L:en-us.cfg:76-81`). (`:589-593`)
3. **Celestial tree** (left, width auto-measured) + **frame toggle grid** (right), both rendered recursively from `Planetarium.fetch.Sun`:
   - Tree row: indent `children_offset*depth` (1 u/level); expand `−`/`+` button 1 u (leaf bodies get a blank label instead); `StandaloneName()`; flexible space; **pin** button (`pinned.png`/`unpinned.png`, tooltip `#..._Pin` = "Pin", 1 u); **focus** button (`focus.png`, tooltip `#..._Focus` = "Focus", 1 u; only in map view) → `PlanetariumCamera.SetTarget(body)` + distance = `Radius*InverseScaleFactor/tan(15°/2)`.
   - Target-vessel pseudo-row under the target's reference body (shown when that body is expanded or the target is pinned): indented one level, blank expand cell, label `#..._Target` = "Target: <<1>>", pin toggle 1 u, focus → `SetTarget(target.mapObject)`, distance = `PlanetariumCamera.minDistance`.
   - Recursion into children only when expanded or a descendant is pinned; `MeasureSubtree` mirrors `RenderSubtree` exactly for width. (`:596-618, 743-844`)
   - Grid row for each body (button-styled toggles, 2.25 u columns; lit = selected): `SelectorText`+tooltip for **Body-centred inertial** (`#..._SelectorText_BodyCentredNonRotating`, e.g. "ECI"/"HCI"), **Body-fixed surface** (`_BodySurface`), and (if not root) **Body-centred parent-direction** (`_BodyCentredParentDirection`), and — only for `PlottingFrameParameters` — **Rotating-pulsating/Lagrange** (`_RotatingPulsating`). So the manœuvring-frame selector offers 3 kinds, the plotting-frame selector 4. Target-frame cell appears in the target row (tooltip `#..._Tooltip_Target`).
   - Names/abbreviations: Body-centred inertial = "<<1>>-Centred Inertial" / "<<2>>CI"; Body-fixed = "<<1>>-Centred <<1>>-Fixed" / "<<2>>C<<2>>F"; parent-direction = "<<1>>–<<3>>–Orbit" / "<<2>><<4>>O"; Lagrange = "<<3>>–<<1>> Lagrange" / "<<4>><<2>>L"; target = "Target–<<1>>–Orbit" / "Tgt <<2>>O" (`L:en-us.cfg:58-68`). Per-body overrides in `L:celestial_strings.cfg:33-37` (HCI, GSE, geostationary, …).
   - Tooltips (`L:en-us.cfg:89-93`): inertial "for perturbed Keplerian trajectories around <<A:2>>"; surface "for operations involving the surface of <<A:2>>: landings, remote sensing, imaging, ground communications, etc."; parent-direction "for flybys of <<A:2>>, transfers to or from it."; Lagrange "for low-energy transfers or orbits about the <<nom:3>>–<<nom:1>> Lagrange points.".
   (`:846-927, 163-372`)
4. **Plottable time interval** (only for the plotting selector, no target frame, in map view, with an active vessel, `A:reference_frame_selector.cs:621-700`): rule; label `#..._PlottableTimeInterval` = "Plotting" (2 u tall); two `DifferentialSlider`s stacked:
   - `#..._Midpoint` = "Midpoint (MET)", no unit, ≥0, log10 2→6, zero-button = clock icon (`clock.png`) with tooltip `#..._MidpointTooltip` = "Set to now." → `CurrentTime − vessel.launchTime`.
   - `#..._Duration` = "Duration", ≥0, log10 2→6, zero-button = "∞" ⇄ "0" (`PlottableDurationZero*`) where ∞ = `PrincipiaTimeSpan.max_seconds` (= `int.MaxValue` s).
   - Both formatted `FormatPlottableDuration` (`d h min`, no seconds, IAU off); read/written with `VesselGetPlottingFramePayload` / `VesselSetPlottingFramePayload` / `VesselClearPlottingFramePayload` on interval `[launchTime+mid−dur/2, launchTime+mid+dur/2]`; keyed by the plotting frame parameters (per-frame payload). `(0, ∞)` clears the payload (default: no limit).
5. Frame semantics exposed to the rest of the UI (`:467-549`): `Centre()` (body-centred frames only, else null), `Primary()` (two-body frames), `FixesBody()` (used to hide a body's trajectory), `FrameParameters()` — body-centred/body-fixed use `CentreCity`; parent-direction swaps roles (`PrimaryCities=[selected]`, `SecondaryCities=[parent]` because the *fixed* body must be the frame's primary); rotating-pulsating uses the system lists produced by `System()`.
6. Defaults: frame = body-centred inertial, body = home body (`:40-41`); on first change the body is pinned and expanded (`:1018-1023`); `UpdateMainBody()` resets to body-centred inertial of `FlightGlobals.currentMainBody` — called after save load (`A:ksp_plugin_adapter.cs:1296-1300`), so **the plotting frame is not persisted across saves**.
7. Changing anything calls `on_change_` (`UpdatePlottingFrame` in the adapter, `A:ksp_plugin_adapter.cs:2839-2857`): `SetTargetVessel` (target frame) or `SetPlottingFrame`; invalidates navball texture, RSAS override, camera-coordinate transfer, and clears the map-node pool.

### 2.5 W7–W9 Dialogs

- `Dialog` (`A:dialog.cs`): title "Principia", single multiline `TextArea` message (inline in the window body, no buttons, no `×`), modal by virtue of being unsupervised. Used for the apocalypse notification (message supplied by C++, `A:ksp_plugin_adapter.cs:1794-1799`) and the DLL-load failure.
- `MigrationMonitor` (`A:migration_monitor.cs`): title "Principia save file migration", orange multiline warning "The Principia save requires reprocessing … the game will unpause when done…" + scrolling `TextArea` of the reader log; width 60 u; the game is held paused while it is visible (`A:ksp_plugin_adapter.cs:1025-1028, 1072-1076`).

---

## 3. HUD / on-map overlay elements

### 3.1 Trajectory lines (`A:plotter.cs`, colours `A:ksp_plugin_adapter.cs:120-132`)

| Element | Default colour / style |
|---|---|
| vessel history (psychohistory) | XKCD **Lime**, `Faded` |
| vessel prediction | XKCD **Fuchsia**, `Solid` |
| flight-plan coast segments | XKCD **PeriwinkleBlue**, `Dashed` |
| flight-plan burn segments | XKCD **Pink**, `Solid` |
| target history (when a manageable target vessel exists and no target frame) | XKCD **Goldenrod**, `Faded` |
| target prediction | XKCD **LightMauve**, `Solid` |
| celestial past / future | body's stock `orbitColor` (Sun: SunshineYellow); past `Faded`, future `Solid` |
| equipotential surfaces | plotting frame primary's `orbitColor` or SunshineYellow, `Solid` |

- Overridable per section by the `principia_draw_styles` config node: `history`, `prediction`, `flight_plan`, `burn`, `target_history`, `target_prediction`, each with `colour` (HTML/XKCD name) and `style` (`Solid`/`Dashed`/`Faded`) (`A:ksp_plugin_adapter.cs:2859-2883`, `A:config_node_parsers.cs:138-145`).
- Geometry is computed by C++ (`PlanetariumPlot*` in `K:interface_planetarium.cpp`), written into a pinned 10 000-vertex buffer, then drawn as one Unity `Mesh` per line strip in **layer 9 (Atmosphere)** with the camera `PlanetariumCamera.Camera` and an additive shader — large vertex counts are fatal (`A:plotter.cs:241-330`).
- "Dashed" = `MeshTopology.Lines` with `vertex_count & ~1`; "Faded" = per-vertex alpha from 100 % → 20 % (`A:plotter.cs:265-296`).
- Flight-plan segments alternate: even index = coast (`flight_plan_*`), odd = burn (`burn_*`) (`A:plotter.cs:104-124`; same convention in the manœuvre-marker loop `A:ksp_plugin_adapter.cs:2532-2533`).
- Prediction/history t_max: prediction stops at the first terrain collision (`prediction_collision_?.t`), flight plan at its collision time; `history_length` from W1 is passed to the C++ plotter (`A:ksp_plugin_adapter.cs:2436-2467, 2469-2512`).
- Celestial subtrees: a child's trajectory is skipped when the parent's is drawn and the child could not be separated by a pixel (`child.orbit.ApR / min_camera_distance > 2*tan_angular_resolution`, angular resolution from the camera FOV/pixel size) (`A:plotter.cs:13-26, 165-239`).
- Equipotentials only drawn for the plotting frame's `Primary()` (`A:plotter.cs:28-50`; `A:ksp_plugin_adapter.cs:2464`).

### 3.2 Manœuvre markers on the map (`A:manœuvre_marker.cs`)

- One pooled `MonoBehaviour` per manœuvre (created on demand, `A:ksp_plugin_adapter.cs:268-269, 2558-2573`), drawn in scaled space at the manœuvre's initial position, while the flight plan is rendered in map view and the manœuvre is not anomalous (`A:ksp_plugin_adapter.cs:2514-2595`).
- Visual = a **Frenet trihedron**: grey sphere ("bulb", 0.3 scaled-space units) + 3 cylinder arrows (diameter 0.15, length 0.5) oriented along T/N/B in the **plotting frame**. Colours: base LightGrey, tangent NeonYellow, normal AquaBlue, binormal PurplePink (`A:manœuvre_marker.cs:41-51, 76-84, 124-128, 256-289`; `A:style.cs:5-9`).
- Constant apparent size: `scale = distance(camera, marker) * 0.015 * InverseScaleFactor`; hover multiplies 1.25, animated at 0.0625 per frame; hover also boosts HSV value ×1.375 (`A:manœuvre_marker.cs:86-90, 110-120, 166-173, 332-341`).
- Caption (TextMeshPro, UI layer, 140 pt, top-aligned, 300 px wide, offset −15 px): shown when hovered/dragged **or pinned**, and only when on-screen; colour `MarkerCaption` = (191,255,0) interacting, `MarkerCaptionPinned` = same at α=0.6 when merely pinned. (`A:manœuvre_marker.cs:130-163, 280-310`; `A:style.cs:11-15`; string `#Principia_MapNode_ManœuvreCaption` = "<b>Manœuvre #<<1>> </b>\nΔv: <<2>> m/s\n Duration: <<3>> s\n <<4>>" with `<<4>>` = "T" + `(now − initial_time)` formatted with hyphen-minus.)
- Click (no drag): `main_window_.Show(); flight_planner_.Show(); flight_planner_.RequestEditorFocus(index)` — opens W1+W2 focused on that burn (`A:manœuvre_marker.cs:218-230`).
- Drag: converts mouse displacement into a time shift using the initial plotted velocity's screen projection (`Δt = dot(screen_velocity, mouse_displacement)/|screen_velocity|²`) and calls `flight_planner_.ReplaceBurn(index, burn)` — i.e. **dragging re-times the burn** (`:195-216`).
- Right-click over a marker toggles `is_pinned` (`:189-193`).
- While any marker is hovered/dragged, `ManœuvreMarker.has_interacting_marker` is set for the frame and map-node hover/interactivity is disabled (consumed through `MapNodePool.VisibilityModifiers.can_hover`, `A:ksp_plugin_adapter.cs:363-370`; `A:map_node_pool.cs:246-260`).
- Markers are re-disabled each frame when not in map view and reset their hover/drag/pin state on reuse (`A:manœuvre_marker.cs:102-108, 238-254`).

### 3.3 Apsis / node / impact / approach map nodes (`A:map_node_pool.cs`)

- KSP `MapNode.Create("apsis", pixelSize:32, hoverable, pinnable, blocksInput)`, pooled per provenance `{vessel_guid, source ∈ Prediction|FlightPlan, MapObject.ObjectType}`, max **64 per provenance**; unused nodes get `visible=false`, empty provenances are terminated (`:8-13, 52-105, 226-234`).
- Node types/marker shapes are stock KSP (`Periapsis`, `Apoapsis`, `AscendingNode`, `DescendingNode`, `ApproachIntersect`=close-approach, `PatchTransition`=impact). `PatchTransition` is rendered with the stock "Impact" patch-transition icon and `ApproachIntersect` with `CloseApproachOwn` (`:261-275`).
- **Colours** (`:171-224`): apsides = fixed body's stock orbit node colour (Sun: SunshineYellow); nodes in one-body frames = XKCD Chartreuse, in two-body frames = primary body's node colour; impacts = XKCD Orange; approaches = XKCD Chartreuse. Associated map object for click-to-focus: centre body (one-body), primary (two-body), target vessel (approaches).
- **Captions** (`:276-378`, strings `L:en-us.cfg:270-288`, celestial overrides `L:celestial_strings.cfg:10-15`):
  - header: `#Principia_MapNode_PeriapsisHeader`/`ApoapsisHeader` = "<<3>> <<1>> Periapsis:\n<<4>> m" (<<1>> = celestial with article, <<3>> = "Predicted"/"Planned", <<4>> = altitude in metres, integer); nodes: `#..._NodeHeader` = "<<1>> <<2>>:\n<<3>>" (source, "Ascending/Descending Node", reference-plane description such as "equator of Earth" / "orbit of the Moon around the Earth" / "the target"); impacts: `#..._ImpactHeader` = "<<3>> <<1>> Impact:\n<<4>> m"; approaches: `#..._ApproachHeader` = "<<1>> Target Approach: <<2>> m".
  - line1: always "T" + `(UT − node time)` (e.g. "T−1d 02h 03m 04s"); minus sign forced to ASCII hyphen because the map-node font lacks U+2212.
  - line2: apsis = speed "<<1>> m/s"; node = out-of-plane velocity only in two-body frames (`#..._NodeCaptionLine2WithoutAngle`), or out-of-plane velocity + apparent inclination in degrees in one-body frames (`#..._NodeCaptionLine2WithAngle`); approach/impact = speed.
- Left-click on a node re-targets the planetarium camera to the associated map object (or sets the vessel target when in selection mode, see §4).
- Visibility respects the W1 declutter toggles: `icon.visible = node.visible && (show_unpinned || node.Pinned)`; hoverability = `!ManœuvreMarker.has_interacting_marker`. (`:246-260`)

### 3.4 Reference-frame indicator (`A:ksp_plugin_adapter.cs:1166-1286, 2185-2300`)

- **Speed display** text is the frame indicator: when KSP speed mode is Orbit/Surface (or the target frame is selected) the title becomes `plotting_frame_selector_.NavballName()` (abbreviation if the locale/body has one, else "NavballName" string, else full name) and the value is the plugin velocity `"{F1} m/s"` (`#Principia_SpeedDisplayText` = "<<1>> m/s"). If a target vessel is being targeted but the frame is not the target frame, the title is `#Principia_SpeedDisplayModeTarget` = "Target" (`:1189-1222`).
- **Navball texture** is swapped by frame type: body-fixed → `navball_surface.png`; body-centred inertial → `navball_inertial.png`; barycentric-rotating / rotating-pulsating → `navball_barycentric.png`; parent-direction → `navball_body_direction.png`; target frame → `navball_target.png` (`:2252-2297`, textures loaded `:891-898`).
- KSP speed mode is forced to match: target frame ⇒ Target mode; body-fixed ⇒ Surface; else Orbit (`:2257-2280`); conversely changing KSP speed mode changes the frame (`:2232-2250`); FAR compatibility pins the surface frame of the main body when in atmosphere in surface mode (`:1181-1187`).
- Navball orientation from `plugin.NavballOrientation(sun_pos, reference_transform_pos)`; prograde/retrograde/radial-in/out/normal/anti-normal vectors are set from the plugin Frenet trihedron and the **stock SAS target is overridden** so the KSP autopilot flies the Principia Frenet frame (incl. the known radial in/out swap bug work-around) (`:1231-1283, 2302-2314`).
- **Guidance node**: for the first non-anomalous manœuvre in the future, the plugin's guidance vector is rotated into the stock Frenet frame and inserted as the *single* stock `ManeuverNode` (all others removed) with Δv magnitude = ‖Δv‖; cleared for one frame after burnout, and removed if "Show on navball" is off, guidance is NaN, or there is no future manœuvre (`:2093-2183`; toggle `flight_planner_.show_guidance`, `A:flight_planner.cs:37, 607-617`).
- **Camera continuity**: on any plotting-frame change the planetarium camera's heading/pitch/roll are re-derived to keep the view continuous and the old roll is bled to zero over a few frames; radial pulsation is compensated by scaling the camera distance (`A:planetarium_camera_adjuster.cs:18-114`, triggered at `A:ksp_plugin_adapter.cs:2855`).

### 3.5 Status / error displays

- W2's warning block (orange, max-height-stabilised) — the only in-flight error HUD; errors from C++ statuses, transient, first-error-wins (see §2.2.1).
- Orange inline warnings in W3 (no elements, no primary, collision/reentry) and W1 ("Plugin is not started") (`A:orbit_analyser.cs:317, 317-534`, `A:main_window.cs:186-190`).
- No toast/notification system for map view; catastrophic conditions use the modal `Dialog`.

### 3.6 Time warp / pause

- No UI warp/pause restrictions in the C# layer. Explicit interactions: "Warp to manœuvre" = `TimeWarp.WarpTo(burn.initial_time − 60)` (`A:flight_planner.cs:612-615`); the game is force-paused (and autosave bypassed) while a save is being migrated/reprocessed (`A:ksp_plugin_adapter.cs:3044-3058, 1058-1071`); `time_is_advancing` suppresses `AdvanceTime` when paused or when KSP time would go backwards (`A:ksp_plugin_adapter.cs:619-632, 1778-1808`).
- The C++ flight plan is analytic, so map-view warping through a planned burn is possible; "rebase during planned manœuvre execution" is refused when the current time lies inside the first manœuvre's interval (`K:vessel.cpp:491-505`).

---

## 4. Interaction model

| Input | Effect | Evidence |
|---|---|---|
| KSP toolbar (ApplicationLauncher) button, `toolbar_button.png`, `visibleInScenes: ALWAYS` | show/hide W1; button state is re-synced to `main_window_.Shown()` every `OnGUI` (`SetTrue/SetFalse(makeCall:false)`) | `A:ksp_plugin_adapter.cs:1080-1101` |
| Mouse inside any window | KSP control lock (all but cameras & ship controls) — prevents map pan/zoom under the pointer | `A:window_renderer.cs:115-127, 296-300` |
| Window `×` (1 u × 1 u) | `Hide()` (state persists) | `A:window_renderer.cs:338-348` |
| Window title bar | `GUI.DragWindow()` | see §1.1 |
| "Select target vessel..." toggle (W1, map view only) | arms mode; the next left click on a **vessel map node** sets it as KSP target; toggling off clears the mode | `A:main_window.cs:43-61`, `A:ksp_plugin_adapter.cs:2408-2413` |
| "Select target celestial..." toggle (W1 → KSP Features, map view only) | arms mode; next left click on a celestial map node **or** on a body's disc (ray test) sets it as KSP target | `A:main_window.cs:328-355`, `A:ksp_plugin_adapter.cs:2401-2406, 2415-2434` |
| Left click on any celestial/vessel map node while **not** in a selection mode | re-targets the planetarium camera (`SetTarget`) — i.e. click-to-focus | `A:main_window.cs:47-49, 57-60`; `A:ksp_plugin_adapter.cs:2408-2413` |
| Left click on a Principia map node (apsis/node/impact/approach) | focus camera on its associated object | `A:map_node_pool.cs:235-245` |
| Manœuvre marker: hover | highlight + caption | `A:manœuvre_marker.cs:179-181, 130-148` |
| Manœuvre marker: left-drag | re-time the burn along its trajectory (calls `FlightPlanReplace`) | `A:manœuvre_marker.cs:195-216` |
| Manœuvre marker: left-click (no drag ≥1 px) | open W1+W2 focused on that burn editor | `A:manœuvre_marker.cs:218-230` |
| Manœuvre marker: right-click | pin/unpin the caption | `A:manœuvre_marker.cs:189-193` |
| Map-node pin (KSP's own pin) + W1 declutter toggles | control marker visibility | `A:map_node_pool.cs:246-260` |
| Keyboard (no global hotkeys!) | only inside `DifferentialSlider` text fields: ↑/↓ adjust the digit under the cursor; Return/KeypadEnter commit; Esc/blur discards to last good value; mouse-wheel over a digit adjusts that decimal place; a small scroll-indicator texture is drawn over the hovered digit | `A:differential_slider.cs:101-317` |
| Focus blocking | if the pointer is over a map node or a manœuvre marker, map-node hover is disabled to avoid double-pick; tooltips only after 500 ms | `A:map_node_pool.cs:246-260`, `A:window_renderer.cs:210-223` |
| Pointer-over-UI test for body picking | `EventSystem.current.IsPointerOverGameObject()`, `ManeuverGizmo.HasMouseFocus`, `ControlTypes.MAP_UI` unlocked | `A:ksp_plugin_adapter.cs:2415-2421` |
| KSP speed-mode buttons (Orbit/Surface/Target) | select the corresponding reference frame (mutually coupled, see §3.4) | `A:ksp_plugin_adapter.cs:2232-2250` |
| KSP SAS modes | flown in the Principia Frenet frame (RSAS override) | `A:ksp_plugin_adapter.cs:1245-1283` |

**Selection-state machine:** `selecting_target_celestial_` and `selecting_active_vessel_target` are mutually exclusive; each is a one-shot "the next click selects" latch, cleared after use or when the prerequisites disappear (`A:main_window.cs:75, 218-261, 323-356`). Vessel targeting sets `FlightGlobals.SetVesselTarget`; celestial targeting likewise; both immediately clear the latch.

**No drag/resize of windows, no snapping, no docking, no per-window hotkeys, no context menus** in real Principia.

---

## 5. Data and formulas displayed

| Quantity | Where computed | Where formatted | Notes |
|---|---|---|---|
| Mission duration / history length / plan length / coast duration / initial time | C++ (`Instant`s as game-time doubles) | `PrincipiaTimeSpan` (`A:time_span.cs:85-147`) | `d`/`dN` day symbol adapts to KSP's day length (4-digit days when day<10 h); NBSP between number and unit; U+2212 minus; IAU style `ᵈʰᵐˢ` used only for the burn "t initial" and the revolution buttons; seconds shown only for the **plan length** (`FormatPositiveTimeSpan`, `A:flight_planner.cs:726-730`) and the burn "t initial", omitted for history length, mission duration and coast durations |
| Δv per manœuvre | `BurnEditor.Δv()` = ‖(T,N,B)‖ (`A:burn_editor.cs:407-413`); C++ `Manœuvre::Δv` | `"0.000"` for labels, `#Principia_BurnEditor_Δv` = "Manœuvre Δv : <<1>> m/s"; fields use a precision chosen from `dv = 2⁻²²·exp(Δv/Isp)·a₀` clamped to 0…9 fractional digits, apostrophe thousands grouping, figure spaces for leading zeros, `+`/`−` sign | `A:burn_editor.cs:605-653` |
| Total Δv | Σ editor Δv | `"0.000"` | `A:flight_planner.cs:347-351` |
| Burn duration | C++ `Manœuvre::duration()` (constant thrust: `Δv·m₀/F`, initial mass, mass flow, final mass, time of half Δv all in the interface struct) | `"0.0"` s, `#Principia_BurnEditor_Duration` | `K:interface_flight_plan.cpp:196-208`; `K:manœuvre.hpp:154-158` |
| Burn T/N/B | user | cartesian sliders, ±99 999.999 999 999 m/s | `A:burn_editor.cs:18-50, 790-796` |
| Burn spherical | user | ‖Δv‖ + in-plane ∈ [−180°,180°] (modular) + out-of-plane ∈ [−90°,90°] | `A:burn_editor.cs:51-88` |
| Angles | user | `+DDD°MM′SS″.mmm` (milliarcsecond), nbsp separators; parser accepts °/′/″/`.`/`,`/`'` variants | `A:burn_editor.cs:655-728` |
| Orbital elements | C++ `OrbitalElements` as **intervals** (min/max over the analysed trajectory) | midpoint±half-width; digit count from half-width magnitude; lengths in km when half-width ≥100 m; angles in °, "(precesses)" if half-width >180°; apsis altitudes relative to primary radius | `K:interface_body.hpp:878-905`; `A:orbit_analyser.cs:25-72` |
| Periods | `sidereal_period`, `nodal_period`, `anomalistic_period` | `FormatDuration()` | `K:interface_body.hpp:881-883` |
| Nodal precession | rad/s | `°/<day symbol>` with 2 decimals | `A:orbit_analyser.cs:130-136` |
| Recurrence | C++ `OrbitRecurrence` (νₒ, Dᴛₒ, Cᴛₒ, number_of_revolutions, equatorial_shift, base_interval, grid_interval, subcycle); can be overridden by the user's (revolutions/cycle, days/cycle) → C++ recomputes and normalises by gcd | Capderou triple `[νₒ; Dᴛₒ; Cᴛₒ]`, `subcycle` in days, shifts in °(km at equator) | `K:interface_body.hpp:906-930`; `A:orbit_analyser.cs:744-804` |
| Ground track | C++ `EquatorCrossingLongitudes` reduced to ascending/descending pass | °(km) ± half-width; per user-chosen revolution index | `K:interface_body.hpp:931-952`; `A:orbit_analyser.cs:806-831` |
| Mean solar times of nodes | C++ (radians) | mapped to 1 day, `ddʰhhᵐmm` ±… | `A:orbit_analyser.cs:99-118` |
| Orbit "description" adjectives | thresholds in C# (see below) | concatenated celestial-string adjectives then "orbit" | `A:orbit_analyser.cs:393-502` |
| Impact/reentry/collision times | C++ (earliest along the prediction/analysis) | "Collision within <<1>>", "Collision risk after <<1>>", "Reentry in <<1>>", relative to now | `A:orbit_analyser.cs:510-535` |
| Prediction tolerance / max steps | W1 selectors (mm…10 km, 2²…2²⁴) | table lookup, steps shown as `0.0e0` | `A:main_window.cs:472-569, 608-622` |
| Per-plan integration tolerance / max steps | W2 selectors (1 µm…1000 km, 2⁶…2²⁰) | table lookup, steps shown as plain integers | `A:flight_planner.cs:931-939` |
| Reference frame name / abbreviation / navball name / selector text / tooltip / description / reference plane | static functions + celestial localization overrides | see §2.4 | `A:reference_frame_selector.cs:163-465`; `L:celestial_strings.cfg` |

Orbit-description classifier (semantic labels the UI shows, `A:orbit_analyser.cs:406-502`): circular if `max e < 0.01`; highly elliptical if `min e > 0.5`; equatorial if `max i < 5°` or `min i > 175°`; polar if `80° < i < 100°`; retrograde if `min i > 90°`; synchronous if the ground-track drift per nodal day is `< 0.1°` with Cᴛₒ = 1 and νₒ = 1; stationary if additionally circular+equatorial (body-parameterised names: "geostationary orbit"); semisynchronous if Cᴛₒ = 1, νₒ = 2; sun-synchronous if node solar-time drift per revolution `< 0.001°`. Per-body overrides exist for "heliocentric/lunar orbit", "geosynchronous orbit", "perihelion/aphelion", "HCI/GSE" (`L:celestial_strings.cfg:28-37`).

---

## 6. Principia-specific behaviour to preserve vs KSP-specific to abstract

### 6.1 Must be preserved (the "1:1 feel")

1. **Plotting frame == observation frame, globally.** Every trajectory, marker, apsis, node, impact, caption and the navball/speed readout are expressed in the single user-chosen plotting frame; switching frames changes *everything*. One-body frames (body-centred inertial, body-fixed) yield **apsides + nodes + impacts**; two-body frames (parent-direction, rotating-pulsating) yield **nodes only** (no apsides, because `Centre()==null`) and a "reference plane: orbit of A around B"; the target frame yields **close-approach markers** instead of apsides. (`A:map_node_pool.cs:179-224`; `A:ksp_plugin_adapter.cs:2649-2815`; §2.4)
2. **Declutter is per-frame and sticky:** "show unpinned markers/celestials" is a set of frames, so a user can hide cluttered apsides in Earth orbit and show them in solar orbit; a pinned celestial/marker overrides the hide; a body fixed by the plotting frame never draws its own trajectory. (`A:main_window.cs:65-77, 268-304`; `A:ksp_plugin_adapter.cs:293-297`; `A:plotter.cs:190-239`)
3. **Flight-plan selection semantics:** up to 10 plans per vessel labelled A…J; only the selected one is editable/rendered; duplicate inserts *before* the selected plan and selects it; the plan's duration is edited as "Plan length" = time since plan start; rebase restarts the plan at the current actual state, dropping past manœuvres, refused while a manœuvre is executing; deleting is only reachable with 0 manœuvres; anomalous manœuvres are the *last* N, cannot be edited (frame and Δv widgets disabled), and cause the "The last N manœuvres could not be drawn…" warning. (`A:flight_planner.cs:100-136, 370-404, 533-536, 892-907`; `K:vessel.cpp:460-529`; `K:flight_plan.hpp:61-79`)
4. **Manœuvre semantics:** a manœuvre is a constant-thrust arc defined by (frame, initial time, Δv in T/N/B or spherical, actuator, thrust, Isp, inertially-fixed flag); burn rows are collapsible; the frame defaults to the plotting frame (or the rotating frame when the plotting frame is rotating-pulsating); a burn whose frame ≠ the plotting frame warns; the "t initial" widget is a *coast duration from a time base*, where the time base is either the plan start (row 0 only) or the previous manœuvre's end (toggleable). (`A:burn_editor.cs:89-127, 194-205, 288-298, 345-374`; `K:manœuvre.hpp:47-124`)
5. **Analytical execution with navball guidance:** engines are never fired by the plugin; the plan predicts, the stock guidance node (plus "Show on navball") lets the player fly the burn; "Optimize" (Δv + flyby altitude/inclination) and the per-plan integration controls are first-class UI. (`§3.4`, `A:flight_planner.cs:408-499`; `A:burn_editor.cs:385-400`)
6. **Asynchronous analysis as a UI mode:** the orbit analyser runs in the background on the C++ side, shows a progress bar, keeps refreshing while hidden to keep the button's one-line description current, and can be requested per-vessel (current orbit) or per-coast (planned final orbit). The request clears other vessels' analyses. (`A:orbit_analyser.cs:178-208`; `K:interface_vessel.cpp:105-115`)
7. **Typography and units as a feature:** NBSP, U+2212 minus, apostrophe grouping, figure spaces, `°′″`, `∞`, em dash "—" for missing data, `µ` tolerance names, `d`/`d6` day symbols, IAU-style time for burn input. Numbers are formatted *for editing* (leading zeroes, fixed decimal counts) not for science. (`§5`; `A:time_span.cs`; `A:burn_editor.cs:605-692`)
8. **Warning/status grammar:** the composed sentences in §2.2.1 (with remedies) are a large part of the UX; warnings are orange, not red (red only for fatal `Dialog` text).
9. **Window behaviour:** draggable, non-modal, auto-sized, `×`-closable, first-show centred at ⅓ screen height, per-frame input locking, 500 ms tooltips, show-state persisted in the save, geometry clamped to stay partly on screen.
10. **Frame naming identity:** "Earth-Centred Inertial (ECI)", "GSE", "… Lagrange", "Target–X–Orbit" — names/abbreviations/navball short names/descriptions/tooltips per frame type *and* per body, with grammatical (article/gender) handling and per-locale placeholder differences (en/fr/zh show the full name, ru shows the navball short name — `L:ru.cfg:98-99`).
11. **Marker interaction:** manœuvre trihedron with drag-to-re-time, right-click pin, click-to-open-editor; map nodes are stock-KSP-styled and click-to-focus; hovering a manœuvre suppresses node hover.

### 6.2 KSP-specific, to abstract away in v2

| KSP dependency | Where | Abstract as |
|---|---|---|
| `UnityEngine.GUILayout`/`GUISkin`/`OnGUI` events (Layout vs Repaint discipline!) | all of `A:window_renderer.cs`, every window | immediate-mode or retained widgets with a one-pass layout; keep the "state changes only before Layout" invariant |
| KSP skin, `GameSettings.UI_SCALE`, dynamic OS font hack, `UISkinManager.TMPFont` | `A:window_renderer.cs:8-98, 44-94`; `A:manœuvre_marker.cs:280-289` | define a theme with unit scale + font metrics |
| `InputLockManager` / `ControlTypes` | `A:window_renderer.cs:115-127, 296-300` | pointer-blocking / input-consumption model |
| `ApplicationLauncher` toolbar button | `A:ksp_plugin_adapter.cs:1080-1101` | single HUD toggle |
| `PlanetariumCamera`, `ScaledSpace`, `MapNode`, `MapObject`, `PatchRendering`, `ManeuverGizmo`, `ManeuverNode` | `A:manœuvre_marker.cs`, `A:map_node_pool.cs`, `A:ksp_plugin_adapter.cs` | own camera / own marker primitives / own selection gizmos |
| `Planetarium.GetUniversalTime`, `TimeWarp`, `FlightDriver.Pause`, `Krakensbane`, `FloatingOrigin` | §3.6 | own clock/warp/pause API |
| Navball object + textures + stock `SpeedDisplay`, `VesselAutopilot`/RSAS | §3.4 | own navball texture atlas + autopilot-target retargeting hook |
| `Vessel`/`CelestialBody`/`Orbit`/`ModuleEngines`/`ModuleRCS`/`patchedConicSolver` | `A:burn_editor.cs:515-599`; `A:ksp_plugin_adapter.cs` | engine/RCS characterisation from the v2 propulsion model (thrust, Isp, active actuators, gimbal projections along the reference axis) |
| `city` hashes (CityHash64 of body name) as frame identifiers | `A:ksp_plugin_adapter.cs:430-467`; `CityHash` in interfaces | stable body IDs |
| `ScenarioModule` save nodes, `ConfigNode`, `principia_draw_styles.cfg` | persistence, `A:ksp_plugin_adapter.cs:81-180, 2859-2883` | settings/JSON schema with the same keys |
| KSP day length for time formatting (`KSPUtil.dateTimeFormatter`) | `A:time_span.cs:200-222` | configurable day length |
| terrain altitude for collision detection (`RadiusAt`), atmosphere depth for reentry | `A:ksp_plugin_adapter.cs:793-834, 2597-2647` | terrain/atmosphere model query |
| Lingoona grammar tags (`<<A:1>>`, `<<nom:3>>`) | all localized strings | localization system with per-body name + article/gender + per-locale placeholder sets |

---

## 7. First-pass gap list vs the v2 app (evidence-based)

v2 status is taken from `D:\Principia\docs\06-main-render-ui.md` (its §5.2 panel inventory and §2.2.1 UI command list),
which documents 6 Dear ImGui panels: **MAIN** (prediction/body-prediction presets ±, HISTORY num-widget, orbit-label and marker toggles),
**FIRING** (node pills, INSERT/DELETE, AUTO BURN, burn offset, Δv T/N/B, fire prediction, burn-plot frame picker, optimizer with target-body combo / PE·INC target / progress / GO·CANCEL),
**FRAME** (reference-frame tree, collapsible, ancestors of the current frame forced open),
**ORBIT** (read-only classical-elements table + REFRESH + AUTO 2 s),
**A.S.S.** (7 attitude-flip buttons), **WARP** (PE/AP/AN/DN/NODE targets + warp-to/cancel). `HudState`/`RenderOut` provide a 3D HUD with trails, Ap/Pe/AN/DN markers, impact marker, maneuver rings, Δv/thrust/Isp/TWR, clock, RCS gizmo, and right-click marker pinning.

Gaps (Principia capability → v2 state → what to add):

1. **Multiple flight plans per vessel (A…J) with select/create/duplicate/delete/rebase** — absent in v2 (single plan mirror `plan_*`). → add a plan list per ship, a selected-plan pointer, `duplicate`/`rebase` semantics identical to §6.1.3.
2. **Per-plan integration controls (max steps per segment + length/speed tolerance) with min/max discrete selectors and status/optimizer invalidation** — absent (v2 has a global prediction horizon preset only). → add per-plan adaptive-step settings.
3. **Plan length as a duration-from-start slider with deadline "tickle" and anomalous-manœuvre display** — v2 has no plan-length control (Unexecuted-count logic only). → add plan horizon editing + "last N manœuvres anomalous" warning block.
4. **Per-manœuvre reference frame selector** (its own tree/description window, default = plotting frame, warnings when different) — v2 has only a global "burn-plot frame". → add per-node frame.
5. **Actuator choice (Active Engines / Active RCS / Instant Impulse), thrust & Isp derived from the vessel, inertially-fixed flag, cartesian↔spherical TNB switch, ±1 nodal-revolution buttons, time-base toggle (plan start / previous manœuvre end)** — v2's FIRING panel has only Δv T/N/B + burn offset. → add all of these as one collapsible burn editor.
6. **Collapsible burn rows with "Manœuvre #N (Δv m/s)" minimised header and click-to-focus-from-map** — v2 has node pills (equivalent-ish) but no minimised Δv header / focus-from-marker link.
7. **Full orbit analyser**: mean-element **intervals** (midpoint±half-width), periapsis/apoapsis **altitudes**, argument of periapsis, nodal precession, orbit classification adjectives, recurrence (Capderou triple, auto-detect, cycle/subcycle/equatorial shift/grid interval, per-revolution crossings), mean solar times of nodes, and **graphs** (a/e/i/Ω/ω/h_pe/h_ap time series, eccentricity-vector polar plot, Лидов parameter plot with two grid modes), with background progress and per-coast (final trajectory) analysis. v2's ORBIT panel is a read-only classical-elements table with refresh/auto. → biggest single gap; port the analyser data model + graph rendering.
8. **Reference-frame selector completeness**: tree with expand/collapse/pin/focus, 4 frame kinds, per-body names/abbreviations/navball names/descriptions/tooltips, reference-plane description, target frame, and the plottable-time-interval (midpoint MET + duration, ∞) control. v2 has a tree; missing: per-frame descriptions/tooltips, target frame, Lagrange (rotating-pulsating), body-fixed vs inertial naming, plottable-interval payload.
9. **Map HUD richness**: prediction/flight-plan **apsis, node, impact and close-approach** markers with source ("Predicted"/"Planned"), altitude, speed, out-of-plane velocity, apparent inclination, and T− caption; pinning + per-frame declutter (pinned/unpinned); per-provenance cap (64). v2 has Ap/Pe/AN/DN + impact + maneuver rings but no source/Δv/velocity captions, no per-frame declutter, no close-approach markers.
10. **Frenet-trihedron manœuvre markers with drag-to-re-time and right-click pin, click-to-open-editor, hover caption (Δv/duration/T−), and hover suppression of node picking** — v2 draws numbered rings, first node gets a fixed 16 px TNB triad, but no drag-to-retime/pin/open-editor and no caption.
11. **Trajectory styling by role**: history Faded / prediction Solid / flight-plan coast Dashed / burn Solid, distinct colours for target vessel, celestial past vs future, equipotentials, configurable draw styles. v2 has 3 colours (history green, unperturbed prediction pink, post-burn prediction white) and no dashed coast/burn split, no target colours, no equipotentials, no configurable palette.
12. **Plotting vs target frame distinction at the marker level**: close-approach markers only in target frame; apsides only in one/two-body frames; reference-plane description in node captions. v2's frame picker exists but the marker semantics are not frame-dependent.
13. **Navball/speed-display integration**: frame-specific navball textures, speed title = frame short name, plugin velocity, Frenet vectors, stock-SAS target override, guidance node. v2 is an external game: needs its own navball-equivalent indicator (frame name + frame velocity) and guidance-node equivalent.
14. **Main-window panels that v2 equivalents lack**: prediction tolerance/steps selectors (mm…10 km / 2²…2²⁴), history length slider, target-vessel + target-celestial selection modes, "Display patched conics" compatibility toggle, logging settings + journal recording (KSP-only, drop), collapsible sections with ↑/↓ headers.
15. **Window chrome**: draggable non-modal auto-sized windows, `×` close, per-window show state in the save, first-show centring + off-screen clamp, 500 ms tooltips, per-frame input locking. v2 uses fixed-size borderless always-on-top OS windows (per `docs/06 §5.2`) — different model; if a 1:1 feel is wanted, the v2 panels need in-viewport windows or at least persisted geometry/close buttons and hover tooltips.
16. **Localization + typography layer**: all strings localized with grammatical placeholders, per-body apsis/noun overrides, per-locale placeholder sets, NBSP/U+2212/′″/∞/em-dash conventions. v2 has `lang/` but likely no per-body grammar; the typography conventions are a cheap, high-impact port.
17. **Asynchronous orbit analysis UX** (progress bar, refreshed-while-hidden button description, one-vessel-at-a-time analysis clearing others) — absent; needed to keep the UI responsive if analysis is expensive.
18. **KSP-only items to drop** (not gaps): patched-conics display toggle, FAR compatibility, KSP speed-mode coupling, KSP navball textures, toolbar button, ScenarioModule persistence, migration dialog.

Conversely, v2 already has a few things Principia deliberately lacks and should keep: warp-to targets for PE/AP/AN/DN/NODE (Principia only offers warp-to-manœuvre), 7 attitude-flip buttons (A.S.S.), auto-burn, TWR/thrust/Isp/fuel telemetry, and challenge/campaign overlays — these are outside the Principia UI scope and are v2 differentiators, not regressions.

---

### Verification notes

- Every claim above was read from source in `D:\toolchains\Principia-reference` at `6fbcaa9`; no repo file was written.
- Where a localization key exists in `L:en-us.cfg` but is **not referenced** by the C# UI, it is flagged: `#Principia_MainWindow_Declutter` ("Declutter map") and `#Principia_MainWindow_Declutter_Equipotentials` (unused), `#Principia_BurnEditor_Warning_NoActiveEngines` / `_NoActiveRCS` (unused — the actuator buttons are merely disabled), `#Principia_BurnEditor_TimeBase_Tooltip` (unused — the tooltip is hard-coded English at `A:burn_editor.cs:368`).
- `#Principia_ReferenceFrameSelector_Title`/`_ToggleButton` take 3 arguments (`name_`, `Name()`, `NavballName()`) but en-us/fr/zh only use `<<1>>`/`<<2>>` while ru uses `<<3>>` (`L:ru.cfg:98-99`) — a real per-locale behaviour to replicate or fix consciously.
- `A:main_window.cs:213` deliberately strips the last 20 characters of the version string (commit hash) so the platform fits on one line.
