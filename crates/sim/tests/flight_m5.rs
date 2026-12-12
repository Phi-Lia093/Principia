//! M5 tests: TNB resolution, prediction/live consistency, finite burn
//! execution and the background prediction worker.
//!
//! Note: v1's `predictions/*.csv` were generated from a thinned prediction
//! trail and are inconsistent with the v1 live trajectory by kilometres at
//! interior samples (the trail's chord velocity/position interpolation).  M5
//! therefore validates prediction against the authoritative golden
//! *trajectory* and against the live v2 integrator, and validates the burn
//! frame physically; see docs/13 D022.

mod support;

use std::path::Path;
use std::time::{Duration, Instant};

use principia_sim::flight::{self, Flight, PlanNode, V3};
use principia_sim::prediction::{self, PredictionInput};

fn dist(a: V3, b: V3) -> f64 {
    ((a[0] - b[0]).powi(2) + (a[1] - b[1]).powi(2) + (a[2] - b[2]).powi(2)).sqrt()
}

fn golden_rows(root: &Path, id: &str) -> Vec<(f64, V3)> {
    let text = std::fs::read_to_string(
        root.join("tests/golden/scenarios")
            .join(id)
            .join("trajectory.csv"),
    )
    .expect("trajectory");
    let mut out = Vec::new();
    for (i, line) in text.lines().enumerate() {
        if i == 0 || line.trim().is_empty() {
            continue;
        }
        let f: Vec<&str> = line.split(',').collect();
        out.push((
            f[0].parse().unwrap(),
            [
                f[1].parse().unwrap(),
                f[2].parse().unwrap(),
                f[3].parse().unwrap(),
            ],
        ));
    }
    out
}

fn row_at(rows: &[(f64, V3)], t: f64) -> Option<V3> {
    rows.iter()
        .find(|(rt, _)| (rt - t).abs() < 1e-6)
        .map(|(_, p)| *p)
}

#[test]
fn coast_prediction_consistent_with_live_and_golden() {
    let root = support::repo_root();
    if !support::data_available(&root) {
        eprintln!("skip: data missing");
        return;
    }
    let s = support::load_scenario(&root, "01_leo_coast").expect("load scenario");
    let horizon = 2.0 * 86400.0;
    let pred = prediction::predict(
        &s.simulation,
        &PredictionInput {
            horizon,
            sample_dt: 600.0,
            plan: Default::default(),
            include_plan: false,
        },
    )
    .expect("predict");
    assert!(pred.coast.len() >= 288, "points {}", pred.coast.len());
    let last = pred.coast.last().unwrap();

    // Live integrator, one continuous call.
    let live = s.simulation.clone_for_prediction().expect("clone");
    live.step(horizon).expect("live step");
    let live_pos = live.state().pos;
    let d_live = dist(last.pos, live_pos);
    println!(
        "coast end: pred={:?} live={:?} dp={d_live:.3} m",
        last.pos, live_pos
    );
    assert!(d_live < 1000.0, "prediction vs live {d_live} m");

    // The authoritative v1 trajectory at the same time.
    let rows = golden_rows(&root, "01_leo_coast");
    let g = row_at(&rows, horizon).expect("golden row");
    let d_golden = dist(last.pos, g);
    println!("coast end: golden error {d_golden:.3} m");
    assert!(d_golden < 1000.0, "prediction vs golden {d_golden} m");
}

#[test]
fn plan_prediction_consistent_with_live() {
    let root = support::repo_root();
    if !support::data_available(&root) {
        eprintln!("skip: data missing");
        return;
    }
    let s = support::load_scenario(&root, "01_leo_coast").expect("load scenario");
    let horizon = 2.0 * 86400.0;
    let mut plan = principia_sim::flight::Plan::new();
    plan.insert(PlanNode::new(3600.0, [100.0, 0.0, 0.0]).with_center(3));
    let pred = prediction::predict(
        &s.simulation,
        &PredictionInput {
            horizon,
            sample_dt: 600.0,
            plan: plan.clone(),
            include_plan: true,
        },
    )
    .expect("predict");
    assert_eq!(pred.markers.len(), 1, "resolved marker");
    let marker = &pred.markers[0];
    let dv_mag = flight::norm(marker.dv_hci);
    println!(
        "plan marker: t={:.3} |dv|={dv_mag:.6} (input 100)",
        marker.t
    );
    assert!((dv_mag - 100.0).abs() < 1e-6);

    let live = s.simulation.clone_for_prediction().expect("clone");
    let mut flight = Flight::new();
    flight.plan = plan;
    let outcome = flight::run_until(&live, &mut flight, horizon).expect("live plan");
    assert!(!flight.dead, "unexpected death {:?}", outcome.events);
    assert_eq!(outcome.completed_burns, 1);
    let last = pred.plan.last().expect("plan points");
    let d = dist(last.pos, live.state().pos);
    println!(
        "plan end: pred={:?} live={:?} dp={d:.3} m",
        last.pos,
        live.state().pos
    );
    assert!(d < 1000.0, "plan prediction vs live {d} m");
}

#[test]
fn tnb_resolution_is_physical() {
    let root = support::repo_root();
    if !support::data_available(&root) {
        eprintln!("skip: data missing");
        return;
    }
    let s = support::load_scenario(&root, "03_node_burn").expect("load scenario");
    let probe = s.simulation.clone_for_prediction().unwrap();
    probe.set_prediction_mode(false);
    probe.step(1800.0).unwrap();
    let mut node = PlanNode::new(1800.0, [300.0, 0.0, 50.0]).with_center(3);
    assert!(flight::resolve_node(&probe, &mut node));
    let st = probe.state();
    let (_cp, cv) = probe.body_state(3, st.t).unwrap();
    let vrel = [st.vel[0] - cv[0], st.vel[1] - cv[1], st.vel[2] - cv[2]];
    let t_expected = flight::normalize(vrel);
    let t_err = dist(node.axes[0], t_expected);
    let ortho = flight::norm(flight::cross(node.axes[0], node.axes[1]));
    let mag = flight::norm(node.resolved_dv);
    println!("TNB: t error {t_err:.3e}, |T x N|={ortho:.6}, |dv|={mag:.6} (expect 304.138)");
    assert!(t_err < 1e-12);
    assert!((ortho - 1.0).abs() < 1e-9);
    assert!((mag - 304.138).abs() < 0.01);

    // v1 resolved the node from a thinned trail's chord velocity, which lags
    // the exact prograde direction by ~2.5 degrees; that difference is
    // documented (D022) and is not treated as a v2 bug.
    let golden: serde_json::Value = serde_json::from_str(
        &std::fs::read_to_string(root.join("tests/golden/scenarios/03_node_burn/plan.json"))
            .unwrap(),
    )
    .unwrap();
    let golden_axes: Vec<Vec<f64>> = golden["flight_plan"][0]["dv_axes"]
        .as_array()
        .unwrap()
        .iter()
        .map(|v| {
            v.as_array()
                .unwrap()
                .iter()
                .map(|x| x.as_f64().unwrap())
                .collect()
        })
        .collect();
    let golden_t = [golden_axes[0][0], golden_axes[0][1], golden_axes[0][2]];
    let chord_err = dist(node.axes[0], golden_t);
    println!(
        "v1 chord-velocity prograde offset: {chord_err:.4} (angle ~{:.2} deg)",
        chord_err.asin().to_degrees()
    );
    assert!(chord_err < 0.06, "unexpected chord offset {chord_err}");
}

#[test]
fn finite_burn_execution_and_dv() {
    let root = support::repo_root();
    if !support::data_available(&root) {
        eprintln!("skip: data missing");
        return;
    }
    let s = support::load_scenario(&root, "03_node_burn").expect("load scenario");
    let node = s.plan.as_ref().expect("golden node");
    let dv_tnb = node.dv_tnb.expect("dv_tnb");
    let mut plan = principia_sim::flight::Plan::new();
    plan.insert(PlanNode::new(node.burn_time, dv_tnb).with_center(node.firing_center.unwrap_or(3)));
    let target = s.rows.last().unwrap().t;
    // Predict from the initial state before the live run mutates the session.
    let pred = prediction::predict(
        &s.simulation,
        &PredictionInput {
            horizon: target,
            sample_dt: 3600.0,
            plan: plan.clone(),
            include_plan: true,
        },
    )
    .expect("predict");
    let mut flight = Flight::new();
    flight.plan = plan;
    let outcome = flight::run_until(&s.simulation, &mut flight, target).expect("run");
    assert!(!flight.dead, "unexpected death: {:?}", outcome.events);
    assert_eq!(outcome.completed_burns, 1);
    let st = s.simulation.state();
    println!(
        "burn: t={:.3}, dv_used={:.6}, pos={:?}",
        st.t, st.dv_used, st.pos
    );
    assert!((st.dv_used - 304.138).abs() < 0.5, "dv_used {}", st.dv_used);

    // The plan prediction must agree with the live execution at the end.
    let last = pred.plan.last().expect("plan point");
    eprintln!(
        "burn pred last t={} count={} pos={:?}",
        last.t,
        pred.plan.len(),
        last.pos
    );
    let d = dist(last.pos, st.pos);
    println!("burn end: prediction error {d:.3} m");
    assert!(d < 1000.0, "burn prediction vs live {d} m");
}

#[test]
fn prediction_90d_stays_bound() {
    let root = support::repo_root();
    if !support::data_available(&root) {
        eprintln!("skip: data missing");
        return;
    }
    let s = support::load_scenario(&root, "01_leo_coast").expect("load scenario");
    let pred = prediction::predict(
        &s.simulation,
        &PredictionInput {
            horizon: 90.0 * 86400.0,
            sample_dt: 21600.0,
            plan: Default::default(),
            include_plan: false,
        },
    )
    .expect("predict");
    let earth = s.simulation.body_index("Earth").unwrap();
    let mut max_r: f64 = 0.0;
    for p in &pred.coast {
        let (ep, _) = s.simulation.body_state(earth, p.t).unwrap();
        let r = dist(p.pos, ep);
        max_r = max_r.max(r);
    }
    println!(
        "90d coast: {} points, max Earth radius {:.1} km",
        pred.coast.len(),
        max_r / 1000.0
    );
    assert!(max_r < 2.0e7, "LEO prediction escaped: {max_r} m");
}

#[test]
fn adaptive_prediction_sampling_is_dense_enough_for_smooth_trails() {
    let root = support::repo_root();
    if !support::data_available(&root) {
        eprintln!("skip: data missing");
        return;
    }
    let s = support::load_scenario(&root, "01_leo_coast").expect("load scenario");
    let pred = prediction::predict(
        &s.simulation,
        &PredictionInput {
            horizon: 3600.0,
            sample_dt: 0.0,
            plan: Default::default(),
            include_plan: false,
        },
    )
    .expect("predict");
    let mut max_gap: f64 = 0.0;
    for pair in pred.coast.windows(2) {
        max_gap = max_gap.max(pair[1].t - pair[0].t);
    }
    println!(
        "adaptive prediction: {} points, max gap {:.1} s",
        pred.coast.len(),
        max_gap
    );
    assert!(
        pred.coast.len() >= 15,
        "adaptive sampling too sparse: {} points",
        pred.coast.len()
    );
    assert!(
        max_gap <= 300.0,
        "adaptive sample gap {max_gap:.1} s too large for a LEO trail"
    );
}

#[test]
fn prediction_worker_returns_result() {
    let root = support::repo_root();
    if !support::data_available(&root) {
        eprintln!("skip: data missing");
        return;
    }
    let s = support::load_scenario(&root, "01_leo_coast").expect("load scenario");
    let mut worker = principia_sim::prediction::PredictionWorker::new();
    let id = worker.request(
        &s.simulation,
        PredictionInput {
            horizon: 3600.0,
            sample_dt: 600.0,
            plan: Default::default(),
            include_plan: false,
        },
    );
    let deadline = Instant::now() + Duration::from_secs(30);
    let mut got = None;
    while Instant::now() < deadline {
        if let Some((rid, result)) = worker.try_recv() {
            if rid == id {
                got = Some(result);
                break;
            }
        }
        std::thread::sleep(Duration::from_millis(10));
    }
    let result = got.expect("worker timeout").expect("worker result");
    assert!(!result.coast.is_empty());
    println!("prediction worker: {} points", result.coast.len());
}
