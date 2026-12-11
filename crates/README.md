# Principia v2 crates

M0 skeleton mapping (authoritative plan: [`docs/12-reset-plan.md`](../docs/12-reset-plan.md)):

| crate | role | milestone |
|---|---|---|
| `core-sys` | C11 kernel + FFI (`build.rs`, `cc`, hand-written `#[repr(C)]`); only place with `unsafe` | ✅ M1 |
| `core` | safe Rust wrapper: `World`/`Sim` (Arc lifetime, `CoreError`) | ✅ M1 |
| `ephem` | SPK/DAF parsing (`memmap2`) → segment descriptors; Rust validation evaluator | ✅ M1 |
| `astro` | orbitals, frames, Lagrange, apsides (pure math, no GL) | M2/M4 |
| `sim` | single-ship orchestration, prediction worker, plans/burns, trails | M1–M5（骨架） |
| `data` | JSON config/settings, zip saves + JSONL history, Fluent i18n | M2 |
| `render` | glow GL 3.3 renderer: spheres, trails, atmosphere, screenshots | M4 |
| `ui` | egui screens/panels/HUD overlay | M3/M4 |
| `app` | binary: winit/glutin loop, screen state machine, controllers | M3–M6 |
| `xtask` | `cargo xtask package/validate/gen` | M2/M6 |

M1 status: C11 kernel + FFI + golden tests are in place (`cargo test --release -p principia-core --test golden_m1`); see [`docs/14-m1-report.md`](../docs/14-m1-report.md).

Conventions:

- No external crates yet (M0).  Planned dependencies are listed per milestone in `docs/12-reset-plan.md`.
- `#![deny(unsafe_code)]` everywhere except `core-sys` (the FFI boundary).
- The legacy v1 C tree in `src/`, `Makefile*`, `test/` is frozen (tag `legacy-final`) and deleted at M7.
- Golden baselines live in [`tests/golden/`](../tests/golden/README.md).
