# Principia v2 crates

M0 skeleton mapping (authoritative plan: [`docs/12-reset-plan.md`](../docs/12-reset-plan.md)):

| crate | role | milestone |
|---|---|---|
| `core-sys` | C11 kernel + FFI (`build.rs`, `cc`, hand-written `#[repr(C)]`); only place with `unsafe` | ✅ M1 |
| `core` | safe Rust wrapper: `World`/`Sim` (Arc lifetime, `CoreError`) | ✅ M1 |
| `ephem` | SPK/DAF parsing (`memmap2`) → segment descriptors; Rust validation evaluator | ✅ M1 |
| `astro` | orbitals, frames, Lagrange, apsides (pure math, no GL) | M4 |
| `sim` | world loading + single-ship session; prediction worker/plans/trails later | ✅ M2（基础） |
| `data` | JSON config/settings, zip saves + JSONL history, Fluent i18n | ✅ M2 |
| `render` | glow GL 3.3 renderer: spheres, trails, atmosphere, screenshots | M4 |
| `ui` | egui screens/panels/HUD overlay; pure model + commands | ✅ M3 |
| `app` | binary: winit/glutin/glow/egui shell, settings, screenshots | ✅ M3 |
| `xtask` | `gen-config`/`i18n-import`/`validate` (M2), `package` (M6) | ✅ M2 |

M3 status: the egui shell, settings/hotkeys/i18n and world-management screens are in place; renderer/HUD arrive in M4. See [`docs/16-m3-report.md`](../docs/16-m3-report.md).

Conventions:

- External crates are introduced per milestone (see `docs/12-reset-plan.md` §6); M2 added serde/serde_json (`float_roundtrip`), `zip` (deflate), `fluent-bundle`, `unic-langid`, `thiserror`.
- `#![deny(unsafe_code)]` everywhere except `core-sys` (the FFI boundary) and one documented `memmap2` mapping call in `ephem`.
- The legacy v1 C tree in `src/`, `Makefile*`, `test/` is frozen (tag `legacy-final`) and deleted at M7; legacy `config/*.json`/`lang/*.lang` remain as migration sources until then.
- Golden baselines live in [`tests/golden/`](../tests/golden/README.md).
