//! Plain-text data: JSON config/settings, zip saves + JSONL history, Fluent i18n.
//!
//! Part of M2 (see `docs/12-reset-plan.md` §6).  All on-disk state is plain
//! text; the only container is a standard ZIP (deflate) for world saves, with
//! no encryption or obfuscation (D003).
//!
//! Layout convention (during the v2 migration, see D019):
//!
//! ```text
//! <data-root>/config/v2/scenario.json   scenario
//! <data-root>/config/v2/bodies.json     body catalog
//! <data-root>/config/v2/settings.json   settings template
//! <data-root>/lang/en-US.ftl            canonical strings
//! <data-root>/lang/ru-RU.ftl            translation (fallback: en-US)
//! <data-root>/saves/<world-id>.pwz      world archive (ZIP)
//! ```
//!
//! All paths inside the config (`kernels`, `bodies`) are resolved relative to
//! the **data root**, not the config file.

#![deny(unsafe_code)]

pub mod config;
pub mod error;
pub mod i18n;
pub mod save;

pub use config::{
    Atmosphere, Bodies, Body, BodyType, GravityModel, HotkeyBinding, IntegratorConfig, Scenario,
    Settings, ShipDef, State, ViewConfig, DATA_FORMAT_VERSION,
};
pub use error::DataError;
pub use i18n::I18n;
pub use save::{
    CameraSave, History, HistoryPoint, KernelRef, PlanNodeSave, SaveManifest, SaveState, Savepoint,
    SAVE_FORMAT_VERSION,
};

pub const CRATE: &str = "principia-data";
