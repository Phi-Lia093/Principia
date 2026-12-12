//! Pure UI model: navigation, world/savepoint lists, settings draft, rebinding.

use std::path::{Path, PathBuf};

use principia_data::save::{list_worlds, world_summary};
use principia_data::{I18n, Settings};

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum Screen {
    Title,
    NewWorld,
    LoadWorld,
    Saves,
    Settings,
    InGame,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RebindSlot {
    Primary,
    Secondary,
}

#[derive(Clone, Debug, PartialEq, Eq)]
pub struct RebindTarget {
    pub action: String,
    pub slot: RebindSlot,
}

#[derive(Clone, Debug)]
pub enum Command {
    Quit,
    Back,
    StartNewWorld,
    OpenSaves,
    LoadSavepoint { world: PathBuf, slot: String },
    DeleteWorld(PathBuf),
    RenameWorld { path: PathBuf, name: String },
    SetLanguage(String),
    SaveSettings(Settings),
    /* M4/M5 in-game */
    WarpUp,
    WarpDown,
    TogglePause,
    AddNode,
    RemoveNode(usize),
    SelectNode(usize),
    SetNodeDv { index: usize, dv_tnb: [f64; 3] },
    SetNodeTime { index: usize, burn_time: f64 },
    WarpToNext,
    SetFrame(String),
    SetThrottle(f64),
    ToggleEngineMode,
    SetAssTarget(AssTargetView),
    SetRcsAxis { axis: usize, pressed: bool },
    SetRcsFrameDisplay(bool),
    ExecuteNode,
    SetPredictionHorizon(f64),
    SetHistoryCap(usize),
    ToggleTrackShip,
    BackToTitle,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum AssTargetView {
    #[default]
    Off,
    Prograde,
    Retrograde,
    NormalPlus,
    NormalMinus,
    RadialPlus,
    RadialMinus,
    Node,
}

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub enum EngineModeView {
    #[default]
    Main,
    Rcs,
}

impl AssTargetView {
    pub fn label(self, i18n: &I18n) -> String {
        match self {
            Self::Off => i18n.text("m57_off"),
            Self::Prograde => i18n.text("m57_prograde"),
            Self::Retrograde => i18n.text("m57_retrograde"),
            Self::NormalPlus => i18n.text("m57_normal_plus"),
            Self::NormalMinus => i18n.text("m57_normal_minus"),
            Self::RadialPlus => i18n.text("m57_radial_plus"),
            Self::RadialMinus => i18n.text("m57_radial_minus"),
            Self::Node => i18n.text("m57_node"),
        }
    }
}

#[derive(Clone, Debug, Default)]
pub struct NodeView {
    pub burn_time: f64,
    pub dv_tnb: [f64; 3],
    pub executed: bool,
    pub resolved_dv: [f64; 3],
}

#[derive(Clone, Debug)]
pub struct GameHud {
    pub time: f64,
    pub warp_rate: f64,
    pub paused: bool,
    pub speed: f64,
    pub altitude: f64,
    pub skin_temp: f64,
    pub dv_used: f64,
    pub central_name: String,
    pub ap_radius: f64,
    pub pe_radius: f64,
    pub an_deg: f64,
    pub dn_deg: f64,
    pub nodes: Vec<NodeView>,
    pub selected: Option<usize>,
    pub frame: String,
    pub frames: Vec<String>,
    pub prediction_ready: bool,
    pub prediction_horizon: f64,
    pub impact: Option<String>,
    pub dead: bool,
    pub throttle: f64,
    pub engine_accel: f64,
    pub engine_mode: EngineModeView,
    pub ass_target: AssTargetView,
    pub ass_dir: [f64; 3],
    pub ass_dir_valid: bool,
    pub auto_burn: bool,
    pub burn_dv_left: f64,
    pub burn_progress: f64,
    pub ignition_in: f64,
    pub rcs_axes: [bool; 6],
    pub rcs_frame_display: bool,
    pub rcs_frame_name: String,
    pub rcs: bool,
    pub track_ship: bool,
    pub status: String,
    pub semi_major: f64,
    pub eccentricity: f64,
    pub inclination: f64,
    pub period: f64,
    pub argp_deg: f64,
    pub raan_deg: f64,
    pub body_names: Vec<String>,
    pub history_cap: usize,
    pub prediction_setting: f64,
}

#[derive(Clone, Debug)]
pub struct GameWindows {
    pub main: bool,
    pub flight_plan: bool,
    pub ass: bool,
    pub orbit: bool,
    pub frame: bool,
}

impl Default for GameWindows {
    fn default() -> Self {
        Self {
            main: false,
            flight_plan: true,
            ass: true,
            orbit: false,
            frame: false,
        }
    }
}

impl Default for GameHud {
    fn default() -> Self {
        Self {
            time: 0.0,
            warp_rate: 0.0,
            paused: true,
            speed: 0.0,
            altitude: 0.0,
            skin_temp: 293.15,
            dv_used: 0.0,
            central_name: String::new(),
            ap_radius: 0.0,
            pe_radius: 0.0,
            an_deg: 0.0,
            dn_deg: 0.0,
            nodes: Vec::new(),
            selected: None,
            frame: "HCI".to_string(),
            frames: Vec::new(),
            prediction_ready: false,
            prediction_horizon: 0.0,
            impact: None,
            dead: false,
            throttle: 0.0,
            engine_accel: 0.0,
            engine_mode: EngineModeView::Main,
            ass_target: AssTargetView::Off,
            ass_dir: [0.0; 3],
            ass_dir_valid: false,
            auto_burn: false,
            burn_dv_left: 0.0,
            burn_progress: 0.0,
            ignition_in: 0.0,
            rcs_axes: [false; 6],
            rcs_frame_display: false,
            rcs_frame_name: String::new(),
            rcs: false,
            track_ship: false,
            status: String::new(),
            semi_major: 0.0,
            eccentricity: 0.0,
            inclination: 0.0,
            period: 0.0,
            argp_deg: 0.0,
            raan_deg: 0.0,
            body_names: Vec::new(),
            history_cap: 0,
            prediction_setting: 0.0,
        }
    }
}

#[derive(Clone, Debug, Default)]
pub struct ScenarioInfo {
    pub name: String,
    pub bodies: usize,
    pub kernels: usize,
}

#[derive(Clone, Debug, Default)]
pub struct WorldInfo {
    pub name: String,
    pub sim_time: f64,
    pub bodies: usize,
    pub ship_body: i32,
}

#[derive(Clone, Debug)]
pub struct WorldEntry {
    pub path: PathBuf,
    pub name: String,
    pub savepoints: Vec<String>,
}

#[derive(Clone, Debug)]
pub struct StatusMessage {
    pub key: String,
    pub detail: String,
}

pub struct UiModel {
    pub screen: Screen,
    /// Settings draft edited by the Settings screen; persisted on Save.
    pub settings: Settings,
    pub languages: Vec<String>,
    pub scenario: Option<ScenarioInfo>,
    pub worlds: Vec<WorldEntry>,
    pub selected_world: Option<usize>,
    pub selected_savepoint: Option<usize>,
    pub rebinding: Option<RebindTarget>,
    pub rename_draft: String,
    pub status: Option<StatusMessage>,
    pub world_info: Option<WorldInfo>,
    pub game: GameHud,
    pub windows: GameWindows,
    saves_dir: PathBuf,
}

impl UiModel {
    pub fn new(settings: Settings, languages: Vec<String>, saves_dir: PathBuf) -> Self {
        let rename_draft = String::new();
        Self {
            screen: Screen::Title,
            settings,
            languages,
            scenario: None,
            worlds: Vec::new(),
            selected_world: None,
            selected_savepoint: None,
            rebinding: None,
            rename_draft,
            status: None,
            world_info: None,
            game: GameHud::default(),
            windows: GameWindows::default(),
            saves_dir,
        }
    }

    pub fn saves_dir(&self) -> &Path {
        &self.saves_dir
    }

    pub fn set_scenario(&mut self, info: ScenarioInfo) {
        self.scenario = Some(info);
    }

    pub fn set_status(&mut self, key: &str, detail: impl Into<String>) {
        self.status = Some(StatusMessage {
            key: key.to_string(),
            detail: detail.into(),
        });
    }

    pub fn clear_status(&mut self) {
        self.status = None;
    }

    pub fn set_language(&mut self, language: String) {
        self.settings.language = language;
    }

    /// Re-read the saves directory.  Unreadable archives are reported and
    /// skipped rather than aborting the screen.
    pub fn refresh_worlds(&mut self) {
        self.worlds.clear();
        self.selected_world = None;
        self.selected_savepoint = None;
        let paths = match list_worlds(&self.saves_dir) {
            Ok(p) => p,
            Err(e) => {
                self.set_status("m3_load_failed", format!("saves directory: {e}"));
                return;
            }
        };
        for path in paths {
            match world_summary(&path) {
                Ok(sum) => self.worlds.push(WorldEntry {
                    path,
                    name: sum.manifest.name,
                    savepoints: sum.savepoints,
                }),
                Err(e) => {
                    self.set_status("m3_load_failed", format!("{}: {e}", path.display()));
                }
            }
        }
        self.worlds.sort_by(|a, b| {
            a.name
                .to_lowercase()
                .cmp(&b.name.to_lowercase())
                .then_with(|| a.path.cmp(&b.path))
        });
    }

    pub fn open_new_world(&mut self) {
        self.screen = Screen::NewWorld;
    }

    pub fn open_load_world(&mut self) {
        self.refresh_worlds();
        self.screen = Screen::LoadWorld;
    }

    pub fn open_settings(&mut self) {
        self.screen = Screen::Settings;
    }

    pub fn select_world(&mut self, index: usize) {
        if index < self.worlds.len() {
            self.selected_world = Some(index);
            self.selected_savepoint = None;
            self.rename_draft = self.worlds[index].name.clone();
        }
    }

    /// Read the selected world's savepoints and show the Saves screen.
    pub fn open_saves(&mut self) {
        let Some(idx) = self.selected_world else {
            self.set_status("m3_no_selection", "");
            return;
        };
        let Some(world) = self.worlds.get(idx).cloned() else {
            self.selected_world = None;
            return;
        };
        match world_summary(&world.path) {
            Ok(sum) => {
                if let Some(w) = self.worlds.get_mut(idx) {
                    w.savepoints = sum.savepoints.clone();
                }
                self.selected_savepoint = if sum.savepoints.is_empty() {
                    None
                } else {
                    Some(0)
                };
                self.screen = Screen::Saves;
            }
            Err(e) => self.set_status("m3_load_failed", format!("{e}")),
        }
    }

    pub fn select_savepoint(&mut self, index: usize) {
        let Some(w) = self.selected_world.and_then(|i| self.worlds.get(i)) else {
            return;
        };
        if index < w.savepoints.len() {
            self.selected_savepoint = Some(index);
        }
    }

    pub fn selected_world_entry(&self) -> Option<&WorldEntry> {
        self.selected_world.and_then(|i| self.worlds.get(i))
    }

    pub fn selected_savepoint_name(&self) -> Option<&str> {
        let w = self.selected_world_entry()?;
        let i = self.selected_savepoint?;
        w.savepoints.get(i).map(String::as_str)
    }

    pub fn remove_world(&mut self, path: &Path) {
        self.refresh_worlds();
        self.selected_world = self.worlds.iter().position(|w| w.path == path);
        if self.selected_world.is_none() {
            self.selected_savepoint = None;
        }
    }

    /// Navigate back.  Leaving Settings discards the draft and restores the
    /// persisted settings passed by the application.
    pub fn go_back(&mut self, persisted: &Settings) {
        self.screen = match self.screen {
            Screen::Title => Screen::Title,
            Screen::NewWorld | Screen::LoadWorld => Screen::Title,
            Screen::Saves => Screen::LoadWorld,
            Screen::Settings => {
                self.settings = persisted.clone();
                Screen::Title
            }
            Screen::InGame => Screen::Title,
        };
        self.rebinding = None;
        self.clear_status();
    }

    pub fn begin_rebind(&mut self, action: &str, slot: RebindSlot) {
        self.rebinding = Some(RebindTarget {
            action: action.to_string(),
            slot,
        });
    }

    /// Apply a captured key name to the pending rebind target.
    pub fn apply_rebind_key(&mut self, key: &str) -> bool {
        let Some(target) = self.rebinding.take() else {
            return false;
        };
        if key.trim().is_empty() {
            return false;
        }
        if let Some(binding) = self.settings.hotkeys.get_mut(&target.action) {
            match target.slot {
                RebindSlot::Primary => binding.primary = key.to_string(),
                RebindSlot::Secondary => binding.secondary = Some(key.to_string()),
            }
            true
        } else {
            false
        }
    }

    pub fn set_in_game(&mut self, info: WorldInfo) {
        self.world_info = Some(info);
        self.game = GameHud::default();
        self.windows = GameWindows::default();
        self.screen = Screen::InGame;
    }

    pub fn in_game_info(&self) -> Option<&WorldInfo> {
        self.world_info.as_ref()
    }
}
