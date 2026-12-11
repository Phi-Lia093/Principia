//! Reference-frame transforms (the v2 port of the legacy C `frame.c`).
//!
//! Physics and prediction data stay in heliocentric inertial (HCI) world
//! coordinates; a reference frame is a pure coordinate transform applied when
//! projecting to the camera, the HUD or the orbit panel.  This module only
//! performs the math: it never touches an ephemeris or the integrator.  The
//! caller supplies the world-space states the frame needs in a
//! [`FrameBodies`] value and passes the frame kind to [`transform`].
//!
//! # Frame catalogue
//!
//! | kind | centre | required inputs | legacy equivalent (v1 `frame.c`) |
//! |---|---|---|---|
//! | [`FrameKind::Hci`] | Sun | — | `FRAME_HCI` |
//! | [`FrameKind::Eci`] | Earth (`center`) | `center` | `FRAME_BCI`, Earth |
//! | [`FrameKind::Ecef`] | Earth (`center`) | `center`, `spin` | `FRAME_BODYFIXED`, Earth |
//! | [`FrameKind::BodyInertial`] | any body (`center`) | `center` | `FRAME_BCI` |
//! | [`FrameKind::BodyFixed`] | any body (`center`) | `center`, `spin` | `FRAME_BODYFIXED` |
//! | [`FrameKind::Orbital`] | parent of `center` | `center`, `parent`, `orbit_mu` | `FRAME_ORBITAL` |
//! | [`FrameKind::MoonEarthOrbit`] | Earth | `center` = Moon, `parent` = Earth, `orbit_mu` | `FRAME_ORBITAL`, focus Moon |
//! | [`FrameKind::SunEarthL1`]..[`FrameKind::SunEarthL5`] | Sun–Earth L point | `sun`, `earth`, `lagrange_mu` | `FRAME_LPOINT` |
//!
//! The transform is applied to positions only.  Velocities would additionally
//! require the frame's rotation rate (the body-fixed spin or the synodic
//! rate); callers that need a speed use the orbital elements module or extend
//! this API if a velocity transform becomes necessary.
//!
//! # Exact conventions
//!
//! * **HCI** is the identity: world coordinates already are HCI.
//! * **Body-centred inertial (xCI)**: subtract the centre body's position.
//! * **Body-fixed (xCxF / ECEF)**: subtract the centre body's position,
//!   express the result in the body's rotation basis, then rotate by
//!   `-theta` with `theta = w0 - spin*ref_epoch_s + spin*t`.  The rotation
//!   basis has `z` along the pole and `x` along the prime meridian at the
//!   reference instant; for an ecliptic-pole body (`|pole_z| > 0.9999`) the
//!   `x` axis is the world `+x`, exactly as the legacy
//!   `body_fixed_basis`/`fixed_apply` pair.  This is the same transform the v1
//!   gravity field uses, so a body-fixed point stays fixed in the J2 field.
//! * **Orbital (xCO)**: subtract the parent body's position and express the
//!   result in the osculating-orbit basis of the centre body (see
//!   [`crate::orbit::orbital_basis`]): `x` = periapsis (or velocity for a
//!   circular orbit), `z` = orbit normal, `y = z x x`.
//! * **Lagrange (synodic)**: the origin is the L point; `x` points from the
//!   heavier primary (Sun) to the lighter one (Earth), `z` is the primary
//!   system's orbit normal and `y = z x x`.  The collinear points solve the
//!   restricted three-body equation with Newton iterations, L4/L5 are the
//!   two equilateral points 60 degrees ahead/behind Earth.  This is an exact
//!   port of the legacy `collinear_f`/`collinear_df`/`solve_collinear`/
//!   `lpoint_state` functions.
//!
//! Missing/invalid inputs make [`try_transform`] return `None`; the infallible
//! [`transform`] then returns the world point unchanged (the legacy behaviour:
//! an unbuildable frame falls back to HCI).  Propagating a `None` from
//! [`try_transform`] is preferable when the caller can report the problem.

use crate::math::{M3, V3};
use crate::orbit::orbital_basis;

/// `|pole_z|` above which the body-fixed `x` axis is taken as the world `+x`
/// (identical to the legacy C threshold).
const POLE_Z_EPS: f64 = 0.9999;
/// `sqrt(3)/2`, the height of the equilateral Lagrange points in units of the
/// primary separation.
const SQRT_3_2: f64 = 0.866_025_403_784_438_6;
/// Newton iteration cap for the collinear Lagrange roots.
const COLLINEAR_ITERS: usize = 32;

/// Cartesian state of a body in HCI: position in metres, velocity in m/s.
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct State {
    /// Position (m, HCI).
    pub pos: [f64; 3],
    /// Velocity (m/s, HCI).
    pub vel: [f64; 3],
}

impl State {
    /// Construct from a position and velocity.
    pub const fn new(pos: [f64; 3], vel: [f64; 3]) -> Self {
        Self { pos, vel }
    }

    /// Construct from a position, with zero velocity.
    pub const fn at(pos: [f64; 3]) -> Self {
        Self { pos, vel: [0.0; 3] }
    }
}

/// The spin/rotation model of a body, as loaded from the configuration's
/// gravity model (v1 `GravityModel`: `pole` = unit rotation axis in the ecliptic
/// frame, `w0` = prime-meridian angle at the reference instant, `spin` =
/// sidereal rate, `ref_epoch_s` = reference instant in seconds from J2000).
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct SpinModel {
    /// Unit rotation axis (pole) in HCI coordinates.
    pub pole: [f64; 3],
    /// Prime-meridian angle at `ref_epoch_s` (rad).
    pub w0: f64,
    /// Sidereal rotation rate (rad/s; negative for retrograde bodies).
    pub spin: f64,
    /// Reference instant, seconds from J2000 (`0` when the epoch is J2000).
    pub ref_epoch_s: f64,
}

impl Default for SpinModel {
    fn default() -> Self {
        Self {
            pole: [0.0, 0.0, 1.0],
            w0: 0.0,
            spin: 0.0,
            ref_epoch_s: 0.0,
        }
    }
}

impl SpinModel {
    /// Build the model from the raw configuration fields used by the legacy
    /// `config.c` (v2 `config/v2/bodies.json`:
    /// `pole_ra_deg`, `pole_dec_deg`, `ref_angle_deg`, `spin_deg_per_day`,
    /// `ref_epoch_jd`).
    ///
    /// `ref_epoch_s` is the reference instant in seconds from J2000, i.e.
    /// `(ref_epoch_jd - 2451545.0) * 86400` (the J2000 epoch gives `0`).  The
    /// conversion is the legacy one:
    /// `pole = (cos dec cos ra, cos dec sin ra, sin dec)`,
    /// `w0 = ref_angle_deg * pi/180`, `spin = spin_deg_per_day * pi/180 / 86400`.
    pub fn from_config_degrees(
        pole_ra_deg: f64,
        pole_dec_deg: f64,
        ref_angle_deg: f64,
        spin_deg_per_day: f64,
        ref_epoch_s: f64,
    ) -> Self {
        let ra = pole_ra_deg * core::f64::consts::PI / 180.0;
        let dec = pole_dec_deg * core::f64::consts::PI / 180.0;
        Self {
            pole: [dec.cos() * ra.cos(), dec.cos() * ra.sin(), dec.sin()],
            w0: ref_angle_deg * core::f64::consts::PI / 180.0,
            spin: spin_deg_per_day * core::f64::consts::PI / 180.0 / 86_400.0,
            ref_epoch_s,
        }
    }
}

/// Everything a frame transform may need, in HCI world coordinates.
///
/// Only the fields the selected [`FrameKind`] needs must be filled in; the
/// rest may stay at [`FrameBodies::default`] (all-zero, no spin).  See the
/// frame catalogue in the [module docs](self).
#[derive(Clone, Copy, Debug, Default, PartialEq)]
pub struct FrameBodies {
    /// State of the frame's centre body.
    ///
    /// * [`FrameKind::Eci`]/[`FrameKind::Ecef`]: the Earth's state.
    /// * [`FrameKind::BodyInertial`]/[`FrameKind::BodyFixed`]: the pinned
    ///   body's state.
    /// * [`FrameKind::Orbital`]: the body whose orbit is flattened (the
    ///   *focus*, e.g. the Moon for MEO).
    /// * [`FrameKind::MoonEarthOrbit`]: the Moon's state.
    pub center: State,
    /// State of the centre body's parent, when the frame needs it.
    ///
    /// * [`FrameKind::Orbital`]/[`FrameKind::MoonEarthOrbit`]: required; the
    ///   transform subtracts the parent's position.
    /// * [`FrameKind::BodyFixed`]/[`FrameKind::Ecef`] without a [`spin`]
    ///   model: optional synchronous-spin fallback (the legacy table fallback
    ///   used the body's orbital angular momentum).
    ///
    /// [`spin`]: FrameBodies::spin
    pub parent: Option<State>,
    /// The Sun's state (primary 1 of the Sun–Earth Lagrange frames).
    pub sun: State,
    /// The Earth's state (primary 2 of the Sun–Earth Lagrange frames).
    pub earth: State,
    /// The centre body's spin model, when the frame is body-fixed.
    pub spin: Option<SpinModel>,
    /// `mu = m_earth / (m_sun + m_earth)` for the Sun–Earth Lagrange points
    /// (dimensionless, `0 < mu < 0.5`).  Ignored by the other frames.
    pub lagrange_mu: f64,
    /// Two-body `mu = G*(M_focus + M_parent)` in m^3/s^2 for the orbital
    /// frame's periapsis direction.  Ignored by the other frames.
    pub orbit_mu: f64,
    /// Simulation time in seconds from the spin reference epoch; used by the
    /// body-fixed frames as the phase `w0 - spin*ref_epoch_s + spin*time_s`.
    pub time_s: f64,
}

/// The reference frames offered by the crate.
///
/// See the [module docs](self) for the catalogue and the exact convention of
/// every variant.
#[derive(Clone, Copy, Debug, PartialEq, Eq, Hash)]
pub enum FrameKind {
    /// Heliocentric inertial: the identity transform.
    Hci,
    /// Earth-centred inertial (ECI).
    Eci,
    /// Earth-centred, Earth-fixed (ECEF); requires `center` + `spin`.
    Ecef,
    /// Any body-centred inertial (xCI); uses `center`.
    BodyInertial,
    /// Any body-centred, body-fixed frame (xCxF); uses `center` + `spin`.
    BodyFixed,
    /// Parent-centred orbital frame (xCO) flattening `center`'s osculating
    /// orbit about `parent`.
    Orbital,
    /// Moon–Earth orbit frame (MEO): [`FrameKind::Orbital`] with `center` =
    /// Moon and `parent` = Earth.
    MoonEarthOrbit,
    /// Sun–Earth Lagrange 1 synodic frame.
    SunEarthL1,
    /// Sun–Earth Lagrange 2 synodic frame.
    SunEarthL2,
    /// Sun–Earth Lagrange 3 synodic frame.
    SunEarthL3,
    /// Sun–Earth Lagrange 4 synodic frame.
    SunEarthL4,
    /// Sun–Earth Lagrange 5 synodic frame.
    SunEarthL5,
}

impl FrameKind {
    /// The Lagrange-point index `1..=5`, if this is a Lagrange frame.
    pub fn lagrange_index(self) -> Option<u8> {
        match self {
            FrameKind::SunEarthL1 => Some(1),
            FrameKind::SunEarthL2 => Some(2),
            FrameKind::SunEarthL3 => Some(3),
            FrameKind::SunEarthL4 => Some(4),
            FrameKind::SunEarthL5 => Some(5),
            _ => None,
        }
    }

    /// True for a Lagrange (synodic) frame.
    pub fn is_lagrange(self) -> bool {
        self.lagrange_index().is_some()
    }

    /// True for a body-fixed (rotating) frame.
    pub fn is_body_fixed(self) -> bool {
        matches!(self, FrameKind::Ecef | FrameKind::BodyFixed)
    }

    /// All frame kinds, for HUD/frame selectors and tests.
    pub const ALL: [FrameKind; 12] = [
        FrameKind::Hci,
        FrameKind::Eci,
        FrameKind::Ecef,
        FrameKind::BodyInertial,
        FrameKind::BodyFixed,
        FrameKind::Orbital,
        FrameKind::MoonEarthOrbit,
        FrameKind::SunEarthL1,
        FrameKind::SunEarthL2,
        FrameKind::SunEarthL3,
        FrameKind::SunEarthL4,
        FrameKind::SunEarthL5,
    ];
}

/// Solve the normalized restricted three-body collinear equation for
/// Lagrange point `index` (`1..=3`).
///
/// The primaries are normalized to P1 at `-mu`, P2 at `1-mu`, separation 1;
/// the returned `x` is the third-body coordinate in the same normalized frame
/// (so the world position of the point is `p1 + (x + mu) * d * r_hat` for a
/// primary separation `d`).  Newton iterations with the legacy clamps; `None`
/// for an index outside `1..=3` or a `mu` outside `(0, 0.5)`.
pub fn collinear_root(index: u8, mu: f64) -> Option<f64> {
    if !(1..=3).contains(&index) || !mu.is_finite() || mu <= 0.0 || mu >= 0.5 {
        return None;
    }
    let g = (mu / 3.0).cbrt();
    let mut x = match index {
        1 => 1.0 - mu - g,
        2 => 1.0 - mu + g,
        _ => -(1.0 + 5.0 * mu / 12.0),
    };
    for _ in 0..COLLINEAR_ITERS {
        let df = collinear_df(x, mu);
        if df < 1e-30 {
            break;
        }
        let mut nx = x - collinear_f(x, mu) / df;
        match index {
            1 => {
                nx = nx.max(-mu + 1e-9).min(1.0 - mu - 1e-9);
            }
            2 => {
                nx = nx.max(1.0 - mu + 1e-9);
            }
            _ => {
                nx = nx.min(-mu - 1e-9);
            }
        }
        if (nx - x).abs() <= 1e-14 * (1.0 + x.abs()) {
            return Some(nx);
        }
        x = nx;
    }
    Some(x)
}

/// Restricted three-body collinear equation (legacy `collinear_f`).
fn collinear_f(x: f64, mu: f64) -> f64 {
    let a = x + mu;
    let b = x - 1.0 + mu;
    let r1 = a.abs();
    let r2 = b.abs();
    let f1 = if r1 > 1e-15 { a / (r1 * r1 * r1) } else { 0.0 };
    let f2 = if r2 > 1e-15 { b / (r2 * r2 * r2) } else { 0.0 };
    x - (1.0 - mu) * f1 - mu * f2
}

/// Derivative of [`collinear_f`] (legacy `collinear_df`).
fn collinear_df(x: f64, mu: f64) -> f64 {
    let r1 = (x + mu).abs();
    let r2 = (x - 1.0 + mu).abs();
    let d1 = if r1 > 1e-15 {
        1.0 / (r1 * r1 * r1)
    } else {
        0.0
    };
    let d2 = if r2 > 1e-15 {
        1.0 / (r2 * r2 * r2)
    } else {
        0.0
    };
    1.0 + 2.0 * (1.0 - mu) * d1 + 2.0 * mu * d2
}

/// Position and synodic basis of Lagrange point `index` (`1..=5`).
///
/// `primary1` is the heavier primary (the Sun for the Sun–Earth frames) and
/// `primary2` the lighter one (Earth); `mu = m2/(m1+m2)`.  Returns the L point
/// position and the three basis rows `(x, y, z)` of the synodic frame (see the
/// [module docs](self)).  `None` for an invalid index, `mu`, or coincident
/// primaries.
pub fn lagrange_state(
    index: u8,
    primary1_pos: [f64; 3],
    primary1_vel: [f64; 3],
    primary2_pos: [f64; 3],
    primary2_vel: [f64; 3],
    mu: f64,
) -> Option<([f64; 3], M3)> {
    if !(1..=5).contains(&index) || !mu.is_finite() || mu <= 0.0 || mu >= 1.0 {
        return None;
    }
    if index <= 3 && mu >= 0.5 {
        return None;
    }
    let p1 = V3::from_array(primary1_pos);
    let p2 = V3::from_array(primary2_pos);
    let v12 = V3::from_array(primary2_vel) - V3::from_array(primary1_vel);
    if !(p1.is_finite() && p2.is_finite() && v12.is_finite()) {
        return None;
    }
    let r12 = p2 - p1;
    let d = r12.norm();
    if !d.is_finite() || d <= 1e-12 {
        return None;
    }
    let rhat = r12 * (1.0 / d);
    let z = r12.cross(v12).unit(1e-12).unwrap_or(V3::Z);
    let y = z.cross(rhat);
    let rows = M3::from_row_vectors(rhat, y, z);

    let l = if index <= 3 {
        let x = collinear_root(index, mu)?;
        // L = r1 + (x + mu) * d * rhat (primary 1 sits at -mu in the
        // normalized frame).
        p1 + rhat * ((x + mu) * d)
    } else {
        // L4/L5: equilateral triangle, 60 degrees from the primary line.
        let s = if index == 4 { SQRT_3_2 } else { -SQRT_3_2 };
        p1 + rhat * (0.5 * d) + y * (s * d)
    };
    Some((l.to_array(), rows))
}

/// The rotation basis and phase parameters of a body-fixed frame
/// (port of the legacy `body_fixed_basis` + `body_spin_omega` + `th0`).
///
/// Returns the basis rows, the sidereal rotation rate (rad/s) and the phase at
/// `t = 0` (`w0 - spin*ref_epoch_s`).  Without a [`SpinModel`] the legacy
/// fallbacks are used: the osculating-orbit basis of `center` about `parent`
/// with synchronous spin when a parent is supplied, otherwise the identity
/// basis with no rotation (the legacy Sun fallback).
fn fixed_frame(bodies: &FrameBodies) -> (M3, f64, f64) {
    if let Some(spin) = bodies.spin {
        let pole = V3::from_array(spin.pole).unit_or(V3::Z);
        let x = if pole.z.abs() > POLE_Z_EPS {
            V3::X
        } else {
            V3::Z.cross(pole).unit_or(V3::X)
        };
        let y = pole.cross(x).unit_or(V3::Y);
        let rows = M3::from_row_vectors(x, y, pole);
        (rows, spin.spin, spin.w0 - spin.spin * spin.ref_epoch_s)
    } else if let Some(parent) = bodies.parent {
        let r = V3::from_array(bodies.center.pos) - V3::from_array(parent.pos);
        let v = V3::from_array(bodies.center.vel) - V3::from_array(parent.vel);
        let rows = orbital_basis(r.to_array(), v.to_array(), bodies.orbit_mu);
        let r2 = r.norm_sq();
        // Synchronous spin: |r x v| / |r|^2.
        let omega = if r2 > 1e-12 {
            r.cross(v).norm() / r2
        } else {
            0.0
        };
        (rows, omega, 0.0)
    } else {
        (M3::IDENTITY, 0.0, 0.0)
    }
}

/// Rotation matrix of the body-fixed frame at `time_s`: it maps a body-centred
/// inertial vector into body-fixed coordinates (the legacy `fixed_apply`).
fn fixed_matrix(rows: M3, omega: f64, th0: f64, time_s: f64) -> M3 {
    let th = th0 + omega * time_s;
    let (c, s) = (th.cos(), th.sin());
    M3::from_rows([[c, s, 0.0], [-s, c, 0.0], [0.0, 0.0, 1.0]]).mul(&rows)
}

/// The synodic Lagrange state of the configured Sun–Earth pair.
fn sun_earth_lagrange(index: u8, bodies: &FrameBodies) -> Option<(V3, M3)> {
    let (l, rows) = lagrange_state(
        index,
        bodies.sun.pos,
        bodies.sun.vel,
        bodies.earth.pos,
        bodies.earth.vel,
        bodies.lagrange_mu,
    )?;
    Some((V3::from_array(l), rows))
}

/// Origin and rotation rows of a frame for the given [`FrameBodies`].
///
/// The frame transform is `rows.apply(world - origin)`, so a caller that maps
/// many points (a trail, HUD markers, labels) can resolve the origin/basis
/// once with this helper instead of calling [`try_transform`] per point.  It
/// is also the escape hatch for the legacy trail sampler: v1's `frame.c` built
/// the orbit/Lagrange basis from the *live* body states once and then
/// subtracted each trail sample's own centre position, which is exactly the
/// `origin`/`rows` decomposition exposed here.
///
/// Returns `None` when the frame cannot be built, with the same requirements
/// as [`try_transform`].
pub fn try_frame_basis(kind: FrameKind, bodies: &FrameBodies) -> Option<([f64; 3], M3)> {
    let center = V3::from_array(bodies.center.pos);
    let (origin, rows) = match kind {
        FrameKind::Hci => (V3::ZERO, M3::IDENTITY),
        FrameKind::Eci | FrameKind::BodyInertial => (center, M3::IDENTITY),
        FrameKind::Ecef | FrameKind::BodyFixed => {
            let (rows, omega, th0) = fixed_frame(bodies);
            (center, fixed_matrix(rows, omega, th0, bodies.time_s))
        }
        FrameKind::Orbital | FrameKind::MoonEarthOrbit => {
            let parent = bodies.parent?;
            let parent_pos = V3::from_array(parent.pos);
            let r = center - parent_pos;
            let v = V3::from_array(bodies.center.vel) - V3::from_array(parent.vel);
            (
                parent_pos,
                orbital_basis(r.to_array(), v.to_array(), bodies.orbit_mu),
            )
        }
        FrameKind::SunEarthL1
        | FrameKind::SunEarthL2
        | FrameKind::SunEarthL3
        | FrameKind::SunEarthL4
        | FrameKind::SunEarthL5 => {
            let index = kind.lagrange_index()?;
            sun_earth_lagrange(index, bodies)?
        }
    };
    Some((origin.to_array(), rows))
}

/// Transform a world-space position into frame coordinates, or `None` when the
/// frame cannot be built from `bodies` (see the catalogue in the
/// [module docs](self)).
pub fn try_transform(kind: FrameKind, world: [f64; 3], bodies: &FrameBodies) -> Option<[f64; 3]> {
    let w = V3::from_array(world);
    if !w.is_finite() {
        return None;
    }
    if kind == FrameKind::Hci {
        return Some(world);
    }
    let (origin, rows) = try_frame_basis(kind, bodies)?;
    Some(rows.apply(w - V3::from_array(origin)).to_array())
}

/// Inverse of [`try_transform`] for a position: frame coordinates to world.
///
/// `None` when the frame cannot be built from `bodies`.
pub fn try_transform_inverse(
    kind: FrameKind,
    frame_pos: [f64; 3],
    bodies: &FrameBodies,
) -> Option<[f64; 3]> {
    let p = V3::from_array(frame_pos);
    if !p.is_finite() {
        return None;
    }
    if kind == FrameKind::Hci {
        return Some(frame_pos);
    }
    let (origin, rows) = try_frame_basis(kind, bodies)?;
    Some((V3::from_array(origin) + rows.apply_transpose(p)).to_array())
}

/// Transform a world-space position into `kind` coordinates.
///
/// Returns `world` unchanged when the frame cannot be built (the legacy
/// fallback to HCI); use [`try_transform`] when the caller wants to detect and
/// report that case.
pub fn transform(kind: FrameKind, world: [f64; 3], bodies: &FrameBodies) -> [f64; 3] {
    try_transform(kind, world, bodies).unwrap_or(world)
}

/// Inverse of [`transform`]: frame coordinates to world coordinates.
///
/// Returns `frame_pos` unchanged when the frame cannot be built; use
/// [`try_transform_inverse`] to detect that case.
pub fn transform_inverse(kind: FrameKind, frame_pos: [f64; 3], bodies: &FrameBodies) -> [f64; 3] {
    try_transform_inverse(kind, frame_pos, bodies).unwrap_or(frame_pos)
}

#[cfg(test)]
mod tests {
    use core::f64::consts::PI;

    use super::*;
    use crate::math::V3;

    const EARTH_MU: f64 = 3.986_004_354_360_96e14;
    /// Sun/Earth mass ratio (from the legacy `config/bodies.json`, used by the
    /// golden frame samples).
    const SUN_EARTH_MU: f64 = 3.003_480_593_992_992_3e-6;

    fn axis_close(a: [f64; 3], b: [f64; 3], tol: f64) -> bool {
        V3::from_array(a).distance(V3::from_array(b)) <= tol
    }

    fn assert_roundtrip(kind: FrameKind, world: [f64; 3], bodies: &FrameBodies, tol: f64) {
        let frame = try_transform(kind, world, bodies).expect("frame is buildable");
        let back = try_transform_inverse(kind, frame, bodies).expect("inverse is buildable");
        assert!(
            axis_close(back, world, tol),
            "{kind:?}: {world:?} -> {frame:?} -> {back:?}"
        );
    }

    fn sun_earth_bodies(mu: f64) -> FrameBodies {
        let d = 1.495_978_707e11;
        let v = 29_780.0;
        FrameBodies {
            sun: State::at([0.0, 0.0, 0.0]),
            earth: State::new([d, 0.0, 0.0], [0.0, v, 0.0]),
            lagrange_mu: mu,
            ..FrameBodies::default()
        }
    }

    #[test]
    fn hci_is_the_identity() {
        let b = FrameBodies::default();
        let p = [1.0, -2.0, 3.0];
        assert_eq!(try_transform(FrameKind::Hci, p, &b), Some(p));
        assert_eq!(transform(FrameKind::Hci, p, &b), p);
        assert_eq!(try_transform_inverse(FrameKind::Hci, p, &b), Some(p));
    }

    #[test]
    fn inertial_frames_translate_only() {
        let b = FrameBodies {
            center: State::new([1.0, 2.0, 3.0], [4.0, 5.0, 6.0]),
            ..FrameBodies::default()
        };
        assert_eq!(
            try_transform(FrameKind::Eci, [4.0, 6.0, 8.0], &b),
            Some([3.0, 4.0, 5.0])
        );
        assert_eq!(
            try_transform(FrameKind::BodyInertial, [0.0, 0.0, 0.0], &b),
            Some([-1.0, -2.0, -3.0])
        );
        assert_eq!(
            try_transform_inverse(FrameKind::Eci, [3.0, 4.0, 5.0], &b),
            Some([4.0, 6.0, 8.0])
        );
        assert_roundtrip(FrameKind::Eci, [4.0, 6.0, 8.0], &b, 1e-15);
        assert_roundtrip(FrameKind::BodyInertial, [4.0, 6.0, 8.0], &b, 1e-15);
    }

    #[test]
    fn body_fixed_rotates_by_the_spin_phase() {
        // Pole +z, zero prime meridian at t=0, quarter-turn per second.
        let spin = SpinModel {
            pole: [0.0, 0.0, 1.0],
            w0: 0.0,
            spin: PI / 2.0,
            ref_epoch_s: 0.0,
        };
        let b = FrameBodies {
            center: State::at([10.0, 0.0, 0.0]),
            spin: Some(spin),
            time_s: 0.0,
            ..FrameBodies::default()
        };
        // At t=0 the frame is not rotated: (+x, 0, 0) -> (+1, 0, 0).
        assert_eq!(
            try_transform(FrameKind::Ecef, [11.0, 0.0, 0.0], &b),
            Some([1.0, 0.0, 0.0])
        );
        // A quarter turn later theta = pi/2: the inertial +x maps to -y.
        let b1 = FrameBodies { time_s: 1.0, ..b };
        let p = try_transform(FrameKind::Ecef, [11.0, 0.0, 0.0], &b1).unwrap();
        assert!(axis_close(p, [0.0, -1.0, 0.0], 1e-15), "{p:?}");
        assert_roundtrip(FrameKind::Ecef, [11.0, 2.0, -3.0], &b1, 1e-12);
        assert_roundtrip(FrameKind::BodyFixed, [11.0, 2.0, -3.0], &b1, 1e-12);
        // A block/legacy Earth configuration (pole RA/Dec = 0/90 deg) gives the
        // same layout: x and y in the equatorial plane, z = pole.
        let spin = SpinModel {
            pole: [6.123_233_995_736_766e-17, 0.0, 1.0],
            w0: 190.147_f64.to_radians(),
            spin: (360.985_623_5_f64 * PI / 180.0) / 86_400.0,
            ref_epoch_s: 0.0,
        };
        let b = FrameBodies {
            center: State::at([1.0e6, 2.0e5, 3.0e4]),
            spin: Some(spin),
            time_s: 0.0,
            ..FrameBodies::default()
        };
        let p = try_transform(FrameKind::Ecef, [0.0, 0.0, 0.0], &b).unwrap();
        // A point at the centre maps to -rel in the fixed frame, with the
        // phase theta = w0 (t = 0): [c*bx + s*by, -s*bx + c*by, bz].
        let rel = V3::new(-1.0e6, -2.0e5, -3.0e4);
        let bz = spin.pole[0] * rel.x + spin.pole[1] * rel.y + spin.pole[2] * rel.z;
        let (c, s) = (spin.w0.cos(), spin.w0.sin());
        let expected = [c * rel.x + s * rel.y, -s * rel.x + c * rel.y, bz];
        assert!(axis_close(p, expected, 1e-12), "{p:?} vs {expected:?}");
    }

    #[test]
    fn body_fixed_falls_back_like_the_legacy_code() {
        // No spin model, no parent: identity basis and no rotation, so the
        // frame degenerates to the inertial translation.
        let b = FrameBodies {
            center: State::at([1.0, 2.0, 3.0]),
            ..FrameBodies::default()
        };
        assert_eq!(
            try_transform(FrameKind::BodyFixed, [4.0, 6.0, 8.0], &b),
            Some([3.0, 4.0, 5.0])
        );
        assert_roundtrip(FrameKind::BodyFixed, [4.0, 6.0, 8.0], &b, 1e-15);
        // No spin model but a parent: synchronous spin from the orbit
        // angular momentum.  The transform is a rotation about the orbit
        // normal, so it is orthonormal and invertible.
        let b = FrameBodies {
            center: State::new([7.0e6, 0.0, 0.0], [0.0, (EARTH_MU / 7.0e6).sqrt(), 0.0]),
            parent: Some(State::at([0.0; 3])),
            orbit_mu: EARTH_MU,
            ..FrameBodies::default()
        };
        let p = try_transform(FrameKind::BodyFixed, [7.0e6, 1.0e3, 2.0e3], &b).unwrap();
        // Body-fixed fallback basis of the circular xy orbit: x = +y (along
        // track), y = -x, z = +z, so (0, 1e3, 2e3) -> (1e3, 0, 2e3) with the
        // phase th0 = 0.
        assert!(axis_close(p, [1.0e3, 0.0, 2.0e3], 1e-9), "{p:?}");
        assert_roundtrip(FrameKind::BodyFixed, [7.0e6, 1.0e3, 2.0e3], &b, 1e-9);
    }

    #[test]
    fn orbital_frame_flattens_the_focus_orbit() {
        // Circular focus orbit in the xy-plane: orbital x = velocity dir (+y),
        // z = orbit normal (+z), y = z x x = -x.
        let radius = 7.0e6;
        let speed = (EARTH_MU / radius).sqrt();
        let b = FrameBodies {
            center: State::new([radius, 0.0, 0.0], [0.0, speed, 0.0]),
            parent: Some(State::at([0.0; 3])),
            orbit_mu: EARTH_MU,
            ..FrameBodies::default()
        };
        // parent-relative (a, b, c) -> (b, -a, c).
        let p = try_transform(FrameKind::Orbital, [radius + 1.0, 2.0, 3.0], &b).unwrap();
        assert!(axis_close(p, [2.0, -(radius + 1.0), 3.0], 1e-9), "{p:?}");
        assert_roundtrip(FrameKind::Orbital, [radius + 1.0, 2.0, 3.0], &b, 1e-9);
        // The Moon-Earth-Orbit variant is the same math with the documented
        // body assignment (center = Moon, parent = Earth).
        let p = try_transform(FrameKind::MoonEarthOrbit, [radius + 1.0, 2.0, 3.0], &b).unwrap();
        assert!(axis_close(p, [2.0, -(radius + 1.0), 3.0], 1e-9), "{p:?}");
        assert_roundtrip(
            FrameKind::MoonEarthOrbit,
            [radius + 1.0, 2.0, 3.0],
            &b,
            1e-9,
        );
        // Without a parent the orbital frame cannot be built.
        let b = FrameBodies { parent: None, ..b };
        assert!(try_transform(FrameKind::Orbital, [0.0; 3], &b).is_none());
    }

    #[test]
    fn collinear_roots_solve_the_restricted_equation() {
        for &mu in &[SUN_EARTH_MU, 3.0e-6, 1.0e-3, 0.01, 0.1] {
            let x1 = collinear_root(1, mu).unwrap();
            let x2 = collinear_root(2, mu).unwrap();
            let x3 = collinear_root(3, mu).unwrap();
            let f = |x: f64| {
                let a = x + mu;
                let b = x - 1.0 + mu;
                x - (1.0 - mu) * a / a.abs().powi(3) - mu * b / b.abs().powi(3)
            };
            assert!(f(x1).abs() < 1e-13, "mu {mu}: f(L1) = {}", f(x1));
            assert!(f(x2).abs() < 1e-13, "mu {mu}: f(L2) = {}", f(x2));
            assert!(f(x3).abs() < 1e-13, "mu {mu}: f(L3) = {}", f(x3));
            // Ordering: L1 between the primaries (-mu < x1 < 1-mu), L2 beyond
            // the lighter primary, L3 on the far side of the heavier one.
            assert!(x1 > -mu && x1 < 1.0 - mu, "mu {mu}: x1 = {x1}");
            assert!(x2 > 1.0 - mu, "mu {mu}: x2 = {x2}");
            assert!(x3 < -mu, "mu {mu}: x3 = {x3}");
        }
        assert!(collinear_root(0, SUN_EARTH_MU).is_none());
        assert!(collinear_root(4, SUN_EARTH_MU).is_none());
        assert!(collinear_root(1, 0.0).is_none());
        assert!(collinear_root(1, 0.5).is_none());
        assert!(collinear_root(1, f64::NAN).is_none());
    }

    #[test]
    fn sun_earth_lagrange_geometry() {
        let b = sun_earth_bodies(SUN_EARTH_MU);
        let d = 1.495_978_707e11;
        for index in 1..=5 {
            // The transform of the L point itself is the origin.
            let (l, _) = lagrange_state(
                index,
                b.sun.pos,
                b.sun.vel,
                b.earth.pos,
                b.earth.vel,
                b.lagrange_mu,
            )
            .unwrap();
            let kind = match index {
                1 => FrameKind::SunEarthL1,
                2 => FrameKind::SunEarthL2,
                3 => FrameKind::SunEarthL3,
                4 => FrameKind::SunEarthL4,
                _ => FrameKind::SunEarthL5,
            };
            let origin = try_transform(kind, l, &b).unwrap();
            assert!(axis_close(origin, [0.0; 3], 1e-3), "L{index}: {origin:?}");
            assert_roundtrip(kind, [l[0] + 1.0, l[1] + 2.0, l[2] + 3.0], &b, 1e-3);
        }
        // Collinear placement along +x (the Sun->Earth line).
        let l1 = lagrange_state(
            1,
            b.sun.pos,
            b.sun.vel,
            b.earth.pos,
            b.earth.vel,
            b.lagrange_mu,
        )
        .unwrap()
        .0;
        let l2 = lagrange_state(
            2,
            b.sun.pos,
            b.sun.vel,
            b.earth.pos,
            b.earth.vel,
            b.lagrange_mu,
        )
        .unwrap()
        .0;
        let l3 = lagrange_state(
            3,
            b.sun.pos,
            b.sun.vel,
            b.earth.pos,
            b.earth.vel,
            b.lagrange_mu,
        )
        .unwrap()
        .0;
        assert!(l1[0] > 0.0 && l1[0] < d, "L1 = {l1:?}");
        assert!(l2[0] > d, "L2 = {l2:?}");
        assert!(l3[0] < 0.0, "L3 = {l3:?}");
        // L4/L5 are the two equilateral points.
        for (index, sign) in [(4_u8, 1.0), (5_u8, -1.0)] {
            let (l, _) = lagrange_state(
                index,
                b.sun.pos,
                b.sun.vel,
                b.earth.pos,
                b.earth.vel,
                b.lagrange_mu,
            )
            .unwrap();
            let from_sun = V3::from_array(l).norm();
            let from_earth = V3::from_array(l).distance(V3::from_array(b.earth.pos));
            assert!((from_sun - d).abs() < 1e-3, "L{index} |L-Sun| = {from_sun}");
            assert!(
                (from_earth - d).abs() < 1e-3,
                "L{index} |L-Earth| = {from_earth}"
            );
            assert_eq!(sign > 0.0, l[1] > 0.0);
            let angle = (l[1]).atan2(l[0]).to_degrees();
            assert!(
                (angle - sign * 60.0).abs() < 1e-9,
                "L{index} angle = {angle}"
            );
        }
        assert!(lagrange_state(
            6,
            b.sun.pos,
            b.sun.vel,
            b.earth.pos,
            b.earth.vel,
            b.lagrange_mu
        )
        .is_none());
        assert!(lagrange_state(1, b.sun.pos, b.sun.vel, b.earth.pos, b.earth.vel, 0.0).is_none());
        // Coincident primaries are rejected.
        assert!(lagrange_state(1, [0.0; 3], [0.0; 3], [0.0; 3], [0.0; 3], 1e-6).is_none());
    }

    #[test]
    fn missing_inputs_report_none_but_transform_falls_back() {
        let b = FrameBodies::default();
        assert!(try_transform(FrameKind::Orbital, [1.0, 2.0, 3.0], &b).is_none());
        assert!(try_transform(FrameKind::SunEarthL1, [1.0, 2.0, 3.0], &b).is_none());
        // Infallible wrappers return the input unchanged (legacy HCI fallback).
        assert_eq!(
            transform(FrameKind::Orbital, [1.0, 2.0, 3.0], &b),
            [1.0, 2.0, 3.0]
        );
        assert_eq!(
            transform_inverse(FrameKind::SunEarthL4, [1.0, 2.0, 3.0], &b),
            [1.0, 2.0, 3.0]
        );
        assert!(try_transform(FrameKind::Hci, [f64::NAN, 0.0, 0.0], &b).is_none());
    }

    #[test]
    fn spin_model_from_config_degrees_matches_the_legacy_conversion() {
        // The legacy config.c / frame.c Earth model: pole RA/Dec = 0/90 deg,
        // reference angle 190.147 deg, 360.9856235 deg/day at J2000.
        let spin = SpinModel::from_config_degrees(0.0, 90.0, 190.147, 360.985623_5, 0.0);
        let ra = 0.0_f64;
        let dec = 90.0_f64 * PI / 180.0;
        let expected = SpinModel {
            pole: [dec.cos() * ra.cos(), dec.cos() * ra.sin(), dec.sin()],
            w0: 190.147_f64 * PI / 180.0,
            spin: 360.985_623_5_f64 * PI / 180.0 / 86_400.0,
            ref_epoch_s: 0.0,
        };
        assert_eq!(spin, expected);
    }

    #[test]
    fn frame_basis_matches_transform_and_is_orthonormal() {
        // HCI: zero origin, identity rows.
        let b = FrameBodies::default();
        let (origin, rows) = try_frame_basis(FrameKind::Hci, &b).unwrap();
        assert_eq!(origin, [0.0; 3]);
        assert!(rows.is_rotation(1e-15));

        // A populated body set that can build every frame kind.
        let mut b = sun_earth_bodies(SUN_EARTH_MU);
        b.center = State::new([7.0e6, 1.0e3, 2.0e3], [0.0, 7_500.0, 100.0]);
        b.parent = Some(State::at([0.0; 3]));
        b.orbit_mu = EARTH_MU;
        b.spin = Some(SpinModel {
            pole: [0.0, 0.0, 1.0],
            w0: 0.3,
            spin: 1.0e-3,
            ref_epoch_s: 0.0,
        });
        b.time_s = 60.0;
        let world = [1.0e7, -2.0e6, 3.0e5];
        for kind in FrameKind::ALL {
            let (origin, rows) = try_frame_basis(kind, &b).unwrap();
            assert!(
                rows.is_rotation(1e-12),
                "{kind:?} rows are not orthonormal: {:?}",
                rows.rows
            );
            let direct = V3::from_array(world) - V3::from_array(origin);
            let via_basis = rows.apply(direct).to_array();
            let via_transform = try_transform(kind, world, &b).unwrap();
            assert!(axis_close(via_transform, via_basis, 1e-9), "{kind:?}");
            // rows^T * frame + origin recovers the world point (the L-point
            // frames have ~1e11 m coordinates, so allow sub-millimetre error).
            let back = rows.apply_transpose(V3::from_array(via_basis)).to_array();
            assert!(
                axis_close(
                    [
                        back[0] + origin[0],
                        back[1] + origin[1],
                        back[2] + origin[2]
                    ],
                    world,
                    1e-3
                ),
                "{kind:?}"
            );
        }
    }
}
