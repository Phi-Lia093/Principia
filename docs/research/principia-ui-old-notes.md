# Principia (OLD implementation at `D:\Principia`) — in-game HUD/UI notes

Source-audit for a 1:1-style redesign of the **in-game** HUD/UI against the real
Principia mod. Title/settings/menu screens are out of scope except where they
overlay a live session (pause / death / challenge / savepoint dialogs).

Read-only analysis; no repository files were modified.

## 0. Source map and conventions

The task brief names files that do not exist verbatim; actual files analysed:

| Brief name | Actual file | Lines |
|---|---|---|
| `src/ui/ui.c` | `src/ui/ui.cpp` (C++ TU, Dear ImGui) | 2558 |
| `src/ui/*.h` | `src/ui/ui.h` | 300 |
| `src/core/main.c` | `src/main/main.c` | 6452 |
| `src/render/render.c` + `render.h` | same | 1402 / 54 |
| `docs/02-ui-render.md` | **absent**; the equivalent doc is `docs/06-main-render-ui.md` (446 lines, Chinese) | — |
| `lang/en_us.lang` | same (289 keys) | 313 |

Also used for the data contract: `src/core/{apsides,prediction,frame,camera,trail,orbit,hotkey,config,physics,save,lang}.h`,
`src/worker/predworker.h`, `src/core/hotkey.c`, `src/core/camera.c`, `src/core/lang.c`.
Cross-check docs: `docs/06-main-render-ui.md`, `docs/07-coupling-and-dataflow.md`,
`docs/08-code-health.md`, `docs/05-core-services.md`.

Line counts and line numbers below were taken with the `read` tool (1-based), and
match `docs/06-main-render-ui.md:3` exactly (main.c 6452, render.c 1402, ui.cpp 2558,
ui.h 300), so the cross-references are reliable.

The old game is **not** a KSP in-process mod: it is a standalone SDL2/OpenGL
program. Its "HUD" is (a) a GL/TTF screen-space overlay drawn by `render.c`, and
(b) six **separate borderless OS windows** running Dear ImGui on a dedicated UI
thread (`ui.cpp`). The real Principia mod instead draws ImGui panels inside KSP's
own UI layer, so the old shell mechanics (windows/threading/X11) are exactly the
part that must NOT be ported; the widget inventory, labels, colours and layout
intent are what matter.

---

## 1. Screen/panel inventory

### 1.1 ImGui dashboard panels (six independent OS windows)

| # | enum | OS window title | Visible title (`panel_header`) | Size (px) | Default screen pos | Role |
|---|---|---|---|---|---|---|
| 0 | `PANEL_MAIN` | `Principia` (`title_main`) | `Principia` | 496×258 | (40,40) | prediction-step sliders, history window, orbit-label toggle, panel launch buttons |
| 1 | `PANEL_FIRING` | `Maneuver` (`title_firing`) | `Maneuver` | 436×720 | (40,470) | flight-plan node editor, AUTO BURN, optimiser, feedback |
| 2 | `PANEL_FRAME` | `Frame` (`title_frame`) | `Frame` | 368×516 | (480,40) | reference-frame tree selector |
| 3 | `PANEL_ORBIT` | `Orbit analysis` (`title_orbit`) | `Orbit analysis` | 380×600 | (820,40) | classical orbital elements table (REFRESH-driven) |
| 4 | `PANEL_ASS` | `A.S.S.` (`title_ass`) | `A.S.S.` | 392×300 | (40,320) | 7 burn/steering directions |
| 5 | `PANEL_WARP` | `Warp` (`title_warp`) | `Warp` | 360×212 | (880,40) | smart "warp to" PE/AP/AN/DN/node |

Evidence: panel enum `ui.cpp:74-76`; fixed sizes `ui.cpp:102-121`; OS titles
`ui.cpp:2251-2253`; default screen positions `ui.cpp:2254-2255`; window creation
flags (borderless, always-on-top, skip-taskbar) `ui.cpp:2259-2262`; title text is
also `T("title_main")` etc. (same keys as OS titles).

Window flags inside each panel: `NoTitleBar | NoResize | NoMove | NoCollapse |
NoSavedSettings` (+ `NoScrollbar` for MAIN/FIRING/A.S.S./WARP/FRAME; ORBIT may
scroll) — `ui.cpp:966-969`, `1166-1169`, `1416-1419`, `1760-1763`, `1848-1851`,
`1932-1935`. `ImGui::SetNextWindowPos((0,0), Always)` and
`SetNextWindowSize(PANEL_SIZE[i], Always)` — the ImGui window exactly fills its OS
window; `ImGui::GetIO().IniFilename = NULL` (`ui.cpp:2160`) so nothing persists.
**No docking, no collapsing, no resizing, no multi-viewport.** Panel sizes were
pinned to the worst-case content width/height (long translations, longest feedback
line, biggest digit grid, deepest tree) because a historical auto-resize loop
desynced the SDL software renderer and left panels black (`ui.cpp:81-101`).

Visibility:
- Six file-static bools gate the panels: `show_main=true`, `show_firing/frame/
  orbit/ass/warp=false` (`ui.cpp:661-669`). Single instance each.
- Only MAIN is requested visible at `ui_start` (`ui.cpp:2238`); entering the sandbox
  re-asserts `panel_want[MAIN]=true` (`main.c:4143-4147`); session teardown hides
  all six (`main.c:2108-2120`).
- Toggled by: the panel's own custom ✕ (`ui.cpp:790-793,971`); the five launch
  buttons in MAIN (`ui.cpp:1022-1040`); game hotkey `M` → `ui_request_panel(&ui,1)`
  (`main.c:5242-5244`) → UI `consume_panel_toggles` (`ui.cpp:1997-2010`);
  `WM_CLOSE` of a panel window (`ui.cpp:2039-2042`).
- Two-way visibility state: UI-side `show_*` + shared `UIState.panel_want[6]`;
  the OS window show/hide/raise is executed on the **game thread**
  (`ui_sync_panel_windows`, `ui.cpp:855-880`) because SDL2's X11 driver is not
  thread-safe (`ui.cpp:72-73`, `850-854`).

Panel chrome (same for all six): custom header bar 24 px drawn with the window
draw-list — drag handle that moves the **OS window** via `SDL_SetWindowPosition`
(`ui.cpp:756-801`), title text at +10,+4, ✕ glyph at the right; highlighted drag
lifecycle; the header participates in no layout (`ImGui::Dummy(0,24)` only).
Palette/style: `setup_style` (`ui.cpp:174-228`) and palette constants
`ui.cpp:47-62` reproduce the KSP adapter's XKCD colours (dark grey #363737 window,
#A3A3A3 info grey, #F97306 warning orange, #9FFEB0 spearmint "lit",
T/N/B = neon yellow #CFFF04 / aqua #02D8E9 / purple-pink #E03FD8). Font: 15 px
DejaVuSans/UbuntuSans with Greek Δ and ↑ ↓ ▾ arrows and Cyrillic (`ui.cpp:230-262`).

### 1.2 In-viewport overlays drawn by `main.c` (GL/TTF, not ImGui)

These sit on top of the 3-D view and are part of the in-game experience:

| Overlay | Trigger | Panel size/anchor | Items | Evidence |
|---|---|---|---|---|
| Pause menu | Esc (rebindable `HK_PAUSE`) | 340 px wide, centred | 6 items: Resume, Save World, Load World…, Revert to Mission Start, Title Screen, Quit | `main.c:839-885`, drawn `6369-6370` |
| Savepoint-name dialog | Pause→Save | 420 px name box + OK/Cancel | text box with placeholder, caret | `main.c:888-941` |
| Savepoint picker | Pause→Load | 460 px, up to 8 slots + Back | each slot shows name + T+ time | `main.c:944-988` |
| Death overlay | crash/overheat (`system_ship_dead`) | 380 px panel, red full-screen wash | title `VESSEL DESTROYED`, cause line, 2 items (Load previous save / Exit to main menu) | `main.c:990-1046`, drawn `6362-6368` |
| Challenge message modal | campaign trigger | 640×280 | title, wrapped pages, `<` `>` `Close`, page counter | `main.c:1100-1153` |
| Challenge result | level complete | 420 px | `LEVEL COMPLETE`, ★★★ row, `Time %s     Δv %s`, Next / Replay / Main menu | `main.c:1156-1227` |
| Challenge failed | level failed | 380 px | `LEVEL FAILED`, cause, Retry / Main menu | `main.c:1230-1286` |

Overlay visual language: full-screen dim (black α170/255) or red wash (34,0,0 α200);
panel = (18,28,44) α250 with `draw_item` buttons = (18,28,44) α235, hover glow
(44,60,87) + yellow text (255,214,92) (`main.c:595-648`). Draw order / precedence:
challenge modal → result/failed → death → pause → save dialog → picker
(`main.c:6352-6376`); input precedence is save-dialog > picker > death/challenge >
pause (`main.c:5127-5179`, `5390-5620`; `docs/06-main-render-ui.md:206`).

### 1.3 Out of scope (documented only as state machine)

`GameMode` has 8 values (`main.c:334-343`): `MODE_MENU`, `MODE_WORLD`, `MODE_CAMPAIGN`,
`MODE_LEVEL_SETUP`, `MODE_LOAD`, `MODE_LAUNCH`, `MODE_SETTINGS`, `MODE_SANDBOX`.
Pause/death/challenge/savepoint are **booleans/structs inside `main()`**, not modes
(`main.c:2837-2857`), hence 8 + 7 = 15 "screens" (`docs/06-main-render-ui.md:107`).

### 1.4 UI-thread mechanics that shape the panel UX

- One SDL thread + six ImGui contexts + six `SDL_RENDERER_SOFTWARE` renderers
  (`ui.cpp:2152-2166`, `2256-2280`). Windows/renderers are created on the game
  thread because SDL2/X11 is not thread-safe (`ui.cpp:2245-2250`).
- Event path: game thread owns `SDL_PollEvent`, filters events whose `windowID`
  belongs to a panel (`ui_has_window`), forwards them through a 128-slot ring to
  the UI thread (`ui.cpp:123-130`, `2348-2358`; game side `main.c:5083-5106`,
  `2995-3018`).
  Ring full ⇒ silent event drop (`ui.cpp:2352-2355`).
- Render cadence: hidden panels skipped; visible panels repaint if just shown,
  input pending, ≥8 ms since last paint, or an animation needs it (`ui.cpp:2074-2134`);
  idle wait is 16 ms while the sim is moving, 500 ms while frozen/none visible
  (`ui.cpp:686-714`, `2185-2187`).
- Panel paint order/warm-up and teardown (`ui.cpp:2169-2226`, `2296-2337`);
  `ui_stop` has a 2.5 s bounded join and leaks the UI + sets `g_ui_hung` on failure,
  after which the game runs panel-less (`ui.cpp:2302-2326`, `main.c:5437-5438`).
- X11-only extras (not portable): ARGB per-pixel transparency hint
  (`ui.cpp:137-169`), `_NET_WM_STATE_ABOVE` re-assert on re-show (`ui.cpp:809-848`),
  `XInitThreads()` (`main.c:2199-2201`).

---

## 2. Per-panel detail (top-to-bottom)

### 2.0 Shared widgets

**`PillButton(text, id_key, size, accent, enabled)`** — KSP-style flat button,
rounded 3 px, dark face #3C3D3D, white text; `accent=true` ⇒ "lit": spearmint text
+ dim spearmint border; hover/active shades; disabled = panel face + dim text
(`ui.cpp:272-301`). `id_key` decouples widget id from visible label so repeated
labels do not collide (`ui.cpp:269-271`).

**`NumWidget(label, &value, lo, hi, unit, tint, loglo, loghi)`** — a custom
"differential slider" imitating the original Principia adapter (`ui.cpp:303-639`):
- row 1: coloured label (min 96 px column), right-aligned **fixed zero-padded digit
  grid** value field 128×24 (`NDEC=3` decimals, integer digits = digits needed for
  `max(|lo|,|hi|)`, floor 4) (`ui.cpp:419-428`, `396-411`), unit text right of field;
- hover a digit ⇒ up/down chevrons; **mouse wheel rolls that digit's place**
  (`ui.cpp:485-538`); click selects digit; Up/Down arrows roll the selected digit;
  double-click or Enter opens a text-edit popup with OK/Cancel (`ui.cpp:579-636`,
  `T("btn_ok")`, `T("btn_cancel")`);
- out-of-range text input is shown orange (#F97306) while the real value is clamped
  (`ui.cpp:440-447`, `598-607`);
- row 2: a spring-centred log-rate slider (−1..1; dragging integrates
  `rate = 10^(loglo + (loghi−loglo)·|pos|)` per second) + a small `0` button
  (`ui.cpp:545-577`); slider springs back to centre on release.

**`panel_header(title, idx)`** — see §1.4.

**i18n**: every string goes through `T(key)`; built-in English table in
`lang.c:16-...`, optional text file `lang/<code>.lang` overrides it; missing key
falls back to built-in English, then to the key itself (`lang.c:402-410`). The
built-in table and `lang/en_us.lang` have identical key sets (289) but some values
drift — see §6.3.

### 2.1 MAIN — `ui_main_panel` (`ui.cpp:949-1071`)

Header `Principia` → separator → spacing.

1. **Ship predict-step row**: `PillButton("-", "pred_step_minus", 30×26)` (disabled at
   `UI_PRED_EXP_MIN=0`) · info text `SHIP PRED %s` (`lbl_pred_ship`) · `PillButton("+")`
   (disabled at `UI_PRED_EXP_MAX=31`). `%s` = `format_warp_step(2^pred_exp)`
   (`1 y / 1 mo / 1 d / 1 h / 1 m / 1 s`, `ui.cpp:896-904`) — i.e. the unperturbed
   ship prediction horizon is a power of two seconds. The exponent is initialised
   from the scenario's display horizon `round(log2(view.horizon_seconds))`
   (default 90 d ⇒ exponent 23 ⇒ 2^23 s ≈ 97 d) unless a save restores it
   (`main.c:2679-2707`, `config.c:479`, `ui.h:17-20`).
2. **Body predict-step row**: identical, `BODY PRED %s` (`lbl_body_pred`),
   separate exponent 0..31; bodies are kernel-sampled so decades are cheap
   (`ui.cpp:988-1000`).
3. **SHIP HISTORY** `NumWidget` (`lbl_history`), 0…31 536 000 s, unit `s`
   (`unit_s`), log-rate slider 10…10^5, default 86400 s (`ui.cpp:1003-1006`,
   `ui.h:17`) — and it only *windows* the (unbounded, otherwise complete) green
   history trail (`render.c:1246-1255`).
4. **ORBIT LABELS** toggle: full-width pill, lit when on, plus info text `on`/`off`
   (`lbl_orbit_labels_on/off`), default off (`ui.cpp:1008-1018`).
5. Separator; **five panel-launch buttons** (90×28 each, lit while that panel is
   open): `MANEUVER` (`btn_firing`), `FRAME` (`btn_frame`), `ORBIT` (`btn_orbit`),
   `A.S.S.` (`btn_ass`), `WARP` (`btn_warp`) (`ui.cpp:1021-1040`).
6. Final separator + comment that Save/Load live in the pause menu, not here
   (`ui.cpp:1042-1044`).

Events: step deltas accumulate into one-shots `pred_exp_delta` / `body_pred_exp_delta`;
`history_seconds`, `show_orbit_labels` are sticky values; any change bumps
`st->version` under the mutex (`ui.cpp:1049-1070`).

### 2.2 FIRING — `ui_firing_panel` (`ui.cpp:1334-1739`, 406 lines, the largest panel)

Persistent panel state: `burn_offset=3600 s`, `dv[3]=0`, `fire_predict_seconds=86400`,
optimiser `opt_kind=0`, `opt_target=400e3` (400 km / 400 deg placeholder),
`burn_dir_edit=PROGRADE` (`ui.cpp:1335-1346`).

Header `Maneuver` → separator → spacing.

1. **`NODES` label** (`lbl_plan_nodes`, `ui.cpp:1429`). If the selected plan has
   unexecuted nodes: scrollable child (`##node_pills`, height 58) with one numbered
   pill per node (28×24, text = `1..N`, lit = focus) — click ⇒ `focus_node_request`
   (`ui.cpp:1430-1447`). Below it the detail line
   `Node %d - T+%.0fs, |Δv| %.0f m/s%s` (`st_node_detail`) where `%s` is
   `" (anomalous)"` (`st_node_anom`) or empty; offset is relative to sim time
   (`ui.cpp:1448-1455`). If empty: `no nodes` (`st_no_nodes`, `ui.cpp:1456-1458`).
2. **`INSERT NODE`** (`btn_insert_node`, 110×24) and **`DELETE NODE`**
   (`btn_del_node`, 110×24, disabled when plan empty) (`ui.cpp:1459-1468`).
3. **`AUTO BURN`** (`btn_auto_burn`, 200×26, disabled when plan empty) + state lines
   `Auto burn: warping to node…` (`st_auto_burn_warp`, info grey) /
   `Auto burn: burning` (`st_auto_burn_fire`, spearmint) (`ui.cpp:1470-1487`).
4. Separator. **`BURN OFFSET`** `NumWidget` (`lbl_burn_offset`), 0…1e9 s, unit `s`,
   log slider −2…6 (`ui.cpp:1492-1493`) — burn time T+ of the focused node.
5. Hint line `Δv: T prograde / N / B (right-handed)` (`lbl_dv_axes_hint`,
   `ui.cpp:1494`).
6. Three **Δv axes** NumWidgets, range −1e9…1e9 m/s, unit `m/s`, T/N/B labelled
   `Δv tangent` / `Δv normal` / `Δv binormal` (`lbl_dv_t/n/b`) and tinted
   neon-yellow / aqua / purple-pink (TNB palette) (`ui.cpp:1496-1498`).
7. Separator. **`FIRE PREDICT`** `NumWidget` (`lbl_fire_predict`), 0…31 536 000 s,
   slider 1…5, default 86400 s — the post-burn ("fire"/perturbed) trail horizon
   (`ui.cpp:1502-1503`).
8. Separator. **Burn-plot frame selector**: full-width button labelled
   `BURN PLOT <frame> ▾` (`lbl_burn_plot`; `##burn_plot` suffix keeps the id stable),
   opens popup `burn_plot_frame` titled `Burn-plot frame (Δv axes)` (`lbl_plot_frame`)
   listing every xxCI frame name (HCI + each body's centred-inertial frame);
   selecting pushes `firing_frame_request` (`ui.cpp:1506-1536`). **There is no plot
   here** — it is a frame chooser that decides in which frame the T/N/B Δv is
   expressed (`main.c:2579-2592`, `4880-4887`).
9. **Frame-mismatch warning** (orange 255,184,64):
   `⚠ Burn directions are in %s, but the view is in %s.` (`fire_frame_warn`),
   comparing burn-plot frame name with the active view frame name
   (`ui.cpp:1540-1551`).
10. Separator. **Optimiser block** (`ui.cpp:1555-1656`):
    - `OPTIMIZE (%s)` label (`lbl_opt_target`) where `%s` = target body name or
      `auto (parent)` (`opt_body_auto`);
    - combo button labelled `target body: %s` (`lbl_opt_target_body`) listing
      `auto (parent)` + all bodies; choice pushed immediately to
      `UIState.opt_target_body`;
    - two mode pills: `Periapsis alt.` (`btn_opt_pe`) / `Inclination`
      (`btn_opt_inc`) (140×24, lit = mode, disabled while running);
    - current-coast readout: `Current Pe: %.0f km` (`st_opt_pe_now`) or
      `Current inclination: %.1f deg` (`st_opt_inc_now`), or `no analysis`
      (`st_opt_na`);
    - target NumWidget: `Target periapsis altitude` (`lbl_opt_alt`, unit `m`,
      0…1e9) or `Target inclination` (`lbl_opt_inc_deg`, unit `°`, 0…180);
    - `OPTIMIZE` (`btn_opt_go`, 140×26, enabled when plan non-empty + focus node) or
      `CANCEL` (`btn_opt_cancel`, while running) + progress bar
      (full width ×14) fed by `opt_progress`.
11. Separator. **Feedback area** (`ui.cpp:1660-1672`): last game action string
    (`UIState.last_action`, e.g. "Node inserted at T+…"), single-line trimmed to
    the panel edge with `…` (`fit_to_width`, `ui.cpp:909-944`), plus
    `burns executed: %d` (`msg_burns_count`).

Editor semantics that matter for a redesign:
- The panel's `burn_offset`/`dv[]` always target the focused node; values are
  re-anchored from the game whenever the game-pushed focus values change by >1 m/s
  or >30 s and no field is active, to avoid fighting a live edit (`ui.cpp:1391-1411`).
- `INSERT NODE` is a one-shot; the game inserts at `focus+1` with `T+3600 s` and
  zero Δv (`main.c:4758-4769`).
- Users can also *type* into the T/N/B fields with no node present: the game then
  creates a node from the typed values (`main.c:4849-4871`).
- Read-outs use `st->sim_time` outside the mutex at `ui.cpp:1449` (flagged as a
  race in `docs/06-main-render-ui.md:334`).

### 2.3 FRAME — `ui_frame_panel` (`ui.cpp:1917-1995`)

Header `Frame` → separator → label `Reference frame` (`lbl_reference_frame`) →
separator → scrollable child `##frame_list` filling the panel.

Rows come from `UIState.frame_rows[320]` (flattened reference-frame tree built by
`emit_body_rows`, `main.c:238-270`; root HCI row then each body as a foldable
subtree: its xCI, xCO, xCxF and L1…L5 rows, then moons — `main.c:2559-2577`).
- Fold header row: `SmallButton("+"/"-")` at indent `8 + 14·depth`, label = body
  name in info grey; expanded state in `g_frame_expanded[64]`; the **current
  frame's ancestors are force-expanded** (`frame_row_contains`,
  `ui.cpp:1945-1966`, `882-894`).
- Selectable frame row: indented label; clicking pushes `frame_request`; current
  frame drawn selected and scrolled to on appear (`ui.cpp:1967-1978`).
- Frame labels are localized by `frame_name()`:
  `HCI - Sun-centred inertial`, `ECI - Earth-Centred Inertial`,
  `EEO - Earth–Sun–Orbit`, `ECEF - Earth-Centred Earth-Fixed`,
  `EML1 - Earth–Moon Lagrange 1` (`fmt_frame_*`, `lang/en_us.lang:202-208`;
  `docs/05-core-services.md:201-227`).

### 2.4 ORBIT — `ui_orbit_panel` (`ui.cpp:1140-1331`)

Header `Orbit analysis` → separator. **Both selectors are unlabelled combos**
(the keys `lbl_orbit_body` / `lbl_orbit_center` exist but are unused):
1. body combo `##orbit_body` (default = ship index), list = all body names
   (`ui.cpp:1174-1180`);
2. centre combo `##orbit_center` (default `Current frame centre`
   (`opt_frame_center`), or any body) (`ui.cpp:1181-1191`).
3. `REFRESH` (`btn_refresh`, 120×28) and `AUTO` (`btn_auto`, 64×28, lit when on)
   on one row (`ui.cpp:1193-1204`). AUTO pushes a refresh every 2 s and draws a
   6-px grey cycle bar across the panel, resetting each tick; AUTO pauses while the
   panel is hidden (`ui.cpp:1205-1220`, `1122-1138`).
4. Snapshot header line: `<body> / <centre>  T+dd hh mm ss` from the frozen
   snapshot time; or `Choose a body and press REFRESH` (`st_orbit_pending`)
   when no snapshot yet (`ui.cpp:1221-1228`).
5. Separator → classification line: `Elliptical orbit` (`st_orbit_elliptic`),
   `Circular orbit` (`st_orbit_circular`, e < 1e-4), `Hyperbolic (unbound)`
   (`st_orbit_hyperbolic`); or `No orbit at this state` (`st_orbit_none`)
   (`ui.cpp:1233-1243`).
6. Readout rows via `orbit_readout(label, value)` (label left, value at fixed
   x=140; label grey, value near-white — `ui.cpp:1116-1120`):
   `Semi-major axis` (km, or AU when ≥1e9 m), `Eccentricity` (%.6f),
   `Inclination`, `RAAN`, then **circular ⇒ `Arg. of latitude`**; else
   `Arg. of periapsis`, `Long. of periapsis`, `True anomaly`;
   `Periapsis`, `Apoapsis` (radius, with `(alt …)` suffix when the centre radius is
   known), `Period` (`d hh:mm:ss`), `Eccentric anomaly`, `Mean anomaly`,
   `Time to periapsis`, `Time to apoapsis`; then `Ang. momentum` (m²/s),
   `Specific energy` (J/kg), `Speed`, `Radial speed`, `Tangential speed`,
   `Flight-path angle`, `Relative position` `(x, y, z) m`, `Relative velocity`
   `(x, y, z) m/s`, `Gravitational parameter` (m³/s²)
   (`ui.cpp:1245-1315`; key/string pairs `lang/en_us.lang:118-145`).
7. Values are computed on the game thread only when `orbit_refresh` is seen, from
   the **live** state at that moment, and then frozen (`main.c:5023-5066`).

Formatting helpers: distances ≤1e9 m in km, larger in AU; speed ≥1 km/s in km/s;
angles in degrees; durations as `d hh:mm:ss`/`hh:mm:ss`/`mm:ss` (`ui.cpp:1085-1113`).

### 2.5 A.S.S. — `ui_ass_panel` (`ui.cpp:1749-1818`)

Header `A.S.S.` → separator → hint `SAS targets - the reaction wheel steers the
nose` (`lbl_ass_hint`) → 7 direction buttons (100×40, 3 per row, lit = active)
(`ui.cpp:1775-1793`):
`Maneuver node` (`lbl_dir_node`, `BURN_DIR_NODE`), `Prograde`, `Retrograde`,
`Radial in`, `Radial out`, `Normal`, `Anti-normal` (`lbl_dir_prograde` …
`lbl_dir_antinormal`, `lang/en_us.lang:149-155`).
Then separator, status `Steering: %s` (`st_ass_steer`, spearmint) and hint
`The reaction wheel steers the nose; thrust follows it` (`lbl_sas_hint`)
(`ui.cpp:1795-1806`).

Behaviour: clicking a button sets `UIState.burn_direction`; the game's reaction
wheel rotates `att_fwd` toward that target at a finite rate every frame (also while
the sim is frozen) and manual-burn thrust follows the nose. Directions are resolved
in the ship's **local orbital frame** of the body it orbits (prograde = velocity
tangent), NOT the burn-plot frame, despite the header comment (`ui.cpp:1741-1748`).
The comment says "clicking it again flips to the opposite pair"; the code just
re-selects the same direction (`ui.cpp:1785-1793`) — stale comment / possible
regression (`docs/06-main-render-ui.md` does not flag it; verified by reading).

### 2.6 WARP — `ui_warp_panel` (`ui.cpp:1823-1912`)

Header `Warp` → separator. (No "WARP %s" HUD label; `lbl_warp` is dead.)
1. Label `Warp to` (`lbl_warp_target`); full-width combo button showing the target
   name: `Periapsis (PE)`, `Apoapsis (AP)`, `Ascending node (AN)`,
   `Descending node (DN)`, `Maneuver node` (`lbl_warp_pe/ap/an/dn/node`); the node
   entry is disabled unless a manoeuvre is armed (`node_armed`) (`ui.cpp:1858-1874`).
2. `Warp To` (`btn_warp_go`, 140×28, lit while a warp-to is active) and
   `Cancel` (`btn_warp_cancel`, 140×28, enabled only while active) — push
   `warp_to_request` (`ui.cpp:1877-1884`).
3. Status: while active `Warping to %s` (`st_warp_to`), `ETA %s`
   (`st_warp_eta`, formatted by `format_warp_step`), `rate x%.0f` (`st_warp_rate`),
   all spearmint; idle `Standby` (`st_warp_idle`) (`ui.cpp:1888-1897`).

The warp-to target time is computed by the game from the live two-body orbit
(`warp_to_engage_time`, `main.c:149-213`; node ⇒ first unexecuted burn time;
PE/AP ⇒ time to anomaly 0/π; AN/DN ⇒ equatorial-plane crossing of the parent,
Sun⇒ecliptic). The smart rate is a **pure 10^n ladder** chosen so the remaining
time is covered in ~1.5 real seconds, stepped down to avoid overshoot and finally
clamped to land exactly on target (cap ×1e6) (`main.c:5886-5901`,
`docs/06-main-render-ui.md:184`).

---

## 3. HUD / canvas overlays (`render.c`; all in screen space over the 3-D view)

### 3.1 Trajectory rendering styles (`render.c:19-24`, `154-287`, `1207-1255`)

| Line | Colour | Alpha | Notes |
|---|---|---|---|
| Ship history (live past) | green (0.35, 0.90, 0.35) | 190 | only the last `history_window` seconds are projected (`sys.sim_time − window …`); body history not drawn |
| Ship unperturbed prediction | pink (0.95, 0.45, 0.75) | 200 | clipped to the display window `[pred->win_start, pred->win_end]` |
| Ship "fire"/perturbed prediction | white (0.95, 0.95, 0.95) | 240 | **not** clipped to the display window (shows the whole plan to the fire horizon); starts at `win_start` |
| Other bodies (predicted) | per-body `def.color` | 70 (unperturbed) / 160 (perturbed) | faint context lines |

Geometry: trails are decimated to ~1 px screen spacing (skip if both |Δx|,|Δy| < 1),
stride doubled while `count/stride > 60000`; behind-camera samples break the strip;
segments longer than 8 px are subdivided with Catmull-Rom (max 24 sub-segments) so
zoomed-in orbits are smooth arcs; the strip starts at an interpolated point at
`t_min` so it meets the ship (`render.c:144-287`). No per-line width is passed to
the GL layer (widths are whatever `gl.c` sets globally; `MAX_PROJ` is a dead
constant, `docs/06-main-render-ui.md:294`). Frame transforms come from `FrameData`
per trail array, so HCI/xCI/xCO/xCxF/L1-5 all work with the same code
(`render.c:1196-1255`, `frame.h:104-167`).

### 3.2 Body name labels (`render.c:1366-1390`)

Text at `(s.x+6, s.y−6)`, colour (190,200,210,α220). Culled when: behind camera;
outside window ±50 px; occluded by a planet disk; or closer than
`LABEL_MIN_SEP_PX = 48` px to its parent's projected position (this yields the zoom
bands: system view ⇒ Sun only, mid ⇒ Sun+planets, close-up ⇒ everything).
The root body has no parent and is always shown.

### 3.3 Ap/Pe/AN/DN markers + tooltips (`render.c:707-1115`)

Marker data: `Apsides` / `OrbitNodes` singletons scanned from the ship's predicted
trail relative to the current frame's **centre body** (Ap/Pe = local extrema of
centre distance, parabolic refinement; AN/DN = crossings of that body's equatorial
plane — ecliptic for the Sun) and cached per `(centre, trail array, pred id,
win_start)`; max 64 of each kind, `src` 0 = current orbit, 1 = plan path
(`apsides.h:25-111`; `docs/05-core-services.md:229-250`).

Drawing (only when `show_orbit_labels`, `render.c:1391-1393`):
- Ap/Pe: 4×5 px diamond outline, colour (205,215,225) grey; hover ⇒ white + white
  hover ring r=9 α90 (`render.c:789-807`).
- AN: upward triangle, green #9FF07F; DN: downward triangle, red-orange #F08A6A
  (`render.c:779-805`).
- Label text `Ap` / `Pe` / `AN` / `DN` (`lbl_ap/pe/an/dn`) at `(x+12, y−9)` on a
  dark backing box (`draw_label`, `render.c:713-726`).
- Hover hitbox: rectangle (centre−18, centre−16, 70×32), i.e. includes the label;
  markers further than ±60 px off-screen are skipped; a same-kind current/plan
  duplicate (both within 12 px) is dropped; if only an Ap/Pe pair coincide
  (<14 px) they are pushed apart vertically by 14 px (`render.c:968-1065`,
  `1021-1037`).
- Tooltips on hover, placed at cursor +18/+14 and flipped/clamped to stay inside
  the window (dark box + hairline border; title white, body grey
  (`render.c:847-884`)):
  - Ap/Pe: title `Ap · <body>` then `alt  %s` (`lbl_alt`), `t    %s`
    (`lbl_rel_time`, e.g. `+1d 02:13:04`), `|v|  %s` (`lbl_speed`)
    (`render.c:886-910`).
  - AN/DN: title `AN · <ref body>` then `inc  %s` (`lbl_node_angle`),
    `vN   %s` (`lbl_node_vn`), `t    %s` (`lbl_rel_time`), `at   %s`
    (`lbl_sim_clock`) (`render.c:912-937`).
- **Right-click pins** a marker's tooltip so it stays visible while the camera
  moves; right-clicking the same marker again unpins; the pinned tooltip is
  suppressed while the cursor hovers the same marker (no duplicate)
  (`render.c:760-773`, `1079-1097`; input `main.c:5605-5618`; hit areas handed to
  the game in `RenderOut.marker_rects/kinds/idxs`, `render.h:30-39`).
- `PRINCIPIA_DEBUG` dumps every marker (kind, r, t, v, screen) and hover state to
  stderr (`render.c:1099-1114`).

### 3.4 Manoeuvre / node markers (`render.c:344-408`)

For every unexecuted plan node (`pred->plan_n`), projected through the plan
trail's own frame data at `plan_t[m]`:
- next node: green ring r=8 (0.3,1.0,0.6); older nodes: blue-ish ring r=6
  (0.4,0.7,1.0); anomalous node: dim red ring r=8 (0.7,0.4,0.4)
  (`render.c:364-370`; `prediction.h:44-49`).
- node number `1..N` drawn at `(x−4, y−11)`, (240,240,240) α230
  (`render.c:371-376`).
- The **first node only** also gets its T/N/B Frenet trihedron as 16-px screen
  segments with small arrowheads, colours neon yellow / aqua / purple-pink
  ((0.81,1.0,0.02), (0.01,0.85,0.91), (0.88,0.25,0.85)); probe length in world
  space = `max(cam.dist·0.2, 1e6)`; axes occluded by planets are skipped
  (`render.c:377-407`).
- Occlusion: all overlay markers/labels are hidden when their projected point lies
  behind a planet disk (analytic sphere test, occluders = disks ≥3 px,
  `render.c:290-342`).

### 3.5 Predicted-impact marker (`render.c:814-843`)

Only in a body-fixed (xCxF) frame (the ground point is stationary there): red X
(5 px arms) at the first predicted surface-contact point of the ship's line, label
`IMPACT` (`lbl_impact`) at `(x+9, y−9)` in (255,90,90). Both the unperturbed and
the plan line get one (`render.c:1216-1237`, `prediction.h:10-17`, `54-55`).

### 3.6 HUD text blocks (`render.c:425-704`)

Top-left (`draw_clock`, `render.c:592-624`):
- `T+%02dd %02dh %02dm %02ds` (`fmt_clock`) at (12,12) (210,220,230);
- calendar date `yyyy-mm-dd hh:mm:ss` at (12,32) dim (150,160,170), from
  `epoch_jd + sim_time/86400` via `calendar_from_jd`;
- warp rate at (12,54): `×%.0f` gold (245,194,66) while time flows, `× 0` grey when
  frozen. This is the **only** time-warp display; there is no pause badge (pause is
  a full overlay).

Bottom-left orbit block (`draw_hud_orbit_block`, `render.c:544-586`), x=12,
y = winh−72−26−5·18 (above the RCS gizmo):
- `Ap %s` (hud_ap) neon yellow, `Pe %s` (hud_pe) aqua, `Inc %.1f°` (hud_inc)
  light purple; osculating elements of the ship vs its parent (via
  `frame_find_parent`), altitude above the parent's surface; Ap omitted if
  unbound;
- `%s-CI %s` (hud_vel_ci) light blue and `%s-CxF %s` (hud_vel_fix) light green:
  speeds relative to the frame centre body, inertial and rotating-surface
  (`frame_ship_speeds`); distances auto-scale m→km→Mm→Gm (`fmt_hud_dist`,
  `render.c:698-704`, `unit_hud_*`).

Bottom-right engine block (`draw_hud_engine_block`, `render.c:454-540`), only for a
ship with an engine; column at `x = winw−200`, `y = winh−130`:
- `Δv used %.1f m/s` (hud_dv_used) light blue at y−58 — the "fuel gauge" because
  propellant is unlimited;
- `%.1f kN` (hud_engine_kn) green at y−40;
- `TEMP %.0f K` (hud_temp) coloured by `skin_temp/max_skin_temp` (<0.5 blue,
  <0.8 yellow, else red) at y−22; at ≥80% a flashing `OVERHEAT!` (hud_overheat)
  at 250 ms cadence (y−6);
- vertical throttle column 14×84, orange fill (0.96,0.62,0.25) from the bottom,
  percentage text at the right;
- two mode pills under the column, 22 px high: `MODE FIRE` (hud_mode_fire) and
  `MODE RCS` (hud_mode_rcs); active mode highlighted (greenish / orange-ish) and
  brightens while thrust is actually applied (`sh->rcs_mode`, `sh->rcs_key[6]`).

Bottom-left RCS gizmo (`draw_rcs_gizmo`, `render.c:626-695`): centre (70, winh−72),
axis length L=26 px, orthographic projection of the ship's local orbital basis
(prograde/normal/radial) with six tips labelled `P`, `R`, `n`, `N`, `U`, `D`;
axis colours blue/red/green with dim negative ends; tip light: dim grey ring idle,
red square+ring flashing at 1 Hz while that RCS thruster fires
(`rcs_key[0..5]`; opposite keys cancel net thrust but both lights flash).

HUD anchoring is absolute pixel offsets — no scaling/DPI, no safe-area logic.
`HudState.selected`, `HudState.dv_increment` and `HudState.ui` are dead contract
fields (never read in `render.c`; `docs/06-main-render-ui.md:278,435`), and the HUD
never displays `UIState.last_action` (feedback only appears in the FIRING panel).

### 3.7 Declutter / placement rules (summary)

1. Body labels: parent-distance 48 px cull + occlusion + edge margin 50 px.
2. Markers: occlusion by planet disks; off-screen margin 60 px; plan-vs-current
   duplicate suppression at 12 px; Ap/Pe coincidence nudge 14 px; hover rectangle
   covers icon+label.
3. Tooltips: placed next to the cursor, flipped at the right/bottom edges,
   clamped ≥4 px; pinned tooltip follows its marker.
4. Text lines in panels are UTF-8-trimmed with `…` (`fit_to_width`,
   `ui.cpp:909-944`); long menu/overlay labels are ellipsized by `fit_label`
   (`main.c:478-518`) and switch to a 12 px font when needed (`main.c:568-587`).
5. Node list is a scrollable child inside a fixed panel; orbit readouts are the only
   vertically scrolling panel (`docs/06-main-render-ui.md:306-311`).

---

## 4. Input, hotkeys, camera

### 4.1 Rebindable hotkeys (`hotkey.h:13-33`, `hotkey.c:7-26`; defaults)

| Action | Default | Secondary (only while unmodified) | Behaviour |
|---|---|---|---|
| `HK_RCS_FWD/BACK/LEFT/RIGHT` | W/S/A/D | — | RCS translation axes in RCS mode (hold) |
| `HK_RCS_UP/DOWN` | LShift (RShift) / LCtrl (RCtrl) | RShift/RCtrl | RCS up/down in RCS mode; throttle +5%/−5% in FIRE mode (hold repeats every 80 ms) |
| `HK_MODE_TOGGLE` | R | — | toggle FIRE ⇄ RCS (edge-detected in frame body, `main.c:5713-5724`) |
| `HK_WARP_UP/DOWN` | `>` / `<` | Right/Left arrows | animate warp rate one notch up/down; forwarded from panel focus via `warp_rate_delta` |
| `HK_PANEL_MAIN` | M | — | toggle MAIN panel (`main.c:5242-5244`) |
| `HK_PAUSE` | Esc | — | pause menu overlay |
| `HK_THROTTLE_MAX/CUT` | Z / X | — | throttle 100% / 0% (disabled in RCS mode) |
| `HK_QUICK_SAVE/LOAD` | F5 / F9 | — | save to world "latest" savepoint / save+restart |
| `HK_MENU_BACK` | Esc | — | menu/death/challenge back |
| `HK_CHAL_PREV/NEXT` | Left/Right | `<`/`>` | challenge modal paging |

Hotkeys are data-driven (`settings.keys[]`, persisted in `settings.json`;
`main.c:303-322`, `3045-3047`). The Settings screen lists them via
`T(hk_lang_name(a))` (`main.c:3976`), so those `hk_*` lang keys are used
indirectly.

### 4.2 Focus / keyboard routing

- Game window owns the keyboard; keys pressed while a panel window has focus are
  forwarded to ImGui (`main.c:5094-5105`), except the warp-rate keys, which the UI
  thread converts to `warp_rate_delta` unless ImGui wants the keyboard for a text
  field (`ui.cpp:2049-2068`).
- `FOCUS_LOST` clears all held RCS keys so a lost key-up cannot leave a thruster
  stuck on (`main.c:5114-5119`).
- NumWidget keyboard: wheel adjusts the digit under the cursor (claimed via
  `SetItemKeyOwner(MouseWheelY)` so the panel does not scroll), arrows adjust the
  selected digit, Enter opens the text overlay, Esc/OK/Cancel close it
  (`ui.cpp:522-538`, `620-636`).
- Overlay keys: savepoint-name dialog owns Backspace/Enter/Esc
  (`main.c:5127-5161`); picker Esc goes back to the pause menu (`5162-5169`);
  death: Esc = load previous save (campaign: Retry) (`5180-5203`);
  challenge modal: Esc close, arrows page (`5204-5212`).

### 4.3 Mouse / camera (`camera.h:6-41`, `camera.c`)

- Right-drag empty space = orbit (yaw/pitch) with `orbit_sensitivity`
  (default 0.006 rad/px) and `orbit_invert_x/y` (default "grab the world");
  full 360° pitch wrapping; no pitch clamp (`main.c:5637-5642`,
  `camera.c:76-83`).
- Right-click on an Ap/Pe/AN/DN marker = pin/unpin its tooltip instead
  (`main.c:5605-5618`).
- Wheel = dolly `cam_dolly` by `wheel_zoom_factor` (default 1.25) clamped by
  `dist_min/dist_max` (500 m … 1e16 m defaults) (`main.c:5323-5327`,
  `camera.c:85-89`, `97-119`).
- Left-click = select/follow body (projected screen distance; effective radius
  ≥14 px; click the same body again to release; sets `cam.track_body`, camera
  focus follows each frame) (`main.c:5602-5604`, `1886-1916`, `6184-6189`).
- Camera pose (yaw/pitch/dist/focus/track) is saved in the savepoint
  (`save.h:38-40`; `main.c:2153-2157`).
- On first launch the camera snaps to the ship at 5e7 m distance
  (`main.c:4161-4172`).

### 4.4 Node creation / editing / execution

- No arm/fire toggle; the plan is an itinerary and nodes execute automatically as
  warp crosses them (`main.c:4779-4781` comment).
- Insert: at `focus+1`, time = focus time + 3600 s (or now+3600 s), zero Δv
  (`main.c:4758-4769`); feedback `Node inserted at T+%.0fs` (`msg_node_inserted`).
- Delete: removes focus; feedback `Node deleted` (`msg_node_deleted`)
  (`main.c:4771-4777`).
- Editing while focus exists: T/N/B + burn time are applied only when the user
  changed them; a warp-rate-aware tolerance `off_tol = 0.05 + warp_rate·0.3`
  suppresses "phantom" re-anchor pushes and absolute-time drift
  (`main.c:4792-4877`; `docs/06-main-render-ui.md:175,209`).
- Editing with no editable node ⇒ creates the next node from the entered values
  (`main.c:4857-4871`).
- Burn-plot frame choice also locks the manual-burn steering centre
  (`firing_center_locked`) (`main.c:4878-4887`, `2594-2603`); otherwise the centre
  follows the ship's parent each frame (`main.c:5848-5858`).
- AUTO BURN arms the first unexecuted node: warp to burn start (centred burn),
  SAS→node, FIRE mode, clear stale `burn_result`, 0 throttle, warp ×10 if burn ≥15 s
  else ×1, then shut down at completion (`main.c:4958-5004`, `5902-5949`;
  `docs/06-main-render-ui.md:189-193`). Note the comment says phase 2 = finished
  but code uses only −1/0/1 (`main.c:2798` vs `5906-5948`).
- Optimiser: runs on a dedicated thread against a deep copy of the System; on
  success adopts `dv_tnb`/`burn_time` back into the live focus node
  (`main.c:1920-2021`, `6301-6322`); feedback `Optimizing node...` /
  `Optimization done` / `Optimization found no improvement` (`msg_opt_*`).

### 4.5 SAS / attitude / RCS / throttle

- FIRE mode: throttle > 0 starts a manual burn (`system_start_manual_burn`), 0
  stops it; the burn direction is re-pointed from the live Frenet trihedron every
  step (BURN_DIR_*), and while burning the prediction is rebased every frame
  (`main.c:5794-5809`).
- RCS mode: six axes in the local orbital frame; active thrusters force the warp
  floor to 1× even at warp 0 so the burn has an effect; disabled at warp > 1
  (`main.c:5684-5745`, `5725`, `5950-5966`).
- Attitude: reaction wheel integrates toward `burn_direction` every frame on a
  real-time clock (works on the frozen pad) (`main.c:5811-5846`;
  `physics.h:43-57`, `300-323`).
- Throttle sync: game writes both `ShipState.throttle` and `UIState.throttle`
  under lock (`set_throttle`, `main.c:69-87`); the firing panel has **no throttle
  slider** (contrary to README; `docs/08-code-health.md:103`) — throttle only on
  the HUD column and keys.

### 4.6 Warp controls / semantics

- `warp_idx` indexes `view.warp_rates[]` (0 = frozen, then 1×, 10× … 1e7; 9 notches
  by default) (`main.c:2791`, `5874`; `config.h:59-62`).
- Warp-to: smart 10^n ladder (see §2.6), lands exactly, feedback
  `Warp target reached` / `Warp cancelled` / `No reachable warp target (open orbit
  / no maneuver)` (`msg_warp_*`, `main.c:5886-5901`, `4913-4937`).
- Burn/RCS clamp: rate ∈ [1, `burn_warp_max`=10] and `warp_idx` itself is clamped
  so the rate does not jump after the burn; scheduled-burn start is intercepted if
  a frame would cross it (`main.c:5950-5995`).
- Any overlay (pause, save dialogs, death, challenge) forces warp 0
  (`main.c:5875-5877`, `5950-5953`).
- Burn completion / crash / overheat feedback messages:
  `BURN complete: Δv delivered`, `Vessel destroyed: impact`, `Vessel destroyed:
  overheated` (`msg_burn_complete`, `msg_crashed`, `msg_overheated`;
  `main.c:6001-6031`, `6065-6076`). These only land in the FIRING panel's
  `last_action` line, not on the HUD.

---

## 5. Data flow / contracts

### 5.1 `UIState` — bidirectional shared struct (`ui.h:80-212`)

A single mutex-guarded struct + `version` counter is the whole protocol:
- UI → game commands: `burn_offset`, `dv[3]`, `frame_request`,
  `firing_frame_request`, `history_seconds`, `fire_predict_seconds`,
  `show_orbit_labels`, `pred_exp_delta`, `body_pred_exp_delta`,
  `warp_rate_delta`, `warp_to_request`, `auto_burn_request`, `throttle`,
  `burn_direction`, `focus_node_request`, `node_insert`, `node_delete`, `opt_*`,
  `orbit_refresh` (`ui.h:84-150`, `200-208`).
- game → UI telemetry: `sim_time`, `ship_vel_mag`, `current_frame`,
  `frame_rows[320]`, `current_firing_frame`, `firing_names[64][40]`,
  `current_frame_name`, `pred_exp`, `body_pred_exp`, `warp_rate`,
  `warp_to_active/remaining`, `node_armed`, engine read-outs (`fuel_kg`,
  `dry_mass`, `thrust`, `isp`, `burn_duration`, `dv_used`, `twr`, `burn_state`,
  `engine_solid`), `skin_temp(_max)`, `last_action`, `fires`, `plan_len` +
  dynamic node arrays, `focus_*`, `opt_running/progress`, `orbit` snapshot,
  `body_names[64][40]`, `ship_index` (`ui.h:120-208`).
- Panel visibility: `panel_want[6]`, `toggle_panel` (`ui.h:192-198`).
- Poll: `ui_poll` copies the **whole struct** (~30 KB incl. frame_rows /
  firing_names / body_names) when `version` changed (`ui.cpp:2367-2377`);
  this also copies the dynamic-array pointers, which `ui_update_plan` may
  `realloc` later — a latent dangling-pointer hazard (`docs/06-main-render-ui.md:335`).
- One-shots are cleared by `ui_clear_commands` after the game applied them
  (`ui.cpp:2516-2543`) — forgetting this re-executes commands
  (`docs/07-coupling-and-dataflow.md:234`).
- Static lists are pushed once per session: frames `ui_set_frames`
  (`main.c:4128`), burn-plot frame names `ui_set_firing_frames` (`4129`), bodies
  `ui_set_bodies` (`4130-4140`), warp keys `ui_set_warp_keys` (`ui.cpp:2491-2499`,
  set in `main.c:4117-4125`).
- Per-frame pushes happen only on render frames (`frame_changed`), inside
  `main.c:6183-6328`: `ui_update_telemetry` (`6209-6216`),
  `ui_update_plan` (`6295-6296`, with per-frame mallocs `6231-6233`),
  optimiser progress, `ui_update_warp_state` (`6323-6328`).
- Feedback: `ui_feedback(fmt,…)` writes `last_action` under lock and wakes the UI
  (`ui.cpp:2379-2388`); second `ui_poll` after clearing gives same-frame HUD
  visibility (`main.c:5067-5069`).

### 5.2 Prediction / apsides / frames refresh

- `Prediction` (`prediction.h:24-62`): `unperturbed` (one trail per body, what
  happens now) and `perturbed` (the selected plan's coast + every finite burn),
  index-aligned time grids; `t_start/t_end`, `body_t_end`, first-node
  `burn_time/dv/dv_axes/burn_pos`, full plan arrays (`plan_t/pos/dv/anomalous`),
  `impact`/`plan_impact`, generation `id`, and the sliding display window
  `win_start/win_end`.
- Background worker `PredWorker` triple-buffers predictions and resolves the node
  T/N/B into the HCI impulse (`predworker.h:28-87`); game requests on
  `pred_dirty`, adopts non-blocking; cache horizon = display horizon ×
  `prediction_cache_mult` (default 4) (`main.c:1874-1882`, `6117-6176`).
- Triggers: node/Δv/time/fire-horizon/burn-plot-frame edits ⇒
  `pred_fire_dirty` ⇒ instant `prediction_recompute_fire` on the game buffer
  (cheap, post-burn only) + a worker refresh (`main.c:6131-6176`); manual burn
  every frame ⇒ full rebase; cache-exhaustion prefetch driven by measured
  compute time (`main.c:6088-6108`); prediction window slides every render frame
  (`main.c:6347-6350`).
- Apsides/nodes are recomputed lazily inside `render_frame` (once per frame per
  key) from the predicted trail, not per hover (`render.c:940-1115`;
  `apsides.h:14-23`).
- Frames: 5 kinds (`frame.h:19-34`): HCI, BCI (xCI), body-fixed (xCxF), orbital
  (xCO), Lagrange L1–L5. Slots are built at startup for every body: HCI root,
  then per body xCI, xCO (if parent), xCxF, and L1–L5 (except root/ship), capped at
  320 (`main.c:2520-2557`); the same slots feed the FRAME tree, the burn-plot
  frame list (HCI + xxCI only) and save/restore of the view frame
  (`main.c:2579-2628`, `save.h:41-43`). `FrameData` is rebuilt per trail array per
  render frame (`frame_data_init`, `frame.h:91-97`), and L-point caches are keyed
  by trail pointer + count (`docs/05-core-services.md:227`).
- Camera data: `Camera` (`camera.h:10-18`) — pose saved, not simulated; HUD uses
  `cam_project`, `cam_project_radius`, `cam_basis`.

### 5.3 Save/restore of UI state

`SaveContext` stores `cam_yaw/pitch/dist/focus/track`, `frame_slot`,
`firing_frame_slot`, `pred_exp`, `body_pred_exp`, `history_seconds`,
`fire_predict_seconds` (`save.h:38-47`; written `main.c:2153-2169`; restored
`main.c:2708-2725`, `2623-2628`, `2668-2677`). The ship's complete unbounded
history trail is delta-coded into the save (`main.c:4069-4084`, `2181-2188`;
`docs/05-core-services.md:179-199`). Panel widget values themselves are not saved;
they are re-seeded from settings/UI defaults each session (`main.c:4107-4126`).

### 5.4 Known coupling / technical debt (documented, cross-checked)

- `UIState` is a 300-line bidirectional shared-memory protocol with hand-written
  locks; a command-queue + one-way snapshot is the recommended replacement
  (`docs/07-coupling-and-dataflow.md:197,203,274-280`;
  `docs/08-code-health.md:198`).
- `main()` is a single ~4.3 k-line function; `ui.cpp` is 2559 lines with zero tests
  (`docs/08-code-health.md:34,45,127`; `docs/07-coupling-and-dataflow.md:329`).
- Node-editing ownership is split (game pushes focus values, UI keeps temp edits),
  patched by the edit tracker + `off_tol` + phantom-node suppression
  (`docs/06-main-render-ui.md:330`; `main.c:4792-4877`).
- Threading hazards: UI reads `st->sim_time` without the lock (`ui.cpp:1449`);
  whole-struct `ui_poll` copy aliases dynamic arrays (`docs/06-main-render-ui.md:334-335`);
  event ring drops silently when full (`ui.cpp:2352-2355`); X11 non-thread-safety
  forced all window ops onto the game thread and a 2.5 s bounded join for
  `ui_stop` (`ui.cpp:2296-2337`).
- Dead/duplicated UI structures: `HudState.selected/dv_increment/ui` unused; the
  HUD cannot show UI feedback (`docs/06-main-render-ui.md:278,435`); `MAX_PROJ`
  unused (`docs/06-main-render-ui.md:294`); `g_pin_*` pinned-marker state is not
  reset across worlds (`docs/06-main-render-ui.md:443`).
- README drift (important for "1:1 against the real mod" reasoning): README claims
  a THROTTLE slider + thrust/Isp/Δv/TWR/burn-time read-outs in the FIRING panel
  (they exist only on the HUD), claims only 3 panels (6 actually), and claims the
  threaded panels are compiled out on Windows (they are not)
  (`docs/08-code-health.md:98-104`; `docs/06-main-render-ui.md:321-326`).

---

## 6. First-pass list: hard / inappropriate to port

### 6.1 Shell/windowing (do not port; replace with in-mod ImGui)

1. Six separate borderless, always-on-top OS windows with their own SDL renderers
   and ImGui contexts, custom OS-level drag, `SKIP_TASKBAR`, `IniFilename=NULL`
   (`ui.cpp:2251-2280`, `756-801`). In-mod this must become ImGui windows inside
   KSP's UI canvas.
2. X11-specific transparency (`ARGB` visual hint), `_NET_WM_STATE_ABOVE`
   re-assert, `XInitThreads`, and the "game thread must own SDL window ops" wart
   (`ui.cpp:137-169`, `809-848`; `main.c:2199-2201`).
3. The whole two-thread split + 128-slot event ring + 8 ms/500 ms cadence + warm-up
   frames + `g_ui_hung` leak fallback (`ui.cpp:2152-2337`). KSP plugins run on the
   Unity main thread; this machinery adds nothing and is the main failure surface.
4. Fixed pixel sizes/offsets and a single 15 px font with no DPI/scale handling
   (`ui.cpp:102-121`, `230-262`; HUD absolute offsets in `render.c:454-704`).
5. Panel value ownership split + warp-rate-tolerance phantom-node hacks — redesign
   as explicit "editing command" model instead of diffing mirrored values.
6. Backend-specific quirks: `SDL_SetWindowInputFocus` on session entry, focus-lost
   clearing of held RCS keys, `ImGui::SetItemKeyOwner(MouseWheelY)`.

### 6.2 KSP/mod-specific or old-design artifacts

7. **Manual-burn A.S.S.** direction buttons (7 flip pills) imitating SAS with a
   reaction-wheel model (`ui.cpp:1749-1818`, `physics.h:43-57`) — KSP has real SAS,
   RCS and engines; the mod should drive KSP attitude/engine controls.
8. **Manual throttle + AUTO BURN + unlimited propellant** and the "Δv used"
   pseudo-fuel gauge (`main.c:4958-5004`, `5794-5809`; `render.c:460-478`)
   — KSP knows fuel/throttle; replace with real Principia manoeuvre execution.
9. **Warp-to (PE/AP/AN/DN/node) smart rate ladder**, per-panel warp keys and warp
   under burns (`main.c:149-213`, `5886-5901`, `5950-5995`) — KSP owns time warp;
   Principia only predicts.
10. **A.S.S. panel state machine** + `BURN_DIR_*` semantics, incl. BURN_DIR_NODE
    (`physics.h:43-57`) — no equivalent in the real mod.
11. **"Burn plot" that is actually an xxCI frame selector** (`ui.cpp:1506-1536`);
    the real Principia has an actual burn plot/graph. Renaming alone will mislead.
12. **Orbit-analysis panel with manual REFRESH/AUTO 2 s cadence and a PENDING
    state** (`ui.cpp:1140-1331`) — in the real mod orbital/apsidal data updates
    continuously; the frozen-snapshot semantics are an artifact of the old shell.
13. **Body/centre combos duplicating frame selection** and the unused
    `lbl_orbit_body/lbl_orbit_center` labels; in-mod the centre is the current
    reference frame.
14. **AN/DN relative to the parent's equator** (Earth-centred orbit ⇒ equatorial
    AN/DN even for heliocentric z) plus its "inc/vN" tooltip (`apsides.h:61-101`) —
    not KSP's AN/DN convention; must be mapped to the mod's node semantics.
15. **Numbered node pills 1..N showing only unexecuted nodes**, `INSERT/DELETE`
    buttons and "executed nodes stay in the plan as history" (`ui.cpp:1429-1468`,
    `physics.h:187-234`) — real Principia's flight plan UI lists all manoeuvres
    with time/Δv editing; re-map the workflow, not the widget.
16. **Reference-frame tree with +/− fold rows and forced-expanded ancestors**
    (`ui.cpp:1917-1995`) — the real mod's frame selector is a different
    interaction (list/target selector); reuse the *data* (frame names, hierarchy)
    but not the tree widget.
17. **HUD blocks**: calendar date from `epoch_jd` (irrelevant in KSP), ×warp rate
    text, RCS 3-axis gizmo with 1 Hz thruster lights, FIRE/RCS mode pills,
    skin-temperature/OVERHEAT, `IMPACT` X marker, `Ap/Pe/Inc` osculating block
    (`render.c:425-704`, `814-843`). Orbit-map overlays that DO map to Principia:
    Ap/Pe/AN/DN markers, node markers with TNB axes, predicted-impact marker,
    trail colours for history/prediction/fire, body labels, and right-click-pinned
    detail tooltips — keep those semantics/colours.
18. **Overlay screens** (pause/death/challenge/savepoint) are old-game UI; the
    in-mod equivalents belong to KSP's pause dialog / campaign system, not ported
    as-is.
19. **Localization via custom `.lang` key:message + `T()`** (`lang.c:402-410`) —
    in-mod should use KSP localization keys; also two English variants exist
    (built-in table vs `lang/en_us.lang`) and they drift (see 6.3), so extract
    strings from the `.lang` file, not from `lang.c`.
20. **Dev hooks leaking into UI behaviour**: `PRINCIPIA_DEBUG` marker dumps
    (`render.c:1099-1114`), `PRINCIPIA_BENCH`, screenshot mode, and the scripted
    test harnesses that poke `ui.dv[]/burn_offset` directly (`main.c:4177-4219`).

### 6.3 Dead keys / stale comments verified (useful to avoid porting ghosts)

- Lang keys never referenced by `T()` for in-game UI: `lbl_warp` ("WARP %s"),
  `hud_burning` ("BURN"), `hud_radar_alt` ("ALT %s"), `lbl_burn_dir`,
  `lbl_ecliptic` ("Ecliptic"), `lbl_orbit_body`, `lbl_orbit_center`,
  `btn_save`, `btn_load` (verified by scripted cross-reference of all
  `T("key")`/`T(expr)` uses; `hk_*`, `ch_lv*`, `gen_*`, `lbl_orbit_labels_on/off`,
  `fmt_save_line` are used indirectly and are false positives).
- Built-in `lang.c` vs `lang/en_us.lang` text drift (same 289 keys):
  `msg_saved` "Saved to saves/quick.json" vs "Saved";
  `lbl_opt_target_body` "target: %s" vs "target body: %s";
  `gen_date`, `load_subtitle`, `sp_name_hint` (ASCII "..." vs "…"),
  `dlg_del_title` (straight vs curly quotes), and several pure escaping diffs
  (Δ/²/³/° written as `\xCE\x94`/`\xC2\xB2`/… in `lang.c`).
- Stale comments: A.S.S. "clicking again flips to the opposite pair" — code does
  not flip (`ui.cpp:1741-1793`); AUTO BURN "phase 2 = finished" — code uses −1/0/1
  (`main.c:2798` vs `5906-5948`); `HudState.ui` documented as "HUD shows UI
  feedback" — never read (`render.h:22`, `docs/06-main-render-ui.md:435`);
  `MAX_PROJ` never used (`render.c:43`).
- `UIState` fields pushed but never displayed by panels: `fuel_kg`, `dry_mass`,
  `thrust`, `isp`, `burn_duration`, `dv_used`, `twr`, `burn_state`,
  `engine_solid`, `skin_temp`, `skin_temp_max`, `ship_vel_mag`, `frames`. They are
  written by `ui_update_telemetry` (`ui.cpp:2390-2420`) and only some are read by
  the HUD through the live `System`/`ShipState` instead (`docs/06-main-render-ui.md:326`).

---

## Appendix — quick reference tables

### A. Panel/OS window constants

| Constant | Value | Source |
|---|---|---|
| `PANEL_MAIN` / `_W` / `_H` | 496 × 258 | `ui.cpp:102-103` |
| `PANEL_FIRING` | 436 × 720 | `ui.cpp:104-105` |
| `PANEL_FRAME` | 368 × 516 | `ui.cpp:106-107` |
| `PANEL_ORBIT` | 380 × 600 | `ui.cpp:108-109` |
| `PANEL_ASS` | 392 × 300 | `ui.cpp:110-111` |
| `PANEL_WARP` | 360 × 212 | `ui.cpp:112-113` |
| screen positions | {40,40},{40,470},{480,40},{820,40},{40,320},{880,40} | `ui.cpp:2254-2255` |
| font size / style | 15 px; rounding 0; padding 6,4 | `ui.cpp:259`, `178-193` |
| UI defaults | history 86400 s, fire predict 86400 s, pred exp 0..31 | `ui.h:17-20` |

### B. HUD colour constants (`render.c:22-24`, `ui.cpp:47-62`)

| Element | RGB | α |
|---|---|---|
| history trail | 0.35, 0.90, 0.35 | 190 |
| prediction trail | 0.95, 0.45, 0.75 | 200 (ship) |
| fire/plan trail | 0.95, 0.95, 0.95 | 240 (ship), 160 (bodies) |
| other bodies' prediction | body colour | 70/160 |
| Ap/Pe marker | 205,215,225 | 255 |
| AN / DN marker | 159,240,127 / 240,138,106 | 255 |
| hover marker / ring | 255,255,255 / ring α90 | 255 |
| node focus / other / anomalous | 0.30,1.00,0.60 / 0.40,0.70,1.00 / 0.70,0.40,0.40 | 255 |
| node number | 240,240,240 | 230 |
| T / N / B axes | 0.81,1.00,0.02 / 0.01,0.85,0.91 / 0.88,0.25,0.85 | 255 |
| body label | 190,200,210 | 220 |
| T+ clock / date / warp | 210,220,230 / 150,160,170 / gold 245,194,66 (frozen: 150,160,170) | 255 |
| HUD Ap / Pe / Inc | 0xCF,0xFF,0x04 / 0x02,0xD8,0xE9 / 0xE0,0xB0,0xFF | 255 |
| HUD xCI / xCxF speed | 0x9A,0xD4,0xF2 / 0x8A,0xE6,0x9A | 255 |
| Δv used / thrust | 0x9A,0xD4,0xF2 / 170,210,170 | 255 |
| panel window / info grey / warn / lit | #363737 / #A3A3A3 / #F97306 / #9FFEB0 | 255 |
| TNB panel tint | #CFFF04 / #02D8E9 / #E03FD8 | 255 |

### C. Verification notes

- Every line reference above was read in the listed file with the `read` tool;
  ui.h 300 lines / ui.cpp 2558 / main.c 6452 / render.c 1402 match
  `docs/06-main-render-ui.md:3`.
- Cross-checked UI claims against `docs/06-main-render-ui.md` §1.6 (state machine),
  §2.2/§2.2.1 (frame order, UI command block), §2.4 (warp semantics), §2.5 (auto
  burn), §4.1 (HUD blocks), §4.4 (render contract/dead fields), §5.2-§5.5 (panels,
  API, responsiveness), §7.1 (function sizes), §8 (risks); against
  `docs/07-coupling-and-dataflow.md` §2.3/§4.4 (thread + UIState); and against
  `docs/08-code-health.md` §2.1 (largest files) and §5 (README drift). No
  contradictions found; three additional findings not in the docs are flagged
  above (A.S.S. flip comment, unused orbit combo labels, `msg_saved` lang drift).
