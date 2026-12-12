//! M5 flight: flight plans, TNB resolution, finite centered burns and warp
//! stepping.  All math is HCI; rendering/frame transforms live elsewhere.

use principia_core::{PcEvent, PcShipState, PC_EVENT_DV_REACHED};

use crate::{SimResult, Simulation};

pub type V3 = [f64; 3];

pub fn vadd(a: V3, b: V3) -> V3 {
    [a[0] + b[0], a[1] + b[1], a[2] + b[2]]
}
pub fn vsub(a: V3, b: V3) -> V3 {
    [a[0] - b[0], a[1] - b[1], a[2] - b[2]]
}
pub fn vscale(a: V3, s: f64) -> V3 {
    [a[0] * s, a[1] * s, a[2] * s]
}
pub fn dot(a: V3, b: V3) -> f64 {
    a[0] * b[0] + a[1] * b[1] + a[2] * b[2]
}
pub fn cross(a: V3, b: V3) -> V3 {
    [
        a[1] * b[2] - a[2] * b[1],
        a[2] * b[0] - a[0] * b[2],
        a[0] * b[1] - a[1] * b[0],
    ]
}
pub fn norm(a: V3) -> f64 {
    dot(a, a).sqrt()
}
pub fn normalize(a: V3) -> V3 {
    let n = norm(a);
    if n > 1e-15 {
        vscale(a, 1.0 / n)
    } else {
        [0.0; 3]
    }
}
pub fn dist(a: V3, b: V3) -> f64 {
    norm(vsub(a, b))
}

/// Legacy-compatible Frenet trihedron: T = prograde, N = the in-plane normal
/// (gravity minus its tangential component), B = T x N = orbit normal.
pub fn tnb_basis(r: V3, v: V3, a: V3) -> (V3, V3, V3) {
    let t = normalize(v);
    if norm(v) < 1e-12 {
        return ([0.0; 3], [0.0; 3], [0.0; 3]);
    }
    let mut n = vsub(a, vscale(t, dot(a, t)));
    if norm(n) < 1e-12 {
        let h = cross(r, v);
        if norm(h) > 1e-12 {
            n = normalize(cross(h, t));
        } else {
            let abs = [t[0].abs(), t[1].abs(), t[2].abs()];
            let reference = if abs[0] < abs[1] && abs[0] < abs[2] {
                [1.0, 0.0, 0.0]
            } else if abs[1] < abs[2] {
                [0.0, 1.0, 0.0]
            } else {
                [0.0, 0.0, 1.0]
            };
            n = normalize(cross(t, reference));
        }
    } else {
        n = normalize(n);
    }
    (t, n, cross(t, n))
}

#[derive(Clone, Debug)]
pub struct PlanNode {
    pub id: u64,
    pub burn_time: f64,
    /// Requested TNB impulse (prograde / normal / binormal), m/s.
    pub dv_tnb: V3,
    /// Burn-plot centre body (-1 = local parent/nearest body).
    pub firing_center: i32,
    pub executed: bool,
    pub anomalous: bool,
    /// Resolved HCI impulse and axes (filled by [`resolve_node`]).
    pub resolved_dv: V3,
    pub axes: [V3; 3],
    pub resolved: bool,
    pub resolved_t: f64,
    pub resolved_pos: V3,
}

impl PlanNode {
    pub fn new(burn_time: f64, dv_tnb: V3) -> Self {
        Self {
            id: 0,
            burn_time,
            dv_tnb,
            firing_center: -1,
            executed: false,
            anomalous: false,
            resolved_dv: [0.0; 3],
            axes: [[0.0; 3]; 3],
            resolved: false,
            resolved_t: burn_time,
            resolved_pos: [0.0; 3],
        }
    }

    pub fn with_center(mut self, center: i32) -> Self {
        self.firing_center = center;
        self
    }

    pub fn dv_magnitude(&self) -> f64 {
        norm(self.dv_tnb)
    }
}

#[derive(Clone, Debug, Default)]
pub struct Plan {
    /// Sorted by burn_time (executed nodes keep their place).
    pub nodes: Vec<PlanNode>,
    pub selected: Option<usize>,
    next_id: u64,
}

impl Plan {
    pub fn new() -> Self {
        Self::default()
    }

    pub fn sort(&mut self) {
        let selected_id = self.selected.and_then(|i| self.nodes.get(i)).map(|n| n.id);
        self.nodes
            .sort_by(|a, b| a.burn_time.total_cmp(&b.burn_time));
        if let Some(id) = selected_id {
            self.selected = self.nodes.iter().position(|n| n.id == id);
        }
    }

    pub fn insert(&mut self, mut node: PlanNode) -> usize {
        self.next_id += 1;
        node.id = self.next_id;
        let id = node.id;
        self.nodes.push(node);
        self.sort();
        self.nodes.iter().position(|n| n.id == id).unwrap_or(0)
    }

    pub fn remove(&mut self, index: usize) {
        if index < self.nodes.len() {
            self.nodes.remove(index);
            if self.selected == Some(index) {
                self.selected = None;
            } else if let Some(sel) = self.selected {
                if sel > index {
                    self.selected = Some(sel - 1);
                }
            }
        }
    }

    pub fn next_unexecuted(&self, after: f64) -> Option<usize> {
        self.nodes
            .iter()
            .enumerate()
            .filter(|(_, n)| !n.executed && !n.anomalous && n.burn_time >= after - 1e-9)
            .min_by(|(_, a), (_, b)| a.burn_time.total_cmp(&b.burn_time))
            .map(|(i, _)| i)
    }

    pub fn first_unexecuted(&self) -> Option<usize> {
        self.nodes.iter().position(|n| !n.executed && !n.anomalous)
    }

    pub fn reset_executed(&mut self) {
        for n in &mut self.nodes {
            n.executed = false;
            n.anomalous = false;
        }
    }
}

#[derive(Clone, Debug)]
pub struct ActiveBurn {
    pub node_index: usize,
    pub dir: V3,
    pub accel: f64,
    pub start: f64,
    pub end: f64,
    pub target_dv: f64,
}

#[derive(Clone, Debug, Default)]
pub struct Flight {
    pub plan: Plan,
    pub active_burn: Option<ActiveBurn>,
    pub dead: bool,
    pub warp_index: usize,
    pub paused: bool,
    /// Warp-to target sim time (None = free warp).
    pub warp_target: Option<f64>,
    pub throttle: f64,
    pub central_body: i32,
    pub frame: String,
    /// If false, `run_until` only coasts; the application drives the engine,
    /// A.S.S. and explicit node execution (M5.7).  Defaults to true for M5 tests.
    pub auto_execute: bool,
}

#[derive(Clone, Debug, Default)]
pub struct RunOutcome {
    pub events: Vec<PcEvent>,
    pub completed_burns: usize,
    /// True when a burn is still in progress at the requested time.
    pub burning: bool,
}

impl Flight {
    pub fn new() -> Self {
        Self {
            plan: Plan::new(),
            active_burn: None,
            dead: false,
            warp_index: 0,
            paused: true,
            warp_target: None,
            throttle: 0.0,
            central_body: -1,
            frame: "HCI".to_string(),
            auto_execute: true,
        }
    }

    pub fn add_node(&mut self, burn_time: f64, dv_tnb: V3) -> usize {
        let node = PlanNode::new(burn_time, dv_tnb);
        self.plan.insert(node)
    }
}

/// Resolve a node's TNB impulse at the simulation's current state (which must
/// already be at/near the burn-plot time).
pub fn resolve_node(sim: &Simulation, node: &mut PlanNode) -> bool {
    let st = sim.state();
    let ship = sim.ship_body();
    let center = choose_center(sim, node.firing_center);
    let (r, v, a) = relative_burn_state(sim, &st, center);
    let (t, n, b) = tnb_basis(r, v, a);
    if norm(t) == 0.0 {
        return false;
    }
    node.axes = [t, n, b];
    node.resolved_dv = vadd(
        vscale(t, node.dv_tnb[0]),
        vadd(vscale(n, node.dv_tnb[1]), vscale(b, node.dv_tnb[2])),
    );
    node.resolved = true;
    node.resolved_t = st.t;
    node.resolved_pos = st.pos;
    let _ = ship;
    true
}

pub fn choose_center(sim: &Simulation, requested: i32) -> i32 {
    if requested >= 0 && requested < sim.ship_body() {
        return requested;
    }
    sim.central_body()
}

fn relative_burn_state(sim: &Simulation, st: &PcShipState, center: i32) -> (V3, V3, V3) {
    if center >= 0 && center < sim.ship_body() {
        let (cp, cv) = sim.body_state(center, st.t).unwrap_or(([0.0; 3], [0.0; 3]));
        let r = vsub(st.pos, cp);
        let v = vsub(st.vel, cv);
        let a = vsub(
            sim.gravity_at(st.pos, st.t, sim.ship_body()),
            sim.gravity_at(cp, st.t, center),
        );
        (r, v, a)
    } else {
        let r = st.pos;
        let v = st.vel;
        let a = sim.gravity_at(st.pos, st.t, sim.ship_body());
        (r, v, a)
    }
}

fn apply_impulse(sim: &Simulation, dv: V3) {
    let st = sim.state();
    let next = PcShipState {
        vel: vadd(st.vel, dv),
        ..st
    };
    sim.set_state(&next);
}

fn mark_executed(flight: &mut Flight, index: usize) {
    if let Some(n) = flight.plan.nodes.get_mut(index) {
        n.executed = true;
    }
}

/// Advance the simulation from its current time to `target`, executing any
/// due plan nodes (finite centered burns, or instantaneous impulses for an
/// engine-less ship).  A burn that straddles `target` stays active and is
/// resumed by the next call.
pub fn run_until(sim: &Simulation, flight: &mut Flight, target: f64) -> SimResult<RunOutcome> {
    let mut out = RunOutcome::default();
    if flight.dead || target <= sim.time() + 1e-9 {
        return Ok(out);
    }
    if !flight.auto_execute {
        let events = sim.step(target)?;
        out.events.extend(events.iter().copied());
        if !events.is_empty() {
            flight.dead = true;
        }
        return Ok(out);
    }
    loop {
        if flight.dead {
            break;
        }
        let now = sim.time();
        if target <= now + 1e-9 {
            break;
        }
        if let Some(ab) = flight.active_burn.clone() {
            let to = ab.end.min(target);
            let events = sim.step(to)?;
            out.events.extend(events.iter().copied());
            if events.iter().any(|e| e.type_ != PC_EVENT_DV_REACHED) {
                flight.dead = true;
                sim.thrust_off();
                flight.active_burn = None;
                break;
            }
            if events.iter().any(|e| e.type_ == PC_EVENT_DV_REACHED) || sim.time() >= ab.end - 1e-9
            {
                sim.thrust_off();
                mark_executed(flight, ab.node_index);
                flight.active_burn = None;
                out.completed_burns += 1;
                if target <= sim.time() + 1e-9 {
                    break;
                }
                continue;
            }
            // Burn still active at the requested time.
            out.burning = true;
            break;
        }

        let Some(idx) = flight.plan.next_unexecuted(now) else {
            let events = sim.step(target)?;
            out.events.extend(events.iter().copied());
            if !events.is_empty() {
                flight.dead = true;
            }
            break;
        };
        let node = flight.plan.nodes[idx].clone();
        let engine = sim.ship_visual().engine_accel() > 0.0;
        let dv_mag = node.dv_magnitude();

        if dv_mag <= 1e-9 {
            mark_executed(flight, idx);
            continue;
        }

        if node.burn_time > target + 1e-9 {
            let events = sim.step(target)?;
            out.events.extend(events.iter().copied());
            if !events.is_empty() {
                flight.dead = true;
            }
            break;
        }

        if !engine {
            // Instant impulse at the node time.
            if node.burn_time > now + 1e-9 {
                let events = sim.step(node.burn_time)?;
                out.events.extend(events.iter().copied());
                if !events.is_empty() {
                    flight.dead = true;
                    break;
                }
            }
            let mut node = flight.plan.nodes[idx].clone();
            resolve_node(sim, &mut node);
            apply_impulse(sim, node.resolved_dv);
            if let Some(n) = flight.plan.nodes.get_mut(idx) {
                n.resolved = node.resolved;
                n.resolved_dv = node.resolved_dv;
                n.axes = node.axes;
                n.resolved_t = node.resolved_t;
                n.resolved_pos = node.resolved_pos;
            }
            mark_executed(flight, idx);
            out.completed_burns += 1;
            continue;
        }

        let duration = sim.ship_visual().burn_duration(dv_mag);
        let mut start = node.burn_time - duration / 2.0;
        if start < now {
            start = now;
        }
        if start > sim.time() + 1e-9 {
            let events = sim.step(start)?;
            out.events.extend(events.iter().copied());
            if !events.is_empty() {
                flight.dead = true;
                break;
            }
        }
        let mut node = flight.plan.nodes[idx].clone();
        if !resolve_node(sim, &mut node) {
            // No usable state: mark anomalous and move on.
            if let Some(n) = flight.plan.nodes.get_mut(idx) {
                n.anomalous = true;
            }
            continue;
        }
        if let Some(n) = flight.plan.nodes.get_mut(idx) {
            n.resolved = true;
            n.resolved_dv = node.resolved_dv;
            n.axes = node.axes;
            n.resolved_t = node.resolved_t;
            n.resolved_pos = node.resolved_pos;
        }
        let resolved_mag = norm(node.resolved_dv);
        if resolved_mag <= 1e-9 {
            mark_executed(flight, idx);
            continue;
        }
        let end = start + duration;
        sim.set_thrust(
            normalize(node.resolved_dv),
            sim.ship_visual().engine_accel(),
            resolved_mag,
        );
        flight.active_burn = Some(ActiveBurn {
            node_index: idx,
            dir: normalize(node.resolved_dv),
            accel: sim.ship_visual().engine_accel(),
            start,
            end,
            target_dv: resolved_mag,
        });
        if end > target + 1e-9 {
            // Execute the visible part of the burn this call.
            let events = sim.step(target)?;
            out.events.extend(events.iter().copied());
            out.burning = true;
            if events.iter().any(|e| e.type_ != PC_EVENT_DV_REACHED) {
                flight.dead = true;
                sim.thrust_off();
                flight.active_burn = None;
            }
            break;
        }
        // Full burn fits in this call: loop back through the active-burn branch.
    }
    if let Some(ab) = flight.active_burn.clone() {
        out.burning = true;
        let _ = ab;
    }
    Ok(out)
}

/// Convenience: coast without a plan.
pub fn coast_until(sim: &Simulation, target: f64) -> SimResult<Vec<PcEvent>> {
    let mut flight = Flight::new();
    Ok(run_until(sim, &mut flight, target)?.events)
}

/// Resolve every unexecuted node from the current live state (for UI preview
/// of the next node).
pub fn resolve_plan(sim: &Simulation, plan: &mut Plan) {
    for node in &mut plan.nodes {
        if !node.executed && !node.resolved {
            // Only resolve nodes reachable at the current time; future nodes
            // are resolved by the prediction worker.
            if node.burn_time <= sim.time() + 1.0 {
                resolve_node(sim, node);
            }
        }
    }
}
