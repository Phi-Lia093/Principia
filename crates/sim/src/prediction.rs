//! M5 forward predictions: coast + plan trajectories, resolved node markers,
//! and a background worker (one thread, stale results discarded by id).

use std::sync::mpsc::{channel, Receiver, Sender};
use std::thread::JoinHandle;

use principia_core::{PcEvent, PC_EVENT_IMPACT, PC_EVENT_OVERHEAT};

use crate::flight::{run_until, Flight, Plan, V3};
use crate::{SimResult, Simulation};

#[derive(Clone, Copy, Debug, Default)]
pub struct PredictionPoint {
    pub t: f64,
    pub pos: V3,
    pub vel: V3,
}

#[derive(Clone, Debug)]
pub struct PredictionMarker {
    pub t: f64,
    pub pos: V3,
    pub dv_tnb: V3,
    pub dv_hci: V3,
    pub axes: [V3; 3],
    pub anomalous: bool,
}

#[derive(Clone, Copy, Debug)]
pub struct ImpactPoint {
    pub t: f64,
    pub body: i32,
    pub pos: V3,
    pub overheat: bool,
}

#[derive(Clone, Debug, Default)]
pub struct Prediction {
    pub coast: Vec<PredictionPoint>,
    pub plan: Vec<PredictionPoint>,
    pub markers: Vec<PredictionMarker>,
    pub t_start: f64,
    pub t_end: f64,
    pub coast_impact: Option<ImpactPoint>,
    pub plan_impact: Option<ImpactPoint>,
    pub generation: u64,
}

#[derive(Clone, Debug)]
pub struct PredictionInput {
    pub horizon: f64,
    /// Sample spacing (s); 0 = pick a spacing from the horizon.
    pub sample_dt: f64,
    pub plan: Plan,
    pub include_plan: bool,
}

impl PredictionInput {
    pub fn coast(horizon: f64) -> Self {
        Self {
            horizon,
            sample_dt: suggest_sample_dt(horizon),
            plan: Plan::new(),
            include_plan: false,
        }
    }

    pub fn with_plan(horizon: f64, plan: Plan) -> Self {
        Self {
            horizon,
            sample_dt: suggest_sample_dt(horizon),
            plan,
            include_plan: true,
        }
    }

    fn dt(&self) -> f64 {
        if self.sample_dt > 0.0 {
            self.sample_dt
        } else {
            suggest_sample_dt(self.horizon)
        }
    }
}

/// Trail sample spacing: dense near the ship, coarse for long horizons.
pub fn suggest_sample_dt(horizon: f64) -> f64 {
    // Dense enough not to alias low orbits in the rendered trail for the
    // default 90-day horizon (LEO period is ~1.5 h).
    if horizon <= 90.0 * 86400.0 {
        600.0
    } else {
        3600.0
    }
}
fn point(sim: &Simulation) -> PredictionPoint {
    let st = sim.state();
    PredictionPoint {
        t: st.t,
        pos: st.pos,
        vel: st.vel,
    }
}

fn impact_of(events: &[PcEvent]) -> Option<ImpactPoint> {
    for ev in events {
        if ev.type_ == PC_EVENT_IMPACT || ev.type_ == PC_EVENT_OVERHEAT {
            return Some(ImpactPoint {
                t: ev.t,
                body: ev.body,
                pos: ev.pos,
                overheat: ev.type_ == PC_EVENT_OVERHEAT,
            });
        }
    }
    None
}

/// Integrate a clone of the live state along a fixed sample grid, optionally
/// executing `plan` (finite burns included).  Returns the world points and
/// the first fatal event.
fn sample_mission(
    sim: &Simulation,
    plan: &Plan,
    horizon: f64,
    dt: f64,
) -> SimResult<(Vec<PredictionPoint>, Option<ImpactPoint>, Plan)> {
    let clone = sim.clone_for_prediction()?;
    clone.set_prediction_mode(true);
    let t_start = clone.time();
    let t_end = t_start + horizon.max(0.0);
    let mut flight = Flight::new();
    flight.plan = plan.clone();
    let mut points = vec![point(&clone)];
    let mut impact = None;
    let mut target = (t_start + dt).min(t_end);
    loop {
        let outcome = run_until(&clone, &mut flight, target)?;
        if let Some(hit) = impact_of(&outcome.events) {
            impact = Some(hit);
            points.push(point(&clone));
            break;
        }
        let p = point(&clone);
        if points.last().map(|q| q.t) != Some(p.t) {
            points.push(p);
        }
        if flight.dead {
            break;
        }
        if target >= t_end - 1e-9 || clone.time() <= t_start {
            break;
        }
        if clone.time() < target - 1e-6 {
            break;
        }
        target = (target + dt).min(t_end);
    }
    Ok((points, impact, flight.plan))
}

pub fn predict(sim: &Simulation, input: &PredictionInput) -> SimResult<Prediction> {
    let dt = input.dt();
    let t_start = sim.time();
    let horizon = input.horizon.max(0.0);
    let (coast, coast_impact, _) = sample_mission(sim, &Plan::new(), horizon, dt)?;
    let (plan, plan_impact, resolved_plan) = if input.include_plan && !input.plan.nodes.is_empty() {
        sample_mission(sim, &input.plan, horizon, dt)?
    } else {
        (Vec::new(), None, input.plan.clone())
    };
    let t_end = t_start + horizon;
    let markers = resolved_plan
        .nodes
        .iter()
        .filter(|n| n.resolved && n.burn_time <= t_end + 1e-9)
        .map(|n| PredictionMarker {
            t: n.resolved_t,
            pos: n.resolved_pos,
            dv_tnb: n.dv_tnb,
            dv_hci: n.resolved_dv,
            axes: n.axes,
            anomalous: n.anomalous,
        })
        .collect();
    Ok(Prediction {
        coast,
        plan,
        markers,
        t_start,
        t_end,
        coast_impact,
        plan_impact,
        generation: 0,
    })
}

/* ------------------------------------------------------------------ */
/* Background worker                                                   */
/* ------------------------------------------------------------------ */

struct Job {
    id: u64,
    sim: Simulation,
    input: PredictionInput,
}

struct JobResult {
    id: u64,
    result: Result<Prediction, String>,
}

pub struct PredictionWorker {
    tx: Option<Sender<Job>>,
    rx: Receiver<JobResult>,
    next_id: u64,
    thread: Option<JoinHandle<()>>,
}

impl PredictionWorker {
    pub fn new() -> Self {
        let (job_tx, job_rx) = channel::<Job>();
        let (res_tx, res_rx) = channel::<JobResult>();
        let thread = std::thread::Builder::new()
            .name("principia-prediction".to_string())
            .spawn(move || {
                while let Ok(job) = job_rx.recv() {
                    let result = predict(&job.sim, &job.input).map_err(|e| e.to_string());
                    if res_tx.send(JobResult { id: job.id, result }).is_err() {
                        break;
                    }
                }
            })
            .ok();
        Self {
            tx: Some(job_tx),
            rx: res_rx,
            next_id: 1,
            thread,
        }
    }

    /// Queue a prediction; returns its id.  Stale results are ignored by the
    /// caller (compare ids).
    pub fn request(&mut self, sim: &Simulation, input: PredictionInput) -> u64 {
        let id = self.next_id;
        self.next_id += 1;
        let sim = match sim.clone_for_prediction() {
            Ok(s) => s,
            Err(_) => return id,
        };
        if let Some(tx) = &self.tx {
            let _ = tx.send(Job { id, sim, input });
        }
        id
    }

    pub fn try_recv(&self) -> Option<(u64, Result<Prediction, String>)> {
        self.rx.try_recv().ok().map(|r| (r.id, r.result))
    }

    pub fn shutdown(&mut self) {
        self.tx = None;
        if let Some(t) = self.thread.take() {
            let _ = t.join();
        }
    }
}

impl Default for PredictionWorker {
    fn default() -> Self {
        Self::new()
    }
}

impl Drop for PredictionWorker {
    fn drop(&mut self) {
        self.shutdown();
    }
}
