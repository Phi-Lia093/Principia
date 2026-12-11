//! Shared M1 test support: build a v2 `World` from the v1 data files and the
//! frozen golden baseline, and compare trajectories.
//!
//! The legacy config parsing here is deliberately test-only: M2 replaces it
//! with the v2 `principia-data` schema.  Nothing in this module ships.

#![allow(dead_code)]

use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::Arc;

use principia_core::{
    CoreError, PcBodyDesc, PcGravDesc, PcIntegratorCfg, PcShipState, Sim, World, PC_BODY_SHIP,
    PC_GRAV_COEF_MAX,
};
use principia_ephem::Ephemeris;
use serde::Deserialize;

pub fn repo_root() -> PathBuf {
    PathBuf::from(env!("CARGO_MANIFEST_DIR")).join("../..")
}

pub fn data_available(root: &Path) -> bool {
    root.join("data/de440s.bsp").is_file()
}

pub fn read_json<T: for<'de> Deserialize<'de>>(path: &Path) -> T {
    let text =
        std::fs::read_to_string(path).unwrap_or_else(|e| panic!("read {}: {e}", path.display()));
    serde_json::from_str(&text).unwrap_or_else(|e| panic!("parse {}: {e}", path.display()))
}

#[derive(Debug, Deserialize)]
pub struct SolarSystemJson {
    #[serde(rename = "G", default = "default_g")]
    pub g: f64,
    #[serde(default = "default_epoch")]
    pub epoch_jd: f64,
    #[serde(default)]
    pub kernels: Vec<String>,
    #[serde(default)]
    pub integrator: IntegratorJson,
    #[serde(default)]
    pub ship: ShipJson,
}

fn default_g() -> f64 {
    6.6743e-11
}
fn default_epoch() -> f64 {
    2451545.0
}

#[derive(Debug, Default, Deserialize)]
pub struct IntegratorJson {
    pub rtol: Option<f64>,
    pub atol_pos: Option<f64>,
    pub atol_vel: Option<f64>,
    pub h_initial: Option<f64>,
    pub h_max: Option<f64>,
    pub max_steps: Option<i64>,
    #[serde(default)]
    pub h_max_local: Option<bool>,
    #[serde(default)]
    pub h_max_local_live: Option<bool>,
}

impl IntegratorJson {
    pub fn to_pc(&self) -> PcIntegratorCfg {
        let mut c = PcIntegratorCfg::default();
        if let Some(v) = self.rtol {
            c.rtol = v;
        }
        if let Some(v) = self.atol_pos {
            c.atol_pos = v;
        }
        if let Some(v) = self.atol_vel {
            c.atol_vel = v;
        }
        if let Some(v) = self.h_initial {
            c.h_initial = v;
        }
        if let Some(v) = self.h_max {
            c.h_max = v;
        }
        if let Some(v) = self.max_steps {
            c.max_steps = v.clamp(1, i32::MAX as i64) as i32;
        }
        c.h_max_local = i32::from(self.h_max_local.unwrap_or(false));
        c.h_max_local_live = i32::from(self.h_max_local_live.unwrap_or(false));
        c
    }
}

#[derive(Debug, Default, Clone, Deserialize)]
pub struct ShipJson {
    pub mass: Option<f64>,
    pub radius: Option<f64>,
    pub thrust: Option<f64>,
    pub drag_cd: Option<f64>,
    pub max_skin_temp: Option<f64>,
}

#[derive(Debug, Deserialize)]
pub struct BodiesRoot {
    pub bodies: Vec<BodyJson>,
}

#[derive(Debug, Default, Clone, Deserialize)]
pub struct BodyJson {
    pub name: String,
    #[serde(rename = "type")]
    pub type_: Option<String>,
    #[serde(default)]
    pub ephemeris: Option<bool>,
    pub naif_id: Option<i32>,
    pub mass: Option<f64>,
    pub radius: Option<f64>,
    pub gm: Option<f64>,
    pub atmo_density: Option<f64>,
    pub atmo_scale_h: Option<f64>,
    pub drag_cd: Option<f64>,
    pub max_skin_temp: Option<f64>,
    pub ref_radius: Option<f64>,
    pub pole_ra_deg: Option<f64>,
    pub pole_dec_deg: Option<f64>,
    pub ref_angle_deg: Option<f64>,
    pub spin_deg_per_day: Option<f64>,
    pub ref_epoch_jd: Option<f64>,
    pub n_harm: Option<i32>,
    pub harmonics: Option<Vec<f64>>,
}

#[derive(Debug, Deserialize)]
pub struct GoldenScenarioJson {
    pub duration: f64,
    pub sample_dt: f64,
    pub ship_index: i32,
    #[serde(default)]
    pub integrator: IntegratorJson,
    #[serde(default)]
    pub ship: ShipJson,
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

#[derive(Debug, Deserialize)]
pub struct PlanNodeJson {
    pub burn_time: f64,
    pub dv: [f64; 3],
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
    pub expected_events: Vec<EventJson>,
    pub dv_used_expected: Option<f64>,
    pub ship_mass: f64,
    pub ship_radius: f64,
    pub ship_thrust: f64,
    pub body_names: Vec<String>,
    pub body_radii: Vec<f64>,
    pub world: Arc<World>,
    pub sim: Sim,
    pub initial_ship: PcShipState,
}

#[allow(clippy::field_reassign_with_default)]
fn build_gravity(b: &BodyJson, body_radius: f64) -> Option<PcGravDesc> {
    let n = b.n_harm?;
    if n < 2 {
        return None;
    }
    let spin_deg_day = b.spin_deg_per_day.unwrap_or(0.0);
    if spin_deg_day == 0.0 {
        return None;
    }
    let need = ((n + 1) * (n + 2) / 2 - 3) as usize;
    if need > PC_GRAV_COEF_MAX {
        return None;
    }
    let harm = b.harmonics.as_ref()?;
    if harm.len() < 2 * need {
        return None;
    }
    let mut g = PcGravDesc::default();
    g.nmax = n;
    let ra = b.pole_ra_deg.unwrap_or(0.0).to_radians();
    let dec = b.pole_dec_deg.unwrap_or(0.0).to_radians();
    g.pole = [dec.cos() * ra.cos(), dec.cos() * ra.sin(), dec.sin()];
    g.w0 = b.ref_angle_deg.unwrap_or(0.0).to_radians();
    g.spin = spin_deg_day.to_radians() / 86400.0;
    g.ref_epoch_s = (b.ref_epoch_jd.unwrap_or(2451545.0) - 2451545.0) * 86400.0;
    g.ref_radius = b.ref_radius.unwrap_or(body_radius);
    for i in 0..need {
        g.c[i] = harm[2 * i];
        g.s[i] = harm[2 * i + 1];
    }
    Some(g)
}

/// Load a golden scenario id (e.g. "01_leo_coast") into a v2 world + sim.
pub fn load_scenario(root: &Path, id: &str) -> Result<ScenarioData, CoreError> {
    let gdir = root.join("tests/golden/scenarios").join(id);
    let scenario: GoldenScenarioJson = read_json(&gdir.join("scenario.json"));
    let sys: SolarSystemJson = read_json(&root.join("config/solar_system.json"));
    let bodies_root: BodiesRoot = read_json(&root.join("config/bodies.json"));
    let by_name: HashMap<&str, &BodyJson> = bodies_root
        .bodies
        .iter()
        .map(|b| (b.name.as_str(), b))
        .collect();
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
        EventsJson { events: vec![] }
    };
    let dv_used_expected = if gdir.join("summary.json").is_file() {
        read_json::<SummaryJson>(&gdir.join("summary.json")).dv_used
    } else {
        None
    };

    let kernel_paths: Vec<PathBuf> = if sys.kernels.is_empty() {
        vec![root.join("data/de440s.bsp")]
    } else {
        sys.kernels.iter().map(|p| root.join(p)).collect()
    };
    let ephem = Ephemeris::load(&kernel_paths)?;

    let ship = &scenario.ship;
    let ship_mass = ship.mass.unwrap_or(5000.0);
    let ship_radius = ship.radius.unwrap_or(2.0);
    let ship_thrust = ship.thrust.unwrap_or(0.0);
    let mut bodies: Vec<PcBodyDesc> = Vec::with_capacity(csv.len());
    let mut gravs: Vec<PcGravDesc> = Vec::new();
    for row in &csv {
        if row.type_ == PC_BODY_SHIP {
            bodies.push(PcBodyDesc {
                naif: -1,
                type_: PC_BODY_SHIP,
                mass: ship_mass,
                gm: 0.0,
                radius: ship_radius,
                atmo_density: 0.0,
                atmo_scale_h: 0.0,
                drag_cd: ship.drag_cd.unwrap_or(0.0),
                max_skin_temp: ship.max_skin_temp.unwrap_or(0.0),
                grav: -1,
            });
            continue;
        }
        let bj = by_name.get(row.name.as_str()).copied();
        let mut grav = -1;
        let mut atmo_density = 0.0;
        let mut atmo_scale_h = 0.0;
        let mut drag_cd = 0.0;
        let mut max_skin_temp = 0.0;
        if let Some(b) = bj {
            if let Some(g) = build_gravity(b, row.radius) {
                grav = gravs.len() as i32;
                gravs.push(g);
            }
            atmo_density = b.atmo_density.unwrap_or(0.0);
            atmo_scale_h = b.atmo_scale_h.unwrap_or(0.0);
            drag_cd = b.drag_cd.unwrap_or(0.0);
            max_skin_temp = b.max_skin_temp.unwrap_or(0.0);
        }
        bodies.push(PcBodyDesc {
            naif: row.naif,
            type_: row.type_,
            mass: row.mass,
            gm: row.gm,
            radius: row.radius,
            atmo_density,
            atmo_scale_h,
            drag_cd,
            max_skin_temp,
            grav,
        });
    }

    let icfg = {
        let mut c = scenario.integrator.to_pc();
        // The shipped scenario's live config (scenario.json omits some keys).
        let live = sys.integrator.to_pc();
        if scenario.integrator.rtol.is_none() {
            c.rtol = live.rtol;
        }
        if scenario.integrator.atol_pos.is_none() {
            c.atol_pos = live.atol_pos;
        }
        if scenario.integrator.atol_vel.is_none() {
            c.atol_vel = live.atol_vel;
        }
        if scenario.integrator.h_initial.is_none() {
            c.h_initial = live.h_initial;
        }
        if scenario.integrator.h_max.is_none() {
            c.h_max = live.h_max;
        }
        if scenario.integrator.h_max_local_live.is_none() {
            c.h_max_local_live = live.h_max_local_live;
        }
        c
    };

    let world = Arc::new(World::new(
        ephem,
        bodies,
        gravs,
        scenario.ship_index,
        sys.g,
        sys.epoch_jd,
        icfg,
    )?);
    let sim = Sim::new(&world)?;

    let ship_row = csv
        .iter()
        .find(|r| r.type_ == PC_BODY_SHIP)
        .expect("ship row");
    let initial_ship = PcShipState {
        t: 0.0,
        pos: ship_row.pos,
        vel: ship_row.vel,
        skin_temp: 293.15,
        dv_used: 0.0,
    };
    sim.set_state(&initial_ship);

    Ok(ScenarioData {
        id: id.to_string(),
        duration: scenario.duration,
        sample_dt: scenario.sample_dt,
        rows,
        plan: plan.and_then(|p| p.flight_plan.into_iter().next()),
        expected_events: expected_events.events,
        dv_used_expected,
        ship_mass,
        ship_radius,
        ship_thrust,
        body_names: csv.iter().map(|b| b.name.clone()).collect(),
        body_radii: csv.iter().map(|b| b.radius).collect(),
        world,
        sim,
        initial_ship,
    })
}
