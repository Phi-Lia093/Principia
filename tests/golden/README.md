# Golden baseline (M0)

**Status**: frozen baseline generated from the v1 C implementation at tag
`legacy-final` (commit `e2f167b`, code identical to `e336ed7`).
This data is the correctness oracle for the v2 rewrite.  It is **plain text**
(CSV / JSON), doubles are printed with `%.17g` (round-trip exact), and the
generator is preserved under [`gen/`](gen/) for provenance only — it builds
against the legacy C core and is deleted at M7.

## Layout

```
metadata.json                  tag/commit/date/platform/compiler/config SHA256
legacy_tests.txt               output of the 8 v1 headless tests (all passed)
scenarios/index.json           scenario list
scenarios/<id>/
  scenario.json                description, config, integrator params, ship, center/parent
  initial_bodies.csv           every body at t=0 (pos/vel/mass/gm/radius/naif)
  trajectory.csv               sampled ship state: t,px,py,pz,vx,vy,vz,alt (HCI, SI)
  events.json                  impact / overheat event (type, t, body, pos, skin_temp) or []
  summary.json                 final state, energy start/end/drift, min/max alt, samples
  plan.json                    resolved flight plan (only 03_node_burn)
frames/frames.csv              reference-frame transforms (HCI/ECI/ECEF/MCI/MEO/SEL1..5)
frames/inputs.csv              world-space inputs for the frame samples
saves/world_a.pwz              legacy PRAAR archive (format itself is NOT a v2 target)
saves/world_b.pwz              same + one resolved node
saves/world_a.state.json       format-independent semantic state dump
saves/world_a.history.csv      decoded ship history (t,x,y,z) — plain text
saves/roundtrip.json           save_write -> save_read comparison (dt/dpos/dvel = 0)
predictions/coast.csv          2-day unperturbed ship trail sampled every 600 s
predictions/plan.csv           2-day plan (perturbed) ship trail every 600 s
predictions/prediction.json    resolved impulse, burn time, impact markers
screenshots/default.png        v1 GL 3.3 frame (default view)
screenshots/earth_zoom.png     v1 GL 3.3 frame (Earth zoom)
screenshots/m3_*.png           v2 M3 UI baseline (see below)
screenshots/m4_ingame.png      v2 M4/M5 in-game baseline (3D + HUD + plan node, ECI)
screenshots/m5_burn.png        v2 M5 post-burn state (dv_used=100, raised orbit)
screenshots/m56_zoom.png       v2 M5.6 smooth trail at 2e7 m (ECI, 90 d prediction)
screenshots/m57_burn.png      v2 M5.7 A.S.S./AUTO BURN completed node (100 m/s)
screenshots/m55_orbit.png     v2 M5.5 floating Flight plan/A.S.S./Orbit windows
```

### v2 M3 UI baseline (2026-12-11)

`m3_title.png`, `m3_new.png`, `m3_load.png`, `m3_settings.png`,
`m3_settings_ru.png`, `m3_ingame.png` are 2560×1600 (2× DPI on the recording
machine, 1280×800 logical).  Regenerate with the v2 app:

```bash
cargo run --release -p principia-app -- --screenshot tests/golden/screenshots/m3_title.png --frames 5 --screen title
cargo run --release -p principia-app -- --screenshot tests/golden/screenshots/m3_settings.png --frames 5 --screen settings
cargo run --release -p principia-app -- --screenshot tests/golden/screenshots/m3_settings_ru.png --frames 5 --screen settings --language ru-RU
```

The screenshot flag is a real window + GL frame captured with `glReadPixels`
(not a software mock); M4 will replace this with the 3D renderer baseline.

## Scenarios

| id | setup | duration / sample | expected |
|---|---|---|---|
| `01_leo_coast` | circular 400 km LEO, inc 51.6°, RAAN 20° | 30 d / 6 h | no events; J2 + third-body perturbation |
| `02_eccentric` | a=12000 km, e=0.35, inc 28° | 30 d / 6 h | no events; perigee ~? (computed by v1) |
| `03_node_burn` | LEO + one node at t=1800 s, TNB (300,0,50) m/s around Earth | 7 d / 1 h | node resolved at burn time via prediction, finite centered burn, `dv_used≈304.14` |
| `04_reentry_crash` | 150 km, 7400 m/s, −10° entry | ≤2 h / 60 s | `impact` at t≈218 s; integration halts at the surface |
| `05_reentry_overheat` | 120 km, 11000 m/s, −30° entry, `max_skin_temp=1200 K` | ≤1 h / 30 s | `overheat` at t≈10.8 s; not a crash |
| `06_heliocentric` | a=1.5 AU, e=0.2, inc 5° around the Sun | 1 yr / 1 d | no events; long-horizon energy check |

Notes:

- The final CSV row of a scenario that dies is the **event time**, not a
  multiple of `sample_dt`.
- `03_node_burn` inserts the node before integrating and resolves it with
  `prediction_compute` first (the game does this through the prediction
  worker).  Resolving lazily from the current state would point the burn the
  wrong way — this is recorded deliberately.
- `05` uses an artificial 1200 K limit because the v1 default
  (`SHIP_SKIN_TEMP_MAX_DEFAULT = 2e8 K`) makes overheat unreachable (see
  [`docs/08-code-health.md`](../../docs/08-code-health.md)).
- PRAAR `.pwz` files are kept as **legacy evidence**; v2 explicitly does not
  read them (D012).  Compare against `*.state.json` / `*.history.csv`, not the
  container.

## v2 comparison policy (adopted in M1; see docs/13 D017)

The v1 and v2 integrators use the same tableau/tolerances, and an A/B run with
**fixed 60 s steps** shows only round-off-level disagreement (1.4 m / 1.6 mm/s
after 14 days).  But the adaptive step controller is discontinuous: last-bit
force differences can flip a step decision and produce metre-level trajectory
differences over weeks even though the physics is equivalent.  M1 therefore
compares physically meaningful quantities, not bit patterns:

| data | metric | M1 result |
|---|---|---|
| `02_eccentric`, `06_heliocentric` trajectories | per-sample position/velocity | bit-identical (0.000 m / 0) |
| `01_leo_coast` (30 d) | per-sample position/velocity | 199.7 m / 0.226 m/s (step-sequence round-off; 1.3e-9 of |r|) |
| `03_node_burn` (7 d) | per-sample position/velocity | 82.5 m / 0.090 m/s; delivered dv within 0.5 m/s |
| `04_reentry_crash` | event type + surface altitude + time | impact, altitude < 10 m, t=214.78 s vs v1 218.15 s (**v1 reports 3.36 s late**; its linear interpolation parks the ship 446 m below the surface) |
| `05_reentry_overheat` | event type + time | overheat, t=10.804942 s = v1 exactly |
| orbit energy | 1-year LEO | relative drift 1.62e-4 (target < 5e-4) |
| ephemeris | 33/33 bodies at J2000 | exact (10 kernels, 1271 segments) |
| performance (this machine, v1 normalized) | 1 y LEO / 90 d prediction / 1 y helio | 5.2–6.0 s / 1.37–1.46 s / 0.009 s; v1 on the same machine: 6.03 s for 1 y LEO |

**Do not loosen these further without recording a decision in docs/13.**  The
event tolerances are not arbitrary: v1's own event handling is the inaccurate
side (see D017), so v2 checks the impact point against the body surface
(|altitude| ≤ 10 m) instead of against v1's interpolated position.

## Regenerating

Prerequisites: the v1 tree at `legacy-final`, the MSYS2/UCRT64 toolchain,
`data/*.bsp` + `config/` in place, and a writable `/tmp` (on native Windows
MinGW that means `D:\tmp`).  From a MSYS2 UCRT64 login shell:

```bash
bash tests/golden/gen/build_and_run.sh
```

The script rebuilds the v1 core objects if needed, compiles
`gen/golden_gen.c` against them, regenerates every file above, runs the v1
test suite into `legacy_tests.txt`, and rewrites `metadata.json`.

**Do not regenerate after M1 starts**: the baseline is frozen.  If a golden
file is found to be wrong, record the change and the reason in
[`docs/13-decisions-log.md`](../../docs/13-decisions-log.md) before replacing
it.
