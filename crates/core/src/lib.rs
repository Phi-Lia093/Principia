//! Safe Rust wrapper over the C11 kernel: `World` + `Sim`.
//!
//! The raw FFI boundary lives in `principia-core-sys` (the only crate with
//! `unsafe`); this layer is safe Rust.  A `Sim` keeps its `World` alive via
//! `Arc`, and the C simulation is destroyed before the world (field order in
//! `Sim`).

#![deny(unsafe_code)]

use std::fmt;
use std::sync::Arc;

use principia_core_sys as sys;
use principia_ephem::Ephemeris;

pub use sys::{
    PcBodyDesc, PcEphemSeg, PcEvent, PcGravDesc, PcIntegratorCfg, PcNaifMap, PcShipState,
    PC_BODY_PLANET, PC_BODY_SHIP, PC_BODY_STAR, PC_EVENT_DV_REACHED, PC_EVENT_IMPACT,
    PC_EVENT_OVERHEAT, PC_GRAV_COEF_MAX,
};

/// Safe error wrapper around the kernel status + message.
#[derive(Debug, Clone)]
pub struct CoreError {
    pub code: i32,
    pub message: String,
}

impl From<sys::Error> for CoreError {
    fn from(e: sys::Error) -> Self {
        Self {
            code: e.code,
            message: e.message,
        }
    }
}

impl From<principia_ephem::EphemError> for CoreError {
    fn from(e: principia_ephem::EphemError) -> Self {
        Self {
            code: sys::PC_ERR_EPHEMERIS,
            message: e.to_string(),
        }
    }
}

impl fmt::Display for CoreError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "core error {}: {}", self.code, self.message)
    }
}

impl std::error::Error for CoreError {}

/// Immutable world: body table, gravity models, ephemeris (mmap) + the C world.
pub struct World {
    handle: sys::WorldHandle,
    /// Kept alive because the C segment descriptors point into its mappings.
    _ephem: Ephemeris,
}

impl World {
    /// Build a world from prepared descriptors.  `ephem` must stay valid (it
    /// is moved in here).  `bodies`, `gravs` are copied by the C world.
    pub fn new(
        ephem: Ephemeris,
        bodies: Vec<PcBodyDesc>,
        gravs: Vec<PcGravDesc>,
        ship_body: i32,
        g: f64,
        epoch_jd: f64,
        icfg: PcIntegratorCfg,
    ) -> Result<Self, CoreError> {
        let segs = ephem.pc_segments();
        let naifs = ephem.naif_maps();
        let desc = sys::PcWorldDesc {
            bodies: bodies.as_ptr(),
            n_bodies: bodies.len() as i32,
            ship_body,
            gravs: gravs.as_ptr(),
            n_gravs: gravs.len() as i32,
            segs: segs.as_ptr(),
            n_segs: segs.len() as i32,
            naifs: naifs.as_ptr(),
            n_naifs: naifs.len() as i32,
            g,
            epoch_jd,
            icfg,
        };
        let handle = sys::WorldHandle::new(&desc).map_err(CoreError::from)?;
        Ok(Self {
            handle,
            _ephem: ephem,
        })
    }

    pub fn body_count(&self) -> i32 {
        self.handle.body_count()
    }

    pub fn ship_body(&self) -> i32 {
        self.handle.ship_body()
    }

    pub fn body_mu(&self, body: i32) -> f64 {
        self.handle.body_mu(body)
    }

    pub fn body_state(&self, body: i32, t: f64) -> Result<([f64; 3], [f64; 3]), CoreError> {
        self.handle.body_state(body, t).map_err(CoreError::from)
    }

    pub fn ephemeris(&self) -> &Ephemeris {
        &self._ephem
    }
}

/// One simulation state (single ship) on a `World`.
pub struct Sim {
    handle: sys::SimHandle,
    world: Arc<World>,
}

impl Sim {
    pub fn new(world: &Arc<World>) -> Result<Self, CoreError> {
        let handle = sys::SimHandle::new(&world.handle).map_err(CoreError::from)?;
        Ok(Self {
            handle,
            world: Arc::clone(world),
        })
    }

    pub fn clone_state(&self) -> Result<Self, CoreError> {
        let handle = self.handle.clone_sim().map_err(CoreError::from)?;
        Ok(Self {
            handle,
            world: Arc::clone(&self.world),
        })
    }

    pub fn world(&self) -> &Arc<World> {
        &self.world
    }

    pub fn set_state(&self, st: &PcShipState) {
        self.handle.set_state(st);
    }

    pub fn state(&self) -> PcShipState {
        self.handle.state()
    }

    pub fn time(&self) -> f64 {
        self.handle.time()
    }

    pub fn set_thrust(&self, dir: [f64; 3], accel: f64, dv_target: f64) {
        self.handle.set_thrust(dir, accel, dv_target);
    }

    pub fn thrust_off(&self) {
        self.handle.thrust_off();
    }

    pub fn set_prediction_mode(&self, on: bool) {
        self.handle.set_prediction_mode(on);
    }

    /// Integrate to `t_to`, returning the events (empty = no death).
    pub fn step(&self, t_to: f64) -> Result<Vec<PcEvent>, CoreError> {
        self.handle.step(t_to).map_err(CoreError::from)
    }
}

pub const CRATE: &str = "principia-core";

/// Raw kernel ABI version (M0 smoke-test compatibility).
pub fn abi_version() -> u32 {
    principia_core_sys::abi_version()
}
