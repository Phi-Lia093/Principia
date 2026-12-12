//! Simulation orchestration: world loading (v2 data + ephemeris + C kernel),
//! the single-ship session wrapper, M5 flight plans and predictions.

#![deny(unsafe_code)]

pub mod flight;
pub mod frames;
pub mod prediction;
pub mod steering;

use std::collections::HashMap;
use std::path::{Path, PathBuf};
use std::sync::Arc;

use principia_core::{
    CoreError, PcBodyDesc, PcGravDesc, PcIntegratorCfg, PcShipState, Sim, World, PC_BODY_PLANET,
    PC_BODY_SHIP, PC_BODY_STAR, PC_GRAV_COEF_MAX,
};
use principia_data::{Bodies, BodyType, Scenario, ShipDef, State, ViewConfig};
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

/// Rendering/orbit metadata for a body (indices match the C world).
#[derive(Debug, Clone)]
pub struct BodyVisual {
    pub name: String,
    pub naif: i32,
    pub mass: f64,
    pub radius: f64,
    pub color: [f64; 3],
    pub star: bool,
    pub atmosphere_density: f64,
    pub atmosphere_scale_h: f64,
    pub parent: i32,
    pub pole: [f64; 3],
    pub spin: Option<principia_astro::frames::SpinModel>,
}

/// Immutable ship parameters (engine/HUD; mass is constant in v1's model).
#[derive(Debug, Clone)]
pub struct ShipVisual {
    pub name: String,
    pub radius: f64,
    pub color: [f64; 3],
    pub mass: f64,
    pub thrust: f64,
    pub isp: f64,
    pub rcs_thrust: f64,
}

impl ShipVisual {
    pub fn engine_accel(&self) -> f64 {
        if self.thrust > 0.0 && self.mass > 0.0 {
            self.thrust / self.mass
        } else {
            0.0
        }
    }
    pub fn burn_duration(&self, dv: f64) -> f64 {
        let a = self.engine_accel();
        if a > 0.0 && dv > 0.0 {
            dv / a
        } else {
            0.0
        }
    }
}

/// Load `scenario_rel` (relative to `data_root`), its body catalog and kernels.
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

fn pole_from_gravity(g: &principia_data::GravityModel) -> [f64; 3] {
    let ra = g.pole_ra_deg.to_radians();
    let dec = g.pole_dec_deg.to_radians();
    [dec.cos() * ra.cos(), dec.cos() * ra.sin(), dec.sin()]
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
        let name_to_index: HashMap<String, i32> = self
            .bodies
            .bodies
            .iter()
            .enumerate()
            .map(|(i, b)| (b.name.clone(), i as i32))
            .collect();
        let mut descs: Vec<PcBodyDesc> = Vec::with_capacity(self.bodies.bodies.len() + 1);
        let mut gravs: Vec<PcGravDesc> = Vec::new();
        let mut visuals: Vec<BodyVisual> = Vec::with_capacity(self.bodies.bodies.len());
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
            visuals.push(BodyVisual {
                name: b.name.clone(),
                naif: b.naif_id,
                mass: b.mass,
                radius: b.radius,
                color: b.color,
                star: b.kind == BodyType::Star,
                atmosphere_density: b.atmosphere.surface_density,
                atmosphere_scale_h: b.atmosphere.scale_height,
                pole: b
                    .gravity
                    .as_ref()
                    .map(pole_from_gravity)
                    .unwrap_or([0.0, 0.0, 1.0]),
                parent: b
                    .parent
                    .as_ref()
                    .and_then(|p| name_to_index.get(p).copied())
                    .unwrap_or(-1),
                spin: b.gravity.as_ref().map(|g| {
                    principia_astro::frames::SpinModel::from_config_degrees(
                        g.pole_ra_deg,
                        g.pole_dec_deg,
                        g.ref_angle_deg,
                        g.spin_deg_per_day,
                        (g.ref_epoch_jd - 2451545.0) * 86400.0,
                    )
                }),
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
        let ship_visual = ShipVisual {
            name: ship.name.clone(),
            radius: ship.radius,
            color: ship.color,
            mass: ship.mass,
            thrust: ship.thrust,
            isp: ship.isp,
            rcs_thrust: ship.rcs_thrust,
        };
        Ok(Simulation {
            world,
            sim,
            scenario_name: self.scenario.name,
            epoch_jd: self.scenario.epoch_jd,
            g: self.scenario.g,
            view: self.scenario.view,
            bodies: visuals,
            ship: ship_visual,
        })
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
    scenario_name: String,
    epoch_jd: f64,
    g: f64,
    view: ViewConfig,
    bodies: Vec<BodyVisual>,
    ship: ShipVisual,
}

impl Simulation {
    pub fn load(data_root: &Path, scenario_rel: &Path) -> SimResult<Self> {
        load(data_root, scenario_rel)?.into_default_simulation()
    }

    pub fn world(&self) -> &Arc<World> {
        &self.world
    }

    pub fn scenario_name(&self) -> &str {
        &self.scenario_name
    }

    pub fn epoch_jd(&self) -> f64 {
        self.epoch_jd
    }

    pub fn g(&self) -> f64 {
        self.g
    }

    pub fn view(&self) -> &ViewConfig {
        &self.view
    }

    pub fn bodies(&self) -> &[BodyVisual] {
        &self.bodies
    }

    pub fn body_index(&self, name: &str) -> Option<i32> {
        self.bodies
            .iter()
            .position(|b| b.name == name)
            .map(|i| i as i32)
    }

    pub fn ship_visual(&self) -> &ShipVisual {
        &self.ship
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

    /// Positions of all bodies at `t` (indices match `bodies()`; the ship is
    /// the last index and is queried from the integrator state).
    pub fn body_positions(&self, t: f64) -> Vec<[f64; 3]> {
        let mut out = Vec::with_capacity(self.bodies.len() + 1);
        for i in 0..self.bodies.len() as i32 {
            match self.world.body_state(i, t) {
                Ok((p, _)) => out.push(p),
                Err(_) => out.push([0.0; 3]),
            }
        }
        out.push(self.state().pos);
        out
    }

    /// Point-mass gravitational acceleration at `pos`, excluding `exclude`.
    /// (Matches the legacy live Frenet gravity; harmonics are omitted there
    /// too, which is enough for the burn frame.)
    pub fn gravity_at(&self, pos: [f64; 3], t: f64, exclude: i32) -> [f64; 3] {
        let mut a = [0.0; 3];
        for j in 0..self.body_count() {
            if j == exclude || j == self.ship_body() {
                continue;
            }
            let mu = self.body_mu(j);
            if mu <= 0.0 {
                continue;
            }
            let (bp, _) = match self.world.body_state(j, t) {
                Ok(s) => s,
                Err(_) => continue,
            };
            let d = [bp[0] - pos[0], bp[1] - pos[1], bp[2] - pos[2]];
            let r2 = d[0] * d[0] + d[1] * d[1] + d[2] * d[2];
            if r2 <= 1e-30 {
                continue;
            }
            let inv3 = mu / (r2 * r2.sqrt());
            a[0] += inv3 * d[0];
            a[1] += inv3 * d[1];
            a[2] += inv3 * d[2];
        }
        a
    }

    /// Body the ship is currently orbiting (nearest centre by distance), or
    /// -1 if there is no other body.
    pub fn central_body(&self) -> i32 {
        let st = self.state();
        let t = st.t;
        let mut best = -1;
        let mut best_d2 = f64::INFINITY;
        for j in 0..self.body_count() {
            if j == self.ship_body() {
                continue;
            }
            let (bp, _) = match self.world.body_state(j, t) {
                Ok(s) => s,
                Err(_) => continue,
            };
            let d2 = (bp[0] - st.pos[0]).powi(2)
                + (bp[1] - st.pos[1]).powi(2)
                + (bp[2] - st.pos[2]).powi(2);
            if d2 < best_d2 {
                best_d2 = d2;
                best = j;
            }
        }
        best
    }

    /// Two-body orbital elements of the ship relative to `center` at the
    /// current time (Ap/Pe/AN/DN HUD).
    pub fn orbit_elements(&self, center: i32) -> Option<principia_astro::orbit::OrbitElements> {
        if center < 0 || center >= self.ship_body() {
            return None;
        }
        let st = self.state();
        let (cp, cv) = self.body_state(center, st.t).ok()?;
        let r = [st.pos[0] - cp[0], st.pos[1] - cp[1], st.pos[2] - cp[2]];
        let v = [st.vel[0] - cv[0], st.vel[1] - cv[1], st.vel[2] - cv[2]];
        principia_astro::orbit::elements(r, v, self.body_mu(center))
    }

    /// Current ship state (HCI; used by the renderer/HUD).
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
            scenario_name: self.scenario_name.clone(),
            epoch_jd: self.epoch_jd,
            g: self.g,
            view: self.view.clone(),
            bodies: self.bodies.clone(),
            ship: self.ship.clone(),
        })
    }
}

/// Convenience for callers that only need the initial ship state of a
/// scenario (e.g. launch screens, tests).
pub fn state_from_ship(ship: &ShipDef) -> State {
    ship.initial_state()
}
