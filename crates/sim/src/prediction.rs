//! M5 forward predictions: coast + plan trajectories, resolved node markers,
//! and a background worker (one thread, stale results discarded by id).

use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::{Arc, Condvar, Mutex};
use std::thread::JoinHandle;

use principia_core::{PcEvent, PC_EVENT_IMPACT, PC_EVENT_OVERHEAT};

use crate::flight::{self, run_until, Flight, Plan, V3};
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
            sample_dt: 0.0,
            plan: Plan::new(),
            include_plan: false,
        }
    }

    pub fn with_plan(horizon: f64, plan: Plan) -> Self {
        Self {
            horizon,
            sample_dt: 0.0,
            plan,
            include_plan: true,
        }
    }

    fn dt(&self) -> f64 {
        self.sample_dt
    }
}

/// Legacy helper: a fixed sample spacing for callers that want one.  The
/// normal path uses `sample_dt = 0`, i.e. curvature-adaptive sampling.
pub fn suggest_sample_dt(horizon: f64) -> f64 {
    if horizon <= 90.0 * 86400.0 {
        600.0
    } else {
        3600.0
    }
}

/// Adaptive sample spacing for the current state: target ~12 degrees of
/// central-body orbital phase per sample.  The renderer subdivides the C¹
/// curve in screen space, so this only has to keep the interpolant close to
/// the true trajectory.
fn adaptive_sample_dt(sim: &Simulation, remaining: f64) -> f64 {
    const TARGET_ANGLE: f64 = 12.0 * std::f64::consts::PI / 180.0;
    let st = sim.state();
    let central = sim.central_body();
    if central >= 0 {
        if let Ok((cp, cv)) = sim.body_state(central, st.t) {
            let r = flight::vsub(st.pos, cp);
            let v = flight::vsub(st.vel, cv);
            let rn = flight::norm(r);
            if rn > 1.0 {
                let omega = flight::norm(flight::cross(r, v)) / (rn * rn);
                if omega > 0.0 {
                    return (TARGET_ANGLE / omega).clamp(30.0, 1800.0).min(remaining);
                }
            }
        }
    }
    remaining.clamp(30.0, 3600.0)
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
    let mut target = (t_start
        + if dt > 0.0 {
            dt
        } else {
            adaptive_sample_dt(&clone, t_end - t_start)
        })
    .min(t_end);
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
        let step = if dt > 0.0 {
            dt
        } else {
            adaptive_sample_dt(&clone, t_end - clone.time())
        };
        target = (target + step).min(t_end);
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

#[derive(Default)]
struct Shared {
    /// Single pending job: a newer request overwrites an older one, exactly
    /// like Principia's `RecurringThread` input slot.  This is what keeps warp
    /// and active burns from queuing minutes of stale predictions.
    job: Mutex<Option<Job>>,
    /// Single result slot: only the latest completed prediction survives.
    result: Mutex<Option<JobResult>>,
    wake: Condvar,
    stop: AtomicBool,
}

/// Background prediction with single-slot request/result semantics.
///
/// `request` never blocks and never queues: if the worker is busy, the new
/// request replaces the pending one; the caller keeps drawing the previous
/// prediction until a result appears via `try_recv`.
pub struct PredictionWorker {
    shared: Arc<Shared>,
    next_id: u64,
    thread: Option<JoinHandle<()>>,
}

impl PredictionWorker {
    pub fn new() -> Self {
        let shared = Arc::new(Shared::default());
        let worker_shared = Arc::clone(&shared);
        let thread = std::thread::Builder::new()
            .name("principia-prediction".to_string())
            .spawn(move || loop {
                let job = {
                    let mut slot = worker_shared.job.lock().expect("prediction job mutex");
                    while slot.is_none() && !worker_shared.stop.load(Ordering::Relaxed) {
                        slot = worker_shared
                            .wake
                            .wait(slot)
                            .expect("prediction job condvar");
                    }
                    if worker_shared.stop.load(Ordering::Relaxed) {
                        return;
                    }
                    slot.take()
                };
                let Some(job) = job else { continue };
                let result = predict(&job.sim, &job.input).map_err(|e| e.to_string());
                *worker_shared
                    .result
                    .lock()
                    .expect("prediction result mutex") = Some(JobResult { id: job.id, result });
            })
            .ok();
        Self {
            shared,
            next_id: 1,
            thread,
        }
    }

    /// Queue a prediction; returns its id.  The worker coalesces this with any
    /// newer request; the caller compares ids to discard stale results.
    pub fn request(&mut self, sim: &Simulation, input: PredictionInput) -> u64 {
        let id = self.next_id;
        self.next_id += 1;
        let sim = match sim.clone_for_prediction() {
            Ok(s) => s,
            Err(_) => return id,
        };
        *self.shared.job.lock().expect("prediction job mutex") = Some(Job { id, sim, input });
        self.shared.wake.notify_one();
        id
    }

    pub fn try_recv(&self) -> Option<(u64, Result<Prediction, String>)> {
        self.shared
            .result
            .lock()
            .expect("prediction result mutex")
            .take()
            .map(|r| (r.id, r.result))
    }

    pub fn shutdown(&mut self) {
        self.shared.stop.store(true, Ordering::Relaxed);
        self.shared.wake.notify_all();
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
