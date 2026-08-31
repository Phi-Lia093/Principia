#ifndef ORBIT_H
#define ORBIT_H

#include <stdbool.h>

#include "vec3.h"

/* Classical Keplerian orbital elements + derived quantities from a relative
 * state (position/velocity) and the two-body gravitational parameter
 * mu = G*(M_center + m_body).
 *
 * The reference plane is the world (HCI) xy-plane with the +z pole.  Element
 * extraction uses the standard recipe:
 *   h = r x v,   e_vec = (v x h)/mu - r_hat,   n = z_hat x h.
 * Degenerate cases follow the usual conventions:
 *   - near-circular (e < ORBIT_E_NEAR_ZERO): argument of periapsis and true
 *     anomaly are undefined; the argument of latitude (angle from the
 *     ascending node to the position) is returned in `u` instead, and
 *     argp/nu are NaN.
 *   - equatorial (|n| ~ 0): the ascending node is undefined; raan = 0.
 *   - hyperbolic / parabolic (e >= 1): a <= 0, and there is no apoapsis,
 *     period or elliptic anomaly (r_a = -1, period = 0, E/M/t_pe/t_ap = NaN).
 *
 * All angles are radians: inclination in [0, pi], the rest in [0, 2pi). */
#define ORBIT_E_NEAR_ZERO 1e-4

typedef struct {
    bool valid;              /* false when r or v is degenerate */
    vec3 r, v;               /* the relative state that was analysed */
    double mu;               /* G*(M_center + m_body), m^3/s^2 */

    double a;                /* semi-major axis, m (<= 0 when e >= 1) */
    double e;                /* eccentricity */
    double inc;              /* inclination, rad */
    double raan;             /* longitude of the ascending node, rad */
    double argp;             /* argument of periapsis, rad (NaN when e ~ 0) */
    double u;                /* argument of latitude, rad (only when e ~ 0) */
    double nu;               /* true anomaly, rad (NaN when e ~ 0) */
    double E_anom, M_anom;   /* eccentric / mean anomaly, rad (bound only) */
    double r_p, r_a;         /* periapsis / apoapsis radius, m (r_a < 0 if e>=1) */
    double period;           /* sidereal period, s (0 if e >= 1) */
    double h;                /* specific angular momentum, m^2/s */
    double energy;           /* specific orbital energy, J/kg */
    double v_mag, v_r, v_t;  /* speed and its radial / tangential parts, m/s */
    double gamma;            /* flight-path angle, rad */
    double t_pe, t_ap;       /* time to the next periapsis / apoapsis, s (bound) */
} OrbitElements;

void orbit_elements(vec3 r, vec3 v, double mu, OrbitElements *out);

/* Inverse of orbit_elements: compute the relative state (r, v) of a bound
 * orbit around a central body from its six classical elements (m, radians;
 * a in metres).  The reference plane is the world (HCI) xy-plane with the
 * +z pole, exactly matching orbit_elements' extraction.  Returns false (and
 * leaves r/v untouched) for degenerate input: mu <= 0, a <= 0 or e >= 1. */
bool orbit_state_from_elements(double mu, double a, double e, double inc,
                               double raan, double argp, double nu,
                               vec3 *r, vec3 *v);

/* Time to the next passage of the given true anomaly `nu_target` (rad) along
 * the orbit described by `el`, s.  For a (near-)circular orbit, where the
 * argument of periapsis is undefined, `nu_target` is interpreted as an
 * argument of latitude (angle from the ascending node).  Returns NaN for
 * open orbits (e >= 1), which never return to a given anomaly.  Use
 * wrap2pi(-argp) / wrap2pi(pi - argp) for the ascending / descending node. */
double orbit_time_to_anomaly(const OrbitElements *el, double nu_target);

/* Right-handed Frenet trihedron of an orbit at (r, v, a): out[0] = prograde
 * (unit relative velocity), out[1] = unit relative acceleration perpendicular
 * to T towards the centre of curvature, out[2] = T x N (orbit normal).  This
 * mirrors the Frenet<Frame> Δv axes of the KSP Principia adapter and is the
 * reference frame for the burn-plot T/N/B components and manual-burn
 * directions.  Degenerate cases fall back to the angular-momentum normal,
 * then to an arbitrary perpendicular, then to zero. */
void frenet_basis(vec3 r, vec3 v, vec3 a, vec3 out[3]);

#endif /* ORBIT_H */
