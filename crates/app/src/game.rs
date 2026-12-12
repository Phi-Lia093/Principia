//! M4/M5 game loop state: warp, flight plan editing, prediction worker, HUD
//! telemetry.  The app owns one `GameState` while in-game.

use std::collections::VecDeque;
use std::time::Instant;

use principia_core::{PC_EVENT_DV_REACHED, PC_EVENT_IMPACT, PC_EVENT_OVERHEAT};
use principia_data::save::SaveState;
use principia_sim::flight::{self, Flight, Plan, PlanNode, V3};
use principia_sim::prediction::{Prediction, PredictionInput, PredictionWorker};
use principia_sim::steering::{self, AssTarget, EngineMode, RcsFrame};
use principia_sim::Simulation;
use principia_ui::{GameHud, NodeView, UiModel};

pub const HISTORY_CAP: usize = 4096;

#[derive(Clone, Debug)]
pub struct AutoBurn {
    pub node_index: usize,
    pub ignition_t: f64,
    pub target_dv: f64,
    pub start_dv: Option<f64>,
    pub started: bool,
}

#[derive(Clone, Copy, Debug)]
pub struct HistorySample {
    pub t: f64,
    pub pos: V3,
}

#[derive(Clone, Copy, Debug)]
pub struct OrbitCamera {
    pub yaw: f64,
    pub pitch: f64,
    pub dist: f64,
    pub track_ship: bool,
}

impl Default for OrbitCamera {
    fn default() -> Self {
        Self {
            yaw: 0.6,
            pitch: 0.95,
            dist: 7.0e7,
            track_ship: false,
        }
    }
}

pub struct GameState {
    pub sim: Simulation,
    pub flight: Flight,
    pub history: VecDeque<HistorySample>,
    pub prediction: Option<Prediction>,
    pub worker: PredictionWorker,
    pub prediction_id: u64,
    pub last_prediction_request: Instant,
    pub prediction_dirty: bool,
    pub prediction_inflight: bool,
    /// Game-time not yet simulated because the per-frame CPU budget ran out.
    pub sim_backlog: f64,
    pub frames: Vec<String>,
    pub frame: String,
    pub camera: OrbitCamera,
    pub dead: bool,
    pub status: String,
    pub history_cap: usize,
    pub prediction_horizon: f64,
    pub throttle: f64,
    pub engine_mode: EngineMode,
    pub ass_target: AssTarget,
    pub rcs_frame: RcsFrame,
    pub rcs_keys: [bool; 6],
    pub auto_burn: Option<AutoBurn>,
    pub thrust_dir: Option<V3>,
    /// Last RCS-mode feedback / selected A.S.S. label.
    pub last_action: String,
}

impl GameState {
    pub fn new(sim: Simulation, plan: Plan) -> Self {
        Self::new_inner(sim, plan, true)
    }

    #[cfg(test)]
    fn new_for_test(sim: Simulation, plan: Plan) -> Self {
        Self::new_inner(sim, plan, false)
    }

    fn new_inner(sim: Simulation, plan: Plan, start_prediction: bool) -> Self {
        let mut flight = Flight::new();
        flight.plan = plan;
        flight.central_body = sim.central_body();
        // M5.7: the application drives the engine/A.S.S. and node execution.
        flight.auto_execute = false;
        let history = VecDeque::from([HistorySample {
            t: sim.time(),
            pos: sim.state().pos,
        }]);
        let frames = vec![
            "HCI".to_string(),
            "ECI".to_string(),
            "ECEF".to_string(),
            "MCI".to_string(),
            "MEO".to_string(),
            "SEL1".to_string(),
            "SEL2".to_string(),
            "SEL3".to_string(),
            "SEL4".to_string(),
            "SEL5".to_string(),
        ];
        let frame = if sim.body_index("Earth").is_some() {
            "ECI".to_string()
        } else {
            sim.view().default_frame.clone()
        };
        let prediction_horizon = sim.view().prediction_horizon_s;
        let mut g = Self {
            sim,
            flight,
            history,
            prediction: None,
            worker: PredictionWorker::new(),
            prediction_id: 0,
            last_prediction_request: Instant::now(),
            prediction_dirty: true,
            prediction_inflight: false,
            sim_backlog: 0.0,
            frames,
            frame,
            camera: OrbitCamera::default(),
            dead: false,
            status: String::new(),
            history_cap: HISTORY_CAP,
            prediction_horizon,
            throttle: 0.0,
            engine_mode: EngineMode::Main,
            ass_target: AssTarget::Off,
            rcs_frame: RcsFrame::LocalOrbital,
            rcs_keys: [false; 6],
            auto_burn: None,
            thrust_dir: None,
            last_action: String::new(),
        };
        if start_prediction {
            g.request_prediction();
        }
        g
    }

    pub fn restore_plan(&mut self, save: &SaveState) {
        self.flight.plan = Plan::new();
        if let Some(save_node) = save.plan.first() {
            self.flight.plan.insert(
                PlanNode::new(save_node.burn_time, save_node.dv_tnb)
                    .with_center(save_node.firing_center),
            );
        }
        self.prediction_dirty = true;
        self.request_prediction();
    }

    pub fn warp_rates(&self) -> &[f64] {
        &self.sim.view().warp_rates
    }

    pub fn warp_rate(&self) -> f64 {
        self.warp_rates()
            .get(self.flight.warp_index)
            .copied()
            .unwrap_or(0.0)
    }

    fn adjust_warp(&mut self, up: bool) {
        let n = self.warp_rates().len();
        if n == 0 {
            return;
        }
        if up {
            self.flight.warp_index = (self.flight.warp_index + 1).min(n - 1);
            if self.flight.warp_index == 0 {
                self.flight.warp_index = 1.min(n - 1);
            }
        } else {
            self.flight.warp_index = self.flight.warp_index.saturating_sub(1);
        }
        self.flight.paused = self.warp_rate() <= 0.0;
        self.prediction_dirty = true;
    }

    pub fn request_prediction(&mut self) {
        let horizon = self.prediction_horizon;
        if horizon <= 0.0 {
            return;
        }
        self.prediction_id = self.worker.request(
            &self.sim,
            PredictionInput::with_plan(horizon, self.flight.plan.clone()),
        );
        self.last_prediction_request = Instant::now();
        self.prediction_dirty = false;
        self.prediction_inflight = true;
    }

    /// Request only when something changed; the worker coalesces/overwrites,
    /// so this can safely race an in-flight prediction (e.g. a plan edit).
    pub fn maybe_request_prediction(&mut self) {
        if self.prediction_dirty {
            self.request_prediction();
        }
    }

    pub fn poll_prediction(&mut self) {
        while let Some((id, result)) = self.worker.try_recv() {
            if id != self.prediction_id {
                continue;
            }
            match result {
                Ok(mut p) => {
                    p.generation = id;
                    self.prediction = Some(p);
                    self.prediction_inflight = false;
                }
                Err(e) => {
                    self.prediction_inflight = false;
                    self.status = format!("prediction: {e}");
                }
            }
            break;
        }
    }

    /// Advance the simulation by real time * warp, clamping frame jumps.
    ///
    /// The integration itself is cheap, but at the highest warp rates one
    /// frame's game-time can exceed a frame budget.  We therefore feed the
    /// requested game time through a small backlog and spend at most ~6 ms of
    /// CPU per frame; the warp then runs slower than requested instead of
    /// hitching the renderer.  The backlog is dropped at an event/pause.
    pub fn advance(&mut self, real_dt: f64) {
        if self.dead || self.flight.paused {
            self.sim.thrust_off();
            self.poll_prediction();
            self.maybe_request_prediction();
            return;
        }
        let mut rate = self.warp_rate();
        if rate <= 0.0 {
            return;
        }
        // Keep real-time propulsion visible: main engine burns, RCS translation
        // and AUTO BURN run at 1x rather than being skipped by warp.
        let auto_active = self
            .auto_burn
            .as_ref()
            .is_some_and(|a| a.started || self.sim.time() >= a.ignition_t);
        let propulsion_active = auto_active
            || self.throttle > 0.0
            || self.rcs_keys.iter().any(|k| *k)
            || self.flight.active_burn.is_some();
        if propulsion_active {
            rate = 1.0;
        }
        let requested = (real_dt.clamp(0.0, 0.1)) * rate;
        if requested <= 0.0 {
            return;
        }
        self.sim_backlog = (self.sim_backlog + requested).min(1.0e6);
        let start = Instant::now();
        let budget = std::time::Duration::from_millis(4);
        let mut chunks = 0;
        while self.sim_backlog > 0.0 && chunks < 64 && start.elapsed() < budget {
            let chunk = self.sim_backlog.min(50_000.0);
            let before = self.sim.time();
            self.advance_once(chunk);
            let simulated = (self.sim.time() - before).max(0.0);
            self.sim_backlog = (self.sim_backlog - simulated).max(0.0);
            chunks += 1;
            if self.dead || self.flight.paused {
                self.sim_backlog = 0.0;
                break;
            }
        }
        self.poll_prediction();
        self.maybe_request_prediction();
        self.refresh_expiring_prediction();
    }

    /// One integration slice; never consumes wall-clock budget itself.
    fn advance_once(&mut self, dt: f64) {
        self.update_propulsion();
        let mut target = self.sim.time() + dt;
        if let Some(wt) = self.flight.warp_target {
            let auto_pending = self
                .auto_burn
                .as_ref()
                .is_some_and(|a| !a.started && self.sim.time() < a.ignition_t);
            if self.flight.active_burn.is_none() && (self.auto_burn.is_none() || auto_pending) {
                target = target.min(wt);
            }
        }
        match flight::run_until(&self.sim, &mut self.flight, target) {
            Ok(outcome) => {
                for ev in &outcome.events {
                    if ev.type_ == PC_EVENT_IMPACT || ev.type_ == PC_EVENT_OVERHEAT {
                        self.dead = true;
                        self.flight.dead = true;
                        self.status = if ev.type_ == PC_EVENT_IMPACT {
                            "impact".to_string()
                        } else {
                            "overheat".to_string()
                        };
                    }
                }
                if self.dead {
                    self.flight.paused = true;
                }
                if let Some(wt) = self.flight.warp_target {
                    if self.sim.time() >= wt - 1e-6
                        && self.flight.active_burn.is_none()
                        && self.auto_burn.is_none()
                    {
                        self.flight.warp_target = None;
                        self.flight.paused = true;
                        self.prediction_dirty = true;
                    }
                }
                if !matches!(
                    outcome.events.last().map(|e| e.type_),
                    Some(PC_EVENT_DV_REACHED)
                ) {
                    // no-op: events were handled above
                }
            }
            Err(e) => {
                self.status = format!("integration: {e}");
                self.flight.paused = true;
            }
        }
        let st = self.sim.state();
        let p = st.pos;
        if self
            .history
            .back()
            .map(|q| dist(q.pos, p) > 1.0)
            .unwrap_or(true)
        {
            self.history.push_back(HistorySample { t: st.t, pos: p });
            while self.history.len() > self.history_cap {
                self.history.pop_front();
            }
        }
    }

    fn refresh_expiring_prediction(&mut self) {
        if self.prediction_inflight {
            return;
        }
        let Some(pred) = &self.prediction else { return };
        let span = (pred.t_end - pred.t_start).max(600.0);
        if pred.t_end - self.sim.time() < 0.1 * span {
            self.prediction_dirty = true;
        }
    }

    pub fn ass_direction(&self) -> Option<V3> {
        let node = self
            .flight
            .plan
            .nodes
            .iter()
            .filter(|n| !n.executed && !n.anomalous)
            .min_by(|a, b| a.burn_time.total_cmp(&b.burn_time))
            .cloned();
        steering::resolve_target(&self.sim, self.ass_target, node.as_ref())
    }

    fn next_node(&self) -> Option<(usize, PlanNode)> {
        self.flight
            .plan
            .nodes
            .iter()
            .enumerate()
            .filter(|(_, n)| !n.executed && !n.anomalous)
            .min_by(|(_, a), (_, b)| a.burn_time.total_cmp(&b.burn_time))
            .map(|(i, n)| (i, n.clone()))
    }

    pub fn toggle_engine_mode(&mut self) {
        if self.auto_burn.is_some() {
            self.abort_auto("auto burn cancelled");
        }
        self.engine_mode = match self.engine_mode {
            EngineMode::Main => EngineMode::Rcs,
            EngineMode::Rcs => EngineMode::Main,
        };
        self.throttle = 0.0;
        self.rcs_keys = [false; 6];
        self.sim.thrust_off();
        self.thrust_dir = None;
        self.last_action = match self.engine_mode {
            EngineMode::Main => "MAIN ENGINE".to_string(),
            EngineMode::Rcs => "RCS".to_string(),
        };
    }

    pub fn set_ass_target(&mut self, target: AssTarget) {
        self.ass_target = target;
        if target.is_off() {
            self.throttle = 0.0;
            self.sim.thrust_off();
            self.thrust_dir = None;
            if self.auto_burn.is_some() {
                self.abort_auto("A.S.S. off");
            }
        }
        self.last_action = ass_label(target);
    }

    pub fn set_rcs_axis(&mut self, axis: usize, pressed: bool) {
        if axis < 6 {
            self.rcs_keys[axis] = pressed;
        }
    }

    pub fn set_rcs_frame_display(&mut self, display: bool) {
        self.rcs_frame = if display {
            RcsFrame::DisplayFrame
        } else {
            RcsFrame::LocalOrbital
        };
    }

    /// Warp to the ignition point of the next node (finite burn centered).
    pub fn warp_to_next(&mut self) {
        let Some((idx, mut node)) = self.next_node() else {
            self.status = "no nodes".to_string();
            return;
        };
        self.flight.plan.selected = Some(idx);
        let dv = if flight::resolve_node(&self.sim, &mut node) {
            flight::norm(node.resolved_dv)
        } else {
            node.dv_magnitude()
        };
        let duration = self.sim.ship_visual().burn_duration(dv);
        let now = self.sim.time();
        let ignition = (node.burn_time - duration / 2.0).max(now);
        self.flight.warp_target = Some(ignition);
        self.flight.paused = false;
        if self.warp_rate() <= 0.0 {
            self.adjust_warp(true);
        }
        let n = self.warp_rates().len();
        self.flight.warp_index = (n / 2).max(1).min(n.saturating_sub(1));
        self.last_action = format!("warp to ignition T+{ignition:.1}s");
    }

    /// Arm the automatic centered finite burn for the next node.
    pub fn execute_node(&mut self) {
        let Some((idx, mut node)) = self.next_node() else {
            self.status = "no nodes".to_string();
            return;
        };
        if !flight::resolve_node(&self.sim, &mut node) {
            self.status = "node resolution failed".to_string();
            return;
        }
        let target_dv = flight::norm(node.resolved_dv);
        let duration = self.sim.ship_visual().burn_duration(target_dv);
        let now = self.sim.time();
        let ignition = (node.burn_time - duration / 2.0).max(now);
        self.flight.plan.selected = Some(idx);
        self.engine_mode = EngineMode::Main;
        self.ass_target = AssTarget::Node;
        self.throttle = 0.0;
        self.auto_burn = Some(AutoBurn {
            node_index: idx,
            ignition_t: ignition,
            target_dv,
            start_dv: None,
            started: false,
        });
        self.flight.warp_target = Some(ignition);
        self.flight.paused = false;
        if self.warp_rate() <= 0.0 {
            self.adjust_warp(true);
        }
        let n = self.warp_rates().len();
        self.flight.warp_index = (n / 2).max(1).min(n.saturating_sub(1));
        self.last_action = format!("AUTO BURN node {} armed", idx + 1);
    }

    fn abort_auto(&mut self, why: &str) {
        self.auto_burn = None;
        self.throttle = 0.0;
        self.sim.thrust_off();
        self.thrust_dir = None;
        self.status = why.to_string();
    }

    fn finish_auto(&mut self) {
        if let Some(a) = self.auto_burn.take() {
            if let Some(n) = self.flight.plan.nodes.get_mut(a.node_index) {
                n.executed = true;
            }
            self.throttle = 0.0;
            self.sim.thrust_off();
            self.thrust_dir = None;
            self.prediction_dirty = true;
            self.status = "burn complete".to_string();
            self.last_action = "burn complete".to_string();
        }
    }

    /// Resolve and apply the propulsion command for this simulation slice.
    fn update_propulsion(&mut self) {
        let now = self.sim.time();
        if let Some(mut auto) = self.auto_burn.clone() {
            if now < auto.ignition_t {
                self.throttle = 0.0;
                self.sim.thrust_off();
                return;
            }
            let node = self.flight.plan.nodes.get(auto.node_index).cloned();
            let Some(node) = node else {
                self.abort_auto("auto burn: node removed");
                return;
            };
            if node.executed {
                self.abort_auto("auto burn: node already executed");
                return;
            }
            if !auto.started {
                auto.started = true;
                auto.start_dv = Some(self.sim.state().dv_used);
                self.auto_burn = Some(auto.clone());
            }
            let dir = if self.ass_target == AssTarget::Node {
                let mut n = node;
                if !flight::resolve_node(&self.sim, &mut n) {
                    self.abort_auto("auto burn: node resolution failed");
                    return;
                }
                flight::normalize(n.resolved_dv)
            } else {
                match self.ass_direction() {
                    Some(d) => d,
                    None => {
                        self.abort_auto("auto burn: no thrust direction");
                        return;
                    }
                }
            };
            let dv_since = self.sim.state().dv_used - auto.start_dv.unwrap_or(0.0);
            if dv_since >= auto.target_dv - 0.05 {
                self.finish_auto();
                return;
            }
            let a_max = self.sim.ship_visual().engine_accel();
            if a_max <= 0.0 {
                self.abort_auto("auto burn: no engine");
                return;
            }
            let dv_left = (auto.target_dv - dv_since).max(0.0);
            let throttle = ((dv_left - 0.05 * a_max) / (0.5 * a_max)).clamp(0.05, 1.0);
            self.throttle = throttle;
            self.sim.set_thrust(dir, a_max * throttle, 0.0);
            self.thrust_dir = Some(dir);
            return;
        }

        if self.engine_mode == EngineMode::Rcs {
            self.throttle = 0.0;
            if let Some(accel) =
                steering::rcs_acceleration(&self.sim, self.rcs_frame, &self.frame, self.rcs_keys)
            {
                let magnitude = flight::norm(accel);
                let dir = flight::normalize(accel);
                self.sim.set_thrust(dir, magnitude, 0.0);
                self.thrust_dir = Some(dir);
            } else {
                self.sim.thrust_off();
                self.thrust_dir = None;
            }
            return;
        }

        if self.throttle > 0.0 && !self.ass_target.is_off() {
            if let Some(dir) = self.ass_direction() {
                let accel = self.sim.ship_visual().engine_accel() * self.throttle;
                self.sim.set_thrust(dir, accel, 0.0);
                self.thrust_dir = Some(dir);
                return;
            }
            self.throttle = 0.0;
        }
        self.sim.thrust_off();
        self.thrust_dir = None;
    }

    pub fn handle_command(&mut self, cmd: &principia_ui::Command) -> bool {
        match cmd {
            principia_ui::Command::WarpUp => {
                self.adjust_warp(true);
                true
            }
            principia_ui::Command::WarpDown => {
                self.adjust_warp(false);
                true
            }
            principia_ui::Command::TogglePause => {
                self.flight.paused = !self.flight.paused;
                if !self.flight.paused && self.warp_rate() <= 0.0 {
                    self.adjust_warp(true);
                }
                self.prediction_dirty = true;
                true
            }
            principia_ui::Command::AddNode => {
                let central = self.sim.central_body();
                let t = self.sim.time() + 1800.0;
                let idx = self
                    .flight
                    .plan
                    .insert(PlanNode::new(t, [100.0, 0.0, 0.0]).with_center(central));
                self.flight.plan.selected = Some(idx);
                self.prediction_dirty = true;
                true
            }
            principia_ui::Command::RemoveNode(i) => {
                self.flight.plan.remove(*i);
                self.prediction_dirty = true;
                true
            }
            principia_ui::Command::SelectNode(i) => {
                if *i < self.flight.plan.nodes.len() {
                    self.flight.plan.selected = Some(*i);
                }
                true
            }
            principia_ui::Command::SetNodeDv { index, dv_tnb } => {
                if let Some(n) = self.flight.plan.nodes.get_mut(*index) {
                    if n.dv_tnb != *dv_tnb {
                        n.dv_tnb = *dv_tnb;
                        n.resolved = false;
                        self.prediction_dirty = true;
                    }
                }
                true
            }
            principia_ui::Command::SetNodeTime { index, burn_time } => {
                if let Some(n) = self.flight.plan.nodes.get_mut(*index) {
                    if (n.burn_time - burn_time).abs() > 1e-9 {
                        n.burn_time = *burn_time;
                        n.resolved = false;
                        self.flight.plan.sort();
                        self.prediction_dirty = true;
                    }
                }
                true
            }
            principia_ui::Command::WarpToNext => {
                self.warp_to_next();
                true
            }
            principia_ui::Command::ExecuteNode => {
                self.execute_node();
                true
            }
            principia_ui::Command::ToggleEngineMode => {
                self.toggle_engine_mode();
                true
            }
            principia_ui::Command::SetAssTarget(target) => {
                self.set_ass_target(match target {
                    principia_ui::AssTargetView::Off => AssTarget::Off,
                    principia_ui::AssTargetView::Prograde => AssTarget::Prograde,
                    principia_ui::AssTargetView::Retrograde => AssTarget::Retrograde,
                    principia_ui::AssTargetView::NormalPlus => AssTarget::NormalPlus,
                    principia_ui::AssTargetView::NormalMinus => AssTarget::NormalMinus,
                    principia_ui::AssTargetView::RadialPlus => AssTarget::RadialPlus,
                    principia_ui::AssTargetView::RadialMinus => AssTarget::RadialMinus,
                    principia_ui::AssTargetView::Node => AssTarget::Node,
                });
                true
            }
            principia_ui::Command::SetRcsAxis { axis, pressed } => {
                self.set_rcs_axis(*axis, *pressed);
                true
            }
            principia_ui::Command::SetRcsFrameDisplay(display) => {
                self.set_rcs_frame_display(*display);
                true
            }
            principia_ui::Command::SetFrame(frame) => {
                self.frame = frame.clone();
                true
            }
            principia_ui::Command::SetPredictionHorizon(h) => {
                let h = h.clamp(3600.0, 365.0 * 86400.0);
                if (h - self.prediction_horizon).abs() > 1e-9 {
                    self.prediction_horizon = h;
                    self.prediction_dirty = true;
                }
                true
            }
            principia_ui::Command::SetHistoryCap(n) => {
                self.history_cap = (*n).clamp(64, 1_000_000);
                while self.history.len() > self.history_cap {
                    self.history.pop_front();
                }
                true
            }
            principia_ui::Command::SetThrottle(t) => {
                let next = t.clamp(0.0, 1.0);
                if (next - self.throttle).abs() > 1e-9 {
                    self.throttle = next;
                    self.prediction_dirty = true;
                }
                true
            }
            principia_ui::Command::ToggleTrackShip => {
                self.camera.track_ship = !self.camera.track_ship;
                true
            }
            _ => false,
        }
    }

    pub fn update_hud(&self, model: &mut UiModel) {
        let st = self.sim.state();
        let central = self.sim.central_body();
        let (central_name, speed, altitude, ap, pe, an, dn) =
            if central >= 0 && central < self.sim.bodies().len() as i32 {
                let body = &self.sim.bodies()[central as usize];
                let (cp, cv) = self
                    .sim
                    .body_state(central, st.t)
                    .unwrap_or(([0.0; 3], [0.0; 3]));
                let rel_v = flight::vsub(st.vel, cv);
                let rel_p = flight::vsub(st.pos, cp);
                let dist = flight::norm(rel_p);
                let mut ap = 0.0;
                let mut pe = 0.0;
                let mut an = 0.0;
                let mut dn = 0.0;
                if let Some(el) = self.sim.orbit_elements(central) {
                    if el.is_bound() {
                        ap = el.apocenter_radius;
                        pe = el.pericenter_radius;
                    }
                    if el.raan.is_finite() {
                        an = el.raan.to_degrees();
                        dn = (el.raan.to_degrees() + 180.0) % 360.0;
                    }
                }
                (
                    body.name.clone(),
                    flight::norm(rel_v),
                    dist - body.radius,
                    ap,
                    pe,
                    an,
                    dn,
                )
            } else {
                (String::new(), flight::norm(st.vel), 0.0, 0.0, 0.0, 0.0, 0.0)
            };
        let elements = if central >= 0 {
            self.sim.orbit_elements(central)
        } else {
            None
        };
        let (semi_major, eccentricity, inclination, period, argp_deg, raan_deg) =
            if let Some(el) = elements {
                (
                    el.a,
                    el.e,
                    el.inc.to_degrees(),
                    el.period,
                    if el.argp.is_finite() {
                        el.argp.to_degrees()
                    } else {
                        0.0
                    },
                    if el.raan.is_finite() {
                        el.raan.to_degrees()
                    } else {
                        0.0
                    },
                )
            } else {
                (0.0, 0.0, 0.0, 0.0, 0.0, 0.0)
            };
        let body_names: Vec<String> = self.sim.bodies().iter().map(|b| b.name.clone()).collect();

        let nodes: Vec<NodeView> = self
            .flight
            .plan
            .nodes
            .iter()
            .map(|n| NodeView {
                burn_time: n.burn_time,
                dv_tnb: n.dv_tnb,
                executed: n.executed,
                resolved_dv: n.resolved_dv,
            })
            .collect();
        let impact = self.prediction.as_ref().and_then(|p| {
            p.coast_impact
                .map(|i| format!("body {} at T+{:.0}s", i.body, i.t))
                .or_else(|| {
                    p.plan_impact
                        .map(|i| format!("body {} at T+{:.0}s", i.body, i.t))
                })
        });
        let horizon = self
            .prediction
            .as_ref()
            .map(|p| p.t_end - p.t_start)
            .unwrap_or(0.0);
        let ass_dir_opt = self.ass_direction();
        let (auto_burn, burn_dv_left, burn_progress, ignition_in) = if let Some(a) = &self.auto_burn
        {
            let dv_since = a
                .start_dv
                .map(|start| (st.dv_used - start).max(0.0))
                .unwrap_or(0.0);
            (
                true,
                (a.target_dv - dv_since).max(0.0),
                if a.target_dv > 1e-9 {
                    (dv_since / a.target_dv).clamp(0.0, 1.0)
                } else {
                    0.0
                },
                a.ignition_t - st.t,
            )
        } else {
            (false, 0.0, 0.0, 0.0)
        };
        model.game = GameHud {
            time: st.t,
            warp_rate: self.warp_rate(),
            paused: self.flight.paused,
            speed,
            altitude,
            skin_temp: st.skin_temp,
            dv_used: st.dv_used,
            central_name,
            ap_radius: ap,
            pe_radius: pe,
            an_deg: an,
            dn_deg: dn,
            nodes,
            selected: self.flight.plan.selected,
            frame: self.frame.clone(),
            frames: self.frames.clone(),
            prediction_ready: self
                .prediction
                .as_ref()
                .is_some_and(|p| p.t_end > self.sim.time() + 1.0 && !self.prediction_inflight),
            prediction_horizon: horizon,
            impact,
            dead: self.dead,
            throttle: self.throttle,
            engine_accel: self.sim.ship_visual().engine_accel(),
            engine_mode: match self.engine_mode {
                EngineMode::Main => principia_ui::EngineModeView::Main,
                EngineMode::Rcs => principia_ui::EngineModeView::Rcs,
            },
            ass_target: ass_target_view(self.ass_target),
            ass_dir: ass_dir_opt.unwrap_or([0.0; 3]),
            ass_dir_valid: ass_dir_opt.is_some(),
            auto_burn,
            burn_dv_left,
            burn_progress,
            ignition_in,
            rcs_axes: self.rcs_keys,
            rcs_frame_display: self.rcs_frame == RcsFrame::DisplayFrame,
            rcs_frame_name: match self.rcs_frame {
                RcsFrame::LocalOrbital => "LOCAL ORBITAL".to_string(),
                RcsFrame::DisplayFrame => self.frame.clone(),
            },
            rcs: self.engine_mode == EngineMode::Rcs,
            track_ship: self.camera.track_ship,
            status: self.status.clone(),
            semi_major,
            eccentricity,
            inclination,
            period,
            argp_deg,
            raan_deg,
            body_names,
            history_cap: self.history_cap,
            prediction_setting: self.prediction_horizon,
        };
    }
}

fn ass_target_view(target: AssTarget) -> principia_ui::AssTargetView {
    use principia_ui::AssTargetView as V;
    match target {
        AssTarget::Off => V::Off,
        AssTarget::Prograde => V::Prograde,
        AssTarget::Retrograde => V::Retrograde,
        AssTarget::NormalPlus => V::NormalPlus,
        AssTarget::NormalMinus => V::NormalMinus,
        AssTarget::RadialPlus => V::RadialPlus,
        AssTarget::RadialMinus => V::RadialMinus,
        AssTarget::Node => V::Node,
        _ => V::Off,
    }
}

fn ass_label(target: AssTarget) -> String {
    match target {
        AssTarget::Off => "OFF".to_string(),
        AssTarget::Prograde => "PROGRADE".to_string(),
        AssTarget::Retrograde => "RETROGRADE".to_string(),
        AssTarget::NormalPlus => "NORMAL+".to_string(),
        AssTarget::NormalMinus => "NORMAL-".to_string(),
        AssTarget::RadialPlus => "RADIAL+".to_string(),
        AssTarget::RadialMinus => "RADIAL-".to_string(),
        AssTarget::Node => "NODE".to_string(),
        AssTarget::Target(i) => format!("TARGET {i}"),
        AssTarget::Custom(_) => "CUSTOM".to_string(),
    }
}

fn dist(a: V3, b: V3) -> f64 {
    flight::dist(a, b)
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::path::Path;

    fn data_root() -> Option<std::path::PathBuf> {
        let root = std::path::PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../..");
        if root.join("data/de440s.bsp").is_file() && root.join("config/v2/scenario.json").is_file()
        {
            Some(root)
        } else {
            None
        }
    }

    #[test]
    fn manual_ass_and_rcs_drive_the_engine() {
        let Some(root) = data_root() else {
            eprintln!("skip: data missing");
            return;
        };
        let sim = Simulation::load(&root, Path::new("config/v2/scenario.json")).expect("load");
        let mut game = GameState::new_for_test(sim, Plan::new());
        game.flight.paused = false;
        game.flight.warp_index = 1;
        game.set_ass_target(AssTarget::Prograde);
        game.handle_command(&principia_ui::Command::SetThrottle(1.0));
        let prograde = game.ass_direction().expect("prograde");
        let dv0 = game.sim.state().dv_used;
        game.advance(0.1);
        let dir = game.thrust_dir.expect("thrust");
        let dot = dir[0] * prograde[0] + dir[1] * prograde[1] + dir[2] * prograde[2];
        assert!(dot > 0.99, "main engine not prograde: {dot}");
        assert!(game.sim.state().dv_used > dv0);

        // Switching A.S.S. during a burn changes the thrust direction at once.
        game.set_ass_target(AssTarget::Retrograde);
        let retro = game.ass_direction().expect("retrograde");
        game.advance(0.1);
        let dir = game.thrust_dir.expect("thrust");
        let dot = dir[0] * retro[0] + dir[1] * retro[1] + dir[2] * retro[2];
        assert!(dot > 0.99, "A.S.S. switch did not take effect: {dot}");

        // RCS is translation-only, aligned to the current orbital frame.
        game.toggle_engine_mode();
        game.set_rcs_axis(0, true);
        game.advance(0.1);
        let dir = game.thrust_dir.expect("rcs thrust");
        let pro = steering::orbital_basis(&game.sim).expect("basis")[0];
        let dot = dir[0] * pro[0] + dir[1] * pro[1] + dir[2] * pro[2];
        assert!(dot > 0.99, "RCS axis not prograde: {dot}");
        assert!((game.sim.state().dv_used - dv0).abs() > 0.0);
    }

    #[test]
    fn auto_warp_executes_a_plan_node() {
        let Some(root) = data_root() else {
            eprintln!("skip: data missing");
            return;
        };
        let sim = Simulation::load(&root, Path::new("config/v2/scenario.json")).expect("load");
        let mut game = GameState::new(sim, Plan::new());
        // Plan a prograde node 30 minutes ahead, then warp to it.
        let node_time = game.sim.time() + 1800.0;
        let central = game.sim.central_body();
        game.flight
            .plan
            .insert(PlanNode::new(node_time, [100.0, 0.0, 0.0]).with_center(central));
        game.flight.plan.selected = Some(0);
        game.handle_command(&principia_ui::Command::ExecuteNode);
        let mut steps = 0;
        while steps < 2000 && !game.flight.plan.nodes[0].executed {
            game.advance(0.1);
            game.poll_prediction();
            steps += 1;
        }
        assert!(game.flight.plan.nodes[0].executed, "node not executed");
        assert!(!game.dead);
        let st = game.sim.state();
        println!(
            "auto-warp: t={:.1}, dv_used={:.3}, steps={steps}",
            st.t, st.dv_used
        );
        assert!(st.t >= node_time);
        assert!((st.dv_used - 100.0).abs() < 0.5);
    }
}
