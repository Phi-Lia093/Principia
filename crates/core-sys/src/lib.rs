//! Raw FFI boundary + thin safe handles for the C11 kernel
//! (`c/include/principia_core.h`).
//!
//! M1: hand-written `#[repr(C)]` declarations (no bindgen); `build.rs`
//! compiles the C kernel with the `cc` crate.  This is the only crate that
//! may contain `unsafe`; `principia-core` and above use these handles.

#![allow(unsafe_code)]

use core::ffi::c_char;
use core::fmt;

pub const PC_ABI_VERSION: i32 = 1;
pub const PC_GRAV_COEF_MAX: usize = 600;
pub const PC_MAX_EVENTS: usize = 8;

pub const PC_OK: i32 = 0;
pub const PC_ERR_ARGUMENT: i32 = 1;
pub const PC_ERR_EPHEMERIS: i32 = 2;
pub const PC_ERR_STATE: i32 = 3;
pub const PC_ERR_NOMEM: i32 = 4;
pub const PC_ERR_INTERNAL: i32 = 5;
pub const PC_ERR_MAX_STEPS: i32 = 6;

pub const PC_BODY_PLANET: i32 = 0;
pub const PC_BODY_STAR: i32 = 1;
pub const PC_BODY_SHIP: i32 = 2;

pub const PC_EVENT_IMPACT: i32 = 1;
pub const PC_EVENT_OVERHEAT: i32 = 2;
pub const PC_EVENT_DV_REACHED: i32 = 3;

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct PcError {
    pub code: i32,
    pub message: [c_char; 256],
}

impl Default for PcError {
    fn default() -> Self {
        Self {
            code: PC_OK,
            message: [0; 256],
        }
    }
}

impl PcError {
    pub fn text(&self) -> String {
        let bytes: Vec<u8> = self
            .message
            .iter()
            .take_while(|&&c| c != 0)
            .map(|&c| c as u8)
            .collect();
        String::from_utf8_lossy(&bytes).into_owned()
    }
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct PcBodyDesc {
    pub naif: i32,
    pub type_: i32,
    pub mass: f64,
    pub gm: f64,
    pub radius: f64,
    pub atmo_density: f64,
    pub atmo_scale_h: f64,
    pub drag_cd: f64,
    pub max_skin_temp: f64,
    pub grav: i32,
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct PcGravDesc {
    pub nmax: i32,
    pub ref_radius: f64,
    pub pole: [f64; 3],
    pub w0: f64,
    pub spin: f64,
    pub ref_epoch_s: f64,
    pub c: [f64; PC_GRAV_COEF_MAX],
    pub s: [f64; PC_GRAV_COEF_MAX],
}

impl Default for PcGravDesc {
    fn default() -> Self {
        Self {
            nmax: 0,
            ref_radius: 0.0,
            pole: [0.0; 3],
            w0: 0.0,
            spin: 0.0,
            ref_epoch_s: 0.0,
            c: [0.0; PC_GRAV_COEF_MAX],
            s: [0.0; PC_GRAV_COEF_MAX],
        }
    }
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct PcEphemSeg {
    pub naif: i32,
    pub center: i32,
    pub type_: i32,
    pub le: i32,
    pub t0: f64,
    pub t1: f64,
    pub init: f64,
    pub intlen: f64,
    pub nrec: i32,
    pub rsize: i32,
    pub ncoef: i32,
    pub base: *const u8,
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct PcNaifMap {
    pub naif: i32,
    pub first_seg: i32,
    pub seg_count: i32,
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct PcIntegratorCfg {
    pub rtol: f64,
    pub atol_pos: f64,
    pub atol_vel: f64,
    pub h_initial: f64,
    pub h_max: f64,
    pub max_steps: i32,
    pub h_max_local: i32,
    pub h_max_local_live: i32,
}

impl Default for PcIntegratorCfg {
    fn default() -> Self {
        Self {
            rtol: 1e-10,
            atol_pos: 1.0,
            atol_vel: 1e-3,
            h_initial: 60.0,
            h_max: 100.0,
            max_steps: 2_000_000,
            h_max_local: 0,
            h_max_local_live: 1,
        }
    }
}

#[repr(C)]
#[derive(Debug, Clone, Copy)]
pub struct PcWorldDesc {
    pub bodies: *const PcBodyDesc,
    pub n_bodies: i32,
    pub ship_body: i32,
    pub gravs: *const PcGravDesc,
    pub n_gravs: i32,
    pub segs: *const PcEphemSeg,
    pub n_segs: i32,
    pub naifs: *const PcNaifMap,
    pub n_naifs: i32,
    pub g: f64,
    pub epoch_jd: f64,
    pub icfg: PcIntegratorCfg,
}

#[repr(C)]
#[derive(Debug, Clone, Copy, Default)]
pub struct PcShipState {
    pub t: f64,
    pub pos: [f64; 3],
    pub vel: [f64; 3],
    pub skin_temp: f64,
    pub dv_used: f64,
}

#[repr(C)]
#[derive(Debug, Clone, Copy, Default)]
pub struct PcEvent {
    pub type_: i32,
    pub t: f64,
    pub body: i32,
    pub pos: [f64; 3],
}

#[repr(C)]
pub struct PcWorld {
    _private: [u8; 0],
}

#[repr(C)]
pub struct PcSim {
    _private: [u8; 0],
}

extern "C" {
    pub fn pc_version() -> *const c_char;
    pub fn pc_abi_version() -> i32;

    fn pc_world_create(desc: *const PcWorldDesc, err: *mut PcError) -> *mut PcWorld;
    fn pc_world_destroy(w: *mut PcWorld);
    fn pc_world_body_count(w: *const PcWorld) -> i32;
    fn pc_world_ship_body(w: *const PcWorld) -> i32;
    fn pc_world_body_mu(w: *const PcWorld, body: i32) -> f64;
    fn pc_world_body_state(
        w: *const PcWorld,
        body: i32,
        t: f64,
        pos: *mut f64,
        vel: *mut f64,
        err: *mut PcError,
    ) -> i32;

    fn pc_sim_create(w: *const PcWorld, err: *mut PcError) -> *mut PcSim;
    fn pc_sim_clone(s: *const PcSim) -> *mut PcSim;
    fn pc_sim_destroy(s: *mut PcSim);
    fn pc_sim_set_state(s: *mut PcSim, st: *const PcShipState);
    fn pc_sim_get_state(s: *const PcSim, out: *mut PcShipState);
    fn pc_sim_time(s: *const PcSim) -> f64;
    fn pc_sim_set_thrust(s: *mut PcSim, dir: *const f64, accel: f64, dv_target: f64);
    fn pc_sim_set_thrust_off(s: *mut PcSim);
    fn pc_sim_set_prediction_mode(s: *mut PcSim, on: i32);
    fn pc_sim_step(
        s: *mut PcSim,
        t_to: f64,
        events: *mut PcEvent,
        max_events: i32,
        n_events: *mut i32,
        err: *mut PcError,
    ) -> i32;
}

/// Error returned by the C kernel (status code + message).
#[derive(Debug, Clone)]
pub struct Error {
    pub code: i32,
    pub message: String,
}

impl Error {
    fn from_last(err: &PcError) -> Self {
        Self {
            code: err.code,
            message: err.text(),
        }
    }
}

impl fmt::Display for Error {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "kernel error {}: {}", self.code, self.message)
    }
}

impl std::error::Error for Error {}

/// Owned C world.  Keep it alive while any `SimHandle` exists.
pub struct WorldHandle {
    ptr: *mut PcWorld,
}

impl WorldHandle {
    pub fn new(desc: &PcWorldDesc) -> Result<Self, Error> {
        let mut err = PcError::default();
        let ptr = unsafe { pc_world_create(desc, &mut err) };
        if ptr.is_null() {
            Err(Error::from_last(&err))
        } else {
            Ok(Self { ptr })
        }
    }

    pub fn body_count(&self) -> i32 {
        unsafe { pc_world_body_count(self.ptr) }
    }

    pub fn ship_body(&self) -> i32 {
        unsafe { pc_world_ship_body(self.ptr) }
    }

    pub fn body_mu(&self, body: i32) -> f64 {
        unsafe { pc_world_body_mu(self.ptr, body) }
    }

    pub fn body_state(&self, body: i32, t: f64) -> Result<([f64; 3], [f64; 3]), Error> {
        let mut pos = [0.0; 3];
        let mut vel = [0.0; 3];
        let mut err = PcError::default();
        let code = unsafe {
            pc_world_body_state(
                self.ptr,
                body,
                t,
                pos.as_mut_ptr(),
                vel.as_mut_ptr(),
                &mut err,
            )
        };
        if code == PC_OK {
            Ok((pos, vel))
        } else {
            Err(Error::from_last(&err))
        }
    }
}

impl Drop for WorldHandle {
    fn drop(&mut self) {
        unsafe { pc_world_destroy(self.ptr) };
    }
}

// The C world is immutable after creation (all queries take `const pc_world *`
// and use local scratch); moving/sharing the handle is sound.  A `SimHandle`
// owns mutable state and is movable between threads but must not be shared.
unsafe impl Send for WorldHandle {}
unsafe impl Sync for WorldHandle {}
unsafe impl Send for SimHandle {}

/// Owned C simulation.  The caller must keep the `WorldHandle` it was created
/// from alive for longer than this value.
pub struct SimHandle {
    ptr: *mut PcSim,
}

impl SimHandle {
    pub fn new(world: &WorldHandle) -> Result<Self, Error> {
        let mut err = PcError::default();
        let ptr = unsafe { pc_sim_create(world.ptr, &mut err) };
        if ptr.is_null() {
            Err(Error::from_last(&err))
        } else {
            Ok(Self { ptr })
        }
    }

    pub fn clone_sim(&self) -> Result<Self, Error> {
        let ptr = unsafe { pc_sim_clone(self.ptr) };
        if ptr.is_null() {
            Err(Error {
                code: PC_ERR_NOMEM,
                message: "pc_sim_clone returned null".into(),
            })
        } else {
            Ok(Self { ptr })
        }
    }

    pub fn set_state(&self, st: &PcShipState) {
        unsafe { pc_sim_set_state(self.ptr, st) };
    }

    pub fn state(&self) -> PcShipState {
        let mut st = PcShipState::default();
        unsafe { pc_sim_get_state(self.ptr, &mut st) };
        st
    }

    pub fn time(&self) -> f64 {
        unsafe { pc_sim_time(self.ptr) }
    }

    pub fn set_thrust(&self, dir: [f64; 3], accel: f64, dv_target: f64) {
        unsafe { pc_sim_set_thrust(self.ptr, dir.as_ptr(), accel, dv_target) };
    }

    pub fn thrust_off(&self) {
        unsafe { pc_sim_set_thrust_off(self.ptr) };
    }

    pub fn set_prediction_mode(&self, on: bool) {
        unsafe { pc_sim_set_prediction_mode(self.ptr, i32::from(on)) };
    }

    /// Integrate to `t_to`; returns the events that stopped/ended the step.
    pub fn step(&self, t_to: f64) -> Result<Vec<PcEvent>, Error> {
        let mut events = [PcEvent::default(); PC_MAX_EVENTS];
        let mut n: i32 = 0;
        let mut err = PcError::default();
        let code = unsafe {
            pc_sim_step(
                self.ptr,
                t_to,
                events.as_mut_ptr(),
                PC_MAX_EVENTS as i32,
                &mut n,
                &mut err,
            )
        };
        if code == PC_OK {
            Ok(events[..n.max(0) as usize].to_vec())
        } else {
            Err(Error::from_last(&err))
        }
    }
}

impl Drop for SimHandle {
    fn drop(&mut self) {
        unsafe { pc_sim_destroy(self.ptr) };
    }
}

/// M0 compatibility shim used by the workspace skeleton smoke test.
pub fn abi_version() -> u32 {
    PC_ABI_VERSION as u32
}
