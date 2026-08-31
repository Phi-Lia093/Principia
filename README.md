# Principia

An n-body spaceflight game. C99 + SDL2 + **OpenGL 3.3** (the game viewport is
GPU-rendered: trails are line strips drawn against a real depth buffer, planets
are lit sphere impostors with a logarithmic-depth z-buffer, so occlusion needs
no painter's sort). The solar system is fully simulated with Newtonian gravity
(adaptive Dormand-Prince RK45), not patched conics.
The game is frozen at the current instant until you warp: `>` ramps the
animated time-warp rate up (×1, ×10, ×100, ...) and `<` ramps it back down to the
frozen ×0 state, and you can always see the predicted future.
Time only moves forward - there is no warp-back or jump to T+0.

## Build

    sudo apt install libsdl2-dev libsdl2-ttf-dev libgl-dev   # one-time
    make
    make test      # physics validation (orbit stability, energy, impulse burns)

The game needs a GL 3.3-capable display (Mesa, NVIDIA, AMD) - there is no
software/headless fallback.

Everything compiles under `build/` and nothing is written next to the sources:

    build/objs/      compiled objects (mirroring the src/ pack layout)
    build/d/         -MMD dependency files (headers trigger correct rebuilds)
    build/tests/     the headless test executables
    build/principia  the game binary itself
    build/mkpak      the resource-packer tool (built by `make pack`)

## Run

    make run                # or: ./build/principia
    make pack               # rebuild res00.dat from config/ + lang/
    make texpack            # rebuild res01.dat from the DDS textures (~/4096)
    make release            # shipped build: dev/test-only code compiled out
    ./build/principia --config config/solar_system.json
    ./build/principia --settings settings.json
    ./build/principia --track Earth --zoom 3000   # start zoomed in on Earth
    ./build/principia --screenshot out.bmp        # render one frame and save it

## Dev vs. release builds

The default build is the **dev** build: it keeps the `--test-*` headless
harnesses, the one-shot `--save` CLI, `--config` / `--settings` /
`--screenshot` / `--track` / `--zoom` / `--pitch` / `--yaw` / `--dist`, the
benchmark loop and the `PRINCIPIA_AUTOLAUNCH` / `PRINCIPIA_DEBUG_TEARDOWN` /
`PRINCIPIA_TEST_FULL_HORIZON` / `PRINCIPIA_BENCH` / `PRINCIPIA_WARP_RATE` /
`PRINCIPIA_DEBUG` / `PRINCIPIA_DATA` / `PRINCIPIA_TEX` / `PRINCIPIA_LANG` env
hooks so `make test` can drive the game deterministically.

**`make release`** rebuilds with `-DPRINCIPIA_RELEASE` (`src/core/build.h`): ALL of
that surface is compiled OUT of the binary - no user CLI switches are parsed,
no `PRINCIPIA_*` env hooks are read, and the harness code cannot run.  The only
switch left is `--load`, which the game's own savepoint picker / death-reload
uses to restart into a world (an internal handoff).  Everything static
(scenario, bodies, campaign, language tables, shaders) comes from the packed +
obfuscated `res00.dat`; the only external file is `settings.json` (cwd,
language + hotkey bindings).  Code inside the binary uses `#if PRINCIPIA_DEV` (0/1) to gate
dev-only sections.

## Windows (cross-compile)

`make -f Makefile.win` cross-compiles the game and the headless tests for
Windows x64 with MinGW-w64 (no Windows machine needed to build).  One-time
setup downloads the SDL2/SDL2_ttf mingw devel packages and cross-builds
liblzma into `third_party/win/` (details in the header of `Makefile.win`);
`third_party/fonts/DejaVuSans.ttf` is the bundled font.  `make -f Makefile.win
dist` assembles `dist/win/` - `principia.exe`, SDL2.dll / SDL2_ttf.dll,
`res00.dat` / `res01.dat` (built on Linux by `make pack` / `make texpack`),
the font and the docs.  Copy that folder to a Windows PC and run
`principia.exe` (it reads res00/res01 + writes `settings.json` next to the
exe).

Platform-specific code is confined to one place: `src/core/platform.h/.c`
(file maps via mmap/CreateFileMapping, `/dev/shm` / `%TEMP%` resource cache,
process restart via execl/_spawnl, saves-dir listing, exe-dir resolution).
On Windows the GL 1.2+/3.x entry points are loaded at runtime through
`src/render/gl_load.{h,c}` (`SDL_GL_GetProcAddress`; opengl32.dll only exports
GL 1.1), so the renderer code itself is `#ifdef`-free.  The X11-only bits
(threaded SDL panels, transparency, always-on-top) are guarded by
`SDL_VIDEO_DRIVER_X11 && __unix__` and compile out on Windows.

## Language

The UI text is translated from `lang/<code>.lang` files - one `key:message`
pair per line, `#` comments allowed (English is built in, so any missing key
falls back to English).  Bundled: `en_us`, `ru_ru`.  Pick the language with
the `"language"` key in the external `settings.json` (`"language": "ru_ru"`).
`settings.json` is generated in the working directory on first run with
`{"language": "", "keys": {<default bindings>}}` (English default) and is the
ONLY user-editable settings file — every other setting is static and packed
into `res00.dat`.  (Dev builds also honor the `PRINCIPIA_LANG` environment
variable, which wins.)

`lang/en_us.lang` is the canonical key list; every `T("key")` used in the
source must exist there *and* in the built-in English table in
`src/core/lang.c` (the fallback for untranslated languages), or the game would
show a raw key.  `python3 tools/check_lang.py` enforces this and runs as part
of `make test`.

**Adding a language** (e.g. French): copy `lang/en_us.lang` to
`lang/fr_fr.lang`, translate the messages, and add one
`{ "fr_fr", "Français" }` line to the `k_langs[]` table in `src/main.c` (the
Settings list, font probing and `check_lang.py` pick it up automatically).

## Main menu, worlds & launching

The game starts at a **main menu** (Sandbox / Campaign / Settings / Quit).

- **Sandbox** opens the **world menu**: *Create New World* (start a fresh
  world with no ships) or *Load World* (pick a saved world, then the
  savepoint inside it to resume).  Creating a new world takes you to the
  **launch screen**: give the world a **name**, pick the **centre body** and
  the six **orbital elements** for the one sandbox ship — semi-major axis a,
  eccentricity e, inclination, RAAN, argument of periapsis and true anomaly —
  then press **LAUNCH** and start flying.  The rocket itself is the scenario
  config's ship (one ship per world, one stage: a single engine with a fixed
  wet / dry mass).
- **Campaign** is the **challenge mode** (see below).
- **Settings** picks the UI language (English / Русский) **and remaps the
  game hotkeys**, persisted to the external `settings.json`.  The hotkey
  editor lists every key-driven action (RCS axes, warp up/down, throttle,
  pause, quick save/load, ...): click a row and press the new key
  (Esc cancels); a *Reset keys* button restores the defaults.  The bound
  keycodes are stored under the `"keys"` object in `settings.json`, so they
  are external and user-editable like the language.
- **Quit** exits.

### Campaign (challenge levels)

`config/campaign.json` defines any number of levels.  Each level starts the
ship on a **Keplerian orbit around a centre body** (six classical elements:
semi-major axis `a`, eccentricity `e`, inclination, RAAN, argument of
periapsis and true anomaly).  Elements marked `"editable"` are tuneable on
the level's setup screen (`[−] value [+]`); the rest are fixed by the config
so the puzzle stays interesting.  Levels also define:

- **Triggers** — code-side conditions that fire config actions:
  - `soi` — the ship's parent (SOI) body becomes `body`;
  - `orbit` — the ship's elements around `center` match `{"a": [value, tol],
    "e": […], "inc": […], …}` where `tol` is a *relative* tolerance
    (`0.05` = 5%, `0.10` = 10%; angles measured circularly);
  - `time` — `seconds` since the level started;
  - `dv` — cumulative Δv used since the level started;
  - `alt` — radar altitude drops to `meters` or below.
  Each trigger has `"once"` (default true) and an `"actions"` list.
- **Actions**:
  - `message` with `pages` — a paged overlay on top of the game
    (**`<` prev / `>` next / Close**, `Esc` closes); the sim and the other
    panels freeze while it is up.  Pages may be literal text or `key:<lang
    key>`.
  - `complete` / `fail` — finish the level (result overlay: stars, time, Δv).
  - `feedback` — a small non-blocking HUD toast.
- **Rating** — `"rating": {"stars": [{"time": …, "dv": …}, …]}` lists the
  best→worst budgets; the level earns the highest tier whose *both* time and
  Δv budgets are met.  Best stars are stored in `saves/progress.json` and
  shown in the campaign list (★★☆).  `"unlock_sequential": true` gates each
  level behind the previous one's completion.
- **Death**: with `"fail_on_death": true` (the default), crashing or
  overheating during a level shows **LEVEL FAILED** with *Retry* (back to the
  level's setup) / *Exit to main menu* instead of the plain sandbox death
  menu.

The result overlay offers **Next level** (when one exists), **Replay** and
**Main menu**.

**Worlds & saves.**  A *world* is everything the sim tracks: the ship (with
its flight plan, attitude and burn state), the bodies' positions and
velocities, the **full flight history** (the ship's complete past path, kept
in memory unbounded and packed into every save — delta-coded + LZMA, exact),
the master clock and the camera.  Each world lives in one **PRAAR archive**
(`saves/<world-id>.pwz`), holds a display **name** inside its state JSON
(never a raw filename), and contains one or more **savepoints** — named
snapshots.  A **`latest`** savepoint is auto-maintained: it is created when
the world is created and rewritten whenever you leave for the title screen,
so a world is always resumeable from where you left it.  Press **Esc** in
flight for the pause menu: **Resume**, **Save** (type a savepoint name),
**Load** (pick a savepoint of the current world), **Title Screen** (saves
`latest` and returns
to the main menu) and **Quit**.  The main menu's *Load World* lists every
world by its display name with its sim date, savepoint count and ship count;
click one to see its savepoints and pick the exact one to resume, and each
world can be **renamed** or **deleted** (with a confirmation) right from the
list.  **F5** quick-saves to the world's `latest` savepoint and **F9**
restarts from it.  Loading restores the whole flight history too (the green
line reappears in full), even though only the last *history window* is drawn
at any zoom.

`--screenshot`, `--save`, `--load`, `PRINCIPIA_BENCH` and the headless flow
tests skip the menu and run the sim directly (dev builds only; backward
compatible with the old single-ship flow).  The headless tests (run by
`make test` under `SDL_VIDEODRIVER=offscreen`; SDL events are injected
in-process, so they never touch the X display or the mouse) cover:

- `--test-flow`      menu → new world → launch → pause/save → title → load list
- `--test-fire-save` + `--load … --test-fire`   node edit updates the fire line
- `--load … --test-drag` / `--test-drag`        right-drag orbits the camera
- `--test-reentry`   Title Screen / pause-Load fully tear down the session;
                     re-entering starts a clean world and node edits still
                     move the predicted fire line
- `--test-plan`      node insert → first fire → edit again; also verifies a
                     planned burn re-resolves when the cached impulse is stale
                     (edits always fire with the current Δv magnitude)
- `--test-death`     launch → quicksave → deorbit → the ship crashes, the death
                     overlay appears, and Exit-to-main-menu returns to the title
- `--test-campaign`  menu → Campaign → level 0 → LAUNCH; the level's orbit
                     trigger completes on the first advanced frame (stars are
                     recorded in saves/progress.json)
- `--test-rcs` / `--test-autoburn`   RCS thrust at warp 0 / the AUTO BURN chain

## Controls

    > / <          increase / decrease the animated warp rate
    Right / Left   same (work on any keyboard layout, even when a panel has focus)
                   (0 = frozen, then x1, x10, x100, ... x10000000)
    M              toggle the main control panel
    R              toggle FIRE mode / RCS mode
    Z              full throttle (FIRE mode)
    X              cut throttle (FIRE mode)
    Shift / Ctrl   throttle +5% / -5% (FIRE mode); HOLD to keep trimming
                   (~5% every 80 ms while held)
    W / S          RCS thrusters: prograde / retrograde (RCS mode)
    A / D          RCS thrusters: anti-normal / normal (RCS mode)
    Shift / Ctrl   RCS thrusters: radial out / in (RCS mode)
    Esc            pause menu: resume / save savepoint / load savepoint / title
    F5             quick save to the world's latest savepoint
    F9             quick save to latest + restart from it (load)
    mouse wheel    zoom (at cursor)
    right-drag     pan
    right-click    pin / unpin an Ap-Pe-AN-DN marker's detail tooltip
    left-click     select a body for the camera to follow (click again: release)

The one-shot CLI modes (`--screenshot`, `--bench`, `--save`, `--load`) skip the
menu and behave exactly as before.

## Burns (unlimited propellant, Δv used)

The ship is a **single-stage rocket**: the config's `thrust`, `isp` and
`fuel` fields describe the engine (thrust) and the wet / dry mass (the Isp is
kept as a model parameter for the readouts).  **Firing is unlimited** — the
propellant is never consumed, so the mass stays at the wet mass and the ship
accelerates at `a = thrust / wet_mass` while the throttle is open.  The Firing
panel shows the engine readouts (thrust, Isp, propellant capacity, wet/dry
mass, **cumulative Δv used**, TWR, estimated burn time for the armed Δv), a
THROTTLE slider (Z full / X cut / Shift-Ctrl ±10%), and the burn status.

Maneuver nodes are still planned as ideal impulses (the predicted orbit you
see is the instant-node ideal), but warp executes a node as a centered burn:
the ship starts burning half a burn-time before the node so the mean thrust
point lands on it, and the achieved orbit hugs the plan.  The burn duration
is `t = Δv · m / T` (constant mass).

Manual flying is KSP-style: whenever THROTTLE > 0 the engine burns along the
selected direction (prograde / retrograde / normal / anti-normal / radial /
maneuver-node), re-aimed each step from the live Frenet trihedron of the
firing frame.  The directions are relative to the **burn-plot frame** (the
same frame the maneuver Δv is expressed in): prograde is tangential, radial
is along the centre-to-ship radius, and normal is the out-of-plane orbit
normal.  The frame defaults to the ship's parent body (LEO → Earth, escape →
Sun) and follows it until you pick a frame explicitly in the Firing panel.
While the engine burns, the predicted line is re-prognosticated
 every frame from the live state, so the orbit the ship is on RIGHT NOW is
drawn - burn prograde at Pe and watch Ap rise in real time (both the HUD
readout and the line), exactly like KSP with Principia.  The prediction never
extrapolates "keep burning", so it stays stable and truthful while you fly
the burn; when you cut the throttle, the line simply shows the extended orbit
you have actually achieved.  Warp is clamped to a visible rate during a burn
and drops to real time when a scheduled burn starts.

**Δv used** is the replacement for a fuel gauge: every burning second adds
`a · dt` to `ShipState.dv_used` (manual burns, scheduled burns and RCS alike),
the HUD shows the running total, and it survives save/load.

During a burn the warp is clamped to a visible rate (never faster than
`burn_warp_max`, default x10) **and the warp-rate index itself is clamped to
that notch**: pressing `>` many times while the engine is lit no longer
inflates the warp silently — when the burn ends the sim stays at the same
visible rate instead of leaping to the high notches you pressed mid-burn.

## AUTO BURN (firing panel)

The Firing panel's **AUTO BURN** button executes the next maneuver node for
you: it warps to the node's burn start, aims the A.S.S. at the node, switches
to FIRE mode (RCS off), runs the node's burn (at **x10** when the burn is long
enough, otherwise x1 so you can watch it), and **shuts the engine down** when
the node's Δv is delivered.  The panel shows the progress (warping → burning)
and the HUD keeps the usual burn readouts.  The throttle bar reads 100% while
the scheduled burn runs (the scheduled burn's thrust is automatic; the throttle
is opened for the display) and drops to 0% when it finishes.

AUTO BURN can be used again and again: it always targets the next *unexecuted*
node, a previous burn's completion state is cleared when the next one arms, and
the burn-start warp stops the sim when it arrives (no lingering high warp).

## RCS fine-tune mode

Press **R** to toggle between **FIRE mode** (the main engine, Z/X/Shift/Ctrl
throttle) and **RCS mode** — fine-tune translation thrusters for precise
orbital adjustments.  In RCS mode the six axes are the **local orbital frame**
of the body the ship currently orbits, so they follow the orbit — never the
ship's roll:

- **W / S** = prograde / retrograde (along the velocity tangent — W raises Ap)
- **Shift / Ctrl** = radial out / in (away / toward the planet — "up" is always
  up, never retrograde)
- **D / A** = normal / anti-normal (the orbit-plane axis)

Several axes fire at once (e.g. W+D pushes prograde + normal diagonally);
**opposite keys cancel the net thrust** — pressing A+D does nothing to the
ship, but *both* lights flash.  RCS accelerates at `rcs_thrust / wet_mass` per
commanded axis (`rcs_thrust` in the config's ship, e.g. 2000 N → 0.4 m/s² on
the 5 t ship; if a ship has a main engine but no `rcs_thrust`, it defaults to
0.25 % of the main thrust, at least 500 N), and its delta-v is counted into the
used-Δv meter (shown to 0.1 m/s).

RCS works at warp **0** and **1×**: while you hold any RCS key at warp 0 the
sim advances at 1× real time so the fine-tune thrust actually changes the
orbit, and it freezes again the moment you release it (the same "a burn is
always visible" rule as the main engine).  At higher warp the thrusters are
disabled.

## The HUD

The HUD (top-left) shows the ACTIVE ship's **frame-centred speeds** — `xCI`
(the ship's speed relative to the current frame's centre body in inertial
space) and `xCxF` (the same velocity seen in that body's rotating frame, so an
equatorial LEO reads ~7.66 km/s vs ~1.72 km/s) — the **cumulative Δv used**,
the **manual throttle** as a bar + percentage (Z full, X cut, Shift/Ctrl
±5%), the current **FIRE / RCS mode**, the engine
line (thrust · mass · TWR), the **radar altitude** above the nearest body's
surface, the **atmospheric skin temperature** (blue → amber → red as it
approaches the lethal limit, with a flashing **OVERHEAT!** warning above ~80%),
the burn status, a flashing **BURN** marker while the engine is lit, and the
osculating **Ap / Pe** altitudes vs the ship's parent.

At the bottom-left of the window is the **3-axis RCS model**: the ship's local
orbital frame (prograde / normal / radial-out projected onto the screen) with
a light at each of the six direction tips.  A light flashes **red at 1 Hz**
while that direction's RCS thruster is firing — so you can see exactly which
fine-tune thrusters are lit, including when you hold opposing keys (both
lights flash, the ship stays still).  The map renders the
predicted future line (orange) and the live ship-history trail (green); the
Ap / Pe / AN / DN markers are computed relative to the current frame's centric
body.  Planets with an atmosphere draw a **light opaque ring** hugging the
silhouette (brighter on the sun-facing limb, dimmer on the night side), so
Venus, Earth, Mars, Jupiter and Neptune visibly "breathe" while the airless
bodies stay sharp-edged.  The ring is a **visual-only ~100 km shell** — it is
drawn with a real raycast depth (it never z-fights or flashes against the
planet) and rendered *under* the orbit/trail lines so nothing is hidden; the
physical atmosphere (drag + heating) is independent and still follows the
configured scale height.  Bodies are billboard sphere impostors whose quads
are sized to cover the sphere's **exact projected silhouette ellipse** (the
tangent cone cut by the billboard plane) in every azimuth and at every zoom,
so a planet never gets flat-cut by a "phantom inner window" border — even when
a huge body sits off-axis with its centre near the window edge.

## Atmosphere, heating & death

The sim is orbital mechanics first, but planets can carry an **exponential
atmosphere** (surface density + scale height in `config/planets.json` — Venus,
Earth, Mars, Jupiter and Neptune ship profiles).  Inside an atmosphere the ship
feels **quadratic drag** (`F = ½ ρ Cd A v²` against the body, which rotates
with it) and its **skin temperature** rises toward the convective equilibrium
`T_eq = T_start + Δ·q/(q+q_ref)` with `q = ½ ρ v³` (the exact exponential
relaxation is used, so it is stable for any warp step).  In vacuum the skin
cools back to ambient.  The heat is real physics — it applies to the live sim,
to the plan/unperturbed prediction lines and to the live burn line, so a
planned descent through an atmosphere deorbits and heats exactly like the real
thing.

The predicted lines **stop at the first body they hit** (no tunnelling), and in
a **body-fixed (xCxF)** frame the map draws a red **X on the ground** at the
impact point.  In the live sim, hitting a body's surface **crashes** the ship;
reaching the skin-temperature limit **overheats** it.  Both halt the
integration exactly at the event and bring up the **VESSEL DESTROYED** overlay:
**Load previous save** (the world's `latest` savepoint, or the newest world — a full
re-init) or **Exit to main menu** (Esc = load).  There is still no landing and
no terrain: the ground is a perfect sphere, and touching it is the end of the
flight.

## A.S.S. panel

The **A.S.S.** panel (opened from the main panel) owns the manual-burn
steering: seven flip buttons — **Node**, **Prograde**, **Retrograde**,
**Radial in**, **Radial out**, **Normal**, **Anti-normal** — matching the
`BURN_DIR_*` directions.  The active direction is lit green; clicking it
again *flips* it to the opposite pair (prograde ↔ retrograde, radial in ↔
out, normal ↔ anti-normal; the node toggles back to the default prograde).

The six orbital directions are always resolved in the ship's **local orbital
frame** — the osculating orbit around the body it *currently* orbits (its
parent) — never in a burn-plot/view frame's velocity.  So **Prograde** is the
velocity tangent that **raises Ap**, retrograde lowers it, radial in/out move
Pe, and normal/anti-normal rotate the inclination (KSP-style SAS).  The
**Node** button is separate: it steers along the next armed maneuver's resolved
impulse (expressed in the firing panel's burn-plot frame, which only affects
the maneuver node, not the A.S.S. directions).

## Flight plans

The **FIRING** panel edits the ship's manoeuvre list (Principia-style): an
ordered list of **nodes**, each with a burn time and a T/N/B Δv expressed in
the burn-plot frame (the Frenet trihedron at the node, relative to the chosen
xxCI frame).  A row of **node pills** (1, 2, 3 …) selects which node the
T/N/B axes and the burn-time field edit; **INSERT NODE** adds one after the
focus and **DELETE NODE** removes it; executed nodes stay in the list as
history.  **Plans have no node limit** — the list is dynamic and can grow as
long as you keep flying and planning (executed nodes are history, never
dropped, and the whole list — history included — survives save/load).  The
node pill row scrolls in the panel once it overflows the fixed height.  Every
unexecuted node appears as a **numbered marker** on the map
(white ring = next node with the T/N/B axes; blue = later; dim red =
anomalous — the trajectory cannot reach it, e.g. after an escape).  Nodes
execute automatically when warp crosses them (centered constant-mass burns,
the Δv recorded into the ship's used-Δv total).  A node's **burn time is
absolute** — time-warping toward it never re-bases it (the node stays put and
the ship coasts toward it; the panel's time field re-anchors to the live
offset without touching the node).  The prediction always shows the
**Ap / Pe / AN / DN** markers, computed **relative to the current frame's
centric body** (MoonCI measures them against the Moon's equator, EarthCI
against Earth's, etc.), on the current orbit and on the plan path when nodes
are armed - including the closest / farthest approach of the prediction, so a
lunar-flyby periapsis is never missed.  Hovering a marker's icon or label
pops up its detail; **right-click** the marker to keep that detail pinned on
screen (right-click again to release it).

The **optimizer** targets a **periapsis altitude** (drives the node's
prograde Δv and time) or an **inclination** (drives the normal Δv) of the
coast after the focused node; the panel shows the **current** Pe altitude /
inclination of that coast so the target is easy to pick.  A gradient descent
adjusts the node so the achieved coast hits the target, running on a
dedicated thread with a progress bar and **CANCEL**.

## Save / load

The game state — bodies (live position/velocity/mass), the integrator
config, the whole flight-plan set (executed history included), the active
reference frame, prediction windows and the camera — is saved in a
**PRAAR v1 world archive** (`saves/<world_id>.pwz`, one file per world; see
`src/pack.h` for the container spec).  Each savepoint is a pair of entries
in the archive:

- `<savepoint>.state` — a small, versioned, extensible JSON document with the
  game state (the ship's flight history is NOT here);
- `<savepoint>.hist` — the ship's full flight-history trail as a delta-coded
  binary blob (`src/histenc.h`: first-order deltas, column-wise, lossless).

The whole archive payload is LZMA-compressed as one stream (repeated
savepoints share bytes across entries) and then XOR-obfuscated with the
game's own xoshiro256** keystream (anti-cheat / anti-casual-tamper — not
real cryptography), with per-entry + TOC + payload CRC32s for damage
detection.  Writes are atomic (temp file + rename).

    ./build/principia --save myworld.pwz             # save the current state
    ./build/principia --load myworld.pwz             # load the "latest" slot
    ./build/principia --load myworld.pwz@savepoint   # load a named slot

In game, **F5** quick-saves to the current world's **`latest`** savepoint
and **F9** saves then restarts from it (a full re-init of the
kernel/frames/UI — the safest way to load mid-flight).  The pause menu's
**Save** / **Load** handle named savepoints of the current world.

The state loader **ignores unknown keys** (forward compatibility) and
**defaults missing keys** (backward compatibility); future game features add
new top-level sections without invalidating old saves.  A loaded save becomes
the new anchor (rewind works within the loaded session).  The save also
carries the world's **display name** and its **savepoint slot** (used by the
load-world list).  Legacy `saves/*.json` world saves (pre-archive builds) are
**not** supported — the game only reads PRAAR archives.

## WARP panel

The **WARP** panel (opened from the main panel) adds a smart **warp to**: pick
a target — periapsis, apoapsis, ascending node, descending node, or the armed
maneuver node — and press **Warp To**.  The game computes the target's sim
time from the ship's live two-body orbit and warps to it with the
powers-of-ten ladder (×1, ×10, ×100, ...): it starts at the smallest notch that
covers the remaining sim time in ~1.5 real seconds, holds each notch while it
cannot overshoot, and steps down as it approaches, landing exactly on the
target.  The warp is fast, the shown rate is always a clean 10^n (it never
flickers between values), and it never overshoots.  The rate is capped at
×1 000 000.  **Cancel** stops the warp-to and freezes time.

The on-map **AN**/**DN** markers (and the warp-to node targets) are relative
to the equatorial plane of the body the ship orbits (its parent): for an orbit
around the Sun that is the ecliptic, and for an orbit around a planet it is
that planet's equator — so a LEO satellite always shows its twice-per-orbit
node crossings (its heliocentric position never reaches the ecliptic plane,
but its orbit around Earth does cross Earth's equator).  Hovering a node
shows its **phase angle** (how far around the orbit it sits, measured from the
ship's current position) and the **out-of-plane crossing speed** (the ship's
relative normal-axis speed, negative at the descending node), alongside the
time and clock.

The Orbit analysis panel (opened from the main panel) shows the classical
Keplerian elements of any body's orbit relative to any centre body — semi-major
axis, eccentricity, inclination, RAAN, argument of periapsis, true/eccentric/
mean anomaly, periapsis/apoapsis (with surface altitude), period, times to the
apsides, angular momentum, energy, speed components, flight-path angle, and the
raw position/velocity used.  Press REFRESH to sample the live state at that
moment; the readouts stay frozen until the next REFRESH.  Turn on AUTO for a
0.5 Hz refresh — a grey bar fills over the 2-second cycle and resets when each
refresh fires.

## How it works

    config/settings.json      (removed - only the external settings.json language item remains)
    config/static.json        static app settings (window, camera, trails, UI, debug) - packed
    config/bodies.json        the merged body list: every non-ship body's generic data + J2000 initial state
    config/solar_system.json  scenario: integrator/view/input, ship, the "bodies" file + the kernel list
    src/core/                 shared engine: physics, config, SPK, prediction, save, pack/VFS, frames, i18n...
      src/core/physics.c      Newtonian n-body + adaptive RK45 (Dormand-Prince)
      src/core/spk.c          minimal JPL SPK (DE440s) ephemeris reader
      src/core/orbit.c        classical Keplerian elements from a state (r, v)
      src/core/prediction.c   forward prediction -> trajectory polylines
      src/core/vfs.c          packed-data VFS: res00.dat first, loose files on disk
      src/core/lang.c         manual i18n: lang/<code>.lang lookup (T())
      src/core/pack.c         PRAAR archive: LZMA + XOR-obfuscated resource/world files
    src/render/               GL 3.3 viewport: gl.c (renderer), tex.c (DDS textures), render.c (HUD, markers)
    src/ui/                   threaded control panels (ImGui): maneuver, frames, orbit
    src/worker/               background prediction thread (predworker)
    src/main/                 game loop, time warp, maneuver planning
    test/                     headless unit + integration tests (test_physics, test_spk, test_save, ...)

The live simulation and the prediction use the same integrator and force
model, so a planned burn executes exactly where it was predicted. Physics is
in 3D (`vec3`); only the camera projects to the 2D screen, so a 3D renderer
can be swapped in later without touching the physics.

## 3D view

The renderer is full perspective 3D (software projection on the SDL renderer -
no extra libraries). The camera orbits a focus point (default: the Sun, or the
body you click). Coordinates are the JPL ICRF frame (the kernel's frame); the
ecliptic is tilted ~23.4° to the equatorial x-y plane, and the planets have
real orbital inclinations so the system has depth.

    right-drag     orbit the camera (yaw/pitch) — full 360° rotation
    wheel          dolly in/out

CLI: --pitch <rad> --yaw <rad> --dist <m> --track <name> --zoom <factor>

## Reference frames

The physics and prediction are always computed in heliocentric inertial (HCI)
coordinates, but you can render the scene from any frame, like Principia in
KSP. Cycle frames from the **Frame panel** (or the reference-frame list). Every body offers
the reference's frame set, shown in the Frame panel's tree:

    HCI
    Sun
      SCSF  - Sun-Centred Sun-Fixed
      Mercury
        MCI  - Mercury-Centred Inertial
        MSO  - Mercury-Sun-Orbit
        MCMF - Mercury-Centred Mercury-Fixed
        SML1..SML5 - Sun-Mercury Lagrange 1..5
      Earth
        ECI  - Earth-Centred Inertial
        ESO  - Earth-Sun-Orbit
        ECEF - Earth-Centred Earth-Fixed
        SEL1..SEL5 - Sun-Earth Lagrange 1..5
        Moon
          MCI  - Moon-Centred Inertial
          MEO  - Moon-Earth-Orbit
          MCMF - Moon-Centred Moon-Fixed
          EML1..EML5 - Earth-Moon Lagrange 1..5
      ...

**Centred inertial frames** (`xCI`, e.g. `ECI`) subtract that body's
trajectory from everything, so the body sits at the origin and the Sun and
planets orbit around it.

**Orbit frames** (`xCO`, e.g. `MEO - Moon-Earth-Orbit`) are centered on the
focus body's parent and rotated to the focus body's osculating orbit: the
parent is pinned at the origin and the focus body's orbit is drawn flat in the
XY plane (periapsis to +x). The parent comes from the config hierarchy (each
body's `"parent"` field: moons orbit their planet, planets orbit the Sun), so
the panel tree always matches the real system (Charon under Pluto, Uranus
under the Sun); bodies without a configured parent - the ship - fall back to
the nearest body at least 10x their mass (LEO → Earth, escape → Sun).

**Body-fixed frames** (`xCxF`, e.g. `ECEF`) are centered on the body and rotate
with its sidereal spin, like the Earth-centred Earth-fixed frame of real
navigation. Planets use their real sidereal rotation periods (negative where
retrograde, e.g. Venus); moons default to synchronous rotation (one spin per
orbit, which matches most of them); the Sun spins about the ecliptic pole.

**Lagrange-point frames** are synodic (rotating) frames centered on L1..L5 of
the (parent, body) pair of every body: the primaries stay on the x-axis, so
the ship's L1/L2 orbit looks like a halo loop instead of a drifting curve. The
frame rotates with the primary line, and the L points are computed exactly
(Newton solve of the restricted 3-body equation for L1-L3, equilateral
triangles for L4/L5).

All trails are transformed point-by-point (they share one time grid), so orbits
stay exact in every frame. The camera focus and click-to-warp work in any
frame, and the HUD shows the active frame.

Config: `"default_frame"` in the `view` section can be `"HCI"`, a body name
(`"Earth"`), `"ORB"`, or a Lagrange pair (`"Sun-Earth L1"`).

## Idle rendering

Time is frozen unless you warp, so the game renders **on demand**: the per-frame
work (transforming ~900k trail points to camera space, uploading the VBO,
drawing) only runs when something actually changed — input, a warp, or a window
event. When idle the loop blocks in `SDL_WaitEventTimeout`, so CPU usage drops
to ~0% instead of busy-polling. `PRINCIPIA_BENCH=1` (or `"bench": true` in the
`debug` section of `config/settings.json`) forces a re-render every frame so
the benchmark still measures the real render cost.

## Configuration

Everything user-facing is data-driven from JSON files under `config/`, so new
options can be added without touching C code.  Precedence: **CLI flags (dev
builds only) > `PRINCIPIA_*` environment variables (dev builds only) >
settings.json (language only) > config/static.json (static settings) >
built-in defaults.**

All static data (config JSONs + lang files + the GLSL shaders from
`shaders/`) is packed into **`res00.dat`** (a PRAAR archive: LZMA-compressed
and XOR-obfuscated, see `src/pack.h`) by `tools/mkpak.sh` / `make pack`; the
game reads through the VFS (`src/vfs.c`), falling back to the loose files on
disk when the archive is missing (dev/test mode).  The GLSL sources are loaded
through the VFS at GL init (`shaders/color.vs`, `shaders/sphere.fs`, ...) -
nothing is embedded in the binary.  `PRINCIPIA_DATA` (dev builds) overrides
the archive location; otherwise the game looks for `res00.dat` next to the
executable, then in the working directory.

**`res01.dat`** carries the planet/moon surface textures: 32 DDS files (DXT1 /
DXT5-compressed, 4096x2048 with full mip chains) packed **XOR-obfuscated only,
no LZMA** (they are already compressed - LZMA would cost seconds for no size
gain) by `tools/mktex.sh` / `make texpack` from `$TEXDIR` / `./textures` /
`~/4096`.  The loader (`src/tex.c`) parses the DDS headers and uploads each
map to GL on first use (`glCompressedTexImage2D`, cached), so boot stays fast
and bodies with no archive just keep their flat config colours.  The Sun has
no map (it is a star); the Moon uses `MoonColor.dds`.  Saturn additionally
gets its ring from `SaturnRing.dds` (a radial strip raycast in the equatorial
plane).  `PRINCIPIA_TEX` overrides the texture archive location.

    settings.json        EXTERNAL (cwd, generated on first run): the
                         language item + the "keys" object (SDL_Keycode per
                         rebindable hotkey action; see src/hotkey.c for the
                         canonical action list and defaults).
    static.json          packed static settings: window size/title, camera
                         pose and clamps, trail point budgets, UI default
                         horizons, and a debug section (verbose / bench /
                         warp_rate - the file equivalents of PRINCIPIA_DEBUG /
                         PRINCIPIA_BENCH / PRINCIPIA_WARP_RATE).
    bodies.json          the MERGED body list: every non-ship body - the 11
                         planets (Sun .. Pluto) and the 22 moons / asteroids
                         (Phobos, Deimos, Ceres, Vesta, Io, Europa, Ganymede,
                         Callisto, Mimas, Enceladus, Tethys, Dione, Rhea,
                         Titan, Iapetus, Miranda, Ariel, Umbriel, Titania,
                         Oberon, Triton, Charon).  Each entry: name, type,
                         parent, naif_id, mass, radius, color, the atmosphere
                         profile (`atmo_density` kg/m³ + `atmo_scale_h` m;
                         `atmo_density <= 0` = airless), the spherical-harmonic
                         gravity model (see below), `"ephemeris": true` and a
                         FULL initial `pos`/`vel` (J2000, ICRS, m / m/s) - the
                         states are what the n-body integrator falls back to
                         when a kernel is missing or a warp leaves its time
                         coverage (see "Mixed real solar system" below).
                         Generated from the generic-data masters
                         `planets.json` + `moons.json` by
                         `tools/gen_bodies.py` (states from the upstream
                         `sol_initial_state_jd_2451545_000000000.proto.txt`).
    solar_system.json    the scenario: G, epoch_jd, ephemeris_file + the
                         `"kernels"` list, integrator / view / input, the
                         ship (state + engine) and the `"bodies"` reference
                         (a legacy flat `"bodies"` array or the split
                         `"planets"` / `"moons"` files are still accepted).

The shipped scenario references `"bodies": "bodies.json"`; a legacy flat
`"bodies"` array or the old split `"planets"` + `"moons"` files are still
accepted for backward compatibility.  Bodies with `"ephemeris": true` +
`"naif_id"` are kernel-driven; their `pos`/`vel` are optional at load but
strongly recommended - they are what the integrator falls back to when the
kernel is missing or out of coverage.

The sections of `solar_system.json`:

    "G"            gravitational constant
    "integrator"   RK45 tolerances, initial step, and h_max: a hard cap on
                  the step size. Without it the step can grow to a large
                  fraction of the fastest orbit (the ship's LEO), and RK45's
                  truncation error then drains the orbit's energy until it
                  crashes into the planet. h_max=100 keeps the LEO stable
                  (~1 km drift per year). trail_dt_min (s) and trail_dt_pow
                  control the prediction/history trail resolution: points
                  are recorded every trail_dt_min seconds near the start,
                  with the spacing growing as trail_dt_min*(dt/86400)^pow
                  for long horizons, so the trail stays dense where the
                  camera is instead of degrading to a sharp polygon. When a
                  trail still outgrows its point budget, curvature-aware
                  thinning (Douglas-Peucker, per body) drops the nearly-
                  straight samples first while keeping every orbit's bend.
    "view"         prediction horizon, warp-rate presets, dV increment,
                  default frame + Lagrange primary pairs; prediction_cache_mult
                  (default 4) = how far ahead the prediction is precomputed
                  (the display window slides inside this cache while warping,
                  so the prediction line never waits on a recompute)
    "input"        orbit drag direction/sensitivity, wheel zoom factor
    "epoch_jd"     TDB Julian date of sim time 0 (default J2000).  Only used
                  when the config has ephemeris bodies.
    "ephemeris_file"  path to the first/primary SPK kernel (default
                  data/de440s.bsp).
    "kernels"      optional list of SPK kernels queried in order - the first
                  kernel containing a body (and covering the requested time)
                  wins.  The stock solar_system.json ships de440s.bsp for the
                  planets plus the small-body kernels (mar099s/mar099 for
                  Phobos + Deimos, jup365 for the Galileans, sat441 for the
                  Saturn majors, nep097 for Triton, ura111l for the five
                  Uranus majors, plu060 for Charon, ceres/vesta).  Kernels
                  are memory-mapped (only the touched pages are resident) and
                  the reader handles multiple segments per body and
                  big-endian (BIG-IEEE) files.
    "integrator"   RK45 tolerances, initial step, and h_max: a hard cap on
                  the step size. Without it the step can grow to a large
                  fraction of the fastest orbit (the ship's LEO), and RK45's
                  truncation error then drains the orbit's energy until it
                  crashes into the planet. h_max=100 keeps the LEO stable
                  (~1 km drift per year). "h_max_local_live": true re-derives
                  the cap from the ship's local orbital period (0.02 * T, up
                  to 1 day), so a heliocentric cruise takes ~1-day steps
                  while LEO keeps ~h_max. trail_dt_min (s) and trail_dt_pow
                  control the prediction/history trail resolution: points
                  are recorded every trail_dt_min seconds near the start,
                  with the spacing growing as trail_dt_min*(dt/86400)^pow
                  for long horizons, so the trail stays dense where the
                  camera is instead of degrading to a sharp polygon. When a
                  trail still outgrows its point budget, curvature-aware
                  thinning (Douglas-Peucker, per body) drops the nearly-
                  straight samples first while keeping every orbit's bend.
    "view"         prediction horizon, warp-rate presets, dV increment,
                  default frame + Lagrange primary pairs; prediction_cache_mult
                  (default 4) = how far ahead the prediction is precomputed
                  (the display window slides inside this cache while warping,
                  so the prediction line never waits on a recompute)
    "input"        orbit drag direction/sensitivity, wheel zoom factor
    "ship"         the ship: type "ship", pos/vel at the epoch, mass, radius,
                  color, plus optional `"thrust"` (N), `"isp"` (s) and
                  `"fuel"` (kg) — the single-stage rocket model (see
                  "Burns (unlimited propellant, Δv used)"): thrust gives the
                  ship an engine, the wet mass is `mass`, the dry mass is
                  `mass - fuel`, and the propellant is never consumed (the
                  used Δv is recorded instead).  Optional `"drag_cd"` (0 =
                   default) and `"max_skin_temp"` (K, 0 = the 2000 K default
                   lethal skin temperature) tune the atmosphere model.  Without
                   `"thrust"` maneuvers stay instantaneous.
    "ship_leo_altitude"  metres above Earth's surface for the generated LEO
                  state (used by tools/gen_scenario.py).

**Why every body also carries a position**: the kernels provide state vectors
for the planets and moons but *no masses, radii or colors*, so `bodies.json`
holds the generic data AND the full J2000 initial state of every body (the
same states that drive the integrator when a kernel is absent).  With the full
kernel set loaded the integrator only advances the ship; with a missing kernel
(or a warp beyond a kernel's time coverage) the affected body drops the
ephemeris flag, warns once, and is numerically integrated from its stored /
last-known state instead - slower, but the sim never freezes or breaks.

Example: set `"orbit_invert_x": false` in the `input` section to swap the
orbit-drag direction back to the old (turntable) style. Missing keys fall back
to built-in defaults, so an older config file keeps working.


## Oblateness (J2 and the full spherical-harmonic gravity model)

Beyond the point-mass Newtonian terms, bodies can carry a **spherical-harmonic
gravity model** (the reason real low orbits precess).  `tools/gen_gravity_model.py`
reads a KSP/RSS-style gravity-model file (each body's gravitational parameter,
rotation pole RA/Dec, prime-meridian angle, sidereal rate and the fully
normalized C̄nm/S̄nm geopotential coefficients) and expands it into
`config/planets.json` and `config/moons.json`:

- `gm` — the body's gravitational parameter (m³/s²), overriding `G·mass`
  everywhere gravity is computed (`derivs`, HUD, predictions, orbit elements).
- `ref_radius` — the reference radius (m) the coefficients are normalized to.
- `pole_ra_deg` / `pole_dec_deg` — the rotation axis (ecliptic frame), which
  also becomes the xCxF frame's spin axis (matching the field the integrator
  applies).
- `ref_angle_deg` / `spin_deg_per_day` / `ref_epoch_jd` — the prime-meridian
  phase and sidereal rate (used for the rotating frame and the tesseral terms).
- `n_harm` + `harmonics` — the fully-normalized C̄nm/S̄nm coefficients, flattened
  in triangular order `n(n+1)/2 + m − 3` for n ≥ 2 (0-padded).

The physics (`system_harmonic_at`) evaluates the field in the body's real
rotating frame with the standard normalized-Legendre recursion (Vallado), so
a circular inclined LEO precesses its node at the secular J2 rate and the
higher zonals/tesserals (e.g. the Moon's degree-30 field) act on low orbits.
The field is gated to ~30 reference radii — beyond that the harmonic terms
are sub-0.1% of the point mass — so a LEO ship never pays for the Moon's
full degree-30 table on every derivative call.  The same field is applied in
the burn-line prediction (`prediction.c`), keeping the fire trail consistent
with the live sim.

The shipped config carries full models for Earth, the Moon, Mars, Mercury,
Venus, Jupiter, Saturn, Uranus, Neptune, the Sun and Vesta (the RSS file's
`geopotential_row` entries; bodies with only the unnormalized `j`/`j2` zonal
values are converted: `C̄n0 = −Jn/√(2n+1)`).  Bodies without a model stay
pure point masses, and old saves that predate the model re-attach it by body
name on load (`gravity_models_attach`).


## Mixed real solar system (default)

The default `config/solar_system.json` runs the whole 33-body real solar
system: the **11 planets** (Sun, Mercury, Venus, Earth, Moon, Mars, Jupiter,
Saturn, Uranus, Neptune, Pluto) come from the **JPL DE440s** ephemeris (NAIF
kernel `data/de440s.bsp`, public domain; grab it from
`https://ssd.jpl.nasa.gov/ftp/eph/planets/bsp/de440s.bsp`), and the **22
moons / asteroids** (Phobos, Deimos, Ceres, Vesta, Io, Europa, Ganymede,
Callisto, Mimas, Enceladus, Tethys, Dione, Rhea, Titan, Iapetus, Miranda,
Ariel, Umbriel, Titania, Oberon, Triton, Charon) ride the small-body kernel
set (mar099s, jup365, sat441, nep097, ura111l, plu060, ceres, vesta).  With
the full set loaded only the **ship** is integrated.

The ephemeris bodies' positions are queried from the kernel (O(1) Chebyshev
evaluation) at the integrator's own step times, and the prediction/history
trails sample the same shared time grid as the ship, so frames, apsides and
burn plots work exactly as in a fully integrated sim.

**Fallback.**  A kernel that is missing on disk (or a warp that leaves a
kernel's time coverage) does NOT break the sim: `bodies.json` keeps every
body's full J2000 initial state, so the affected body is automatically
demoted to the n-body integrator with a one-time warning
(`spk: <body> (NAIF <id>) has no kernel state at t=...s - falling back to the
n-body integrator`).  The integrator continues the body from its last known
(or stored) state - correct but slow: without the kernels all 33 bodies are
integrated.  Any config can mix the two: bodies with `"ephemeris": true` come
from the kernel, everything else is integrated.

`tools/gen_scenario.py` re-derives the ship's LEO state at any epoch from the
kernel, and can re-fit the moon states from the JPL planetary-satellite
kernels (`--refit-moons`, dev-only jplephem dependency).
`tools/gen_bodies.py` regenerates `config/bodies.json` from the generic-data
masters (`planets.json` + `moons.json`) and the upstream
`sol_initial_state_jd_2451545_000000000.proto.txt`.
`tools/gen_spk_checkpoints.py` regenerates the reference states used by
`test_spk` (dev-only jplephem dependency).

At any warp rate the prediction line stays glued to the ship without
recomputing every second: the worker precomputes a long trajectory cache
(`horizon x prediction_cache_mult`), the renderer draws only the sliding
window `[sim_time, sim_time + horizon]` (binary-searched, so projection cost
is independent of the cache length), and a fresh cache is requested only when
the ship approaches the cache end or a burn/UI change rebases it.  The live
ship follows the same deterministic trajectory as the cache (verified to
sub-metre agreement at the trail points), so the drawn line never lags even
at the maximum warp notch.  `PRINCIPIA_WARP_RATE=<sim-sec/s>` forces the closest
warp notch, so `PRINCIPIA_BENCH=1 PRINCIPIA_WARP_RATE=1000000` measures
high-warp render performance.
