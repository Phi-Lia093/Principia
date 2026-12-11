//! `principia-astro` — pure orbital math for Principia v2.
//!
//! Dependency-free, safe Rust (`#![deny(unsafe_code)]`) with three modules:
//!
//! * [`math`] — [`V3`]/[`M3`] vector and matrix helpers.
//! * [`orbit`] — two-body [`OrbitElements`], the T/N/B burn-plot axes used by
//!   the manoeuvre nodes, the Frenet trihedron and the osculating-orbit basis.
//! * [`frames`] — the reference-frame transforms ported from the legacy C
//!   `frame.c`: HCI, ECI, ECEF, body-centred inertial, orbital (Moon–Earth
//!   orbit) and the Sun–Earth L1..L5 synodic frames.
//!
//! Everything works on plain `[f64; 3]` arrays in bits of metre and
//! metre/second; the crate never touches an ephemeris, the integrator or the
//! file system.  The caller (the `sim`/`app` layers) supplies world-space body
//! states and the configuration's spin/mass parameters, so a frame transform is
//! a pure function of its inputs.  The golden `tests/golden/frames/frames.csv`
//! comparison therefore belongs to the integration layer; this crate's tests
//! pin the mathematical conventions against the same frozen legacy values
//! where no ephemeris state is needed (see `tests/golden_vectors.rs`).
//!
//! Conventions worth knowing before using the crate:
//!
//! * Positions are always HCI world coordinates unless a `FrameKind` is
//!   applied; `+z` is the world/ecliptic pole for element extraction.
//! * A Δv node stores `(T, N, B)` components: `T` prograde, `B` orbit normal
//!   and `N = B x T` the in-plane principal normal (toward the orbit centre,
//!   i.e. `-r_hat` at an apsis).  The basis is right-handed and matches the v1
//!   burn-plot axes bit-for-bit (`tests/golden/scenarios/03_node_burn`).
//! * The Sun–Earth Lagrange collinear solver and the body-fixed rotation
//!   phase replicate the legacy `frame.c` formulas exactly (including the
//!   `w0 - spin*ref_epoch + spin*t` phase and the `|pole_z| > 0.9999` axis
//!   fallback), so a v2 app can compare against the frozen golden frames.

#![deny(unsafe_code)]
#![warn(missing_docs)]

pub mod frames;
pub mod math;
pub mod orbit;

pub use frames::{
    collinear_root, lagrange_state, transform, transform_inverse, try_frame_basis, try_transform,
    try_transform_inverse, FrameBodies, FrameKind, SpinModel, State,
};
pub use math::{M3, V3};
pub use orbit::{
    elements, frenet_basis, orbit_state_from_elements, orbital_basis, resolve_tnb, time_to_anomaly,
    tnb_basis, OrbitElements, ORBIT_E_NEAR_ZERO,
};

/// Crate name, kept from the M0 skeleton.
pub const CRATE: &str = "principia-astro";
