//! v2 configuration schema (plain JSON) and loading.
//!
//! - `scenario.json`: the run (G, epoch, kernels, integrator, view defaults,
//!   the single ship).  All `kernels` / `bodies` paths are relative to the
//!   data root.
//! - `bodies.json`: the body catalog (mass/gravity/atmosphere; every body is
//!   ephemeris-driven, D006).
//! - `settings.json`: the external, user-editable settings file (window,
//!   camera, trail budgets, language, hotkeys).

// Validation deliberately uses negated comparisons so NaN is rejected too.
#![allow(clippy::neg_cmp_op_on_partial_ord)]

use std::collections::{BTreeMap, HashSet};
use std::path::{Path, PathBuf};

use serde::{Deserialize, Serialize};

use crate::error::{DataError, DataResult};

pub const DATA_FORMAT_VERSION: u32 = 2;

/* ------------------------------------------------------------------ */
/* Scenario                                                            */
/* ------------------------------------------------------------------ */

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Scenario {
    pub format_version: u32,
    #[serde(default)]
    pub name: String,
    #[serde(rename = "g")]
    pub g: f64,
    pub epoch_jd: f64,
    pub kernels: Vec<String>,
    pub bodies: String,
    #[serde(default)]
    pub integrator: IntegratorConfig,
    #[serde(default)]
    pub view: ViewConfig,
    #[serde(default)]
    pub ship: ShipDef,
}

#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq)]
pub struct State {
    pub pos: [f64; 3],
    pub vel: [f64; 3],
}

impl Default for State {
    fn default() -> Self {
        Self {
            pos: [0.0; 3],
            vel: [0.0; 3],
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct IntegratorConfig {
    #[serde(default = "d_rtol")]
    pub rtol: f64,
    #[serde(default = "d_atol_pos")]
    pub atol_pos: f64,
    #[serde(default = "d_atol_vel")]
    pub atol_vel: f64,
    #[serde(default = "d_h_initial")]
    pub h_initial: f64,
    #[serde(default = "d_h_max")]
    pub h_max: f64,
    #[serde(default = "d_max_steps")]
    pub max_steps: i32,
    #[serde(default)]
    pub h_max_local: bool,
    #[serde(default)]
    pub h_max_local_live: bool,
}

fn d_rtol() -> f64 {
    1e-10
}
fn d_atol_pos() -> f64 {
    1.0
}
fn d_atol_vel() -> f64 {
    1e-3
}
fn d_h_initial() -> f64 {
    60.0
}
fn d_h_max() -> f64 {
    100.0
}
fn d_max_steps() -> i32 {
    2_000_000
}

impl Default for IntegratorConfig {
    fn default() -> Self {
        Self {
            rtol: d_rtol(),
            atol_pos: d_atol_pos(),
            atol_vel: d_atol_vel(),
            h_initial: d_h_initial(),
            h_max: d_h_max(),
            max_steps: d_max_steps(),
            h_max_local: false,
            h_max_local_live: true,
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ViewConfig {
    #[serde(default = "d_horizon")]
    pub prediction_horizon_s: f64,
    #[serde(default = "d_cache_mult")]
    pub prediction_cache_mult: f64,
    #[serde(default = "d_warp_rates")]
    pub warp_rates: Vec<f64>,
    #[serde(default = "d_dv_increment")]
    pub dv_increment: f64,
    #[serde(default = "d_default_frame")]
    pub default_frame: String,
    #[serde(default = "d_burn_warp_max")]
    pub burn_warp_max: f64,
}

fn d_horizon() -> f64 {
    90.0 * 86400.0
}
fn d_cache_mult() -> f64 {
    4.0
}
fn d_warp_rates() -> Vec<f64> {
    vec![
        0.0,
        1.0,
        10.0,
        100.0,
        1000.0,
        10000.0,
        100000.0,
        1_000_000.0,
        10_000_000.0,
    ]
}
fn d_dv_increment() -> f64 {
    1000.0
}
fn d_default_frame() -> String {
    "HCI".to_string()
}
fn d_burn_warp_max() -> f64 {
    10.0
}

impl Default for ViewConfig {
    fn default() -> Self {
        Self {
            prediction_horizon_s: d_horizon(),
            prediction_cache_mult: d_cache_mult(),
            warp_rates: d_warp_rates(),
            dv_increment: d_dv_increment(),
            default_frame: d_default_frame(),
            burn_warp_max: d_burn_warp_max(),
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct ShipDef {
    #[serde(default = "d_ship_name")]
    pub name: String,
    #[serde(default = "d_ship_mass")]
    pub mass: f64,
    #[serde(default = "d_ship_radius")]
    pub radius: f64,
    #[serde(default = "d_color")]
    pub color: [f64; 3],
    #[serde(default)]
    pub thrust: f64,
    #[serde(default)]
    pub isp: f64,
    #[serde(default)]
    pub fuel: f64,
    #[serde(default)]
    pub rcs_thrust: f64,
    #[serde(default)]
    pub torque: f64,
    #[serde(default)]
    pub drag_cd: f64,
    #[serde(default)]
    pub max_skin_temp: f64,
    #[serde(default)]
    pub pos: [f64; 3],
    #[serde(default)]
    pub vel: [f64; 3],
}

fn d_ship_name() -> String {
    "Ship".to_string()
}
fn d_ship_mass() -> f64 {
    5000.0
}
fn d_ship_radius() -> f64 {
    2.0
}
fn d_color() -> [f64; 3] {
    [0.7, 0.7, 0.7]
}

impl Default for ShipDef {
    fn default() -> Self {
        Self {
            name: d_ship_name(),
            mass: d_ship_mass(),
            radius: d_ship_radius(),
            color: d_color(),
            thrust: 0.0,
            isp: 0.0,
            fuel: 0.0,
            rcs_thrust: 0.0,
            torque: 0.0,
            drag_cd: 0.0,
            max_skin_temp: 0.0,
            pos: [0.0; 3],
            vel: [0.0; 3],
        }
    }
}

impl ShipDef {
    pub fn initial_state(&self) -> State {
        State {
            pos: self.pos,
            vel: self.vel,
        }
    }
}

impl Scenario {
    /// Read a scenario.  `data_root` is the base for `bodies`/`kernels`
    /// (kept in the signature so callers use one consistent root).
    pub fn load(data_root: &Path, scenario_path: &Path) -> DataResult<Self> {
        let _ = data_root;
        let s: Scenario = read_json(scenario_path)?;
        check_version(s.format_version)?;
        s.validate()?;
        Ok(s)
    }

    pub fn validate(&self) -> DataResult<()> {
        if !(self.g > 0.0) {
            return Err(DataError::invalid("scenario: g must be > 0"));
        }
        if !self.epoch_jd.is_finite() {
            return Err(DataError::invalid("scenario: epoch_jd must be finite"));
        }
        if self.kernels.is_empty() {
            return Err(DataError::invalid(
                "scenario: at least one kernel is required",
            ));
        }
        if self.bodies.trim().is_empty() {
            return Err(DataError::invalid("scenario: bodies file is required"));
        }
        if !(self.ship.mass > 0.0) || !(self.ship.radius > 0.0) {
            return Err(DataError::invalid("scenario: ship mass/radius must be > 0"));
        }
        let c = &self.integrator;
        if !(c.rtol > 0.0) || !(c.atol_pos > 0.0) || !(c.atol_vel > 0.0) {
            return Err(DataError::invalid(
                "scenario: integrator tolerances must be > 0",
            ));
        }
        if !(c.h_initial > 0.0) || !(c.h_max >= 0.0) || c.max_steps <= 0 {
            return Err(DataError::invalid(
                "scenario: invalid integrator step config",
            ));
        }
        if self.view.warp_rates.is_empty() {
            return Err(DataError::invalid("scenario: view.warp_rates is empty"));
        }
        Ok(())
    }

    pub fn bodies_path(&self, data_root: &Path) -> PathBuf {
        data_root.join(&self.bodies)
    }

    pub fn kernel_paths(&self, data_root: &Path) -> Vec<PathBuf> {
        self.kernels.iter().map(|k| data_root.join(k)).collect()
    }

    /// Sim seconds -> TDB seconds past J2000 (the SPK time basis).
    pub fn sim_to_tdb(&self, t: f64) -> f64 {
        (self.epoch_jd - 2451545.0) * 86400.0 + t
    }

    pub fn load_bodies(&self, data_root: &Path) -> DataResult<Bodies> {
        Bodies::load(&self.bodies_path(data_root))
    }
}

/* ------------------------------------------------------------------ */
/* Bodies                                                              */
/* ------------------------------------------------------------------ */

#[derive(Debug, Clone, Copy, Serialize, Deserialize, PartialEq, Eq)]
#[serde(rename_all = "lowercase")]
pub enum BodyType {
    Planet,
    Star,
}

#[derive(Debug, Clone, Default, Serialize, Deserialize)]
pub struct Atmosphere {
    #[serde(default)]
    pub surface_density: f64,
    #[serde(default)]
    pub scale_height: f64,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct GravityModel {
    pub nmax: i32,
    pub ref_radius: f64,
    pub pole_ra_deg: f64,
    pub pole_dec_deg: f64,
    pub ref_angle_deg: f64,
    pub spin_deg_per_day: f64,
    pub ref_epoch_jd: f64,
    /// Fully-normalized C/S coefficients, interleaved `[C0,S0,C1,S1,...]` in
    /// triangular order for n >= 2 (identical to the legacy layout).
    pub harmonics: Vec<f64>,
}

impl GravityModel {
    pub fn coefficient_count(&self) -> usize {
        let n = self.nmax.max(0) as usize;
        if n < 2 {
            0
        } else {
            (n + 1) * (n + 2) / 2 - 3
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Body {
    pub name: String,
    #[serde(rename = "type")]
    pub kind: BodyType,
    #[serde(default)]
    pub parent: Option<String>,
    pub naif_id: i32,
    pub mass: f64,
    pub radius: f64,
    #[serde(default)]
    pub gm: f64,
    #[serde(default = "d_color")]
    pub color: [f64; 3],
    #[serde(default)]
    pub atmosphere: Atmosphere,
    #[serde(default)]
    pub gravity: Option<GravityModel>,
    /// Initial state (mostly for validation/tests; the ephemeris supplies the
    /// runtime state).
    #[serde(default)]
    pub state: Option<State>,
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Bodies {
    pub format_version: u32,
    pub bodies: Vec<Body>,
}

impl Bodies {
    pub fn load(path: &Path) -> DataResult<Self> {
        let b: Bodies = read_json(path)?;
        check_version(b.format_version)?;
        b.validate()?;
        Ok(b)
    }

    pub fn validate(&self) -> DataResult<()> {
        if self.bodies.is_empty() {
            return Err(DataError::invalid("bodies: empty catalog"));
        }
        let mut names = HashSet::new();
        let mut naifs = HashSet::new();
        for b in &self.bodies {
            if b.name.trim().is_empty() {
                return Err(DataError::invalid("bodies: empty name"));
            }
            if !names.insert(b.name.as_str()) {
                return Err(DataError::invalid(format!(
                    "bodies: duplicate name {}",
                    b.name
                )));
            }
            if b.naif_id < 0 {
                return Err(DataError::invalid(format!(
                    "bodies: {} has no NAIF id (D006: no fallback)",
                    b.name
                )));
            }
            if !naifs.insert(b.naif_id) {
                return Err(DataError::invalid(format!(
                    "bodies: duplicate NAIF id {}",
                    b.naif_id
                )));
            }
            if !(b.mass > 0.0) || !(b.radius > 0.0) {
                return Err(DataError::invalid(format!(
                    "bodies: {} mass/radius must be > 0",
                    b.name
                )));
            }
            if !(b.gm >= 0.0) {
                return Err(DataError::invalid(format!("bodies: {} gm < 0", b.name)));
            }
            if let Some(g) = &b.gravity {
                if g.nmax < 2 {
                    return Err(DataError::invalid(format!(
                        "bodies: {} gravity nmax < 2",
                        b.name
                    )));
                }
                let need = g.coefficient_count();
                if g.harmonics.len() < 2 * need {
                    return Err(DataError::invalid(format!(
                        "bodies: {} harmonics has {} values, need {}",
                        b.name,
                        g.harmonics.len(),
                        2 * need
                    )));
                }
                if !(g.ref_radius > 0.0) {
                    return Err(DataError::invalid(format!(
                        "bodies: {} gravity ref_radius must be > 0",
                        b.name
                    )));
                }
            }
        }
        for b in &self.bodies {
            if let Some(parent) = &b.parent {
                if !parent.is_empty() && !names.contains(parent.as_str()) {
                    return Err(DataError::invalid(format!(
                        "bodies: {} parent {} is not in the catalog",
                        b.name, parent
                    )));
                }
            }
        }
        Ok(())
    }

    pub fn by_name(&self, name: &str) -> Option<&Body> {
        self.bodies.iter().find(|b| b.name == name)
    }
}

/* ------------------------------------------------------------------ */
/* Settings (external, user-editable)                                  */
/* ------------------------------------------------------------------ */

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct Settings {
    #[serde(default = "d_version")]
    pub format_version: u32,
    #[serde(default = "d_language")]
    pub language: String,
    #[serde(default)]
    pub window: WindowSettings,
    #[serde(default)]
    pub camera: CameraSettings,
    #[serde(default)]
    pub trails: TrailSettings,
    #[serde(default)]
    pub ui: UiSettings,
    #[serde(default = "default_hotkeys")]
    pub hotkeys: BTreeMap<String, HotkeyBinding>,
}

fn d_language() -> String {
    "en-US".to_string()
}

fn d_version() -> u32 {
    DATA_FORMAT_VERSION
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct WindowSettings {
    #[serde(default = "d_window_title")]
    pub title: String,
    #[serde(default = "d_window_w")]
    pub width: u32,
    #[serde(default = "d_window_h")]
    pub height: u32,
}
fn d_window_title() -> String {
    "Principia".to_string()
}
fn d_window_w() -> u32 {
    1280
}
fn d_window_h() -> u32 {
    800
}
impl Default for WindowSettings {
    fn default() -> Self {
        Self {
            title: d_window_title(),
            width: d_window_w(),
            height: d_window_h(),
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct CameraSettings {
    #[serde(default = "d_fovy")]
    pub fovy_deg: f64,
    #[serde(default = "d_yaw")]
    pub yaw: f64,
    #[serde(default = "d_pitch")]
    pub pitch: f64,
    #[serde(default = "d_dist_min")]
    pub dist_min: f64,
    #[serde(default = "d_dist_max")]
    pub dist_max: f64,
}
fn d_fovy() -> f64 {
    45.0
}
fn d_yaw() -> f64 {
    0.6
}
fn d_pitch() -> f64 {
    0.95
}
fn d_dist_min() -> f64 {
    500.0
}
fn d_dist_max() -> f64 {
    1e16
}
impl Default for CameraSettings {
    fn default() -> Self {
        Self {
            fovy_deg: d_fovy(),
            yaw: d_yaw(),
            pitch: d_pitch(),
            dist_min: d_dist_min(),
            dist_max: d_dist_max(),
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct TrailSettings {
    #[serde(default = "d_history_cap")]
    pub history_cap: i32,
    #[serde(default = "d_pred_cap_total")]
    pub prediction_cap_total: i32,
    #[serde(default = "d_pred_cap_min")]
    pub prediction_cap_min: i32,
}
fn d_history_cap() -> i32 {
    16384
}
fn d_pred_cap_total() -> i32 {
    458752
}
fn d_pred_cap_min() -> i32 {
    8192
}
impl Default for TrailSettings {
    fn default() -> Self {
        Self {
            history_cap: d_history_cap(),
            prediction_cap_total: d_pred_cap_total(),
            prediction_cap_min: d_pred_cap_min(),
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct UiSettings {
    #[serde(default = "d_history_seconds")]
    pub history_seconds: f64,
    #[serde(default = "d_fire_predict_seconds")]
    pub fire_predict_seconds: f64,
    #[serde(default = "d_show_orbit_labels")]
    pub show_orbit_labels: bool,
}
fn d_history_seconds() -> f64 {
    86400.0
}
fn d_fire_predict_seconds() -> f64 {
    86400.0
}
fn d_show_orbit_labels() -> bool {
    true
}
impl Default for UiSettings {
    fn default() -> Self {
        Self {
            history_seconds: d_history_seconds(),
            fire_predict_seconds: d_fire_predict_seconds(),
            show_orbit_labels: d_show_orbit_labels(),
        }
    }
}

#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct HotkeyBinding {
    pub primary: String,
    #[serde(default)]
    pub secondary: Option<String>,
}

/// Canonical rebindable actions: (action id, default primary, default secondary).
/// M3 maps these names to the winit key codes.
pub const HOTKEY_ACTIONS: &[(&str, &str, Option<&str>)] = &[
    ("rcs_fwd", "W", None),
    ("rcs_back", "S", None),
    ("rcs_left", "A", None),
    ("rcs_right", "D", None),
    ("rcs_up", "Shift", None),
    ("rcs_down", "Ctrl", None),
    ("mode_toggle", "R", None),
    ("warp_up", ">", Some("Right")),
    ("warp_down", "<", Some("Left")),
    ("panel_main", "M", None),
    ("pause", "Escape", None),
    ("throttle_max", "Z", None),
    ("throttle_cut", "X", None),
    ("quick_save", "F5", None),
    ("quick_load", "F9", None),
    ("menu_back", "Escape", None),
    ("chal_prev", "Left", Some("<")),
    ("chal_next", "Right", Some(">")),
];

pub fn default_hotkeys() -> BTreeMap<String, HotkeyBinding> {
    HOTKEY_ACTIONS
        .iter()
        .map(|(id, primary, secondary)| {
            (
                (*id).to_string(),
                HotkeyBinding {
                    primary: (*primary).to_string(),
                    secondary: secondary.map(str::to_string),
                },
            )
        })
        .collect()
}

impl Default for Settings {
    fn default() -> Self {
        let mut hotkeys = BTreeMap::new();
        hotkeys.extend(default_hotkeys());
        Self {
            format_version: DATA_FORMAT_VERSION,
            language: d_language(),
            window: WindowSettings::default(),
            camera: CameraSettings::default(),
            trails: TrailSettings::default(),
            ui: UiSettings::default(),
            hotkeys,
        }
    }
}

impl Settings {
    /// Load the external settings file; a missing file yields defaults (the
    /// file is generated on first save).
    pub fn load_or_default(path: &Path) -> DataResult<Self> {
        if !path.exists() {
            return Ok(Self::default());
        }
        let s: Settings = read_json(path)?;
        check_version(s.format_version)?;
        s.validate()?;
        Ok(s)
    }

    pub fn validate(&self) -> DataResult<()> {
        if self.language.trim().is_empty() {
            return Err(DataError::invalid("settings: language is empty"));
        }
        if !(self.camera.fovy_deg > 0.0) || !(self.camera.dist_min > 0.0) {
            return Err(DataError::invalid("settings: invalid camera"));
        }
        if self.trails.history_cap <= 0 || self.trails.prediction_cap_total <= 0 {
            return Err(DataError::invalid("settings: invalid trail budgets"));
        }
        if !(self.ui.history_seconds > 0.0) {
            return Err(DataError::invalid("settings: invalid ui history window"));
        }
        Ok(())
    }

    /// Write pretty JSON (plain text, deterministic field order).
    pub fn save(&self, path: &Path) -> DataResult<()> {
        let text = serde_json::to_string_pretty(self).map_err(|e| DataError::json(path, e))?;
        std::fs::write(path, text + "\n").map_err(|e| DataError::io(path, e))
    }
}

/* ------------------------------------------------------------------ */
/* Helpers                                                             */
/* ------------------------------------------------------------------ */

fn check_version(found: u32) -> DataResult<()> {
    if found != DATA_FORMAT_VERSION {
        return Err(DataError::Version {
            found,
            expected: DATA_FORMAT_VERSION,
        });
    }
    Ok(())
}

pub fn read_json<T: for<'de> Deserialize<'de>>(path: &Path) -> DataResult<T> {
    let text = std::fs::read_to_string(path).map_err(|e| DataError::io(path, e))?;
    serde_json::from_str(&text).map_err(|e| DataError::json(path, e))
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn defaults_are_valid() {
        Settings::default().validate().unwrap();
        let s = Scenario {
            format_version: DATA_FORMAT_VERSION,
            name: "t".into(),
            g: 6.6743e-11,
            epoch_jd: 2451545.0,
            kernels: vec!["data/de440s.bsp".into()],
            bodies: "config/v2/bodies.json".into(),
            integrator: IntegratorConfig::default(),
            view: ViewConfig::default(),
            ship: ShipDef::default(),
        };
        s.validate().unwrap();
        assert_eq!(s.sim_to_tdb(0.0), 0.0);
    }

    #[test]
    fn version_is_checked() {
        let dir = std::env::temp_dir();
        let p = dir.join(format!("principia_v2_version_{}.json", std::process::id()));
        std::fs::write(&p, "{\"format_version\": 1, \"language\": \"en-US\"}").unwrap();
        let err = Settings::load_or_default(&p).unwrap_err();
        assert!(matches!(err, DataError::Version { .. }));
        let _ = std::fs::remove_file(&p);
    }

    #[test]
    fn hotkey_defaults_cover_actions() {
        let h = default_hotkeys();
        assert_eq!(h.len(), HOTKEY_ACTIONS.len());
        assert_eq!(h["warp_up"].primary, ">");
        assert_eq!(h["warp_up"].secondary.as_deref(), Some("Right"));
    }
}
