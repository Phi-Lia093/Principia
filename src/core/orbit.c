#include "orbit.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#define TWO_PI 6.28318530717958647692

static double norm2(vec3 a) { return a.x * a.x + a.y * a.y + a.z * a.z; }

/* Wrap an angle into [0, 2pi). */
static double wrap2pi(double x) { return fmod(fmod(x, TWO_PI) + TWO_PI, TWO_PI); }

void orbit_elements(vec3 r, vec3 v, double mu, OrbitElements *out) {
    memset(out, 0, sizeof(*out));
    const double rm = sqrt(norm2(r));
    const double vm = sqrt(norm2(v));
    if (rm < 1e-12 || vm < 1e-12 || mu <= 0.0) return;   /* out->valid = false */

    out->valid = true;
    out->r = r;
    out->v = v;
    out->mu = mu;

    /* Specific angular momentum and energy. */
    const vec3 h = v3_cross(r, v);
    const double hm = sqrt(norm2(h));
    const double energy = 0.5 * vm * vm - mu / rm;
    const double v_r = v3_dot(r, v) / rm;                 /* radial speed */
    const double v_t = sqrt(fmax(0.0, vm * vm - v_r * v_r));

    out->h = hm;
    out->energy = energy;
    out->v_mag = vm;
    out->v_r = v_r;
    out->v_t = v_t;
    out->gamma = atan2(v_r, v_t);

    /* Eccentricity vector e = (v x h)/mu - r_hat; the magnitude is taken from
     * the energy / angular-momentum identity e^2 = 1 + 2*energy*h^2/mu^2,
     * which is numerically cleaner than the vector norm for near-circular
     * orbits.  The vector itself drives the angle extraction. */
    const vec3 vxh = v3_cross(v, h);
    const vec3 e_vec = v3_sub(v3_scale(vxh, 1.0 / mu), v3_scale(r, 1.0 / rm));
    const double e2 = 1.0 + 2.0 * energy * hm * hm / (mu * mu);
    const double e = sqrt(fmax(0.0, e2));
    out->e = e;

    /* Semi-major axis from the vis-viva energy (negative for hyperbolae). */
    out->a = (fabs(energy) > 1e-300) ? -mu / (2.0 * energy) : 0.0;

    /* Inclination against the +z pole. */
    out->inc = acos(fmax(-1.0, fmin(1.0, h.z / hm)));

    /* Node vector n = z_hat x h and its magnitude. */
    const vec3 n = v3(-h.y, h.x, 0.0);
    const double nm = sqrt(norm2(n));
    out->raan = (nm > 1e-12) ? wrap2pi(atan2(n.y, n.x)) : 0.0;

    /* Periapsis / apoapsis radii.  r_p = h^2/(mu(1+e)) holds for every conic;
     * r_a only exists for closed orbits. */
    out->r_p = hm * hm / (mu * (1.0 + e));
    if (e < 1.0)
        out->r_a = hm * hm / (mu * (1.0 - e));
    else
        out->r_a = -1.0;

    if (e < ORBIT_E_NEAR_ZERO) {
        /* Circular: the argument of latitude (angle from the node to the
         * position) replaces argp + nu, which are undefined. */
        if (nm > 1e-12)
            out->u = wrap2pi(atan2(r.z / rm, v3_dot(n, r) / (nm * rm)));
        else
            out->u = wrap2pi(atan2(r.y, r.x));   /* equatorial: x-axis node */
        out->argp = NAN;
        out->nu = NAN;
    } else {
        /* Argument of periapsis: angle from the node vector to e_vec.  The
         * sine uses the fully general formula sin(w) = (h x n).e / (|h||n||e|),
         * which is valid for every inclination (the commonly quoted
         * e_z/(|e| sin i) divides by zero at the equator). */
        const double ev = sqrt(norm2(e_vec));
        double cosw, sinw;
        if (nm > 1e-12) {
            cosw = v3_dot(n, e_vec) / (nm * ev);
            const vec3 hxn = v3_cross(h, n);
            sinw = v3_dot(hxn, e_vec) / (hm * nm * ev);
        } else {   /* equatorial: take the x-axis as the node direction */
            cosw = e_vec.x / ev;
            sinw = e_vec.y / ev;
        }
        out->argp = wrap2pi(atan2(sinw, cosw));

        /* True anomaly: angle from e_vec to r.  sin nu = v_r*h/(mu*e). */
        const double cosv = v3_dot(e_vec, r) / (ev * rm);
        const double sinv = v_r * hm / (mu * e);
        out->nu = wrap2pi(atan2(sinv, cosv));
    }

    if (e < 1.0) {
        /* Bound orbit: elliptic + mean anomaly, period, times to the apsides. */
        const double mean_motion = sqrt(mu / (out->a * out->a * out->a));
        const double E = atan2(sqrt(1.0 - e * e) * sin(out->nu),
                               e + cos(out->nu));
        const double M = E - e * sin(E);
        out->E_anom = E;
        out->M_anom = M;
        out->period = TWO_PI / mean_motion;
        const double M_norm = wrap2pi(M);
        /* Time until the next apsis passage; 0 when already there. */
        out->t_pe = (M_norm < 1e-6) ? 0.0 : (TWO_PI - M_norm) / mean_motion;
        out->t_ap = (fabs(M_norm - M_PI) < 1e-6)
                        ? 0.0
                        : wrap2pi(M_PI - M_norm) / mean_motion;
    } else {
        out->E_anom = NAN;
        out->M_anom = NAN;
        out->period = 0.0;
        out->t_pe = NAN;
        out->t_ap = NAN;
    }
}

double orbit_time_to_anomaly(const OrbitElements *el, double nu_target) {
    if (!el->valid || el->e >= 1.0 || el->period <= 0.0) return NAN;
    const double mean_motion = TWO_PI / el->period;
    if (fabs(el->e) < ORBIT_E_NEAR_ZERO)
        /* Circular: nu_target is an argument of latitude (angle from node). */
        return wrap2pi(nu_target - el->u) / mean_motion;
    /* Map the target true anomaly to a mean anomaly and measure the angular
     * distance from the current one (both anomalies are at the current state,
     * so the mean anomaly at nu_target is M_t; the elapsed time is
     * wrap2pi(M_t - M_now) / n). */
    const double E =
        2.0 * atan2(sqrt(1.0 - el->e) * sin(nu_target / 2.0),
                    sqrt(1.0 + el->e) * cos(nu_target / 2.0));
    const double M = E - el->e * sin(E);
    return wrap2pi(M - el->M_anom) / mean_motion;
}

/* Perifocal -> inertial rotation for the given argument of periapsis,
 * inclination and RAAN (all radians).  The perifocal frame has x = periapsis
 * direction, z = orbit normal; the inertial frame is the world (HCI) basis
 * with the +z pole as the reference normal. */
static void perifocal_axes(double inc, double raan, double argp,
                           vec3 *e1, vec3 *e2, vec3 *en) {
    const double co = cos(raan), so = sin(raan);
    const double ci = cos(inc),  si = sin(inc);
    const double cw = cos(argp), sw = sin(argp);
    /* Columns of R = Rz(raan) * Rx(inc) * Rz(argp). */
    e1->x =  co * cw - so * sw * ci;   e1->y =  so * cw + co * sw * ci;
    e1->z = sw * si;
    e2->x = -co * sw - so * cw * ci;   e2->y = -so * sw + co * cw * ci;
    e2->z = cw * si;
    en->x = so * si;                    en->y = -co * si;   en->z = ci;
}

bool orbit_state_from_elements(double mu, double a, double e, double inc,
                               double raan, double argp, double nu,
                               vec3 *r, vec3 *v) {
    if (mu <= 0.0 || a <= 0.0 || e >= 1.0 || e < 0.0) return false;
    const double p = a * (1.0 - e * e);
    if (p <= 0.0) return false;
    const double cn = cos(nu), sn = sin(nu);
    const double denom = 1.0 + e * cn;
    if (denom <= 0.0) return false;   /* inside the hyperbola's forbidden cone */
    const double rmag = p / denom;
    /* Perifocal state: x = periapsis, y = 90 deg ahead. */
    const double x_pf = rmag * cn, y_pf = rmag * sn;
    const double vf = sqrt(mu / p);
    const double vx_pf = -vf * sn, vy_pf = vf * (e + cn);
    vec3 e1, e2, en;
    perifocal_axes(inc, raan, argp, &e1, &e2, &en);
    vec3 rr = v3_add(v3_scale(e1, x_pf), v3_scale(e2, y_pf));
    vec3 vv = v3_add(v3_scale(e1, vx_pf), v3_scale(e2, vy_pf));
    /* Sanity: the computed state must reproduce the input elements (the
     * rotation loses nothing, but check the energy so a bad caller element
     * set cannot silently produce a different orbit). */
    OrbitElements back;
    orbit_elements(rr, vv, mu, &back);
    if (back.valid && fabs(back.e - e) > 1e-6) return false;
    if (r) *r = rr;
    if (v) *v = vv;
    return true;
}

void frenet_basis(vec3 r, vec3 v, vec3 a, vec3 out[3]) {
    vec3 t = v3_norm(v);
    if (v3_len(v) < 1e-12) { out[0] = out[1] = out[2] = v3(0, 0, 0); return; }
    vec3 n = v3_sub(a, v3_scale(t, v3_dot(a, t)));
    double nl = v3_len(n);
    if (nl < 1e-12) {
        /* No normal acceleration (straight line): fall back to the orbit
         * normal, then to an arbitrary perpendicular if not even that. */
        vec3 h = v3_cross(r, v);
        double hl = v3_len(h);
        if (hl > 1e-12) {
            n = v3_norm(v3_cross(h, t));   /* in-plane, toward the centre */
        } else {
            vec3 ref = (fabs(t.x) < fabs(t.y) && fabs(t.x) < fabs(t.z))
                           ? v3(1, 0, 0)
                       : (fabs(t.y) < fabs(t.z)) ? v3(0, 1, 0) : v3(0, 0, 1);
            n = v3_norm(v3_cross(t, ref));
        }
    } else {
        n = v3_norm(n);
    }
    out[0] = t;
    out[1] = n;
    out[2] = v3_cross(t, n);
}
