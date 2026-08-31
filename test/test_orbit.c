/* test_orbit.c - unit tests for the classical-element extraction in orbit.c.
 *
 * Checks known states: a circular equatorial orbit (exact elements), an
 * inclined circle (i / RAAN), an eccentric ellipse at periapsis and at
 * apoapsis (a, e, Pe, Ap, anomalies, times to the apsides), a hyperbolic
 * state (a < 0, e > 1, no Ap/period), and the degenerate guards. */
#include <math.h>
#include <stdio.h>

#include "orbit.h"

static int g_fail = 0;

#define CHECK(cond, msg)                                                     \
    do {                                                                     \
        if (!(cond)) {                                                       \
            printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, msg);             \
            g_fail++;                                                        \
        }                                                                    \
    } while (0)

#define CHECK_NEAR(a, b, tol, msg)                                           \
    do {                                                                     \
        double _a = (a), _b = (b);                                           \
        if (!isfinite(_a) || !isfinite(_b) || fabs(_a - _b) > (tol)) {       \
            printf("FAIL %s:%d: %s (%.6e vs %.6e)\n", __FILE__, __LINE__,    \
                   msg, _a, _b);                                             \
            g_fail++;                                                        \
        }                                                                    \
    } while (0)

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static void test_circular_equatorial(void) {
    const double mu = 3.986004418e14;      /* Earth */
    const double r0 = 6.771e6;             /* LEO radius */
    const double v0 = sqrt(mu / r0);
    OrbitElements o;
    orbit_elements(v3(r0, 0, 0), v3(0, v0, 0), mu, &o);

    CHECK(o.valid, "circular: valid");
    CHECK_NEAR(o.a, r0, 1.0, "circular: a = r0");
    CHECK_NEAR(o.e, 0.0, 1e-9, "circular: e = 0");
    CHECK_NEAR(o.inc, 0.0, 1e-9, "circular: i = 0");
    CHECK_NEAR(o.raan, 0.0, 1e-9, "circular: RAAN = 0 (equatorial)");
    CHECK_NEAR(o.r_p, r0, 1.0, "circular: r_p = r0");
    CHECK_NEAR(o.r_a, r0, 1.0, "circular: r_a = r0");
    CHECK_NEAR(o.u, 0.0, 1e-9, "circular: argument of latitude = 0");
    CHECK(isnan(o.argp), "circular: argp undefined (NaN)");
    CHECK(isnan(o.nu), "circular: nu undefined (NaN)");
    CHECK_NEAR(o.period, 2.0 * M_PI * sqrt(r0 * r0 * r0 / mu), 1e-3,
               "circular: period");
    CHECK_NEAR(o.h, r0 * v0, 1.0, "circular: h = r0*v0");
    CHECK_NEAR(o.v_mag, v0, 1e-6, "circular: speed = v0");
    CHECK_NEAR(o.v_r, 0.0, 1e-9, "circular: radial speed = 0");
    CHECK_NEAR(o.v_t, v0, 1e-6, "circular: tangential speed = v0");
    CHECK_NEAR(o.gamma, 0.0, 1e-9, "circular: flight-path angle = 0");
}

static void test_circular_inclined(void) {
    const double mu = 1.0, r0 = 2.0;
    const double v0 = sqrt(mu / r0);
    const double i = 30.0 * M_PI / 180.0;
    /* r along +x, v in the yz-plane tilted by i. */
    OrbitElements o;
    orbit_elements(v3(r0, 0, 0), v3(0, v0 * cos(i), v0 * sin(i)), mu, &o);

    CHECK_NEAR(o.inc, i, 1e-9, "inclined: i = 30 deg");
    CHECK_NEAR(o.raan, 0.0, 1e-9, "inclined: RAAN = 0 (node on +x)");
    CHECK_NEAR(o.a, r0, 1e-9, "inclined: a = r0");
    CHECK_NEAR(o.e, 0.0, 1e-9, "inclined: e = 0");
    CHECK_NEAR(o.u, 0.0, 1e-9, "inclined: u = 0 (r on the node)");
}

static void test_ellipse(void) {
    const double mu = 1.0;
    const double r_p = 1.0, r_a = 4.0;
    const double e = (r_a - r_p) / (r_a + r_p);      /* 0.6 */
    const double a = (r_p + r_a) / 2.0;              /* 2.5 */

    /* At periapsis. */
    {
        const double vp = sqrt(mu * (1.0 + e) / r_p);
        OrbitElements o;
        orbit_elements(v3(r_p, 0, 0), v3(0, vp, 0), mu, &o);
        CHECK_NEAR(o.e, e, 1e-9, "ellipse: e at Pe");
        CHECK_NEAR(o.a, a, 1e-9, "ellipse: a at Pe");
        CHECK_NEAR(o.r_p, r_p, 1e-9, "ellipse: r_p");
        CHECK_NEAR(o.r_a, r_a, 1e-9, "ellipse: r_a");
        CHECK_NEAR(o.inc, 0.0, 1e-9, "ellipse: equatorial i = 0");
        CHECK_NEAR(o.raan, 0.0, 1e-9, "ellipse: equatorial RAAN = 0");
        CHECK_NEAR(o.nu, 0.0, 1e-9, "ellipse: nu = 0 at Pe");
        CHECK_NEAR(o.argp, 0.0, 1e-9, "ellipse: argp = 0 (e along +x)");
        CHECK_NEAR(o.E_anom, 0.0, 1e-9, "ellipse: E = 0 at Pe");
        CHECK_NEAR(o.M_anom, 0.0, 1e-9, "ellipse: M = 0 at Pe");
        CHECK_NEAR(o.t_pe, 0.0, 1e-9, "ellipse: t_pe = 0 at Pe");
    }
    /* At apoapsis (true anomaly pi). */
    {
        const double va = sqrt(mu * (1.0 - e) / r_a);
        OrbitElements o;
        orbit_elements(v3(-r_a, 0, 0), v3(0, -va, 0), mu, &o);
        const double T = 2.0 * M_PI * sqrt(a * a * a / mu);
        CHECK_NEAR(o.e, e, 1e-9, "ellipse: e at Ap");
        CHECK_NEAR(o.nu, M_PI, 1e-9, "ellipse: nu = pi at Ap");
        CHECK_NEAR(o.E_anom, M_PI, 1e-9, "ellipse: E = pi at Ap");
        CHECK_NEAR(o.M_anom, M_PI, 1e-9, "ellipse: M = pi at Ap");
        CHECK_NEAR(o.t_ap, 0.0, 1e-9, "ellipse: t_ap = 0 at Ap");
        CHECK_NEAR(o.t_pe, T / 2.0, 1e-6, "ellipse: t_pe = T/2 at Ap");
        CHECK_NEAR(o.v_mag, va, 1e-9, "ellipse: speed matches vis-viva");
    }
}

static void test_hyperbolic(void) {
    const double mu = 1.0;
    OrbitElements o;
    /* r=(1,0,0), v=(0,2,0): energy = 2 - 1 = +1 > 0 -> hyperbolic. */
    orbit_elements(v3(1, 0, 0), v3(0, 2, 0), mu, &o);
    CHECK(o.valid, "hyperbolic: valid");
    CHECK_NEAR(o.e, 3.0, 1e-9, "hyperbolic: e = 3");
    CHECK_NEAR(o.a, -0.5, 1e-9, "hyperbolic: a = -mu/(2E)");
    CHECK_NEAR(o.r_p, 1.0, 1e-9, "hyperbolic: r_p = h^2/(mu(1+e))");
    CHECK(o.r_a < 0.0, "hyperbolic: r_a undefined (< 0)");
    CHECK_NEAR(o.period, 0.0, 0.0, "hyperbolic: no period");
    CHECK(isnan(o.t_pe), "hyperbolic: t_pe undefined");
    CHECK(isnan(o.M_anom), "hyperbolic: M undefined");
}

static void test_degenerate(void) {
    OrbitElements o;
    orbit_elements(v3(0, 0, 0), v3(1, 0, 0), 1.0, &o);
    CHECK(!o.valid, "degenerate: zero position -> invalid");
    orbit_elements(v3(1, 0, 0), v3(0, 0, 0), 1.0, &o);
    CHECK(!o.valid, "degenerate: zero velocity -> invalid");
    orbit_elements(v3(1, 0, 0), v3(0, 1, 0), 0.0, &o);
    CHECK(!o.valid, "degenerate: zero mu -> invalid");
}

int main(void) {
    test_circular_equatorial();
    test_circular_inclined();
    test_ellipse();
    test_hyperbolic();
    test_degenerate();
    if (g_fail) {
        printf("orbit: %d check(s) FAILED\n", g_fail);
        return 1;
    }
    printf("orbit: all checks passed\n");
    return 0;
}
