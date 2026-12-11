//! Simulation orchestration: world loading (v2 data + ephemeris + C kernel)
//! and the single-ship session wrapper.
//!
//! M2 scope: load a v2 scenario, validate ephemeris coverage (D006), build the
//! C `World`, and step/clone a single ship.  Prediction workers, plans/burns
//! and trails arrive in M5; the C API already supports the needed operations.

#![deny(unsafe_code)]

use std::path::{Path, PathBuf};
use std::sync::Arc;

use principia_core::{
    CoreError, PcBodyDesc, PcGravDesc, PcIntegratorCfg, PcShipState, Sim, World, PC_BODY_PLANET,
    PC_BODY_SHIP, PC_BODY_STAR, PC_GRAV_COEF_MAX,
};
use principia_data::{Bodies, BodyType, Scenario, ShipDef, State};
use principia_ephem::Ephemeris;

pub const SHIP_SKIN_TEMP_START: f64 = 293.15;

#[derive(Debug, thiserror::Error)]
pub enum SimError {
    #[error(transparent)]
    Data(#[from] principia_data::DataError),
    #[error(transparent)]
    Ephem(#[from] principia_ephem::EphemError),
    #[error(transparent)]
    Core(#[from] CoreError),
    #[error("invalid simulation setup: {0}")]
    Invalid(String),
}

pub type SimResult<T> = Result<T, SimError>;

/// A scenario plus the body catalog and opened ephemeris kernels.
pub struct LoadedScenario {
    pub scenario: Scenario,
    pub bodies: Bodies,
    pub ephem: Ephemeris,
}

/// Load `scenario_rel` (relative to `data_root`), its body catalog and kernels.
/// Fails if any ephemeris body is absent from / not covered by the kernels at
/// the scenario epoch (D006: no numerical fallback).
pub fn load(data_root: &Path, scenario_rel: &Path) -> SimResult<LoadedScenario> {
    let scenario_path = data_root.join(scenario_rel);
    let scenario = Scenario::load(data_root, &scenario_path)?;
    let bodies = scenario.load_bodies(data_root)?;
    let kernel_paths: Vec<PathBuf> = scenario.kernel_paths(data_root);
    for k in &kernel_paths {
        if !k.is_file() {
            return Err(SimError::Invalid(format!(
                "missing ephemeris kernel {} (D006: no fallback)",
                k.display()
            )));
        }
    }
    let ephem = Ephemeris::load(&kernel_paths)?;
    let tdb_epoch = scenario.sim_to_tdb(0.0);
    for b in &bodies.bodies {
        match ephem.coverage(b.naif_id) {
            Some((t0, t1)) if t0 <= tdb_epoch && tdb_epoch <= t1 => {}
            Some((t0, t1)) => {
                return Err(SimError::Invalid(format!(
                    "kernel coverage for {} (NAIF {}) is [{t0}, {t1}], epoch tdb={tdb_epoch}",
                    b.name, b.naif_id
                )));
            }
            None => {
                return Err(SimError::Invalid(format!(
                    "no kernel segment for {} (NAIF {}) (D006: no fallback)",
                    b.name, b.naif_id
                )));
            }
        }
    }
    Ok(LoadedScenario {
        scenario,
        bodies,
        ephem,
    })
}

/// Initial ship state from a scenario's ship block.
pub fn initial_state(ship: &ShipDef) -> PcShipState {
    let s = ship.initial_state();
    PcShipState {
        t: 0.0,
        pos: s.pos,
        vel: s.vel,
        skin_temp: SHIP_SKIN_TEMP_START,
        dv_used: 0.0,
    }
}

fn gravity_desc(g: &principia_data::GravityModel) -> PcGravDesc {
    let ra = g.pole_ra_deg.to_radians();
    let dec = g.pole_dec_deg.to_radians();
    let mut d = PcGravDesc {
        nmax: g.nmax,
        ref_radius: g.ref_radius,
        pole: [dec.cos() * ra.cos(), dec.cos() * ra.sin(), dec.sin()],
        w0: g.ref_angle_deg.to_radians(),
        spin: g.spin_deg_per_day.to_radians() / 86400.0,
        ref_epoch_s: (g.ref_epoch_jd - 2451545.0) * 86400.0,
        ..Default::default()
    };
    let need = g.coefficient_count();
    let vals = &g.harmonics;
    for i in 0..need.min(PC_GRAV_COEF_MAX) {
        if 2 * i + 1 < vals.len() {
            d.c[i] = vals[2 * i];
            d.s[i] = vals[2 * i + 1];
        }
    }
    d
}

impl LoadedScenario {
    /// Build a `Simulation`.  `ship` may override the scenario ship (golden
    /// tests use this for per-scenario engine/skin-temperature variants).
    pub fn into_simulation(self, ship: &ShipDef, state: PcShipState) -> SimResult<Simulation> {
        let mut descs: Vec<PcBodyDesc> = Vec::with_capacity(self.bodies.bodies.len() + 1);
        let mut gravs: Vec<PcGravDesc> = Vec::new();
        for b in &self.bodies.bodies {
            let mut grav = -1;
            if let Some(g) = &b.gravity {
                grav = gravs.len() as i32;
                gravs.push(gravity_desc(g));
            }
            descs.push(PcBodyDesc {
                naif: b.naif_id,
                type_: match b.kind {
                    BodyType::Star => PC_BODY_STAR,
                    BodyType::Planet => PC_BODY_PLANET,
                },
                mass: b.mass,
                gm: b.gm,
                radius: b.radius,
                atmo_density: b.atmosphere.surface_density,
                atmo_scale_h: b.atmosphere.scale_height,
                drag_cd: 0.0,
                max_skin_temp: 0.0,
                grav,
            });
        }
        let ship_body = descs.len() as i32;
        descs.push(PcBodyDesc {
            naif: -1,
            type_: PC_BODY_SHIP,
            mass: ship.mass,
            gm: 0.0,
            radius: ship.radius,
            atmo_density: 0.0,
            atmo_scale_h: 0.0,
            drag_cd: ship.drag_cd,
            max_skin_temp: ship.max_skin_temp,
            grav: -1,
        });
        let icfg = PcIntegratorCfg {
            rtol: self.scenario.integrator.rtol,
            atol_pos: self.scenario.integrator.atol_pos,
            atol_vel: self.scenario.integrator.atol_vel,
            h_initial: self.scenario.integrator.h_initial,
            h_max: self.scenario.integrator.h_max,
            max_steps: self.scenario.integrator.max_steps,
            h_max_local: i32::from(self.scenario.integrator.h_max_local),
            h_max_local_live: i32::from(self.scenario.integrator.h_max_local_live),
        };
        let world = World::new(
            self.ephem,
            descs,
            gravs,
            ship_body,
            self.scenario.g,
            self.scenario.epoch_jd,
            icfg,
        )?;
        let world = Arc::new(world);
        let sim = Sim::new(&world)?;
        sim.set_state(&state);
        Ok(Simulation { world, sim })
    }

    /// Build using the scenario's own ship block and initial state.
    pub fn into_default_simulation(self) -> SimResult<Simulation> {
        let ship = self.scenario.ship.clone();
        let state = initial_state(&ship);
        self.into_simulation(&ship, state)
    }
}

/// One live simulation (single ship) on an immutable world.
pub struct Simulation {
    world: Arc<World>,
    sim: Sim,
}

impl Simulation {
    pub fn load(data_root: &Path, scenario_rel: &Path) -> SimResult<Self> {
        load(data_root, scenario_rel)?.into_default_simulation()
    }

    pub fn world(&self) -> &Arc<World> {
        &self.world
    }

    pub fn body_count(&self) -> i32 {
        self.world.body_count()
    }

    pub fn ship_body(&self) -> i32 {
        self.world.ship_body()
    }

    pub fn body_mu(&self, body: i32) -> f64 {
        self.world.body_mu(body)
    }

    pub fn body_state(&self, body: i32, t: f64) -> Result<([f64; 3], [f64; 3]), CoreError> {
        self.world.body_state(body, t)
    }

    pub fn state(&self) -> PcShipState {
        self.sim.state()
    }

    pub fn time(&self) -> f64 {
        self.sim.time()
    }

    pub fn set_state(&self, st: &PcShipState) {
        self.sim.set_state(st)
    }

    pub fn step(&self, t_to: f64) -> Result<Vec<principia_core::PcEvent>, CoreError> {
        self.sim.step(t_to)
    }

    pub fn set_thrust(&self, dir: [f64; 3], accel: f64, dv_target: f64) {
        self.sim.set_thrust(dir, accel, dv_target)
    }

    pub fn thrust_off(&self) {
        self.sim.thrust_off()
    }

    pub fn set_prediction_mode(&self, on: bool) {
        self.sim.set_prediction_mode(on)
    }

    /// Cheap copy for a background prediction worker (single ship).
    pub fn clone_for_prediction(&self) -> SimResult<Self> {
        Ok(Self {
            world: Arc::clone(&self.world),
            sim: self.sim.clone_state()?,
        })
    }
}

/// Convenience for callers that only need the initial ship state of a
/// scenario (e.g. launch screens, tests).
pub fn state_from_ship(ship: &ShipDef) -> State {
    ship.initial_state()
}
