//! v2 UI skeleton (M3): screen state machine + egui screens.
//!
//! The UI is split into a pure model ([`UiModel`]) and an immediate-mode
//! `draw` function.  The model owns navigation, settings draft, world/savepoint
//! lists and rebinding state; `draw` only reads the model and emits
//! [`Command`]s for the application shell to execute (load a simulation, save
//! settings, delete a world, ...).  This keeps the model unit-testable without
//! a window or GL context.
//!
//! Screens (docs/12 M3): Title, NewWorld, LoadWorld, Saves, Settings, InGame.

#![deny(unsafe_code)]

mod draw;
mod model;

pub use draw::draw;
pub use model::{
    Command, RebindSlot, RebindTarget, ScenarioInfo, Screen, UiModel, WorldEntry, WorldInfo,
};

/// Every UI string key used by this crate; checked by tests against en-US.ftl.
pub const UI_KEYS: &[&str] = &[
    "title_main",
    "m3_subtitle",
    "m3_new_world",
    "m3_load_world",
    "m3_settings",
    "m3_quit",
    "m3_back",
    "m3_start",
    "m3_open",
    "m3_bodies",
    "m3_kernels",
    "m3_scenario",
    "m3_no_worlds",
    "m3_world_name",
    "m3_savepoints",
    "m3_slot",
    "m3_load",
    "m3_delete",
    "m3_rename",
    "m3_apply",
    "m3_language",
    "m3_hotkeys",
    "m3_action",
    "m3_primary",
    "m3_secondary",
    "m3_rebind",
    "m3_press_key",
    "m3_save",
    "m3_in_game",
    "m3_time",
    "m3_ship",
    "m3_no_selection",
    "m3_ready",
    "m3_loading",
    "m3_error",
    "m3_saved",
    "m3_settings_saved",
    "m3_world_deleted",
    "m3_world_renamed",
    "m3_load_failed",
    "m3_worlds",
    "m3_saves_for",
    "m3_double_click_hint",
    "m3_name",
    "m3_cancel",
];

pub const CRATE: &str = "principia-ui";

#[cfg(test)]
mod tests;
