#include "core_internal.h"

/* Spherical-harmonic acceleration of `body`'s gravity field, evaluated at
 * world point p at sim time t.  Ported from the v1 kernel (which was checked
 * against the J2 secular precession test in test_physics). */
pc_vec3 pc_harmonic_accel(const pc_world *w, int32_t body, pc_vec3 centre,
                          pc_vec3 p, double sim_t) {
    pc_vec3 zero = pcv3(0, 0, 0);
    if (!w || body < 0 || body >= w->n_bodies) return zero;
    int32_t gi = w->bodies[body].grav;
    if (gi < 0 || gi >= w->n_gravs) return zero;
    const pc_grav_desc *g = &w->gravs[gi];
    if (g->nmax < 2 || g->ref_radius <= 0.0) return zero;

    pc_vec3 rel = pcv_sub(p, centre);
    double r2 = pcv_dot(rel, rel);
    if (r2 <= 1e-30) return zero;
    double rr = sqrt(r2);
    if (rr > 30.0 * g->ref_radius) return zero;

    pc_vec3 pole = pcv3(g->pole[0], g->pole[1], g->pole[2]);
    double pz = pcv_dot(pole, pcv3(0, 0, 1));
    pc_vec3 rx, ry;
    if (fabs(pz) > 0.9999) {
        rx = pcv3(1, 0, 0);
        ry = pcv3(0, 1, 0);
    } else {
        pc_vec3 n = pcv_cross(pcv3(0, 0, 1), pole);
        rx = pcv_norm(n);
        ry = pcv_norm(pcv_cross(pole, rx));
    }
    double th = g->w0 + g->spin * (sim_t - g->ref_epoch_s);
    double c = cos(th), sn = sin(th);

    double bx = pcv_dot(rx, rel), by = pcv_dot(ry, rel), bz = pcv_dot(pole, rel);
    double x = c * bx + sn * by;
    double y = -sn * bx + c * by;
    double z = bz;
    double rbf = sqrt(x * x + y * y + z * z);
    if (rbf <= 1e-30) return zero;
    double sinp = z / rbf;
    double cosp = sqrt(fmax(0.0, 1.0 - sinp * sinp));
    double lam = atan2(y, x);

    int N = g->nmax;
    if (N >= 39) N = 39;
    {
        double rratio = rbf / g->ref_radius;
        if (rratio > 2.0 && N > 2) {
            double nlim = ceil(9.0 / log10(rratio));
            if (nlim < (double)N) {
                if (nlim < 2.0) nlim = 2.0;
                N = (int)nlim;
            }
        }
    }
    double P[40][40], dP[40][40];
    P[0][0] = 1.0;
    dP[0][0] = 0.0;
    if (N >= 1) {
        P[1][0] = sqrt(3.0) * sinp;
        P[1][1] = sqrt(3.0) * cosp;
        dP[1][0] = sqrt(3.0) * cosp;
        dP[1][1] = -sqrt(3.0) * sinp;
    }
    for (int n = 2; n <= N; n++) {
        for (int m = 0; m <= n; m++) {
            if (m == n) {
                double s2 = sqrt((2.0 * n + 1.0) / (2.0 * n));
                P[n][n] = s2 * cosp * P[n - 1][n - 1];
                dP[n][n] = s2 * (cosp * dP[n - 1][n - 1] - sinp * P[n - 1][n - 1]);
            } else if (m == n - 1) {
                double s1 = sqrt(2.0 * n + 1.0);
                P[n][m] = s1 * sinp * P[n - 1][n - 1];
                dP[n][m] = s1 * (sinp * dP[n - 1][n - 1] + cosp * P[n - 1][n - 1]);
            } else {
                double a = sqrt((2.0 * n - 1.0) * (2.0 * n + 1.0) /
                                ((n - m) * (n + m)));
                double bb = sqrt(((n + m - 1.0) * (n - m - 1.0) * (2.0 * n + 1.0)) /
                                 ((n - m) * (n + m) * (2.0 * n - 3.0)));
                P[n][m] = a * sinp * P[n - 1][m] - bb * P[n - 2][m];
                dP[n][m] = a * (sinp * dP[n - 1][m] + cosp * P[n - 1][m]) -
                           bb * dP[n - 2][m];
            }
        }
    }

    double mu = pc_body_mu(w, body);
    double q = g->ref_radius / rbf;
    double qn = q * q;
    double sum_r = 0.0, sum_phi = 0.0, sum_lam = 0.0;
    double cosp_inv = cosp > 1e-12 ? 1.0 / cosp : 0.0;
    for (int n = 2; n <= N; n++) {
        for (int m = 0; m <= n; m++) {
            int idx = n * (n + 1) / 2 + m - 3;
            if (idx < 0 || idx >= PC_GRAV_COEF_MAX) continue;
            double C = g->C[idx], S = g->S[idx];
            double ml = m * lam;
            double cm = cos(ml), sm = sin(ml);
            double V = C * cm + S * sm;
            double W = -C * sm + S * cm;
            sum_r += (n + 1) * qn * P[n][m] * V;
            sum_phi += qn * dP[n][m] * V;
            if (m > 0 && cosp_inv > 0.0)
                sum_lam += m * qn * P[n][m] * W * cosp_inv;
        }
        qn *= q;
    }
    double a_r = -(mu / r2) * sum_r;
    double a_phi = (mu / r2) * sum_phi;
    double a_lam = (mu / r2) * sum_lam;

    double cl = cos(lam), sl = sin(lam);
    double ax = a_r * cosp * cl - a_phi * sinp * cl - a_lam * sl;
    double ay = a_r * cosp * sl - a_phi * sinp * sl + a_lam * cl;
    double az = a_r * sinp + a_phi * cosp;

    double wx = c * ax - sn * ay;
    double wy = sn * ax + c * ay;
    double wz = az;
    return pcv_add(pcv_add(pcv_scale(rx, wx), pcv_scale(ry, wy)), pcv_scale(pole, wz));
}
