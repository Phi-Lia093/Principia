//! Shared M2 golden test support: build a `principia_sim::Simulation` from the
//! v2 config (`config/v2/scenario.json` + `bodies.json` + kernels) and the
//! frozen golden baseline, then compare trajectories.
//!
//! The v2 data loader replaces the M1 test-only legacy config parsing; the
//! per-scenario overrides (ship engine / skin-temperature limit / initial
//! state) still come from the golden `scenario.json` + `initial_bodies.csv`
//! because those describe the v1 test variant, not the shipped scenario.

#![allow(dead_code)]

use std::path::{Path, PathBuf};

use principia_core::PcShipState;
use principia_sim::Simulation;
use serde::Deserialize;

pub fn repo_root() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../..")
}

pub fn data_available(root: &Path) -> bool {
    root.join("data/de440s.bsp").is_file() && root.join("config/v2/scenario.json").is_file()
}

pub fn read_json<T: for<'de> Deserialize<'de>>(path: &Path) -> T {
    let text =
        std::fs::read_to_string(path).unwrap_or_else(|e| panic!("read {}: {e}", path.display()));
    serde_json::from_str(&text).unwrap_or_else(|e| panic!("parse {}: {e}", path.display()))
}

#[derive(Debug, Default, Deserialize)]
pub struct GoldenScenarioJson {
    pub duration: f64,
    pub sample_dt: f64,
    #[serde(default)]
    pub ship: GoldenShipJson,
}

#[derive(Debug, Default, Clone, Deserialize)]
pub struct GoldenShipJson {
    pub mass: Option<f64>,
    pub radius: Option<f64>,
    pub thrust: Option<f64>,
    pub drag_cd: Option<f64>,
    pub max_skin_temp: Option<f64>,
}

#[derive(Debug, Clone)]
pub struct CsvBody {
    pub index: i32,
    pub name: String,
    pub naif: i32,
    pub type_: i32,
    pub parent: String,
    pub mass: f64,
    pub gm: f64,
    pub radius: f64,
    pub pos: [f64; 3],
    pub vel: [f64; 3],
}

pub fn parse_initial_bodies(path: &Path) -> Vec<CsvBody> {
    let text =
        std::fs::read_to_string(path).unwrap_or_else(|e| panic!("read {}: {e}", path.display()));
    let mut out = Vec::new();
    for (lineno, line) in text.lines().enumerate() {
        if lineno == 0 || line.trim().is_empty() {
            continue;
        }
        let f: Vec<&str> = line.split(',').collect();
        assert!(f.len() >= 14, "bad row in {}: {line}", path.display());
        let num = |i: usize| f[i].parse::<f64>().unwrap();
        out.push(CsvBody {
            index: f[0].parse().unwrap(),
            name: f[1].to_string(),
            naif: f[2].parse().unwrap(),
            type_: f[3].parse().unwrap(),
            parent: f[4].to_string(),
            mass: num(5),
            gm: num(6),
            radius: num(7),
            pos: [num(8), num(9), num(10)],
            vel: [num(11), num(12), num(13)],
        });
    }
    out
}

#[derive(Debug, Clone)]
pub struct TrajectoryRow {
    pub t: f64,
    pub pos: [f64; 3],
    pub vel: [f64; 3],
    pub alt: f64,
}

pub fn parse_trajectory(path: &Path) -> Vec<TrajectoryRow> {
    let text =
        std::fs::read_to_string(path).unwrap_or_else(|e| panic!("read {}: {e}", path.display()));
    let mut out = Vec::new();
    for (lineno, line) in text.lines().enumerate() {
        if lineno == 0 || line.trim().is_empty() {
            continue;
        }
        let f: Vec<&str> = line.split(',').collect();
        assert!(f.len() >= 7, "bad row in {}: {line}", path.display());
        let v: Vec<f64> = f.iter().map(|s| s.parse().unwrap()).collect();
        out.push(TrajectoryRow {
            t: v[0],
            pos: [v[1], v[2], v[3]],
            vel: [v[4], v[5], v[6]],
            alt: if v.len() > 7 { v[7] } else { f64::NAN },
        });
    }
    out
}

#[derive(Debug, Deserialize)]
pub struct PlanJson {
    pub flight_plan: Vec<PlanNodeJson>,
}

#[derive(Debug, Clone, Deserialize)]
pub struct PlanNodeJson {
    pub burn_time: f64,
    pub dv: [f64; 3],
    #[serde(default)]
    pub dv_tnb: Option<[f64; 3]>,
    #[serde(default)]
    pub firing_center: Option<i32>,
    #[serde(default)]
    pub dv_axes: Option<[[f64; 3]; 3]>,
    #[serde(default)]
    pub executed: bool,
}

#[derive(Debug, Deserialize)]
pub struct EventsJson {
    pub events: Vec<EventJson>,
}

#[derive(Debug, Deserialize)]
pub struct EventJson {
    #[serde(rename = "type")]
    pub type_: String,
    pub t: f64,
    pub body: Option<i32>,
    pub pos: [f64; 3],
}

#[derive(Debug, Deserialize)]
pub struct SummaryJson {
    pub dv_used: Option<f64>,
}

pub struct ScenarioData {
    pub id: String,
    pub duration: f64,
    pub sample_dt: f64,
    pub rows: Vec<TrajectoryRow>,
    pub plan: Option<PlanNodeJson>,
    pub flight_plan: Vec<PlanNodeJson>,
    pub expected_events: Vec<EventJson>,
    pub dv_used_expected: Option<f64>,
    pub ship_mass: f64,
    pub ship_radius: f64,
    pub ship_thrust: f64,
    pub body_names: Vec<String>,
    pub body_radii: Vec<f64>,
    pub simulation: Simulation,
}

/// Load a golden scenario id (e.g. "01_leo_coast") into a v2 simulation.
pub fn load_scenario(root: &Path, id: &str) -> Result<ScenarioData, String> {
    let gdir = root.join("tests/golden/scenarios").join(id);
    let golden: GoldenScenarioJson = read_json(&gdir.join("scenario.json"));
    let csv = parse_initial_bodies(&gdir.join("initial_bodies.csv"));
    let rows = parse_trajectory(&gdir.join("trajectory.csv"));
    let plan: Option<PlanJson> = if gdir.join("plan.json").is_file() {
        Some(read_json(&gdir.join("plan.json")))
    } else {
        None
    };
    let expected_events: EventsJson = if gdir.join("events.json").is_file() {
        read_json(&gdir.join("events.json"))
    } else {
        EventsJson { events: Vec::new() }
    };
    let dv_used_expected = if gdir.join("summary.json").is_file() {
        read_json::<SummaryJson>(&gdir.join("summary.json")).dv_used
    } else {
        None
    };

    let loaded = principia_sim::load(root, Path::new("config/v2/scenario.json"))
        .map_err(|e| format!("load v2 scenario: {e}"))?;
    let body_names: Vec<String> = loaded
        .bodies
        .bodies
        .iter()
        .map(|b| b.name.clone())
        .collect();
    let body_radii: Vec<f64> = loaded.bodies.bodies.iter().map(|b| b.radius).collect();

    // Per-scenario ship variant from the golden scenario.json.
    let mut ship = loaded.scenario.ship.clone();
    if let Some(v) = golden.ship.mass {
        ship.mass = v;
    }
    if let Some(v) = golden.ship.radius {
        ship.radius = v;
    }
    if let Some(v) = golden.ship.thrust {
        ship.thrust = v;
    }
    if let Some(v) = golden.ship.drag_cd {
        ship.drag_cd = v;
    }
    if let Some(v) = golden.ship.max_skin_temp {
        ship.max_skin_temp = v;
    }

    let ship_row = csv
        .iter()
        .find(|r| r.type_ == 2)
        .ok_or_else(|| format!("{id}: no ship row"))?;
    let state = PcShipState {
        t: 0.0,
        pos: ship_row.pos,
        vel: ship_row.vel,
        skin_temp: principia_sim::SHIP_SKIN_TEMP_START,
        dv_used: 0.0,
    };
    let simulation = loaded
        .into_simulation(&ship, state)
        .map_err(|e| format!("build simulation: {e}"))?;

    Ok(ScenarioData {
        id: id.to_string(),
        duration: golden.duration,
        sample_dt: golden.sample_dt,
        rows,
        plan: plan.as_ref().and_then(|p| p.flight_plan.first().cloned()),
        flight_plan: plan.map(|p| p.flight_plan).unwrap_or_default(),
        expected_events: expected_events.events,
        dv_used_expected,
        ship_mass: ship.mass,
        ship_radius: ship.radius,
        ship_thrust: ship.thrust,
        body_names,
        body_radii,
        simulation,
    })
}
