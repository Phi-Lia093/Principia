# Principia v2 crates

M0 skeleton mapping (authoritative plan: [`docs/12-reset-plan.md`](../docs/12-reset-plan.md)):

| crate | role | milestone |
|---|---|---|
| `core-sys` | C11 kernel + FFI (`build.rs`, `cc`, hand-written `#[repr(C)]`); only place with `unsafe` | ✅ M1 |
| `core` | safe Rust wrapper: `World`/`Sim` (Arc lifetime, `CoreError`) | ✅ M1 |
| `ephem` | SPK/DAF parsing (`memmap2`) → segment descriptors; Rust validation evaluator | ✅ M1 |
| `astro` | orbitals, TNB, reference frames, Lagrange points (pure math, no GL) | ✅ M4 |
| `sim` | world loading + single-ship session + flight plan/centered burns + prediction worker + frames | ✅ M2/M5 |
| `data` | JSON config/settings, zip saves + JSONL history, Fluent i18n | ✅ M2 |
| `render` | glow GL 3.3 renderer: impostor spheres, atmosphere, rings, log depth, trails/markers | ✅ M4 |
| `ui` | egui screens/panels/HUD overlay; pure model + commands | ✅ M3/M5 |
| `app` | binary: winit/glutin/glow/egui shell, 3D in-game view, settings, screenshots | ✅ M3–M5 |
| `xtask` | `gen-config`/`i18n-import`/`validate` (M2), `package` (M6) | ✅ M2 |

M5 status: 3D rendering/HUD, reference frames, flight plans/centered burns, warp-to and the background prediction worker are in place. See [`docs/17-m4-m5-report.md`](../docs/17-m4-m5-report.md).

Conventions:

- External crates are introduced per milestone (see `docs/12-reset-plan.md` §6); M2 added serde/serde_json (`float_roundtrip`), `zip` (deflate), `fluent-bundle`, `unic-langid`, `thiserror`; M4 added winit/glutin/glow/egui and the pure-math astro/render crates.
- `#![deny(unsafe_code)]` everywhere except `core-sys` (the FFI boundary), one documented `memmap2` mapping call in `ephem`, and the GL API crates `render`/`app` (documented in `gl_setup.rs`).
- The legacy v1 C tree in `src/`, `Makefile*`, `test/` is frozen (tag `legacy-final`) and deleted at M7; legacy `config/*.json`/`lang/*.lang` remain as migration sources until then.
- Golden baselines live in [`tests/golden/`](../tests/golden/README.md).
