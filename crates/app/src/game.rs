//! M4/M5 game loop state: warp, flight plan editing, prediction worker, HUD
//! telemetry.  The app owns one `GameState` while in-game.

use std::collections::VecDeque;
use std::time::Instant;

use principia_core::{PC_EVENT_DV_REACHED, PC_EVENT_IMPACT, PC_EVENT_OVERHEAT};
use principia_data::save::SaveState;
use principia_sim::flight::{self, Flight, Plan, PlanNode, V3};
use principia_sim::prediction::{Prediction, PredictionInput, PredictionWorker};
use principia_sim::Simulation;
use principia_ui::{GameHud, NodeView, UiModel};

pub const HISTORY_CAP: usize = 4096;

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
    pub throttle: f64,
    pub rcs: bool,
}

impl GameState {
    pub fn new(sim: Simulation, plan: Plan) -> Self {
        let mut flight = Flight::new();
        flight.plan = plan;
        flight.central_body = sim.central_body();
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
            throttle: 0.0,
            rcs: false,
        };
        g.request_prediction();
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
        let horizon = self.sim.view().prediction_horizon_s;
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
            self.update_manual_thrust();
            self.poll_prediction();
            self.maybe_request_prediction();
            return;
        }
        let mut rate = self.warp_rate();
        if rate <= 0.0 {
            return;
        }
        // Keep burns visible: while a finite burn is running, advance in
        // real time; otherwise warp-to may jump to the node in one frame.
        if self.flight.active_burn.is_some() {
            rate = 1.0;
        }
        let requested = (real_dt.clamp(0.0, 0.1)) * rate;
        if requested <= 0.0 {
            return;
        }
        self.sim_backlog = (self.sim_backlog + requested).min(1.0e6);
        let start = Instant::now();
        let budget = std::time::Duration::from_millis(6);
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
        let was_burning = self.flight.active_burn.is_some();
        let mut target = self.sim.time() + dt;
        if let Some(wt) = self.flight.warp_target {
            if self.flight.active_burn.is_none() {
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
                    if self.sim.time() >= wt - 1e-6 && self.flight.active_burn.is_none() {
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
        if was_burning && self.flight.active_burn.is_none() {
            // The burn changed the state; re-anchor the long prediction.
            self.prediction_dirty = true;
        }
        self.update_manual_thrust();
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

    fn update_manual_thrust(&mut self) {
        if self.flight.active_burn.is_some() {
            return;
        }
        let engine = self.sim.ship_visual().engine_accel();
        if engine <= 0.0 {
            return;
        }
        if self.throttle > 0.0 {
            let central = self.sim.central_body();
            let st = self.sim.state();
            let v = if central >= 0 {
                let (_, cv) = self
                    .sim
                    .body_state(central, st.t)
                    .unwrap_or(([0.0; 3], [0.0; 3]));
                flight::normalize(flight::vsub(st.vel, cv))
            } else {
                flight::normalize(st.vel)
            };
            self.sim.set_thrust(v, engine * self.throttle, 0.0);
        } else {
            self.sim.thrust_off();
        }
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
                let now = self.sim.time();
                if let Some(idx) = self
                    .flight
                    .plan
                    .nodes
                    .iter()
                    .enumerate()
                    .filter(|(_, n)| !n.executed)
                    .min_by(|(_, a), (_, b)| a.burn_time.total_cmp(&b.burn_time))
                    .map(|(i, _)| i)
                {
                    let bt = self.flight.plan.nodes[idx].burn_time;
                    self.flight.plan.selected = Some(idx);
                    if bt > now {
                        self.flight.warp_target = Some(bt);
                        self.flight.paused = false;
                        if self.warp_rate() <= 0.0 {
                            self.adjust_warp(true);
                        }
                        let n = self.warp_rates().len();
                        self.flight.warp_index = (n / 2).max(1).min(n.saturating_sub(1));
                    }
                }
                true
            }
            principia_ui::Command::SetFrame(frame) => {
                self.frame = frame.clone();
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
            principia_ui::Command::ToggleRcs => {
                self.rcs = !self.rcs;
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
            rcs: self.rcs,
            track_ship: self.camera.track_ship,
            status: self.status.clone(),
        };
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
        game.handle_command(&principia_ui::Command::WarpToNext);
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
