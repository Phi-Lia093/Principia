//! M1/M2 golden comparison: the v2 C11 kernel + v2 data/sim loading vs the
//! frozen v1 baseline.
//!
//! For every scenario in `tests/golden/scenarios/` we load the v2 scenario
//! (`config/v2/scenario.json` + body catalog + SPK kernels), apply the golden
//! per-scenario ship variant/initial state, integrate with the same chunking as
//! the v1 generator, and compare every sampled state.  Burns use the resolved
//! golden impulse (T/N/B resolution itself is M5).
//!
//! Parity policy (docs/13 D017): the adaptive step controller is
//! discontinuous, so round-off-level force differences can change the step
//! sequence.  M1/M2 compare physically meaningful quantities:
//!   - sampled position <= 1 km, velocity <= 1 m/s over <= 1 year;
//!   - event type/time (impact <= 5 s vs v1, overheat <= 2 s);
//!   - impact point on the body surface (|altitude| <= 10 m);
//!   - scheduled-burn delivered dv within 0.5 m/s.

mod support;

use std::time::Instant;

use principia_core::{PcEvent, PC_EVENT_IMPACT, PC_EVENT_OVERHEAT};
use support::{load_scenario, repo_root, ScenarioData};

struct Burn {
    bstart: f64,
    bend: f64,
    dir: [f64; 3],
    accel: f64,
}

fn burn_from_golden(s: &ScenarioData) -> Option<Burn> {
    let node = s.plan.as_ref()?;
    let dv = node.dv;
    let mag = (dv[0] * dv[0] + dv[1] * dv[1] + dv[2] * dv[2]).sqrt();
    if mag <= 1e-9 || s.ship_thrust <= 0.0 {
        return None;
    }
    let accel = s.ship_thrust / s.ship_mass;
    let duration = mag / accel;
    Some(Burn {
        bstart: node.burn_time - duration / 2.0,
        bend: node.burn_time + duration / 2.0,
        dir: [dv[0] / mag, dv[1] / mag, dv[2] / mag],
        accel,
    })
}

/// Step the sim to `target`, splitting at the burn window when needed.
fn advance_to(s: &ScenarioData, burn: Option<&Burn>, target: f64) -> Vec<PcEvent> {
    let mut out = Vec::new();
    loop {
        let t = s.simulation.time();
        if t >= target - 1e-9 {
            break;
        }
        if let Some(b) = burn {
            if t < b.bstart - 1e-9 && b.bstart < target - 1e-9 {
                let ev = s.simulation.step(b.bstart).expect("step to burn start");
                if !ev.is_empty() {
                    out.extend(ev);
                    break;
                }
                continue;
            }
            if t >= b.bstart - 1e-9 && t < b.bend - 1e-9 {
                s.simulation.set_thrust(b.dir, b.accel, 0.0);
                let to = b.bend.min(target);
                let ev = s.simulation.step(to).expect("step during burn");
                if s.simulation.time() >= b.bend - 1e-9 {
                    s.simulation.thrust_off();
                }
                if !ev.is_empty() {
                    out.extend(ev);
                    break;
                }
                continue;
            }
        }
        let ev = s.simulation.step(target).expect("step");
        if !ev.is_empty() {
            out.extend(ev);
            break;
        }
    }
    out
}

fn dist(a: &[f64; 3], b: &[f64; 3]) -> f64 {
    ((a[0] - b[0]).powi(2) + (a[1] - b[1]).powi(2) + (a[2] - b[2]).powi(2)).sqrt()
}

fn event_kind(ev: &PcEvent) -> &'static str {
    match ev.type_ {
        PC_EVENT_IMPACT => "impact",
        PC_EVENT_OVERHEAT => "overheat",
        _ => "other",
    }
}

struct Stats {
    max_pos: f64,
    max_vel: f64,
    rows: usize,
}

fn run_scenario(id: &str) -> Result<Stats, String> {
    let root = repo_root();
    let s = load_scenario(&root, id)?;
    let burn = burn_from_golden(&s);
    let mut stats = Stats {
        max_pos: 0.0,
        max_vel: 0.0,
        rows: 0,
    };
    let mut death: Option<PcEvent> = None;
    let event_t = s.expected_events.first().map(|e| e.t);
    for (i, row) in s.rows.iter().enumerate() {
        if event_t.is_some() && row.t >= event_t.unwrap() - 1e-9 {
            break;
        }
        let ev = if i == 0 {
            Vec::new()
        } else {
            advance_to(&s, burn.as_ref(), row.t)
        };
        if !ev.is_empty() {
            death = Some(ev[0]);
        }
        let st = s.simulation.state();
        let dp = dist(&st.pos, &row.pos);
        let dv = dist(&st.vel, &row.vel);
        if std::env::var_os("GOLDEN_DEBUG").is_some() {
            eprintln!(
                "DEBUG {id} row={i} t={:.3} dp={dp:.9e} dv={dv:.9e} alt={:.1} skin={:.3}",
                row.t, row.alt, st.skin_temp
            );
        }
        stats.max_pos = stats.max_pos.max(dp);
        stats.max_vel = stats.max_vel.max(dv);
        stats.rows += 1;
        if death.is_some() {
            break;
        }
    }

    // Event scenarios: integrate to our own event (see D017).
    if !s.expected_events.is_empty() && death.is_none() {
        while s.simulation.time() < s.duration {
            let next = (s.simulation.time() + s.sample_dt).min(s.duration);
            let ev = advance_to(&s, None, next);
            if !ev.is_empty() {
                death = Some(ev[0]);
                break;
            }
            if next <= s.simulation.time() + 1e-9 {
                break;
            }
        }
    }

    if let Some(exp) = s.expected_events.first() {
        let ev = death.ok_or_else(|| format!("{id}: expected {:?}, sim did not die", exp.type_))?;
        let kind = event_kind(&ev);
        if kind != exp.type_ {
            return Err(format!("{id}: event type {kind} != {}", exp.type_));
        }
        let dt = (ev.t - exp.t).abs();
        let tol = if kind == "impact" { 5.0 } else { 2.0 };
        if dt > tol {
            return Err(format!(
                "{id}: event time mismatch dt={dt:.6}s (tolerance {tol}s; golden t={:.6})",
                exp.t
            ));
        }
        if kind == "impact" {
            let body = ev.body.max(0) as usize;
            let (bp, _) = s
                .simulation
                .body_state(ev.body, ev.t)
                .map_err(|e| format!("{id}: event body state: {e}"))?;
            let radius = s.body_radii.get(body).copied().unwrap_or(0.0);
            let alt = dist(&ev.pos, &bp) - radius;
            if alt.abs() > 10.0 {
                return Err(format!(
                    "{id}: impact point altitude {alt:.3} m not on the surface"
                ));
            }
        }
        eprintln!(
            "{id}: event {kind} t={:.6} (golden {:.6}, dt={dt:.6}s)",
            ev.t, exp.t
        );
    } else if death.is_some() {
        return Err(format!("{id}: unexpected death {death:?}"));
    }

    if let (Some(expected), Some(_)) = (s.dv_used_expected, burn.as_ref()) {
        let got = s.simulation.state().dv_used;
        if (got - expected).abs() > 0.5 {
            return Err(format!(
                "{id}: delivered dv {got:.3} m/s != golden {expected:.3} m/s"
            ));
        }
    }

    let pos_tol = 1000.0;
    let vel_tol = 1.0;
    if stats.max_pos > pos_tol || stats.max_vel > vel_tol {
        return Err(format!(
            "{id}: golden mismatch max_pos={:.3} m max_vel={:.3e} m/s rows={}",
            stats.max_pos, stats.max_vel, stats.rows
        ));
    }
    println!(
        "{id}: rows={} max_pos={:.3} m max_vel={:.3e} m/s burn={}",
        stats.rows,
        stats.max_pos,
        stats.max_vel,
        burn.is_some()
    );
    Ok(stats)
}

#[test]
fn golden_scenarios_match_v1() {
    let root = repo_root();
    if !support::data_available(&root) {
        eprintln!("skip: data/de440s.bsp or config/v2/scenario.json not present");
        return;
    }
    let ids = [
        "01_leo_coast",
        "02_eccentric",
        "03_node_burn",
        "04_reentry_crash",
        "05_reentry_overheat",
        "06_heliocentric",
    ];
    let mut failures = Vec::new();
    for id in ids {
        if let Err(e) = run_scenario(id) {
            failures.push(e);
        }
    }
    assert!(
        failures.is_empty(),
        "golden mismatches:\n{}",
        failures.join("\n")
    );
}

#[test]
fn m1_timing_baseline() {
    if cfg!(debug_assertions) {
        eprintln!("skip: timing baseline is release-only");
        return;
    }
    let root = repo_root();
    if !support::data_available(&root) {
        eprintln!("skip: data missing");
        return;
    }
    // 1-year LEO live integration (v1 reference: 3.85 s on the M0 machine).
    let start = Instant::now();
    let leo = load_scenario(&root, "01_leo_coast").expect("load 01");
    let earth = leo
        .body_names
        .iter()
        .position(|n| n == "Earth")
        .expect("Earth") as i32;
    let e0 = rel_energy(&leo, earth);
    leo.simulation
        .step(365.0 * 86400.0)
        .expect("1-year integrate");
    let leo_live = start.elapsed();
    let e1 = rel_energy(&leo, earth);
    let drift = ((e1 - e0) / e0).abs();
    println!("M1 energy: 1y LEO relative drift={drift:.3e}");

    // 1-year heliocentric cruise.
    let start = Instant::now();
    let helio = load_scenario(&root, "06_heliocentric").expect("load 06");
    helio
        .simulation
        .step(365.0 * 86400.0)
        .expect("1-year helio");
    let helio_live = start.elapsed();

    // 90-day prediction: clone the initial LEO state and use the prediction cap.
    let pstart = Instant::now();
    let p = load_scenario(&root, "01_leo_coast").expect("load 01");
    let pred = p.simulation.clone_for_prediction().expect("clone");
    pred.set_prediction_mode(true);
    pred.step(90.0 * 86400.0).expect("predict");
    let prediction = pstart.elapsed();

    println!(
        "M1 timing (debug={}): 1y LEO={:.3}s, 1y helio={:.3}s, 90d prediction={:.3}s",
        cfg!(debug_assertions),
        leo_live.as_secs_f64(),
        helio_live.as_secs_f64(),
        prediction.as_secs_f64()
    );
    // See docs/14: the M0 target (5 s / 1.5 s) was set on a faster machine;
    // this machine runs the v1 kernel at 6.03 s for the same 1-year LEO case.
    assert!(
        leo_live.as_secs_f64() < 12.0,
        "1-year LEO integration too slow"
    );
    assert!(prediction.as_secs_f64() < 4.0, "90d prediction too slow");
    assert!(drift < 5e-4, "LEO 1-year energy drift too large");
}

fn rel_energy(s: &ScenarioData, earth: i32) -> f64 {
    let st = s.simulation.state();
    let (bp, bv) = s.simulation.body_state(earth, st.t).expect("Earth state");
    let rx = st.pos[0] - bp[0];
    let ry = st.pos[1] - bp[1];
    let rz = st.pos[2] - bp[2];
    let vx = st.vel[0] - bv[0];
    let vy = st.vel[1] - bv[1];
    let vz = st.vel[2] - bv[2];
    let r = (rx * rx + ry * ry + rz * rz).sqrt();
    let mu = s.simulation.body_mu(earth);
    0.5 * (vx * vx + vy * vy + vz * vz) - mu / r
}
