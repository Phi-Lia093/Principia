/* Numerical check of the Ap/Pe extraction: a ship on an analytic eccentric
 * orbit around Earth.  The extracted radii and relative speeds must match
 * the two-body values at perigee/apogee. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "apsides.h"
#include "physics.h"
#include "prediction.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static int n_fail = 0;

#define CHECK(cond, ...)                                                     \
    do {                                                                     \
        if (!(cond)) {                                                       \
            printf("FAIL: %s\n", #cond);                                     \
            printf("      " __VA_ARGS__);                                    \
            n_fail++;                                                        \
        }                                                                    \
    } while (0)

/* The adaptive integrator phase-locks its steps to the orbit; when the
 * extrema land exactly between samples, strict comparisons miss them all.
 * Feed a synthetic trail whose peaks/minima fall exactly between samples
 * and check that the relaxed detector still finds them (with correct values
 * after the parabolic refinement). */
static void test_phase_locked(void) {
    System sys;
    system_init(&sys);
    sys.count = 2;
    sys.bodies = (Body *)calloc(2, sizeof(Body));
    strcpy(sys.bodies[0].def.name, "Earth");
    sys.bodies[0].def.type = BODY_PLANET;
    sys.bodies[0].def.mass = 5.9722e24;
    sys.bodies[0].def.radius = 6371000.0;
    sys.bodies[0].pos = v3(0, 0, 0);
    sys.bodies[0].vel = v3(0, 0, 0);
    strcpy(sys.bodies[1].def.name, "Ship");
    sys.bodies[1].def.type = BODY_SHIP;
    sys.bodies[1].pos = v3(1e8, 0, 0);
    sys.bodies[1].vel = v3(0, 0, 0);

    Prediction pred = {0};
    pred.id = 7;
    pred.t_start = 0.0;
    pred.unperturbed = (Trail *)calloc(2, sizeof(Trail));
    trail_init(&pred.unperturbed[0], 96);   /* centre */
    trail_init(&pred.unperturbed[1], 96);   /* ship */

    /* Weak wobble: r(t) = R + A cos(2 pi t / P - pi/2).  Peaks fall exactly
     * between samples 12/13 and 62/63, minima between 37/38 and 87/88. */
    const double R = 1e8, A = 1e5, P = 50000.0, dt = 1000.0;
    for (int i = 0; i < 96; i++) {
        double t = i * dt;
        double r = R + A * cos(2.0 * M_PI * t / P - M_PI / 2.0);
        pred.unperturbed[0].p[i] = v3(0, 0, 0);
        pred.unperturbed[1].p[i] = v3(r, 0, 0);
        pred.unperturbed[0].t[i] = t;
        pred.unperturbed[1].t[i] = t;
        pred.unperturbed[0].count = i + 1;
        pred.unperturbed[1].count = i + 1;
    }

    const Apsides *ap = apsides_get(&sys, &pred, 1, 0);
    CHECK(ap != NULL, "no apsides\n");
    if (ap) {
        printf("phase-locked: n_apo=%d n_peri=%d\n", ap->n_apo, ap->n_peri);
        CHECK(ap->n_apo >= 2, "expected both between-sample apogees\n");
        CHECK(ap->n_peri >= 2, "expected both between-sample perigees\n");
        if (ap->n_apo >= 1)
            CHECK(fabs(ap->apo_r[0] - (R + A)) < 1e3 * (R / 1e8),
                  "apo[0] r = %.6e, expected %.6e\n", ap->apo_r[0], R + A);
        if (ap->n_apo >= 1)
            CHECK(fabs(ap->apo_t[0] - 12500.0) < dt,
                  "apo[0] t = %.0f, expected 12500\n", ap->apo_t[0]);
        if (ap->n_peri >= 1)
            CHECK(fabs(ap->peri_r[0] - (R - A)) < 1e3 * (R / 1e8),
                  "peri[0] r = %.6e, expected %.6e\n", ap->peri_r[0], R - A);
        if (ap->n_peri >= 1)
            CHECK(fabs(ap->peri_t[0] - 37500.0) < dt,
                  "peri[0] t = %.0f, expected 37500\n", ap->peri_t[0]);
    }

    for (int i = 0; i < 2; i++) trail_free(&pred.unperturbed[i]);
    free(pred.unperturbed);
    free(sys.bodies);
}

/* A perfectly circular orbit has no local extrema; the osculating fallback
 * must supply one Ap and one Pe at the current position with the circular
 * radius. */
static void test_circular_fallback(void) {
    System sys;
    system_init(&sys);
    sys.count = 2;
    sys.bodies = (Body *)calloc(2, sizeof(Body));
    strcpy(sys.bodies[0].def.name, "Earth");
    sys.bodies[0].def.type = BODY_PLANET;
    sys.bodies[0].def.mass = 5.9722e24;
    sys.bodies[0].def.radius = 6371000.0;
    sys.bodies[0].pos = v3(0, 0, 0);
    sys.bodies[0].vel = v3(0, 0, 0);
    strcpy(sys.bodies[1].def.name, "Ship");
    sys.bodies[1].def.type = BODY_SHIP;
    const double r0 = 7.5e6;
    const double vc = sqrt(sys.G * sys.bodies[0].def.mass / r0);
    sys.bodies[1].pos = v3(r0, 0, 0);
    sys.bodies[1].vel = v3(0, vc, 0);

    Prediction pred = {0};
    pred.id = 9;
    pred.t_start = 0.0;
    pred.unperturbed = (Trail *)calloc(2, sizeof(Trail));
    trail_init(&pred.unperturbed[0], 200);
    trail_init(&pred.unperturbed[1], 200);
    /* Circular trail: the centre stays put, the ship rides a circle. */
    for (int i = 0; i < 200; i++) {
        double t = i * 60.0;
        double a = 2.0 * M_PI * t / (2.0 * M_PI * r0 / vc);
        pred.unperturbed[0].p[i] = v3(0, 0, 0);
        pred.unperturbed[1].p[i] = v3(r0 * cos(a), r0 * sin(a), 0);
        pred.unperturbed[0].t[i] = t;
        pred.unperturbed[1].t[i] = t;
        pred.unperturbed[0].count = i + 1;
        pred.unperturbed[1].count = i + 1;
    }

    const Apsides *ap = apsides_get(&sys, &pred, 1, 0);
    CHECK(ap != NULL, "no apsides\n");
    if (ap) {
        const double half_period = M_PI * sqrt(r0 * r0 * r0 / sys.G / sys.bodies[0].def.mass);
        printf("circular fallback: n_apo=%d n_peri=%d r_ap=%.1f km r_pe=%.1f km\n",
               ap->n_apo, ap->n_peri, ap->apo_r[0] / 1e3, ap->peri_r[0] / 1e3);
        CHECK(ap->n_apo == 1 && ap->n_peri == 1,
              "circular orbit must produce exactly one Ap and one Pe\n");
        CHECK(fabs(ap->apo_r[0] - r0) < 1.0, "apo r = %.0f, expected %.0f\n",
              ap->apo_r[0], r0);
        CHECK(fabs(ap->peri_r[0] - r0) < 1.0, "peri r = %.0f, expected %.0f\n",
              ap->peri_r[0], r0);
        /* Pe at the current position, Ap at the opposite point of the orbit. */
        CHECK(ap->peri_t[0] == pred.t_start,
              "periapsis must sit at the current position\n");
        CHECK(fabs(ap->apo_t[0] - (pred.t_start + half_period)) < 60.0,
              "apo t = %.0f, expected %.0f\n", ap->apo_t[0],
              pred.t_start + half_period);
        CHECK(v3_dist(ap->apo_pos[0], ap->peri_pos[0]) > 2.0 * r0 * 0.99,
              "Ap and Pe must be opposite: separation %.0f km, expected ~%.0f km\n",
              v3_dist(ap->apo_pos[0], ap->peri_pos[0]) / 1e3, 2.0 * r0 / 1e3);
        CHECK(fabs(ap->apo_speed[0] - vc) < 1e-6 * vc &&
                  fabs(ap->peri_speed[0] - vc) < 1e-6 * vc,
              "fallback speed = %.4f, expected %.4f\n", ap->apo_speed[0], vc);
    }

    for (int i = 0; i < 2; i++) trail_free(&pred.unperturbed[i]);
    free(pred.unperturbed);
    free(sys.bodies);
}

/* AN/DN node extraction: a ship on a circular orbit inclined to the world
 * ecliptic.  The orbit starts 60 degrees past the ascending node, so the
 * first crossing is the descending node at theta = pi and the first
 * ascending node at theta = 2 pi - both analytically known. */
static void test_nodes(void) {
    System sys;
    system_init(&sys);
    sys.count = 2;
    sys.bodies = (Body *)calloc(2, sizeof(Body));
    strcpy(sys.bodies[0].def.name, "Earth");
    sys.bodies[0].def.type = BODY_PLANET;
    sys.bodies[0].def.mass = 5.9722e24;
    sys.bodies[0].def.radius = 6371000.0;
    sys.bodies[0].pos = v3(0, 0, 0);
    sys.bodies[0].vel = v3(0, 0, 0);
    strcpy(sys.bodies[1].def.name, "Ship");
    sys.bodies[1].def.type = BODY_SHIP;
    sys.bodies[1].mass = 1000.0;

    const double R = 1.0e8, inc = M_PI / 4.0;
    const double mu = sys.G * sys.bodies[0].def.mass;
    const double om = sqrt(mu / (R * R * R));
    const double th0 = M_PI / 3.0;   /* 60 deg past the ascending node */
    sys.bodies[1].pos = v3(R * cos(th0), R * sin(th0) * cos(inc),
                           R * sin(th0) * sin(inc));
    sys.bodies[1].vel = v3(-om * R * sin(th0),
                            om * R * cos(th0) * cos(inc),
                            om * R * cos(th0) * sin(inc));

    Prediction pred = {0};
    if (!prediction_compute(&sys, 5.0 * 86400.0, 5.0 * 86400.0, 5.0 * 86400.0, &pred, NULL)) {
        printf("FAIL: nodes prediction_compute\n");
        free(sys.bodies);
        return;
    }
    const OrbitNodes *nd = nodes_get(&sys, &pred, 1, 0);
    CHECK(nd != NULL, "no nodes returned\n");
    if (nd) {
        printf("n_an = %d, n_dn = %d\n", nd->n_an, nd->n_dn);
        const double t_dn = (M_PI - th0) / om;      /* first theta = pi */
        const double t_an = (2.0 * M_PI - th0) / om;/* first theta = 2 pi */
        CHECK(nd->n_dn >= 1, "expected a descending node\n");
        CHECK(nd->n_an >= 1, "expected an ascending node\n");
        if (nd->n_dn > 0) {
            CHECK(fabs(nd->dn_t[0] - t_dn) < 0.01 * t_dn,
                  "dn[0] t = %.0f s, expected %.0f s\n", nd->dn_t[0], t_dn);
            CHECK(fabs(nd->dn_pos[0].z) < 1.0, "DN lies on the ecliptic\n");
            CHECK(nd->dn_pos[0].x < 0.0, "DN at theta = pi (x < 0)\n");
        }
        if (nd->n_an > 0) {
            CHECK(fabs(nd->an_t[0] - t_an) < 0.01 * t_an,
                  "an[0] t = %.0f s, expected %.0f s\n", nd->an_t[0], t_an);
            CHECK(fabs(nd->an_pos[0].z) < 1.0, "AN lies on the ecliptic\n");
            CHECK(nd->an_pos[0].x > 0.0, "AN at theta = 2 pi (x > 0)\n");
        }
        /* Node angle and out-of-plane (normal-axis) speed at the nodes: the
         * angle is the velocity-vs-equator climb angle, which for this
         * Keplerian inclined (45 deg) circular orbit equals the inclination
         * at both nodes; the crossing normal speed is |v| sin(i) up through
         * the AN and down through the DN. */
        const double vn_exp = om * R * sin(inc);
        CHECK(nd->n_dn > 0 && fabs(nd->dn_angle[0] * 180.0 / M_PI - 45.0) < 0.5,
              "DN angle ~ 45 deg (got %.1f)\n",
              nd->n_dn > 0 ? nd->dn_angle[0] * 180.0 / M_PI : -1.0);
        CHECK(nd->n_an > 0 && fabs(nd->an_angle[0] * 180.0 / M_PI - 45.0) < 0.5,
              "AN angle ~ 45 deg (got %.1f)\n",
              nd->n_an > 0 ? nd->an_angle[0] * 180.0 / M_PI : -1.0);
        CHECK(nd->n_dn > 0 && fabs(nd->dn_vn[0] + vn_exp) < 0.01 * vn_exp,
              "DN normal speed ~ -%.1f m/s (got %.1f)\n", vn_exp,
              nd->n_dn > 0 ? nd->dn_vn[0] : 0.0);
        CHECK(nd->n_an > 0 && fabs(nd->an_vn[0] - vn_exp) < 0.01 * vn_exp,
              "AN normal speed ~ +%.1f m/s (got %.1f)\n", vn_exp,
              nd->n_an > 0 ? nd->an_vn[0] : 0.0);
        /* A second call must hit the cache (identical pointer). */
        CHECK(nodes_get(&sys, &pred, 1, 0) == nd,
              "nodes cache should return the same object\n");
    }
    prediction_free(&pred);
    free(sys.bodies);
}

/* LEO regression: Earth sits far from the world ecliptic (as it does in the
 * ICRF world frame), and the ship rides a small orbit inclined to Earth's
 * equator.  The ship's heliocentric z NEVER changes sign, so the old
 * world-plane scan found nothing; the nodes must be found relative to the
 * equator of the body it orbits (Earth), twice per orbit. */
static void test_leo_nodes(void) {
    System sys;
    system_init(&sys);
    sys.count = 2;
    sys.bodies = (Body *)calloc(2, sizeof(Body));
    strcpy(sys.bodies[0].def.name, "Earth");
    sys.bodies[0].def.type = BODY_PLANET;
    sys.bodies[0].def.mass = 5.9722e24;
    sys.bodies[0].def.radius = 6371000.0;
    sys.bodies[0].pos = v3(1.5e11, 0, 1.0e11);   /* far above the ecliptic */
    sys.bodies[0].vel = v3(0, 0, 0);
    strcpy(sys.bodies[1].def.name, "Ship");
    sys.bodies[1].def.type = BODY_SHIP;
    sys.bodies[1].mass = 1000.0;

    /* LEO-sized circular orbit inclined 45 deg to Earth's equator.  Earth has
     * no parent here, so the equator normal falls back to the ecliptic pole:
     * rel.n = rel.z, which oscillates and crosses 0 twice per orbit. */
    const double R = 7.0e6, inc = M_PI / 4.0;
    const double mu = sys.G * sys.bodies[0].def.mass;
    const double om = sqrt(mu / (R * R * R));
    const double th0 = M_PI / 3.0;
    sys.bodies[1].pos = v3_add(
        sys.bodies[0].pos,
        v3(R * cos(th0), R * sin(th0) * cos(inc), R * sin(th0) * sin(inc)));
    sys.bodies[1].vel = v3_add(
        sys.bodies[0].vel,
        v3(-om * R * sin(th0), om * R * cos(th0) * cos(inc),
           om * R * cos(th0) * sin(inc)));

    Prediction pred = {0};
    if (!prediction_compute(&sys, 2.0 * 86400.0, 2.0 * 86400.0, 2.0 * 86400.0, &pred, NULL)) {
        printf("FAIL: LEO nodes prediction_compute\n");
        free(sys.bodies);
        return;
    }
    const OrbitNodes *nd = nodes_get(&sys, &pred, 1, 0);
    CHECK(nd != NULL, "LEO: no nodes returned\n");
    if (nd) {
        printf("LEO n_an = %d, n_dn = %d\n", nd->n_an, nd->n_dn);
        CHECK(nd->n_an >= 1 && nd->n_dn >= 1,
              "LEO: nodes found on the parent's equator\n");
        const double t_dn = (M_PI - th0) / om;      /* first theta = pi */
        const double t_an = (2.0 * M_PI - th0) / om;/* first theta = 2 pi */
        if (nd->n_dn > 0)
            CHECK(fabs(nd->dn_t[0] - t_dn) < 0.01 * t_dn,
                  "LEO dn[0] t = %.0f s, expected %.0f s\n", nd->dn_t[0], t_dn);
        if (nd->n_an > 0)
            CHECK(fabs(nd->an_t[0] - t_an) < 0.01 * t_an,
                  "LEO an[0] t = %.0f s, expected %.0f s\n", nd->an_t[0], t_an);
        /* The marker must sit on the ship's trajectory near the equator. */
        if (nd->n_dn > 0)
            CHECK(fabs(nd->dn_pos[0].z - sys.bodies[0].pos.z) < 1.0,
                  "LEO: DN on Earth's equatorial plane\n");
    }
    prediction_free(&pred);
    free(sys.bodies);
}

int main(void) {
    test_phase_locked();
    test_circular_fallback();
    test_nodes();
    test_leo_nodes();
    System sys;
    system_init(&sys);
    sys.count = 3;
    sys.bodies = (Body *)calloc(3, sizeof(Body));

    strcpy(sys.bodies[0].def.name, "Sun");
    sys.bodies[0].def.type = BODY_STAR;
    sys.bodies[0].def.mass = 1.989e30;
    sys.bodies[0].def.radius = 6.96e8;
    sys.bodies[0].pos = v3(0, 0, 0);
    sys.bodies[0].vel = v3(0, 0, 0);

    strcpy(sys.bodies[1].def.name, "Earth");
    sys.bodies[1].def.type = BODY_PLANET;
    sys.bodies[1].def.mass = 5.9722e24;
    sys.bodies[1].def.radius = 6371000.0;
    sys.bodies[1].pos = v3(1.49598e11, 0, 0);
    sys.bodies[1].vel = v3(0, 29789.1, 0);

    const double r_p = 6.9e6, r_a = 1.2e7;   /* perigee / apogee radius, m */
    const double a = 0.5 * (r_p + r_a);
    const double mu = sys.G * sys.bodies[1].def.mass;
    const double v_p = sqrt(mu * (2.0 / r_p - 1.0 / a));
    const double v_a = sqrt(mu * (2.0 / r_a - 1.0 / a));
    const double T = 2.0 * M_PI * sqrt(a * a * a / mu);

    strcpy(sys.bodies[2].def.name, "Ship");
    sys.bodies[2].def.type = BODY_SHIP;
    sys.bodies[2].def.mass = 5000.0;
    sys.bodies[2].def.radius = 2.0;
    sys.bodies[2].pos = v3(1.49598e11 + r_p, 0, 0);   /* at perigee, +x of Earth */
    sys.bodies[2].vel = v3(0, 29789.1 + v_p, 0);
    system_setup_ships(&sys);

    Prediction pred = {0};
    if (!prediction_compute(&sys, 5.0 * 86400.0, 5.0 * 86400.0, 5.0 * 86400.0, &pred, NULL)) {
        printf("FAIL: prediction_compute\n");
        return 1;
    }
    printf("trail points: %d, orbital period T = %.1f s\n",
           pred.unperturbed[2].count, T);

    const Apsides *ap = apsides_get(&sys, &pred, system_ship_index(&sys), 1);
    CHECK(ap != NULL, "no apsides returned\n");
    if (!ap) return 1;
    printf("n_apo = %d, n_peri = %d\n", ap->n_apo, ap->n_peri);
    CHECK(ap->n_apo >= 3, "expected several apsides in a 5-day horizon\n");
    CHECK(ap->n_peri >= 3, "expected several periapsides\n");

    /* The ship starts at perigee, so the first apsis is an apogee at T/2. */
    CHECK(fabs(ap->apo_r[0] - r_a) < 0.005 * r_a,
          "apo[0] r = %.0f km, expected %.0f km\n", ap->apo_r[0] / 1e3,
          r_a / 1e3);
    CHECK(fabs(ap->apo_speed[0] - v_a) < 0.01 * v_a,
          "apo[0] v = %.2f m/s, expected %.2f m/s\n", ap->apo_speed[0], v_a);
    CHECK(fabs(ap->apo_t[0] - (pred.t_start + 0.5 * T)) < 0.02 * T,
          "apo[0] t = %.0f s, expected %.0f s\n", ap->apo_t[0],
          pred.t_start + 0.5 * T);

    CHECK(fabs(ap->peri_r[0] - r_p) < 0.005 * r_p,
          "peri[0] r = %.0f km, expected %.0f km\n", ap->peri_r[0] / 1e3,
          r_p / 1e3);
    CHECK(fabs(ap->peri_speed[0] - v_p) < 0.01 * v_p,
          "peri[0] v = %.2f m/s, expected %.2f m/s\n", ap->peri_speed[0], v_p);
    CHECK(fabs(ap->peri_t[0] - (pred.t_start + T)) < 0.02 * T,
          "peri[0] t = %.0f s, expected %.0f s\n", ap->peri_t[0],
          pred.t_start + T);

    /* Markers must be in time order, strictly in the future. */
    for (int i = 1; i < ap->n_apo; i++)
        CHECK(ap->apo_t[i] > ap->apo_t[i - 1], "apo times not increasing\n");
    for (int i = 1; i < ap->n_peri; i++)
        CHECK(ap->peri_t[i] > ap->peri_t[i - 1], "peri times not increasing\n");
    CHECK(ap->apo_t[0] > pred.t_start, "marker not in the future\n");

    /* A second call must hit the cache (identical pointer). */
    const Apsides *ap2 = apsides_get(&sys, &pred, system_ship_index(&sys), 1);
    CHECK(ap2 == ap, "cache should return the same object\n");

    /* A different center body must NOT reuse the cache. */
    const Apsides *ap3 = apsides_get(&sys, &pred, system_ship_index(&sys), 0);
    CHECK(ap3 == NULL || ap3->center_body == 0,
          "cache key must include the center body\n");

    prediction_free(&pred);
    free(sys.bodies);

    if (n_fail == 0) {
        printf("apsides: all checks passed\n");
        return 0;
    }
    printf("apsides: %d check(s) failed\n", n_fail);
    return 1;
}
