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
mod hud;
mod model;

pub use draw::draw;
pub use model::{
    AssTargetView, Command, EngineModeView, GameHud, NodeView, RebindSlot, RebindTarget,
    ScenarioInfo, Screen, UiModel, WorldEntry, WorldInfo,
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
    "m4_plan",
    "m4_nodes",
    "m4_no_nodes",
    "m4_add_node",
    "m4_delete_node",
    "m4_warp_to_node",
    "m4_execute",
    "m4_speed",
    "m4_altitude",
    "m4_skin_temp",
    "m4_dv_used",
    "m4_apoapsis",
    "m4_periapsis",
    "m4_an",
    "m4_dn",
    "m4_central",
    "m4_prediction",
    "m4_pred_ready",
    "m4_pred_waiting",
    "m4_pred_horizon",
    "m4_impact",
    "m4_frame",
    "m4_warp",
    "m4_paused",
    "m4_warp_up",
    "m4_warp_down",
    "m4_pause",
    "m4_resume",
    "m4_throttle",
    "m4_rcs",
    "m4_burn_time",
    "m4_dv_tnb",
    "m4_t",
    "m4_n",
    "m4_b",
    "m4_back_title",
    "m4_dead",
    "m4_engine",
    "m4_seconds",
    "m4_km",
    "m4_mps",
    "m4_follow",
    "m57_ass",
    "m57_main",
    "m57_rcs",
    "m57_target",
    "m57_off",
    "m57_prograde",
    "m57_retrograde",
    "m57_normal_plus",
    "m57_normal_minus",
    "m57_radial_plus",
    "m57_radial_minus",
    "m57_node",
    "m57_execute",
    "m57_burn",
    "m57_dv_left",
    "m57_ignition",
    "m57_rcs_axes",
    "m57_rcs_frame",
    "m57_no_direction",
];

pub const CRATE: &str = "principia-ui";

#[cfg(test)]
mod tests;
