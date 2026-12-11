//! Two-body orbital elements, the T/N/B burn-plot axes and Frenet helpers.
//!
//! All positions/velocities are relative to the two-body centre of mass
//! (`r` = position of the orbiting body relative to the centre, `v` = its
//! relative velocity) in HCI world coordinates.  `mu` is the two-body
//! gravitational parameter `G * (M_centre + m_body)` in m^3/s^2.
//!
//! The reference plane is the world (HCI) xy-plane with +z as the pole.  The
//! convention is the classic one:
//!
//! * `h = r x v`, `e_vec = (v x h)/mu - r_hat`, `n = z_hat x h`.
//! * Inclination is measured from +z, the node from +x, and all angles are in
//!   `[0, 2pi)` except the inclination (`[0, pi]`).
//! * Degenerate cases follow the legacy C `orbit_elements` (v1
//!   `src/core/orbit.c`), which is the golden oracle for this crate:
//!   - near-circular (`e < ORBIT_E_NEAR_ZERO`): the periapsis and the true
//!     anomaly are undefined; `argp`/`nu` are `NaN` and the argument of
//!     latitude (angle from the ascending node to the position) is returned in
//!     [`OrbitElements::argument_of_latitude`]; the elliptic/mean anomaly and
//!     the time-to-apsis values are `NaN` as well, but `period` is still
//!     valid.
//!   - equatorial (node length below 1e-12): the node is undefined and
//!     `raan = 0` (the +x axis takes the node's role for `argp`).
//!   - parabolic / hyperbolic (`e >= 1`): `a <= 0`, `period = 0`,
//!     `apocenter_radius = -1` and the elliptic/mean anomaly and
//!     time-to-apsis values are `NaN`.
//!
//! The burn-plot axes ([`tnb_basis`]) match the legacy Frenet trihedron of
//! v1 `src/core/physics.c::resolve_manoeuvre_*`: `T` is the prograde (unit
//! relative velocity) axis, `B = T x N` is the orbit normal and `N = B x T`
//! is the in-plane principal normal.  For a two-body orbit `N` points toward
//! the orbit's centre of curvature, i.e. `N = -r_hat` at an apsis (the `+r_hat`
//! direction is `-N`).  `(T, N, B)` is a right-handed orthonormal basis and a
//! Δv written `(dv_t, dv_n, dv_b)` in that basis resolves to the inertial
//! impulse `dv_t*T + dv_n*N + dv_b*B` via [`resolve_tnb`].

use core::f64::consts::{PI, TAU};

use crate::math::{M3, V3};

/// Eccentricity threshold below which an orbit is treated as circular
/// (identical to the legacy C `ORBIT_E_NEAR_ZERO`).
pub const ORBIT_E_NEAR_ZERO: f64 = 1e-4;

/// Below this length the node vector `z_hat x h` is treated as undefined.
const NODE_EPS: f64 = 1e-12;
/// Below this length a position/velocity vector is treated as degenerate.
const VEC_EPS: f64 = 1e-12;

/// Wrap an angle into `[0, 2pi)`.  `NaN` propagates.
pub fn wrap_two_pi(x: f64) -> f64 {
    x.rem_euclid(TAU)
}

/// Classical Keplerian elements and derived quantities of a two-body state.
///
/// See the [module docs](self) for the convention and the degenerate-case
/// handling.  All angles are radians; positions are metres; `a` and the
/// apsis radii are metres; `period`/`time_to_*` are seconds; `mu` is m^3/s^2;
/// `h` is m^2/s; `specific_energy` is J/kg.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct OrbitElements {
    /// The relative position this analysis was computed from (m).
    pub r: [f64; 3],
    /// The relative velocity this analysis was computed from (m/s).
    pub v: [f64; 3],
    /// Two-body gravitational parameter (m^3/s^2).
    pub mu: f64,
    /// Semi-major axis (m); negative for hyperbolae, `0` for a parabolic
    /// state whose specific energy is exactly zero.
    pub a: f64,
    /// Eccentricity (dimensionless).
    pub e: f64,
    /// Inclination against the world +z pole (rad, `[0, pi]`).
    pub inc: f64,
    /// Longitude of the ascending node (rad, `[0, 2pi)`; `0` when equatorial).
    pub raan: f64,
    /// Argument of periapsis (rad, `[0, 2pi)`; `NaN` when circular).
    pub argp: f64,
    /// True anomaly (rad, `[0, 2pi)`; `NaN` when circular).
    pub nu: f64,
    /// Argument of latitude, i.e. the angle from the node to the position
    /// (rad, `[0, 2pi)`; only meaningful/`Some`-like when circular, `NaN`
    /// otherwise).
    pub argument_of_latitude: f64,
    /// Eccentric anomaly (rad, `NaN` for circular/open orbits).
    pub eccentric_anomaly: f64,
    /// Mean anomaly (rad, `NaN` for circular/open orbits).
    pub mean_anomaly: f64,
    /// Sidereal period (s); `0` for open orbits.
    pub period: f64,
    /// Apoapsis radius (m); `-1` for parabolic/hyperbolic states, which never
    /// return to an apoapsis.
    pub apocenter_radius: f64,
    /// Periapsis radius (m); always defined (contract for every conic).
    pub pericenter_radius: f64,
    /// Specific orbital energy (J/kg), `v^2/2 - mu/r`.
    pub specific_energy: f64,
    /// Specific angular momentum vector `r x v` (m^2/s).
    pub angular_momentum: [f64; 3],
    /// Magnitude of [`OrbitElements::angular_momentum`] (m^2/s).
    pub h: f64,
    /// Speed (m/s).
    pub v_mag: f64,
    /// Radial velocity component (m/s; positive outward).
    pub v_r: f64,
    /// Tangential (in-plane, perpendicular to `r`) speed (m/s).
    pub v_t: f64,
    /// Flight-path angle above the local horizon (rad, `atan2(v_r, v_t)`).
    pub flight_path_angle: f64,
    /// Time to the next periapsis passage (s; `NaN` for open orbits).
    pub time_to_pericenter: f64,
    /// Time to the next apoapsis passage (s; `NaN` for open orbits).
    pub time_to_apocenter: f64,
}

impl OrbitElements {
    /// True for a closed (elliptic or circular) orbit.
    pub fn is_bound(&self) -> bool {
        self.e < 1.0
    }
}

/// Compute the classical elements of the two-body state `(r, v)` around `mu`.
///
/// Returns `None` for a degenerate state or parameter set, matching the legacy
/// `orbit_elements` guard: `mu <= 0`, `|r| < 1e-12` or `|v| < 1e-12`, or a
/// non-finite input.
pub fn elements(r: [f64; 3], v: [f64; 3], mu: f64) -> Option<OrbitElements> {
    let rv = V3::from_array(r);
    let vv = V3::from_array(v);
    if !rv.is_finite() || !vv.is_finite() || !mu.is_finite() || mu <= 0.0 {
        return None;
    }
    let rm = rv.norm();
    let vm = vv.norm();
    if rm < VEC_EPS || vm < VEC_EPS {
        return None;
    }

    // Specific angular momentum, energy and the speed decomposition.
    let h_vec = rv.cross(vv);
    let h = h_vec.norm();
    let energy = 0.5 * vm * vm - mu / rm;
    let v_r = rv.dot(vv) / rm;
    let v_t = (vm * vm - v_r * v_r).max(0.0).sqrt();
    let flight_path_angle = v_r.atan2(v_t);

    // Eccentricity vector e = (v x h)/mu - r_hat.  Its magnitude comes from the
    // energy/angular-momentum identity (numerically cleaner near circle); the
    // vector itself drives the angle extraction.
    let e_vec = vv.cross(h_vec) * (1.0 / mu) - rv * (1.0 / rm);
    let e2 = 1.0 + 2.0 * energy * h * h / (mu * mu);
    let e = e2.max(0.0).sqrt();

    // Semi-major axis from vis-viva (negative for hyperbolae).
    let a = if energy.abs() > 1e-300 {
        -mu / (2.0 * energy)
    } else {
        0.0
    };

    // Inclination against the +z pole.
    let inc = (h_vec.z / h).clamp(-1.0, 1.0).acos();

    // Node vector n = z_hat x h = (-h.y, h.x, 0).
    let n_vec = V3::new(-h_vec.y, h_vec.x, 0.0);
    let nm = n_vec.norm();
    let raan = if nm > NODE_EPS {
        wrap_two_pi(n_vec.y.atan2(n_vec.x))
    } else {
        0.0
    };

    // Periapsis / apoapsis radii: r_p = h^2/(mu(1+e)) holds for every conic;
    // r_a exists only for closed orbits.
    let pericenter_radius = h * h / (mu * (1.0 + e));
    let apocenter_radius = if e < 1.0 {
        h * h / (mu * (1.0 - e))
    } else {
        -1.0
    };

    let (argp, argument_of_latitude, nu) = if e < ORBIT_E_NEAR_ZERO {
        // Circular: the argument of latitude replaces argp + nu.
        let u = if nm > NODE_EPS {
            wrap_two_pi((rv.z / rm).atan2(n_vec.dot(rv) / (nm * rm)))
        } else {
            // Equatorial: take the +x axis as the node direction.
            wrap_two_pi(rv.y.atan2(rv.x))
        };
        (f64::NAN, u, f64::NAN)
    } else {
        // Argument of periapsis: angle from the node vector to e_vec.  The sine
        // uses the general formula sin(w) = (h x n).e / (|h||n||e|), valid at
        // every inclination (e_z/(|e| sin i) divides by zero at the equator).
        let ev = e_vec.norm();
        let (cos_w, sin_w) = if nm > NODE_EPS {
            (
                n_vec.dot(e_vec) / (nm * ev),
                h_vec.cross(n_vec).dot(e_vec) / (h * nm * ev),
            )
        } else {
            (e_vec.x / ev, e_vec.y / ev)
        };
        let argp = wrap_two_pi(sin_w.atan2(cos_w));
        // True anomaly: angle from e_vec to r; sin(nu) = v_r*h/(mu*e).
        let cos_nu = e_vec.dot(rv) / (ev * rm);
        let sin_nu = v_r * h / (mu * e);
        (argp, f64::NAN, wrap_two_pi(sin_nu.atan2(cos_nu)))
    };

    let (eccentric_anomaly, mean_anomaly, period, time_to_pericenter, time_to_apocenter) =
        if e < 1.0 {
            // Bound orbit: period is well defined even for a circular orbit,
            // but the anomalies and apsis times are only defined when a true
            // anomaly exists (matching the legacy C code, which propagates the
            // NaN through the anomaly formulas).
            let mean_motion = (mu / (a * a * a)).sqrt();
            let period = TAU / mean_motion;
            if argp.is_nan() {
                (f64::NAN, f64::NAN, period, f64::NAN, f64::NAN)
            } else {
                let ecc = ((1.0 - e * e).sqrt() * nu.sin()).atan2(e + nu.cos());
                let mean = ecc - e * ecc.sin();
                let mean_norm = wrap_two_pi(mean);
                // Time until the next apsis passage; 0 when already there.
                let t_pe = if mean_norm < 1e-6 {
                    0.0
                } else {
                    (TAU - mean_norm) / mean_motion
                };
                let t_ap = if (mean_norm - PI).abs() < 1e-6 {
                    0.0
                } else {
                    wrap_two_pi(PI - mean_norm) / mean_motion
                };
                (ecc, mean, period, t_pe, t_ap)
            }
        } else {
            (f64::NAN, f64::NAN, 0.0, f64::NAN, f64::NAN)
        };

    Some(OrbitElements {
        r,
        v,
        mu,
        a,
        e,
        inc,
        raan,
        argp,
        nu,
        argument_of_latitude,
        eccentric_anomaly,
        mean_anomaly,
        period,
        apocenter_radius,
        pericenter_radius,
        specific_energy: energy,
        angular_momentum: h_vec.to_array(),
        h,
        v_mag: vm,
        v_r,
        v_t,
        flight_path_angle,
        time_to_pericenter,
        time_to_apocenter,
    })
}

/// Inverse of [`elements`] for closed orbits: the two-body state of an orbit
/// with the given classical elements (all angles in radians, `a` in metres).
///
/// Returns `None` for degenerate input (non-finite values, `mu <= 0`,
/// `a <= 0`, `e < 0`, `e >= 1`, or a state inside a parabola's forbidden
/// cone), and also when the produced state does not reproduce `e` to 1e-6
/// (the legacy C sanity check, which catches nonsensical element sets).
pub fn orbit_state_from_elements(
    mu: f64,
    a: f64,
    e: f64,
    inc: f64,
    raan: f64,
    argp: f64,
    nu: f64,
) -> Option<([f64; 3], [f64; 3])> {
    if !(mu.is_finite()
        && inc.is_finite()
        && raan.is_finite()
        && argp.is_finite()
        && nu.is_finite())
        || mu <= 0.0
        || !(a.is_finite() && a > 0.0)
        || !(e.is_finite() && (0.0..1.0).contains(&e))
    {
        return None;
    }
    let p = a * (1.0 - e * e);
    if p <= 0.0 {
        return None;
    }
    let (cos_nu, sin_nu) = (nu.cos(), nu.sin());
    let denom = 1.0 + e * cos_nu;
    if denom <= 0.0 {
        return None; // inside the hyperbola's forbidden cone
    }
    let rmag = p / denom;
    // Perifocal state: x = periapsis, y = 90 deg ahead in the orbit plane.
    let x_pf = rmag * cos_nu;
    let y_pf = rmag * sin_nu;
    let vf = (mu / p).sqrt();
    let vx_pf = -vf * sin_nu;
    let vy_pf = vf * (e + cos_nu);

    // Columns of R = Rz(raan) * Rx(inc) * Rz(argp).
    let (co, so) = (raan.cos(), raan.sin());
    let (ci, si) = (inc.cos(), inc.sin());
    let (cw, sw) = (argp.cos(), argp.sin());
    let e1 = V3::new(co * cw - so * sw * ci, so * cw + co * sw * ci, sw * si);
    let e2 = V3::new(-co * sw - so * cw * ci, -so * sw + co * cw * ci, cw * si);
    let rr = e1 * x_pf + e2 * y_pf;
    let vv = e1 * vx_pf + e2 * vy_pf;

    // Sanity: the produced state must reproduce the input eccentricity.
    match elements(rr.to_array(), vv.to_array(), mu) {
        Some(back) if (back.e - e).abs() <= 1e-6 => Some((rr.to_array(), vv.to_array())),
        _ => None,
    }
}

/// Right-handed orbital basis `(x, y, z)` of the relative state `(r, v)`.
///
/// This is the port of the legacy C `frame.c::orbital_basis`, which builds the
/// xCO (orbit) reference frame of the renderer:
///
/// * `z` is the orbit normal `normalize(r x v)` (fallback `+z` when the orbit
///   plane is undefined);
/// * `x` is the periapsis direction `normalize((v x h)/mu - r_hat)`, falling
///   back to the velocity direction for a circular orbit and to `r_hat` when
///   the velocity is degenerate (`mu <= 0` degenerates to `-r_hat`, exactly as
///   in the legacy code);
/// * `y = z x x`.
///
/// The returned matrix's rows are the three axes; use [`M3::apply`] to express
/// an inertial vector in this frame and [`M3::apply_transpose`] to go back.
pub fn orbital_basis(r: [f64; 3], v: [f64; 3], mu: f64) -> M3 {
    let rv = V3::from_array(r);
    let vv = V3::from_array(v);
    let h = rv.cross(vv);
    let z = h.unit(1e-9).unwrap_or(V3::Z);
    let rhat = rv.unit(1e-9).unwrap_or(V3::X);

    let e_vec = if mu > 0.0 {
        vv.cross(h) * (1.0 / mu) - rhat
    } else {
        -rhat
    };
    let x = if e_vec.norm() > 1e-9 {
        e_vec.unit_or(V3::X)
    } else if vv.norm() > 1e-9 {
        vv.unit_or(V3::X)
    } else {
        rhat
    };
    let y = z.cross(x);
    M3::from_row_vectors(x, y, z)
}

/// The burn-plot T/N/B axes of the relative state `(r, v)` (see the
/// [module docs](self) for the exact convention).
///
/// `T = normalize(v)` is prograde, `B = normalize(r x v)` is the orbit normal
/// and `N = B x T` is the in-plane principal normal (`N` points toward the
/// orbit centre; `+r_hat = -N`).  The basis is right-handed: `T x N = B`.
///
/// A degenerate input never panics: with `v = 0` the tangent falls back to
/// `+x`; with an undefined orbit plane (radial trajectory) the normal falls
/// back to an arbitrary axis perpendicular to `T`.
pub fn tnb_basis(r: [f64; 3], v: [f64; 3]) -> ([f64; 3], [f64; 3], [f64; 3]) {
    let rv = V3::from_array(r);
    let vv = V3::from_array(v);
    let t = vv.unit(VEC_EPS).unwrap_or(V3::X);
    let b = rv
        .cross(vv)
        .unit(VEC_EPS)
        .unwrap_or_else(|| arbitrary_perpendicular(t));
    let n = b.cross(t);
    (t.to_array(), n.to_array(), b.to_array())
}

/// Resolve a Δv given as `(dv_t, dv_n, dv_b)` components on a T/N/B axis triple
/// into the inertial (HCI) impulse `dv_t*T + dv_n*N + dv_b*B`.
///
/// This is the inverse of the component extraction and reproduces the legacy
/// burn-plot resolution (`physics.c::resolve_manoeuvre_*`).
pub fn resolve_tnb(dv_tnb: [f64; 3], axes: ([f64; 3], [f64; 3], [f64; 3])) -> [f64; 3] {
    let (t, n, b) = axes;
    let dv = V3::from_array(t) * dv_tnb[0]
        + V3::from_array(n) * dv_tnb[1]
        + V3::from_array(b) * dv_tnb[2];
    dv.to_array()
}

/// Frenet trihedron of a trajectory at `(r, v, a)`.
///
/// Port of the legacy C `orbit.c::frenet_basis`, used by v1 for the live and
/// predicted burn-plot axes: `T = normalize(v)`, `N` = the acceleration
/// component perpendicular to `T`, `B = T x N`.  For a Keplerian orbit the
/// acceleration is radial, so `N = -r_hat` and this equals [`tnb_basis`].
///
/// Returns three zero vectors for a degenerate velocity (legacy behaviour).
pub fn frenet_basis(r: [f64; 3], v: [f64; 3], a: [f64; 3]) -> ([f64; 3], [f64; 3], [f64; 3]) {
    let rv = V3::from_array(r);
    let vv = V3::from_array(v);
    let av = V3::from_array(a);
    let zero = [0.0, 0.0, 0.0];
    let v_len = vv.norm();
    if v_len < VEC_EPS {
        return (zero, zero, zero);
    }
    let t = vv * (1.0 / v_len);
    let mut n = av - t * av.dot(t);
    let n_len = n.norm();
    if n_len < VEC_EPS {
        // No normal acceleration (straight line): fall back to the orbit
        // normal, then to an arbitrary perpendicular.
        let h = rv.cross(vv);
        if h.norm() > VEC_EPS {
            n = h.cross(t);
        } else {
            n = t.cross(least_aligned_axis(t));
        }
        n = n.unit_or(V3::Z);
    } else {
        n = n * (1.0 / n_len);
    }
    (t.to_array(), n.to_array(), t.cross(n).to_array())
}

/// Time until the orbit of `el` passes the true anomaly `nu_target` (rad, in
/// `[0, 2pi)`) again, in seconds.
///
/// For a near-circular orbit, where the periapsis is undefined, `nu_target` is
/// interpreted as an argument of latitude.  Returns `None` for an open orbit
/// (no return is possible).
pub fn time_to_anomaly(el: &OrbitElements, nu_target: f64) -> Option<f64> {
    if !el.is_bound() || !el.period.is_finite() || el.period <= 0.0 {
        return None;
    }
    let mean_motion = TAU / el.period;
    if el.e < ORBIT_E_NEAR_ZERO {
        return Some(wrap_two_pi(nu_target - el.argument_of_latitude) / mean_motion);
    }
    let ecc = 2.0
        * ((1.0 - el.e).sqrt() * (nu_target / 2.0).sin())
            .atan2((1.0 + el.e).sqrt() * (nu_target / 2.0).cos());
    let mean = ecc - el.e * ecc.sin();
    Some(wrap_two_pi(mean - el.mean_anomaly) / mean_motion)
}

/// A unit vector perpendicular to `t`.
fn arbitrary_perpendicular(t: V3) -> V3 {
    t.cross(least_aligned_axis(t)).unit_or(V3::Z)
}

/// The coordinate axis least aligned with `t` (guaranteeing a usable cross
/// product for a unit vector `t`).
fn least_aligned_axis(t: V3) -> V3 {
    let (ax, ay, az) = (t.x.abs(), t.y.abs(), t.z.abs());
    if ax <= ay && ax <= az {
        V3::X
    } else if ay <= az {
        V3::Y
    } else {
        V3::Z
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use crate::math::V3;

    const MU_EARTH: f64 = 3.986_004_354_360_96e14;

    fn circular_state(radius: f64, mu: f64) -> ([f64; 3], [f64; 3]) {
        let speed = (mu / radius).sqrt();
        ([radius, 0.0, 0.0], [0.0, speed, 0.0])
    }

    fn close(a: f64, b: f64, tol: f64) -> bool {
        (a - b).abs() <= tol
    }

    fn axis_close(a: [f64; 3], b: [f64; 3], tol: f64) -> bool {
        V3::from_array(a).distance(V3::from_array(b)) <= tol
    }

    #[test]
    fn circular_equatorial_elements() {
        let (r, v) = circular_state(7.0e6, MU_EARTH);
        let el = elements(r, v, MU_EARTH).expect("valid state");
        assert!(close(el.e, 0.0, 1e-12), "e = {}", el.e);
        assert!(close(el.a, 7.0e6, 1e-3), "a = {}", el.a);
        assert!(close(el.inc, 0.0, 1e-15));
        assert_eq!(el.raan, 0.0);
        assert!(el.argp.is_nan());
        assert!(el.nu.is_nan());
        assert!(close(el.argument_of_latitude, 0.0, 1e-15));
        assert!(close(el.pericenter_radius, 7.0e6, 1e-3));
        assert!(close(el.apocenter_radius, 7.0e6, 1e-3));
        let expected_period = TAU * (7.0e6_f64.powi(3) / MU_EARTH).sqrt();
        assert!(close(el.period, expected_period, 1e-6));
        assert!(close(el.specific_energy, -MU_EARTH / (2.0 * 7.0e6), 1e-12));
        assert!(el.eccentric_anomaly.is_nan());
        assert!(el.mean_anomaly.is_nan());
        assert!(el.time_to_pericenter.is_nan());
        assert!(el.time_to_apocenter.is_nan());
        assert!(el.is_bound());
    }

    #[test]
    fn inclined_eccentric_roundtrip() {
        let (a, e) = (1.2e7, 0.35);
        let (inc, raan, argp, nu) = (
            28.0_f64.to_radians(),
            45.0_f64.to_radians(),
            60.0_f64.to_radians(),
            0.0,
        );
        let (r, v) =
            orbit_state_from_elements(MU_EARTH, a, e, inc, raan, argp, nu).expect("valid elements");
        let el = elements(r, v, MU_EARTH).expect("valid state");
        assert!(close(el.a, a, 1e-6), "a {} vs {}", el.a, a);
        assert!(close(el.e, e, 1e-9), "e {} vs {}", el.e, e);
        assert!(close(el.inc, inc, 1e-12));
        assert!(close(el.raan, raan, 1e-12));
        assert!(close(el.argp, argp, 1e-12));
        assert!(close(el.nu, nu, 1e-12));
        assert!(close(el.apocenter_radius, a * (1.0 + e), 1e-3));
        assert!(close(el.pericenter_radius, a * (1.0 - e), 1e-3));
        assert!(close(el.time_to_pericenter, 0.0, 1e-6));
        assert!(close(el.time_to_apocenter, el.period / 2.0, 1e-3));
        // The state round-trips through the elements again.
        let (r2, v2) =
            orbit_state_from_elements(MU_EARTH, el.a, el.e, el.inc, el.raan, el.argp, el.nu)
                .expect("roundtrip elements");
        assert!(axis_close(r2, r, 1e-3));
        assert!(axis_close(v2, v, 1e-6));
    }

    #[test]
    fn hyperbolic_and_parabolic_degeneracies() {
        let radius = 7.0e6;
        let v_escape = (2.0 * MU_EARTH / radius).sqrt();
        // Hyperbolic: 12 km/s is above escape speed.
        let el = elements([radius, 0.0, 0.0], [0.0, 12_000.0, 0.0], MU_EARTH).unwrap();
        assert!(el.e > 1.0);
        assert!(el.a < 0.0);
        assert_eq!(el.period, 0.0);
        assert_eq!(el.apocenter_radius, -1.0);
        assert!(el.time_to_pericenter.is_nan());
        assert!(el.time_to_apocenter.is_nan());
        assert!(el.specific_energy > 0.0);
        assert!(!el.is_bound());
        // Parabolic: exactly escape speed -> energy ~ 0, e ~ 1.
        let el = elements([radius, 0.0, 0.0], [0.0, v_escape, 0.0], MU_EARTH).unwrap();
        assert!(close(el.e, 1.0, 1e-6), "e = {}", el.e);
        assert!(el.specific_energy.abs() < 1e-9);
        assert_eq!(el.period, 0.0);
        assert_eq!(el.apocenter_radius, -1.0);
    }

    #[test]
    fn degenerate_inputs_are_none() {
        assert!(elements([0.0, 0.0, 0.0], [1.0, 0.0, 0.0], MU_EARTH).is_none());
        assert!(elements([1.0e6, 0.0, 0.0], [0.0, 0.0, 0.0], MU_EARTH).is_none());
        assert!(elements([1.0e6, 0.0, 0.0], [0.0, 1.0, 0.0], 0.0).is_none());
        assert!(elements([1.0e6, 0.0, 0.0], [0.0, 1.0, 0.0], -1.0).is_none());
        assert!(elements([f64::NAN, 0.0, 0.0], [0.0, 1.0, 0.0], MU_EARTH).is_none());
        assert!(orbit_state_from_elements(MU_EARTH, 0.0, 0.0, 0.0, 0.0, 0.0, 0.0).is_none());
        assert!(orbit_state_from_elements(MU_EARTH, 1.0e7, 1.0, 0.0, 0.0, 0.0, 0.0).is_none());
        assert!(orbit_state_from_elements(0.0, 1.0e7, 0.0, 0.0, 0.0, 0.0, 0.0).is_none());
    }

    #[test]
    fn tnb_axes_are_right_handed_and_match_the_legacy_convention() {
        let (r, v) = circular_state(7.0e6, MU_EARTH);
        let (t, n, b) = tnb_basis(r, v);
        assert!(axis_close(t, [0.0, 1.0, 0.0], 1e-15));
        assert!(axis_close(b, [0.0, 0.0, 1.0], 1e-15));
        // N points toward the central body (the legacy Frenet principal
        // normal), i.e. -r_hat for this counter-clockwise circular orbit.
        assert!(axis_close(n, [-1.0, 0.0, 0.0], 1e-15));
        // Right-handed: T x N = B, B x T = N.
        let t3 = V3::from_array(t);
        let n3 = V3::from_array(n);
        let b3 = V3::from_array(b);
        assert!(axis_close(t3.cross(n3).to_array(), b, 1e-15));
        assert!(axis_close(b3.cross(t3).to_array(), n, 1e-15));
        // The +r_hat radial direction is -N.
        assert!(axis_close((-n3).to_array(), [1.0, 0.0, 0.0], 1e-15));
    }

    #[test]
    fn tnb_degenerate_inputs_do_not_panic() {
        let (t, n, b) = tnb_basis([1.0, 2.0, 3.0], [0.0, 0.0, 0.0]);
        let t = V3::from_array(t);
        let n = V3::from_array(n);
        let b = V3::from_array(b);
        assert!(close(t.norm(), 1.0, 1e-15));
        assert!(close(n.norm(), 1.0, 1e-15));
        assert!(close(b.norm(), 1.0, 1e-15));
        assert!(t.cross(n).distance(b) < 1e-15);
        // Radial trajectory: the tangent is +x and the normal is still a
        // valid perpendicular.
        let (t, n, b) = tnb_basis([1.0, 0.0, 0.0], [5.0, 0.0, 0.0]);
        let t = V3::from_array(t);
        let n = V3::from_array(n);
        let b = V3::from_array(b);
        assert!(t.cross(n).distance(b) < 1e-15);
        assert!(close(t.dot(n), 0.0, 1e-15));
    }

    #[test]
    fn frenet_equals_tnb_for_a_keplerian_orbit() {
        let (r, v) = circular_state(7.0e6, MU_EARTH);
        let rv = V3::from_array(r);
        let accel = rv * (-MU_EARTH / rv.norm().powi(3));
        let frenet = frenet_basis(r, v, accel.to_array());
        let tnb = tnb_basis(r, v);
        assert!(axis_close(frenet.0, tnb.0, 1e-9));
        assert!(axis_close(frenet.1, tnb.1, 1e-9));
        assert!(axis_close(frenet.2, tnb.2, 1e-9));
        // Degenerate velocity -> zero axes (legacy behaviour).
        let zero = frenet_basis(r, [0.0; 3], [0.0; 3]);
        assert_eq!(zero.0, [0.0; 3]);
    }

    #[test]
    fn time_to_anomaly_on_a_circular_orbit() {
        let (r, v) = circular_state(7.0e6, MU_EARTH);
        let el = elements(r, v, MU_EARTH).unwrap();
        // Starting at argument of latitude 0, half an orbit is pi radians.
        let t = time_to_anomaly(&el, PI).expect("bound orbit");
        assert!(close(t, el.period / 2.0, 1e-6));
        // Zero advance at the current anomaly.
        assert!(close(time_to_anomaly(&el, 0.0).unwrap(), 0.0, 1e-9));
        // Open orbits have no return time.
        let h = elements([7.0e6, 0.0, 0.0], [0.0, 12_000.0, 0.0], MU_EARTH).unwrap();
        assert!(time_to_anomaly(&h, 0.0).is_none());
    }

    #[test]
    fn orbital_basis_flattens_the_orbit() {
        // Circular: x = along-track (velocity), z = orbit normal.
        let (r, v) = circular_state(7.0e6, MU_EARTH);
        let m = orbital_basis(r, v, MU_EARTH);
        assert!(m.is_rotation(1e-12));
        assert!(axis_close(m.row(0).to_array(), [0.0, 1.0, 0.0], 1e-12));
        assert!(axis_close(m.row(2).to_array(), [0.0, 0.0, 1.0], 1e-12));
        // Eccentric: x = periapsis direction; the periapsis point maps to
        // (r_p, 0, 0) in the orbital frame and the apoapsis point to
        // (-r_a, 0, 0).
        let (a, e) = (1.2e7, 0.35);
        let (inc, raan, argp) = (
            28.0_f64.to_radians(),
            45.0_f64.to_radians(),
            60.0_f64.to_radians(),
        );
        let (r, v) = orbit_state_from_elements(MU_EARTH, a, e, inc, raan, argp, 0.0).unwrap();
        let el = elements(r, v, MU_EARTH).unwrap();
        let m = orbital_basis(r, v, MU_EARTH);
        assert!(m.is_rotation(1e-12));
        // The periapsis radius along +x of the orbital frame.
        let (r_pe, v_pe) = orbit_state_from_elements(MU_EARTH, a, e, inc, raan, argp, 0.0).unwrap();
        let pe_local = m.apply(V3::from_array(r_pe));
        assert!(close(pe_local.x, el.pericenter_radius, 1e-3));
        assert!(close(pe_local.y, 0.0, 1e-3));
        assert!(close(pe_local.z, 0.0, 1e-3));
        let _ = v_pe;
        // The apoapsis is on the -x side of the same frame.
        let (r_ap, _) = orbit_state_from_elements(MU_EARTH, a, e, inc, raan, argp, PI).unwrap();
        let ap_local = m.apply(V3::from_array(r_ap));
        assert!(close(ap_local.x, -el.apocenter_radius, 1e-3));
    }

    #[test]
    fn circular_equatorial_uses_the_x_axis_as_node() {
        // Retrograde equatorial circular orbit: the node is undefined, so the
        // argument of latitude is atan2(y, x) of the position.
        let radius = 7.0e6;
        let speed = (MU_EARTH / radius).sqrt();
        let el = elements([0.0, radius, 0.0], [-speed, 0.0, 0.0], MU_EARTH).unwrap();
        assert!(el.argp.is_nan());
        assert!(close(el.argument_of_latitude, PI / 2.0, 1e-15));
        assert!(close(el.inc, 0.0, 1e-15));
    }
}
