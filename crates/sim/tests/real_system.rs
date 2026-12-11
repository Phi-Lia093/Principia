//! Real-solar-system equivalence (the v2 counterpart of the v1 `test_real`):
//! every ephemeris body's state at the scenario epoch must equal the frozen
//! golden kernel state, and the scenario must build a steppable simulation.

use std::path::Path;

use principia_core::PcShipState;

fn repo_root() -> std::path::PathBuf {
    std::path::PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../..")
}

fn parse_golden_bodies(path: &Path) -> Vec<(String, [f64; 3], [f64; 3])> {
    let text = std::fs::read_to_string(path).expect("read initial_bodies.csv");
    let mut out = Vec::new();
    for (i, line) in text.lines().enumerate() {
        if i == 0 || line.trim().is_empty() {
            continue;
        }
        let f: Vec<&str> = line.split(',').collect();
        if f.len() < 14 {
            continue;
        }
        let num = |k: usize| f[k].parse::<f64>().unwrap();
        out.push((
            f[1].to_string(),
            [num(8), num(9), num(10)],
            [num(11), num(12), num(13)],
        ));
    }
    out
}

#[test]
fn real_system_matches_golden_epoch() {
    let root = repo_root();
    if !root.join("data/de440s.bsp").is_file() || !root.join("config/v2/scenario.json").is_file() {
        eprintln!("skip: data/config not present");
        return;
    }
    let golden =
        parse_golden_bodies(&root.join("tests/golden/scenarios/01_leo_coast/initial_bodies.csv"));
    let loaded = principia_sim::load(&root, Path::new("config/v2/scenario.json")).expect("load");
    assert_eq!(loaded.bodies.bodies.len(), 33);
    assert_eq!(loaded.scenario.kernels.len(), 10);
    assert!(loaded.ephem.segments().len() >= 1000);
    let body_names: Vec<String> = loaded
        .bodies
        .bodies
        .iter()
        .map(|b| b.name.clone())
        .collect();

    let world = loaded.into_default_simulation().expect("build simulation");
    assert_eq!(world.body_count(), 34);
    let ship = world.ship_body();
    assert_eq!(ship, 33);

    let mut worst_pos = 0.0f64;
    let mut worst_vel = 0.0f64;
    for (name, gpos, gvel) in &golden {
        if name == "Ship" {
            continue;
        }
        // Body indices follow the v2 catalog; the catalog order is the legacy
        // bodies.json order, which is also the golden CSV order.
        let body = body_names
            .iter()
            .position(|b| b == name)
            .unwrap_or_else(|| panic!("missing body {name}"));
        let (p, v) = world
            .body_state(body as i32, 0.0)
            .unwrap_or_else(|e| panic!("{name}: {e}"));
        let dp =
            ((p[0] - gpos[0]).powi(2) + (p[1] - gpos[1]).powi(2) + (p[2] - gpos[2]).powi(2)).sqrt();
        let dv =
            ((v[0] - gvel[0]).powi(2) + (v[1] - gvel[1]).powi(2) + (v[2] - gvel[2]).powi(2)).sqrt();
        worst_pos = worst_pos.max(dp);
        worst_vel = worst_vel.max(dv);
    }
    // Kernels are the same bytes; the C evaluator must reproduce them exactly.
    assert!(worst_pos < 1e-3, "worst body position error {worst_pos} m");
    assert!(
        worst_vel < 1e-6,
        "worst body velocity error {worst_vel} m/s"
    );

    // The default ship state comes from the scenario and is steppable.
    let st = world.state();
    assert!((st.pos[0]).is_finite() && (st.vel[0]).is_finite());
    world.step(3600.0).expect("step 1 hour");
    assert!(world.time() > 0.0);
    let _ = PcShipState::default();
}
