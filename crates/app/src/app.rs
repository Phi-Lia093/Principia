//! winit/glutin/egui application shell (M3).

#![forbid(unsafe_op_in_unsafe_fn)]

use std::error::Error;
use std::path::{Path, PathBuf};
use std::sync::Arc;
use std::time::Instant;

use principia_core::PcShipState;
use principia_data::i18n::available_languages;
use principia_data::save::{read_state, SaveState};
use principia_data::{save, I18n, Scenario, Settings};
use principia_render::{BodyInstance, BodyKind, Marker, OrbitCamera, Renderer, Ring, Scene};
use principia_sim::flight::{Plan, PlanNode};
use principia_sim::Simulation;
use principia_ui::{Command, ScenarioInfo, Screen, UiModel, WorldInfo};
use winit::application::ApplicationHandler;
use winit::event::{ElementState, WindowEvent};
use winit::event_loop::{ActiveEventLoop, ControlFlow, EventLoop};
use winit::keyboard::{Key, NamedKey};
use winit::window::WindowId;

use glow::HasContext;

use crate::game::GameState;
use crate::gl_setup::GlWindow;

const DEFAULT_SCENARIO: &str = "config/v2/scenario.json";

pub struct Args {
    pub data_dir: Option<PathBuf>,
    pub scenario: PathBuf,
    pub screenshot: Option<PathBuf>,
    pub frames: u32,
    pub screen: Option<String>,
    pub language: Option<String>,
    pub demo_node: bool,
    pub frame: Option<String>,
    pub demo_warp: bool,
    pub camera_dist: Option<f64>,
    pub warp_index: Option<usize>,
    pub windows: Option<String>,
}

impl Default for Args {
    fn default() -> Self {
        Self {
            data_dir: None,
            scenario: PathBuf::from(DEFAULT_SCENARIO),
            screenshot: None,
            frames: 3,
            screen: None,
            language: None,
            demo_node: false,
            frame: None,
            demo_warp: false,
            camera_dist: None,
            warp_index: None,
            windows: None,
        }
    }
}

fn usage() {
    println!("principia (M3 UI shell)");
    println!("  --data-dir DIR       data root (default: cwd / executable dir)");
    println!("  --scenario PATH      scenario relative to the data root");
    println!("  --screenshot PATH    render a few frames and save a PNG (smoke/screenshot test)");
    println!("  --frames N           frames before the screenshot (default 3)");
    println!("  --screen NAME        title|new|load|settings|saves|ingame (screenshot/staging)");
    println!("  --language CODE      override UI language for this run (staging)");
    println!("  --camera-dist M      staging: set orbit camera distance in metres");
    println!("  --warp-index N       staging: start at warp-rate index N");
    println!("  --windows LIST       staging: open main,flight_plan,ass,orbit,frame");
    println!("  --help");
    println!("  --help");
}

pub fn parse_args() -> Result<Option<Args>, Box<dyn Error>> {
    let mut args = Args::default();
    let mut it = std::env::args().skip(1);
    while let Some(a) = it.next() {
        match a.as_str() {
            "--data-dir" => {
                args.data_dir = Some(PathBuf::from(it.next().ok_or("--data-dir needs a value")?))
            }
            "--scenario" => {
                args.scenario = PathBuf::from(it.next().ok_or("--scenario needs a value")?)
            }
            "--screenshot" => {
                args.screenshot = Some(PathBuf::from(
                    it.next().ok_or("--screenshot needs a value")?,
                ))
            }
            "--screen" => args.screen = Some(it.next().ok_or("--screen needs a value")?),
            "--language" => args.language = Some(it.next().ok_or("--language needs a value")?),
            "--demo-node" => args.demo_node = true,
            "--frame" => args.frame = Some(it.next().ok_or("--frame needs a value")?),
            "--demo-warp" => args.demo_warp = true,
            "--windows" => args.windows = Some(it.next().ok_or("--windows needs a value")?),
            "--warp-index" => {
                args.warp_index = Some(
                    it.next()
                        .ok_or("--warp-index needs a value")?
                        .parse()
                        .map_err(|_| "--warp-index must be an integer")?,
                )
            }
            "--camera-dist" => {
                args.camera_dist = Some(
                    it.next()
                        .ok_or("--camera-dist needs a value")?
                        .parse()
                        .map_err(|_| "--camera-dist must be a number")?,
                )
            }
            "--frames" => {
                args.frames = it
                    .next()
                    .ok_or("--frames needs a value")?
                    .parse()
                    .map_err(|_| "--frames must be an integer")?
            }
            "--help" | "-h" => {
                usage();
                return Ok(None);
            }
            other => return Err(format!("unknown argument {other} (try --help)").into()),
        }
    }
    Ok(Some(args))
}

fn find_data_root(explicit: Option<PathBuf>) -> PathBuf {
    let is_root = |p: &Path| p.join(DEFAULT_SCENARIO).is_file();
    if let Some(p) = explicit {
        return p;
    }
    if let Ok(cwd) = std::env::current_dir() {
        if is_root(&cwd) {
            return cwd;
        }
        let mut parent = cwd.clone();
        if parent.pop() && is_root(&parent) {
            return parent;
        }
    }
    if let Ok(exe) = std::env::current_exe() {
        let mut dir = exe.parent().map(Path::to_path_buf);
        for _ in 0..3 {
            let Some(d) = dir else { break };
            if is_root(&d) {
                return d;
            }
            dir = d.parent().map(Path::to_path_buf);
        }
    }
    std::env::current_dir().unwrap_or_else(|_| PathBuf::from("."))
}

pub fn run() -> Result<(), Box<dyn Error>> {
    let Some(args) = parse_args()? else {
        return Ok(());
    };
    let data_root = find_data_root(args.data_dir.clone());
    let event_loop = EventLoop::new()?;
    event_loop.set_control_flow(ControlFlow::Poll);
    let mut app = App::new(&data_root, &args)?;
    app.apply_screen(args.screen.as_deref());
    app.apply_language(args.language.as_deref());
    app.apply_demo_node(args.demo_node);
    app.apply_frame(args.frame.as_deref());
    app.apply_demo_warp(args.demo_warp);
    app.apply_camera_dist(args.camera_dist);
    app.apply_warp_index(args.warp_index);
    app.apply_windows(args.windows.as_deref());
    event_loop.run_app(&mut app)?;
    Ok(())
}

struct PendingResize {
    width: u32,
    height: u32,
}

pub struct App {
    data_root: PathBuf,
    scenario_rel: PathBuf,
    settings_path: PathBuf,
    settings: Settings,
    i18n: I18n,
    model: UiModel,
    simulation: Option<Simulation>,
    game: Option<GameState>,
    last_frame: Instant,
    mouse_down: bool,
    last_cursor: Option<(f64, f64)>,
    renderer: Option<Renderer>,
    gl: Option<GlWindow>,
    egui_ctx: egui::Context,
    screenshot: Option<PathBuf>,
    screenshot_frames: u32,
    frames: u32,
    pending_resize: Option<PendingResize>,
}

impl App {
    fn new(data_root: &Path, args: &Args) -> Result<Self, Box<dyn Error>> {
        let settings_path = data_root.join("config/v2/settings.json");
        let settings = Settings::load_or_default(&settings_path)?;
        let lang_dir = data_root.join("lang");
        let languages = available_languages(&lang_dir)?;
        if languages.is_empty() {
            return Err(format!(
                "no language files in {} (run from the data root)",
                lang_dir.display()
            )
            .into());
        }
        let i18n = I18n::load(&lang_dir, &settings.language)?;
        let saves_dir = data_root.join("saves");
        let mut model = UiModel::new(settings.clone(), languages, saves_dir.clone());

        match Scenario::load(data_root, &data_root.join(&args.scenario)) {
            Ok(scenario) => match scenario.load_bodies(data_root) {
                Ok(bodies) => model.set_scenario(ScenarioInfo {
                    name: scenario.name.clone(),
                    bodies: bodies.bodies.len(),
                    kernels: scenario.kernels.len(),
                }),
                Err(e) => model.set_status("m3_load_failed", e.to_string()),
            },
            Err(e) => model.set_status("m3_load_failed", e.to_string()),
        }

        let egui_ctx = egui::Context::default();
        egui_ctx.set_theme(egui::ThemePreference::Dark);
        egui_ctx.style_mut(|style| {
            style.spacing.item_spacing = egui::vec2(8.0, 8.0);
            style.spacing.button_padding = egui::vec2(10.0, 6.0);
        });

        Ok(Self {
            data_root: data_root.to_path_buf(),
            scenario_rel: args.scenario.clone(),
            settings_path,
            settings,
            i18n,
            model,
            simulation: None,
            game: None,
            last_frame: Instant::now(),
            mouse_down: false,
            last_cursor: None,
            renderer: None,
            gl: None,
            egui_ctx,
            screenshot: args.screenshot.clone(),
            screenshot_frames: args.frames.max(1),
            frames: 0,
            pending_resize: None,
        })
    }

    fn apply_screen(&mut self, screen: Option<&str>) {
        let Some(name) = screen else { return };
        match name {
            "title" => {}
            "new" => self.model.open_new_world(),
            "load" => self.model.open_load_world(),
            "settings" => self.model.open_settings(),
            "saves" => {
                self.model.open_load_world();
                if self.model.selected_world.is_none() && !self.model.worlds.is_empty() {
                    self.model.select_world(0);
                    self.model.open_saves();
                }
            }
            "ingame" => {
                if let Err(e) = self.load_new_simulation() {
                    self.model.set_status("m3_load_failed", e.to_string());
                }
            }
            other => self
                .model
                .set_status("m3_error", format!("unknown --screen {other}")),
        }
    }

    fn apply_language(&mut self, language: Option<&str>) {
        let Some(language) = language else { return };
        self.model.set_language(language.to_string());
        self.reload_i18n(language);
    }

    fn apply_demo_warp(&mut self, enabled: bool) {
        if !enabled {
            return;
        }
        if let Some(game) = self.game.as_mut() {
            game.handle_command(&Command::ExecuteNode);
            for _ in 0..20_000 {
                game.advance(0.1);
                if game.flight.plan.nodes.iter().any(|n| n.executed) {
                    break;
                }
            }
            game.flight.paused = true;
            game.flight.warp_target = None;
            game.request_prediction();
            game.update_hud(&mut self.model);
        }
    }

    fn apply_camera_dist(&mut self, dist: Option<f64>) {
        if let (Some(game), Some(dist)) = (self.game.as_mut(), dist) {
            game.camera.dist = dist.clamp(1.0e4, 1.0e16);
            game.update_hud(&mut self.model);
        }
    }

    fn apply_windows(&mut self, spec: Option<&str>) {
        let Some(spec) = spec else { return };
        let mut w = principia_ui::GameWindows {
            main: false,
            flight_plan: false,
            ass: false,
            orbit: false,
            frame: false,
        };
        for part in spec.split(',').map(str::trim).filter(|s| !s.is_empty()) {
            match part {
                "main" => w.main = true,
                "flight_plan" | "plan" => w.flight_plan = true,
                "ass" => w.ass = true,
                "orbit" => w.orbit = true,
                "frame" => w.frame = true,
                _ => {}
            }
        }
        self.model.windows = w;
    }

    fn apply_warp_index(&mut self, index: Option<usize>) {
        if let (Some(game), Some(index)) = (self.game.as_mut(), index) {
            let n = game.warp_rates().len();
            if n > 0 {
                game.flight.warp_index = index.min(n - 1);
                game.flight.paused = game.warp_rate() <= 0.0;
            }
        }
    }

    fn apply_frame(&mut self, frame: Option<&str>) {
        let Some(frame) = frame else { return };
        if let Some(game) = self.game.as_mut() {
            game.frame = frame.to_string();
            game.update_hud(&mut self.model);
        }
    }

    fn apply_demo_node(&mut self, demo: bool) {
        if !demo {
            return;
        }
        if let Some(game) = self.game.as_mut() {
            let t = game.sim.time() + 1800.0;
            let central = game.sim.central_body();
            let idx = game
                .flight
                .plan
                .insert(PlanNode::new(t, [100.0, 0.0, 0.0]).with_center(central));
            game.flight.plan.selected = Some(idx);
            game.flight.paused = true;
            game.request_prediction();
            game.update_hud(&mut self.model);
        }
    }

    fn reload_i18n(&mut self, language: &str) {
        let lang_dir = self.data_root.join("lang");
        match I18n::load(&lang_dir, language) {
            Ok(i18n) => self.i18n = i18n,
            Err(e) => self.model.set_status("m3_error", e.to_string()),
        }
    }

    fn load_new_simulation(&mut self) -> Result<(), Box<dyn Error>> {
        let loaded = principia_sim::load(&self.data_root, &self.scenario_rel)?;
        let name = loaded.scenario.name.clone();
        let sim = loaded.into_default_simulation()?;
        let info = WorldInfo {
            name,
            sim_time: sim.time(),
            bodies: sim.body_count() as usize,
            ship_body: sim.ship_body(),
        };
        self.game = Some(GameState::new(sim, Plan::new()));
        self.simulation = None;
        self.model.set_in_game(info);
        self.model.clear_status();
        Ok(())
    }

    fn load_savepoint(&mut self, world: &Path, slot: &str) -> Result<(), Box<dyn Error>> {
        let state = read_state(world, slot)?;
        let manifest = save::read_manifest(world)?;
        let loaded = principia_sim::load(&self.data_root, &self.scenario_rel)?;
        let sim = loaded.into_default_simulation()?;
        sim.set_state(&ship_state_from_save(&state));
        let info = WorldInfo {
            name: manifest.name,
            sim_time: state.sim_time,
            bodies: sim.body_count() as usize,
            ship_body: sim.ship_body(),
        };
        let mut game = GameState::new(sim, Plan::new());
        game.restore_plan(&state);
        self.game = Some(game);
        self.simulation = None;
        self.model.set_in_game(info);
        self.model.clear_status();
        Ok(())
    }

    fn handle_back(&mut self) {
        let was_in_game = self.model.screen == Screen::InGame;
        self.model.go_back(&self.settings);
        if was_in_game {
            self.simulation = None;
            self.game = None;
        }
        let language = self.settings.language.clone();
        self.reload_i18n(&language);
    }

    fn handle_command(&mut self, event_loop: &ActiveEventLoop, cmd: Command) {
        if self.model.screen == Screen::InGame {
            if matches!(cmd, Command::BackToTitle | Command::Back) {
                self.handle_back();
                return;
            }
            let handled = if let Some(game) = self.game.as_mut() {
                game.handle_command(&cmd)
            } else {
                false
            };
            if handled {
                if let Some(game) = self.game.as_mut() {
                    game.update_hud(&mut self.model);
                    game.maybe_request_prediction();
                }
                return;
            }
        }
        match cmd {
            Command::Quit => event_loop.exit(),
            Command::Back | Command::BackToTitle => self.handle_back(),
            Command::StartNewWorld => {
                if let Err(e) = self.load_new_simulation() {
                    self.model
                        .set_status("m3_load_failed", format!("scenario: {e}"));
                }
            }
            Command::OpenSaves => self.model.open_saves(),
            Command::LoadSavepoint { world, slot } => {
                if let Err(e) = self.load_savepoint(&world, &slot) {
                    self.model.set_status("m3_load_failed", e.to_string());
                }
            }
            Command::DeleteWorld(path) => match save::delete_world(&path) {
                Ok(()) => {
                    self.model.remove_world(&path);
                    self.model.set_status("m3_world_deleted", "");
                }
                Err(e) => self.model.set_status("m3_error", e.to_string()),
            },
            Command::RenameWorld { path, name } => match save::rename_world(&path, &name) {
                Ok(()) => {
                    self.model.refresh_worlds();
                    self.model.selected_world =
                        self.model.worlds.iter().position(|w| w.path == path);
                    self.model.set_status("m3_world_renamed", "");
                }
                Err(e) => self.model.set_status("m3_error", e.to_string()),
            },
            Command::SetLanguage(language) => {
                self.model.set_language(language.clone());
                self.reload_i18n(&language);
            }
            Command::SaveSettings(settings) => {
                let language_changed = settings.language != self.settings.language;
                match settings.save(&self.settings_path) {
                    Ok(()) => {
                        self.settings = settings.clone();
                        self.model.settings = settings;
                        self.model.set_status("m3_settings_saved", "");
                        if language_changed {
                            let language = self.settings.language.clone();
                            self.reload_i18n(&language);
                        }
                    }
                    Err(e) => self.model.set_status("m3_error", e.to_string()),
                }
            }
            /* In-game commands are handled above; ignore them outside a game. */
            Command::WarpUp
            | Command::WarpDown
            | Command::TogglePause
            | Command::AddNode
            | Command::RemoveNode(_)
            | Command::SelectNode(_)
            | Command::SetNodeDv { .. }
            | Command::SetNodeTime { .. }
            | Command::WarpToNext
            | Command::SetFrame(_)
            | Command::SetThrottle(_)
            | Command::SetPredictionHorizon(_)
            | Command::SetHistoryCap(_)
            | Command::ToggleEngineMode
            | Command::SetAssTarget(_)
            | Command::SetRcsAxis { .. }
            | Command::SetRcsFrameDisplay(_)
            | Command::ExecuteNode
            | Command::ToggleTrackShip => {}
        }
    }

    fn redraw(&mut self, event_loop: &ActiveEventLoop) {
        let now = Instant::now();
        let real_dt = now.duration_since(self.last_frame).as_secs_f64();
        self.last_frame = now;
        if self.model.screen == Screen::InGame {
            if let Some(game) = self.game.as_mut() {
                game.advance(real_dt);
                game.poll_prediction();
                game.update_hud(&mut self.model);
            }
        }
        let Some(gl) = self.gl.as_mut() else {
            return;
        };
        if let Some(r) = self.pending_resize.take() {
            gl.resize(r.width, r.height);
        }
        let size = gl.window.inner_size();
        if size.width == 0 || size.height == 0 {
            return;
        }

        let raw_input = gl.egui_state.take_egui_input(&gl.window);
        let mut commands = Vec::new();
        let full_output = gl.egui_ctx.run(raw_input, |ctx| {
            commands = principia_ui::draw(ctx, &mut self.model, &self.i18n);
        });
        gl.egui_state
            .handle_platform_output(&gl.window, full_output.platform_output);
        let ppp = gl.egui_ctx.pixels_per_point();
        let primitives = gl.egui_ctx.tessellate(full_output.shapes, ppp);
        unsafe {
            gl.gl.viewport(0, 0, size.width as i32, size.height as i32);
            gl.gl.clear_color(0.04, 0.05, 0.07, 1.0);
            gl.gl.clear(glow::COLOR_BUFFER_BIT);
        }
        if self.model.screen == Screen::InGame {
            if let Some(renderer) = self.renderer.as_mut() {
                if let Some(game) = &self.game {
                    if let Some(scene) = scene_for_game(game, size.width, size.height) {
                        renderer.resize(size.width, size.height);
                        renderer.draw(&scene);
                    }
                }
            }
        }
        gl.painter.paint_and_update_textures(
            [size.width, size.height],
            ppp,
            &primitives,
            &full_output.textures_delta,
        );

        self.frames = self.frames.saturating_add(1);
        let waiting_for_prediction = self.model.screen == Screen::InGame
            && self
                .game
                .as_ref()
                .map(|g| g.prediction.is_none())
                .unwrap_or(false);
        if let (Some(path), true) = (
            self.screenshot.clone(),
            self.frames >= self.screenshot_frames && !waiting_for_prediction,
        ) {
            let rgba = gl.capture_rgba(size.width, size.height);
            match write_png(&path, size.width, size.height, &rgba) {
                Ok(()) => {
                    println!("screenshot: {}", path.display());
                    self.screenshot = None;
                    event_loop.exit();
                }
                Err(e) => {
                    eprintln!("screenshot failed: {e}");
                    self.screenshot = None;
                    event_loop.exit();
                }
            }
        }
        if let Err(e) = gl.swap_buffers() {
            eprintln!("swap buffers: {e}");
            event_loop.exit();
            return;
        }
        if self.screenshot.is_some() {
            gl.window.request_redraw();
        }

        for cmd in commands {
            self.handle_command(event_loop, cmd);
        }
    }
}

fn ship_state_from_save(save: &SaveState) -> PcShipState {
    PcShipState {
        t: save.sim_time,
        pos: save.ship.pos,
        vel: save.ship.vel,
        skin_temp: save.ship.skin_temp,
        dv_used: save.ship.dv_used,
    }
}

fn rcs_axis(key: &Key) -> Option<usize> {
    match key {
        Key::Character(s) => match s.to_ascii_lowercase().as_str() {
            "w" => Some(0),
            "s" => Some(1),
            "d" => Some(2),
            "a" => Some(3),
            _ => None,
        },
        Key::Named(NamedKey::Shift) => Some(4),
        Key::Named(NamedKey::Control) => Some(5),
        _ => None,
    }
}

fn key_name(key: &Key) -> Option<String> {
    match key {
        Key::Character(s) => {
            let upper = s.to_uppercase();
            if upper.is_empty() {
                None
            } else {
                Some(upper)
            }
        }
        Key::Named(named) => Some(
            match named {
                NamedKey::Escape => "Escape",
                NamedKey::Enter => "Enter",
                NamedKey::Tab => "Tab",
                NamedKey::Space => "Space",
                NamedKey::Backspace => "Backspace",
                NamedKey::Delete => "Delete",
                NamedKey::Insert => "Insert",
                NamedKey::Home => "Home",
                NamedKey::End => "End",
                NamedKey::PageUp => "PageUp",
                NamedKey::PageDown => "PageDown",
                NamedKey::ArrowUp => "Up",
                NamedKey::ArrowDown => "Down",
                NamedKey::ArrowLeft => "Left",
                NamedKey::ArrowRight => "Right",
                NamedKey::Shift => "Shift",
                NamedKey::Control => "Ctrl",
                NamedKey::Alt => "Alt",
                NamedKey::Super => "Super",
                NamedKey::F1 => "F1",
                NamedKey::F2 => "F2",
                NamedKey::F3 => "F3",
                NamedKey::F4 => "F4",
                NamedKey::F5 => "F5",
                NamedKey::F6 => "F6",
                NamedKey::F7 => "F7",
                NamedKey::F8 => "F8",
                NamedKey::F9 => "F9",
                NamedKey::F10 => "F10",
                NamedKey::F11 => "F11",
                NamedKey::F12 => "F12",
                _ => return None,
            }
            .to_string(),
        ),
        _ => None,
    }
}

fn write_png(path: &Path, width: u32, height: u32, rgba: &[u8]) -> Result<(), Box<dyn Error>> {
    if let Some(parent) = path.parent() {
        if !parent.as_os_str().is_empty() {
            std::fs::create_dir_all(parent)?;
        }
    }
    let file = std::fs::File::create(path)?;
    let writer = std::io::BufWriter::new(file);
    let mut encoder = png::Encoder::new(writer, width, height);
    encoder.set_color(png::ColorType::Rgba);
    encoder.set_depth(png::BitDepth::Eight);
    let mut writer = encoder.write_header()?;
    writer.write_image_data(rgba)?;
    Ok(())
}

impl ApplicationHandler for App {
    fn resumed(&mut self, event_loop: &ActiveEventLoop) {
        if self.gl.is_some() {
            return;
        }
        match GlWindow::create(event_loop, &self.settings, self.egui_ctx.clone()) {
            Ok(gl) => {
                let renderer = match Renderer::new(Arc::clone(&gl.gl)) {
                    Ok(r) => Some(r),
                    Err(e) => {
                        self.model.set_status("m3_error", format!("renderer: {e}"));
                        eprintln!("renderer init failed: {e}");
                        None
                    }
                };
                self.model.refresh_worlds();
                self.renderer = renderer;
                self.gl = Some(gl);
                if let Some(gl) = &self.gl {
                    gl.window.request_redraw();
                }
            }
            Err(e) => {
                eprintln!("failed to create window/GL context: {e}");
                event_loop.exit();
            }
        }
    }

    fn window_event(&mut self, event_loop: &ActiveEventLoop, _id: WindowId, event: WindowEvent) {
        if matches!(event, WindowEvent::CloseRequested) {
            event_loop.exit();
            return;
        }
        if let WindowEvent::KeyboardInput { event: key, .. } = &event {
            if self.model.screen == Screen::InGame && self.model.rebinding.is_none() {
                if let Some(axis) = rcs_axis(&key.logical_key) {
                    self.handle_command(
                        event_loop,
                        Command::SetRcsAxis {
                            axis,
                            pressed: key.state == ElementState::Pressed,
                        },
                    );
                    if key.state == ElementState::Released {
                        return;
                    }
                }
            }
            if key.state == ElementState::Pressed {
                if self.model.rebinding.is_some() {
                    if let Some(name) = key_name(&key.logical_key) {
                        self.model.apply_rebind_key(&name);
                    }
                    return;
                }
                if matches!(key.logical_key, Key::Named(NamedKey::Escape)) {
                    self.handle_back();
                    return;
                }
                if self.model.screen == Screen::InGame {
                    let cmd = match &key.logical_key {
                        Key::Named(NamedKey::Space) => Some(Command::TogglePause),
                        Key::Character(s) if s == "." || s == ">" => Some(Command::WarpUp),
                        Key::Character(s) if s == "," || s == "<" => Some(Command::WarpDown),
                        Key::Character(s) if s.eq_ignore_ascii_case("n") => Some(Command::AddNode),
                        Key::Character(s) if s.eq_ignore_ascii_case("r") => {
                            Some(Command::ToggleEngineMode)
                        }
                        Key::Character(s) if s.eq_ignore_ascii_case("z") => {
                            Some(Command::SetThrottle(1.0))
                        }
                        Key::Character(s) if s.eq_ignore_ascii_case("x") => {
                            Some(Command::SetThrottle(0.0))
                        }
                        Key::Character(s) if s == "1" => {
                            Some(Command::SetAssTarget(principia_ui::AssTargetView::Prograde))
                        }
                        Key::Character(s) if s == "2" => Some(Command::SetAssTarget(
                            principia_ui::AssTargetView::Retrograde,
                        )),
                        Key::Character(s) if s == "3" => Some(Command::SetAssTarget(
                            principia_ui::AssTargetView::NormalPlus,
                        )),
                        Key::Character(s) if s == "4" => Some(Command::SetAssTarget(
                            principia_ui::AssTargetView::NormalMinus,
                        )),
                        Key::Character(s) if s == "5" => Some(Command::SetAssTarget(
                            principia_ui::AssTargetView::RadialPlus,
                        )),
                        Key::Character(s) if s == "6" => Some(Command::SetAssTarget(
                            principia_ui::AssTargetView::RadialMinus,
                        )),
                        Key::Character(s) if s == "7" => {
                            Some(Command::SetAssTarget(principia_ui::AssTargetView::Node))
                        }
                        Key::Character(s) if s == "0" => {
                            Some(Command::SetAssTarget(principia_ui::AssTargetView::Off))
                        }
                        Key::Named(NamedKey::Delete) => self
                            .game
                            .as_ref()
                            .and_then(|g| g.flight.plan.selected)
                            .map(Command::RemoveNode),
                        _ => None,
                    };
                    if let Some(cmd) = cmd {
                        self.handle_command(event_loop, cmd);
                        return;
                    }
                }
            }
        }
        if let WindowEvent::Resized(size) = &event {
            self.pending_resize = Some(PendingResize {
                width: size.width,
                height: size.height,
            });
        }
        if let Some(gl) = self.gl.as_mut() {
            let response = gl.egui_state.on_window_event(&gl.window, &event);
            if response.repaint {
                gl.window.request_redraw();
            }
        }
        match &event {
            WindowEvent::MouseInput {
                state,
                button: winit::event::MouseButton::Left,
                ..
            } => {
                self.mouse_down = *state == ElementState::Pressed;
            }
            WindowEvent::CursorMoved { position, .. } => {
                if self.mouse_down && self.model.screen == Screen::InGame {
                    if let Some(game) = self.game.as_mut() {
                        if let Some((lx, ly)) = self.last_cursor {
                            let dx = position.x - lx;
                            let dy = position.y - ly;
                            game.camera.yaw -= dx * 0.008;
                            game.camera.pitch = (game.camera.pitch + dy * 0.008).clamp(-1.5, 1.5);
                        }
                    }
                }
                self.last_cursor = Some((position.x, position.y));
            }
            WindowEvent::MouseWheel { delta, .. } if self.model.screen == Screen::InGame => {
                if let Some(game) = self.game.as_mut() {
                    let dy = match delta {
                        winit::event::MouseScrollDelta::LineDelta(_, y) => *y,
                        winit::event::MouseScrollDelta::PixelDelta(p) => p.y as f32 * 0.1,
                    };
                    let factor = (-dy as f64 * 0.15).exp();
                    game.camera.dist = (game.camera.dist * factor).clamp(1.0e4, 1.0e16);
                }
            }
            _ => {}
        }
        if matches!(event, WindowEvent::RedrawRequested) {
            self.redraw(event_loop);
        }
    }

    fn exiting(&mut self, _event_loop: &ActiveEventLoop) {
        if let Some(renderer) = self.renderer.as_mut() {
            renderer.destroy();
        }
    }

    fn about_to_wait(&mut self, _event_loop: &ActiveEventLoop) {
        if let Some(gl) = &self.gl {
            gl.window.request_redraw();
        }
    }
}

fn scene_for_game(game: &GameState, width: u32, height: u32) -> Option<Scene> {
    if width == 0 || height == 0 {
        return None;
    }
    let sim = &game.sim;
    let st = sim.state();
    let t = st.t;
    let frame = principia_sim::frames::frame_transform(sim, &game.frame, t);
    let tr = |p: [f64; 3]| frame.as_ref().map(|f| f.apply(p)).unwrap_or(p);
    let point_tr = |p: [f64; 3], t: f64| {
        if game.frame == "HCI" {
            p
        } else {
            principia_sim::frames::transform(sim, &game.frame, p, t)
        }
    };
    let mut bodies = Vec::new();
    let mut sun: [f64; 3] = [0.0; 3];
    for (i, b) in sim.bodies().iter().enumerate() {
        let (p, _) = match sim.body_state(i as i32, t) {
            Ok(s) => s,
            Err(_) => continue,
        };
        let p = tr(p);
        if b.name == "Sun" || i == 0 {
            sun = p;
        }
        let kind = if b.star {
            BodyKind::Star
        } else {
            BodyKind::Planet
        };
        let mut body = BodyInstance::new(p, b.radius, color4(b.color), kind);
        if b.atmosphere_density > 0.0 {
            body = body.with_atmosphere(b.radius + (b.atmosphere_scale_h * 2.0).max(1000.0));
        }
        if b.name == "Saturn" {
            body = body.with_ring(Ring::saturn(b.radius, b.pole));
        }
        bodies.push(body);
    }
    let target = if game.camera.track_ship {
        tr(st.pos)
    } else {
        let central = sim.central_body();
        if central >= 0 {
            sim.body_state(central, t)
                .map(|(p, _)| tr(p))
                .unwrap_or(tr(st.pos))
        } else {
            tr(st.pos)
        }
    };
    let orbit = OrbitCamera {
        target,
        distance: game.camera.dist.max(1.0),
        yaw: game.camera.yaw,
        pitch: game.camera.pitch,
        up_hint: [0.0, 0.0, 1.0],
    };
    let camera = orbit.to_camera(
        45.0_f64.to_radians(),
        width as f64 / height as f64,
        1.0e-3,
        1.0e17,
        true,
    );
    let mut scene = Scene::new(camera);
    scene.bodies = bodies;
    let ship = sim.ship_visual();
    scene.ship = Some(BodyInstance::new(
        tr(st.pos),
        ship.radius,
        color4(ship.color),
        BodyKind::Ship,
    ));
    scene.history = game.history.iter().map(|s| point_tr(s.pos, s.t)).collect();
    if let Some(pred) = &game.prediction {
        // Reuse the last completed prediction while the worker computes the
        // next one.  When the whole curve is already in the past (very high
        // warp outrunning the worker) it is still the best description of a
        // coasting orbit, so keep drawing it rather than making the line
        // disappear; once there is any future sample, clip the past.
        let coast_has_future = pred.coast.iter().any(|p| p.t >= st.t);
        // At extreme warp the orbit shape is unchanged and the worker cannot
        // keep up; cap the CPU spent transforming/uploading trail samples (the
        // renderer smooths the coarser polyline).
        let stride = if game.warp_rate() >= 1.0e5 {
            pred.coast.len().div_ceil(4096).max(1)
        } else {
            1
        };
        let len = pred.coast.len();
        scene.prediction = pred
            .coast
            .iter()
            .enumerate()
            .filter(|(i, p)| {
                (*i % stride == 0 || *i + 1 == len) && (!coast_has_future || p.t >= st.t - 1e-6)
            })
            .map(|(_, p)| point_tr(p.pos, p.t))
            .collect();
        let plan_has_future = pred.plan.iter().any(|p| p.t >= st.t);
        let plan_stride = if game.warp_rate() >= 1.0e5 {
            pred.plan.len().div_ceil(4096).max(1)
        } else {
            1
        };
        let plan_len = pred.plan.len();
        scene.plan_prediction = pred
            .plan
            .iter()
            .enumerate()
            .filter(|(i, p)| {
                (*i % plan_stride == 0 || *i + 1 == plan_len)
                    && (!plan_has_future || p.t >= st.t - 1e-6)
            })
            .map(|(_, p)| point_tr(p.pos, p.t))
            .collect();
        for m in &pred.markers {
            scene.markers.push(Marker::new(
                point_tr(m.pos, m.t),
                [0.3, 0.85, 1.0, 1.0],
                7.0,
            ));
        }
        if let Some(hit) = pred.coast_impact.or(pred.plan_impact) {
            scene.markers.push(Marker::new(
                point_tr(hit.pos, hit.t),
                [1.0, 0.2, 0.2, 1.0],
                9.0,
            ));
        }
    }
    let light = [sun[0] - target[0], sun[1] - target[1], sun[2] - target[2]];
    scene.light_dir = light;
    Some(scene)
}

fn color4(c: [f64; 3]) -> [f32; 4] {
    [
        c[0].clamp(0.0, 1.0) as f32,
        c[1].clamp(0.0, 1.0) as f32,
        c[2].clamp(0.0, 1.0) as f32,
        1.0,
    ]
}

#[cfg(test)]
mod tests {
    use super::*;
    use principia_data::save::{CameraSave, SaveState, ShipSave, SAVE_FORMAT_VERSION};

    #[test]
    fn key_names_for_rebinding() {
        assert_eq!(key_name(&Key::Character("w".into())).as_deref(), Some("W"));
        assert_eq!(key_name(&Key::Character(">".into())).as_deref(), Some(">"));
        assert_eq!(key_name(&Key::Named(NamedKey::F5)).as_deref(), Some("F5"));
        assert_eq!(
            key_name(&Key::Named(NamedKey::ArrowLeft)).as_deref(),
            Some("Left")
        );
        assert_eq!(
            key_name(&Key::Named(NamedKey::Escape)).as_deref(),
            Some("Escape")
        );
    }

    #[test]
    fn save_state_conversion() {
        let save = SaveState {
            format_version: SAVE_FORMAT_VERSION,
            sim_time: 42.0,
            ship: ShipSave {
                pos: [1.0, 2.0, 3.0],
                vel: [4.0, 5.0, 6.0],
                skin_temp: 300.0,
                dv_used: 7.5,
            },
            plan: vec![],
            camera: CameraSave::default(),
            frame: "HCI".into(),
            history_seconds: 1.0,
            fire_predict_seconds: 1.0,
        };
        let st = ship_state_from_save(&save);
        assert_eq!(st.t, 42.0);
        assert_eq!(st.pos, [1.0, 2.0, 3.0]);
        assert_eq!(st.vel, [4.0, 5.0, 6.0]);
        assert_eq!(st.skin_temp, 300.0);
        assert_eq!(st.dv_used, 7.5);
    }
}
