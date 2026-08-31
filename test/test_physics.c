/* Headless physics validation: Earth keeps a stable orbit, energy is roughly
 * conserved, and an impulse maneuver changes the ship's velocity by exactly
 * the applied delta-v at the scheduled burn time. Run: ./test_physics */

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "config.h"
#include "frame.h"
#include "orbit.h"
#include "physics.h"
#include "planopt.h"
#include "prediction.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static double system_energy(const System *s) {
    double ke = 0, pe = 0;
    for (int i = 0; i < s->count; i++)
        ke += 0.5 * s->bodies[i].def.mass * v3_dot(s->bodies[i].vel, s->bodies[i].vel);
    for (int i = 0; i < s->count; i++) {
        if (s->bodies[i].def.type == BODY_SHIP) continue;
        for (int j = i + 1; j < s->count; j++) {
            if (s->bodies[j].def.type == BODY_SHIP) continue;
            double d = v3_dist(s->bodies[i].pos, s->bodies[j].pos);
            pe -= s->G * s->bodies[i].def.mass * s->bodies[j].def.mass / d;
        }
    }
    return ke + pe;
}

static int body_index(const System *s, const char *name) {
    for (int i = 0; i < s->count; i++)
        if (strcmp(s->bodies[i].def.name, name) == 0) return i;
    return -1;
}

static int failures = 0;
static void check(int ok, const char *fmt, ...) {
    char buf[512];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    printf("%s: %s\n", ok ? "PASS" : "FAIL", buf);
    if (!ok) failures++;
}

/* Fine-tune RCS in the LOCAL ORBITAL frame of the body the ship currently
 * orbits: W/S = prograde/retrograde, A/D = anti-normal/normal, Shift/Ctrl =
 * radial out/in.  The axes follow the orbit, NOT the ship's body attitude, so
 * "up" (Shift) is always radial-out and can never push retrograde.  Several
 * axes fire at once (multi-axis sums) and opposite keys cancel the NET command
 * but keep the direction flags set.  The delivered delta-v is recorded into
 * dv_used.  The RCS impulse is measured as the velocity difference between two
 * identical integrations, one with the thrusters off (gravity cancels). */
static System make_rcs_system(void) {
    const double R = 6.371e6, mu = 6.67430e-11 * 5.972e24;
    const double r = R + 4.0e5, vc = sqrt(mu / r);
    System s;
    system_init(&s);
    s.count = 2;
    s.bodies = (Body *)calloc(2, sizeof(Body));
    snprintf(s.bodies[0].def.name, sizeof(s.bodies[0].def.name), "Earth");
    s.bodies[0].def.type = BODY_PLANET;
    s.bodies[0].def.mass = 5.972e24;
    s.bodies[0].def.radius = R;
    s.bodies[0].mass = 5.972e24;
    snprintf(s.bodies[1].def.name, sizeof(s.bodies[1].def.name), "Ship");
    s.bodies[1].def.type = BODY_SHIP;
    s.bodies[1].def.mass = 5000.0;
    s.bodies[1].def.radius = 2.0;
    s.bodies[1].def.rcs_thrust = 500.0;   /* 0.1 m/s^2 fine-tune */
    s.bodies[1].mass = 5000.0;
    s.bodies[1].pos = v3(r, 0, 0);
    s.bodies[1].vel = v3(0, vc, 0);
    s.anchor = (Body *)malloc(sizeof(Body) * 2);
    memcpy(s.anchor, s.bodies, sizeof(Body) * 2);
    system_setup_ships(&s);
    /* The nose points RADIAL (+x), NOT prograde: the RCS must still push along
     * the orbital axes (the body-frame attitude must be irrelevant). */
    system_set_attitude(&s, 1, v3(1, 0, 0), v3(0, 0, 1));
    return s;
}

static void test_rcs(void) {
    const double T = 2.0;   /* s */
    const double A = 0.1;   /* rcs_thrust / mass = 500 / 5000 */
    /* Circular equatorial LEO: rhat = +x, vhat = +y, hhat = +z. */
    const vec3 VHAT = {0, 1, 0}, HHAT = {0, 0, 1}, RHAT = {1, 0, 0};

    /* W (prograde): thrust along the local velocity (+y), NOT the nose (+x). */
    System a = make_rcs_system();
    System b = make_rcs_system();
    ShipState *sha = system_active_ship(&a);
    ShipState *shb = system_active_ship(&b);
    sha->rcs_mode = true;
    sha->rcs_cmd = v3(1, 0, 0);          /* +prograde (W) */
    sha->rcs_key[0] = true;
    system_integrate(&a, 0, T, false, NULL, NULL);
    system_integrate(&b, 0, T, false, NULL, NULL);
    vec3 dvv = v3_sub(a.bodies[1].vel, b.bodies[1].vel);
    check(fabs(v3_len(dvv) - A * T) < 1e-3,
          "rcs: W pushes prograde (|dv| %.4f, want %.4f)", v3_len(dvv), A * T);
    check(fabs(v3_dot(dvv, VHAT) - A * T) < 1e-3,
          "rcs: prograde thrust follows the local velocity tangent, not the nose");
    check(fabs((sha->dv_used - shb->dv_used) - A * T) < 1e-3,
          "rcs: delivered delta-v recorded into dv_used");
    system_free(&a);
    system_free(&b);

    /* D (normal): thrust along +z (r x v), the orbit-plane normal. */
    a = make_rcs_system();
    b = make_rcs_system();
    sha = system_active_ship(&a);
    shb = system_active_ship(&b);
    sha->rcs_mode = true;
    sha->rcs_cmd = v3(0, 1, 0);          /* +normal (D) */
    sha->rcs_key[3] = true;
    system_integrate(&a, 0, T, false, NULL, NULL);
    system_integrate(&b, 0, T, false, NULL, NULL);
    dvv = v3_sub(a.bodies[1].vel, b.bodies[1].vel);
    check(fabs(v3_dot(dvv, HHAT) - A * T) < 1e-3,
          "rcs: D pushes the orbit-plane normal (|dv| %.4f)", v3_len(dvv));
    system_free(&a);
    system_free(&b);

    /* Shift (radial out): thrust along +x (away from Earth) - never retrograde. */
    a = make_rcs_system();
    b = make_rcs_system();
    sha = system_active_ship(&a);
    shb = system_active_ship(&b);
    sha->rcs_mode = true;
    sha->rcs_cmd = v3(0, 0, 1);          /* +radial out (Shift) */
    sha->rcs_key[4] = true;
    system_integrate(&a, 0, T, false, NULL, NULL);
    system_integrate(&b, 0, T, false, NULL, NULL);
    dvv = v3_sub(a.bodies[1].vel, b.bodies[1].vel);
    check(fabs(v3_dot(dvv, RHAT) - A * T) < 1e-3,
          "rcs: Shift pushes radial-out, never retrograde (|dv| %.4f)",
          v3_len(dvv));
    system_free(&a);
    system_free(&b);

    /* Multi-axis (W + D): both thrusters fire -> |a| = A*sqrt(2). */
    a = make_rcs_system();
    b = make_rcs_system();
    sha = system_active_ship(&a);
    shb = system_active_ship(&b);
    sha->rcs_mode = true;
    sha->rcs_cmd = v3(1, 1, 0);          /* prograde + normal */
    system_integrate(&a, 0, T, false, NULL, NULL);
    system_integrate(&b, 0, T, false, NULL, NULL);
    dvv = v3_sub(a.bodies[1].vel, b.bodies[1].vel);
    check(fabs(v3_len(dvv) - A * sqrt(2.0) * T) < 2e-3,
          "rcs: two axes fire at once (|dv| %.4f, want %.4f)", v3_len(dvv),
          A * sqrt(2.0) * T);
    check(fabs((sha->dv_used - shb->dv_used) -
               A * sqrt(2.0) * T) < 2e-3,
          "rcs: multi-axis delta-v recorded");
    system_free(&a);
    system_free(&b);

    /* Opposite keys (W + S): the NET command is zero -> no thrust, but both
     * direction flags stay set (the HUD flashes both lights). */
    a = make_rcs_system();
    b = make_rcs_system();
    sha = system_active_ship(&a);
    shb = system_active_ship(&b);
    sha->rcs_mode = true;
    sha->rcs_cmd = v3(0, 0, 0);          /* W + S cancel */
    sha->rcs_key[0] = sha->rcs_key[1] = true;
    system_integrate(&a, 0, T, false, NULL, NULL);
    system_integrate(&b, 0, T, false, NULL, NULL);
    check(v3_dist(a.bodies[1].vel, b.bodies[1].vel) < 1e-6 &&
          fabs(sha->dv_used - shb->dv_used) < 1e-9,
          "rcs: opposite keys cancel the net thrust (both lights stay set)");
    system_free(&a);
    system_free(&b);

    /* Mode off: no RCS even with a command. */
    a = make_rcs_system();
    b = make_rcs_system();
    sha = system_active_ship(&a);
    shb = system_active_ship(&b);
    sha->rcs_mode = false;
    sha->rcs_cmd = v3(1, 0, 0);
    system_integrate(&a, 0, T, false, NULL, NULL);
    system_integrate(&b, 0, T, false, NULL, NULL);
    check(v3_dist(a.bodies[1].vel, b.bodies[1].vel) < 1e-6,
          "rcs: disabled outside RCS mode");
    system_free(&a);
    system_free(&b);
}

/* Attitude / SAS directions: every BURN_DIR resolves to the correct target
 * (prograde = +v, retrograde = -v, radial out = +r, radial in = -r, normal /
 * anti-normal = ±h) IN THE SHIP'S LOCAL ORBITAL FRAME around its parent body
 * - even when the burn-plot frame centre is a different body (the old
 * behaviour followed the burn-plot frame's velocity, so "prograde" pointed
 * along the heliocentric velocity dominated by Earth's orbit around the Sun
 * instead of the orbit-raising tangent).  Also verifies the reaction wheel
 * can actually rotate the nose 180° to RETROGRADE. */
static void test_attitude_directions(void) {
    const double R = 6.371e6, mu = 6.67430e-11 * 5.972e24;
    const double r = R + 4.0e5;              /* ship orbital radius around Earth */
    const double vc = sqrt(mu / r);          /* circular-orbit speed */
    const double AU = 1.5e11;
    const double v_e = sqrt(6.67430e-11 * 1.989e30 / AU);  /* Earth around Sun */
    System s;
    system_init(&s);
    s.count = 3;
    s.bodies = (Body *)calloc(3, sizeof(Body));
    snprintf(s.bodies[0].def.name, sizeof(s.bodies[0].def.name), "Sun");
    s.bodies[0].def.type = BODY_STAR;
    s.bodies[0].def.mass = 1.989e30;
    s.bodies[0].mass = 1.989e30;
    s.bodies[0].pos = v3(0, 0, 0);
    snprintf(s.bodies[1].def.name, sizeof(s.bodies[1].def.name), "Earth");
    s.bodies[1].def.type = BODY_PLANET;
    s.bodies[1].def.mass = 5.972e24;
    s.bodies[1].def.radius = R;
    s.bodies[1].mass = 5.972e24;
    s.bodies[1].pos = v3(AU, 0, 0);
    s.bodies[1].vel = v3(0, v_e, 0);
    snprintf(s.bodies[2].def.name, sizeof(s.bodies[2].def.name), "Ship");
    s.bodies[2].def.type = BODY_SHIP;
    s.bodies[2].def.mass = 6000.0;
    s.bodies[2].def.radius = 2.0;
    s.bodies[2].def.torque = 2000.0;   /* reaction wheel */
    s.bodies[2].mass = 6000.0;
    s.bodies[2].pos = v3(AU + r, 0, 0);
    /* The ship orbits Earth in the xz-plane (perpendicular to Earth's motion
     * around the Sun), so the Sun-relative velocity and the local tangent are
     * genuinely different directions - the test can tell the two apart. */
    s.bodies[2].vel = v3(0, v_e, vc);
    s.anchor = (Body *)malloc(sizeof(Body) * 3);
    memcpy(s.anchor, s.bodies, sizeof(Body) * 3);
    system_setup_ships(&s);

    ShipState *sh = system_active_ship(&s);
    /* The burn-plot frame centre is the SUN - it must be ignored: the A.S.S.
     * directions are always the ship's local orbital frame around its parent
     * (Earth, the nearest 10x-mass body). */
    sh->firing_center = 0;
    vec3 rel = v3_sub(s.bodies[2].pos, s.bodies[1].pos);
    vec3 rv = v3_sub(s.bodies[2].vel, s.bodies[1].vel);
    vec3 rhat = v3_norm(rel);
    vec3 vhat = v3_norm(rv);
    vec3 hhat = v3_norm(v3_cross(rel, rv));

    /* Sanity: the Sun-relative velocity is NOT the local tangent, so the
     * checks below really distinguish local-frame from burn-plot-frame. */
    vec3 sv = v3_norm(v3_sub(s.bodies[2].vel, s.bodies[0].vel));
    check(v3_dot(vhat, sv) < 0.5,
          "att: sun-relative velocity != local tangent (dot %.3f)",
          v3_dot(vhat, sv));

    vec3 tgt;
    sh->burn_direction = BURN_DIR_PROGRADE;
    check(system_attitude_resolve(&s, sh, &tgt) &&
          v3_dot(tgt, vhat) > 0.9999, "att: prograde = local velocity tangent");
    sh->burn_direction = BURN_DIR_RETROGRADE;
    check(system_attitude_resolve(&s, sh, &tgt) &&
          v3_dot(tgt, vhat) < -0.9999,
          "att: retrograde = -local velocity (opposite prograde)");
    sh->burn_direction = BURN_DIR_NORMAL;
    check(system_attitude_resolve(&s, sh, &tgt) &&
          v3_dot(tgt, hhat) > 0.9999, "att: normal = +orbit normal");
    sh->burn_direction = BURN_DIR_ANTINORMAL;
    check(system_attitude_resolve(&s, sh, &tgt) &&
          v3_dot(tgt, hhat) < -0.9999,
          "att: antinormal = -orbit normal (opposite normal)");
    sh->burn_direction = BURN_DIR_RADIAL_OUT;
    check(system_attitude_resolve(&s, sh, &tgt) &&
          v3_dot(tgt, rhat) > 0.9999, "att: radial out = +radius");
    sh->burn_direction = BURN_DIR_RADIAL_IN;
    check(system_attitude_resolve(&s, sh, &tgt) &&
          v3_dot(tgt, rhat) < -0.9999,
          "att: radial in = -radius (opposite radial out)");

    /* The maneuver node's T/N/B resolution must also default to the LOCAL
     * orbital frame: a "prograde" node (dv_tnb T=1000) whose burn-plot frame
     * is the HCI root (Sun, index 0 - the UI default) or unset (-1) must
     * resolve to the ship's local velocity tangent, NOT Earth's heliocentric
     * velocity (which would fire sideways and can crash a LEO ship). */
    {
        Manoeuvre mn;
        memset(&mn, 0, sizeof(mn));
        mn.dv_tnb = v3(1000, 0, 0);
        mn.firing_center = 0;        /* Sun HCI (the default frame) */
        resolve_manoeuvre_live(&s, &mn, 0.0);
        check(v3_dot(v3_norm(mn.dv), vhat) > 0.9999,
              "node: HCI-default prograde node resolves to local prograde "
              "(dot %.3f, dv %.0f,%.0f,%.0f)",
              v3_dot(v3_norm(mn.dv), vhat), mn.dv.x, mn.dv.y, mn.dv.z);
        mn.dv = v3(0, 0, 0);
        mn.firing_center = -1;       /* unset */
        resolve_manoeuvre_live(&s, &mn, 0.0);
        check(v3_dot(v3_norm(mn.dv), vhat) > 0.9999,
              "node: unset-frame prograde node resolves to local prograde "
              "(dot %.3f)", v3_dot(v3_norm(mn.dv), vhat));
    }

    /* The 180° flip: nose starts prograde; selecting RETROGRADE must turn the
     * ship all the way around (the old controller saw fwd × -fwd = 0 and did
     * nothing).  Then back to prograde. */
    system_set_attitude(&s, 2, s.bodies[2].vel, v3(0, 0, 1));
    sh->burn_direction = BURN_DIR_RETROGRADE;
    for (int i = 0; i < 500; i++) system_update_attitude(&s, 0.05);
    check(v3_dot(sh->att_fwd, vhat) < -0.9,
          "att: wheel flips the nose 180° to retrograde (dot %.3f)",
          v3_dot(sh->att_fwd, vhat));
    sh->burn_direction = BURN_DIR_PROGRADE;
    for (int i = 0; i < 500; i++) system_update_attitude(&s, 0.05);
    check(v3_dot(sh->att_fwd, vhat) > 0.9,
          "att: wheel flips the nose back to prograde (dot %.3f)",
          v3_dot(sh->att_fwd, vhat));

    system_free(&s);
}

/* Frame-centred speeds: for a ship in a circular EQUATORIAL orbit around
 * Earth, the xCI speed is the orbital speed and the xCxF speed is the same
 * velocity minus the surface co-rotation (v - omega*r), matching the
 * body-fixed frame the renderer uses. */
static void test_frame_ship_speeds(void) {
    const double R = 6.371e6, mu = 6.67430e-11 * 5.972e24;
    const double r = R + 4.0e5;
    const double omega = 2.0 * M_PI / 86164.0905;   /* Earth sidereal day */
    const double vc = sqrt(mu / r);
    System s;
    system_init(&s);
    s.count = 2;
    s.bodies = (Body *)calloc(2, sizeof(Body));
    snprintf(s.bodies[0].def.name, sizeof(s.bodies[0].def.name), "Earth");
    s.bodies[0].def.type = BODY_PLANET;
    s.bodies[0].def.mass = 5.972e24;
    s.bodies[0].def.radius = R;
    s.bodies[0].mass = s.bodies[0].def.mass;
    snprintf(s.bodies[1].def.name, sizeof(s.bodies[1].def.name), "Ship");
    s.bodies[1].def.type = BODY_SHIP;
    s.bodies[1].def.mass = 6000.0;
    s.bodies[1].mass = 6000.0;
    s.bodies[1].pos = v3(r, 0, 0);            /* equatorial, prograde */
    s.bodies[1].vel = v3(0, vc, 0);
    s.anchor = (Body *)malloc(sizeof(Body) * 2);
    memcpy(s.anchor, s.bodies, sizeof(Body) * 2);
    s.sim_time = 10000.0;

    double ci = 0.0, fix = 0.0;
    double expect = vc - omega * r;   /* prograde orbit minus co-rotation */
    Frame f;
    f.kind = FRAME_BCI;
    f.center_body = 0;
    check(frame_ship_speeds(&s, &f, 1, &ci, &fix), "speeds: BCI resolves");
    check(fabs(ci - vc) < 1e-6 * vc,
          "speeds: xCI = orbital speed (rel err %.2e)", (ci - vc) / vc);
    check(fabs(fix - expect) < 1e-6 * vc,
          "speeds: xCxF = orbital - surface spin even in an inertial frame "
          "(%.3f vs %.3f)", fix, expect);

    f.kind = FRAME_BODYFIXED;
    f.center_body = 0;
    check(frame_ship_speeds(&s, &f, 1, &ci, &fix),
          "speeds: BODYFIXED resolves");
    check(fabs(ci - vc) < 1e-6 * vc, "speeds: xCI unchanged in fixed frame");
    check(fabs(fix - expect) < 1e-6 * vc,
          "speeds: xCxF = orbital - surface spin (%.3f vs %.3f)", fix,
          expect);

    system_free(&s);
}

/* J2 (oblateness) gravity: the spherical-harmonic acceleration must match the
 * closed-form J2 expression, and a circular inclined LEO must precess its
 * ascending node at the secular rate Omega_dot = -1.5 * J2 * n * (R/p)^2 *
 * cos(i).  Builds a hand-made two-body system with a C̄20-only model so the
 * numbers are exact. */
static void test_j2_gravity(void) {
    const double R = 6.371e6;
    const double mu = 3.986004418e14;
    const double J2 = 1.08262668e-3;          /* unnormalized Earth J2 */
    const double C20 = -J2 / sqrt(5.0);       /* fully-normalized C̄20 */

    System s;
    system_init(&s);
    s.count = 2;
    s.bodies = (Body *)calloc(2, sizeof(Body));
    snprintf(s.bodies[0].def.name, sizeof(s.bodies[0].def.name), "Earth");
    s.bodies[0].def.type = BODY_PLANET;
    s.bodies[0].def.mass = 5.972e24;
    s.bodies[0].def.radius = R;
    s.bodies[0].def.gm = mu;
    s.bodies[0].mass = s.bodies[0].def.mass;
    /* A model with only the zonal C20 (pole = +z ecliptic). */
    GravityModel gm;
    memset(&gm, 0, sizeof(gm));
    gm.nmax = 2;
    gm.ref_radius = R;
    gm.pole[0] = 0.0;
    gm.pole[1] = 0.0;
    gm.pole[2] = 1.0;
    gm.C[0] = C20;   /* index 2*3/2 + 0 - 3 = 0 */
    s.bodies[0].def.grav = &gm;
    snprintf(s.bodies[1].def.name, sizeof(s.bodies[1].def.name), "Ship");
    s.bodies[1].def.type = BODY_SHIP;
    s.bodies[1].def.mass = 6000.0;
    s.bodies[1].mass = 6000.0;
    s.anchor = (Body *)malloc(sizeof(Body) * 2);
    memcpy(s.anchor, s.bodies, sizeof(Body) * 2);

    /* 1) Field magnitude at a point over the equator vs the analytic J2:
     *    a_J2,radial = -(3/2) J2 mu R^2 / r^4  (z=0). */
    {
        double r = R + 4.0e5;
        vec3 p = v3(r, 0, 0);
        vec3 a = system_harmonic_at(&s, 0, p, 0.0);
        double expect = -1.5 * J2 * mu * R * R / (r * r * r * r);
        check(v3_len(a) > 0.0 && fabs(a.x - expect) < 1e-6 * fabs(expect),
              "j2: harmonic acceleration at equator = -1.5 J2 mu R^2/r^4 "
              "(got %.4e, want %.4e)", a.x, expect);
        /* The harmonic term is purely radial at the equator. */
        check(fabs(a.y) < 1e-9 && fabs(a.z) < 1e-9,
              "j2: no transverse component at the equator");
    }

    /* 2) Precession of a circular inclined orbit.  Secular node rate:
     *    Omega_dot = -(3/2) J2 n (R/p)^2 cos i, p = a for circular. */
    {
        double a = R + 5.0e5, inc = 28.5 * M_PI / 180.0;
        double n = sqrt(mu / (a * a * a));
        double Omega_dot = -1.5 * J2 * n * (R / a) * (R / a) * cos(inc);
        /* Ship on a circular inclined orbit: node along +x. */
        vec3 h = v3(0, sin(inc), cos(inc));   /* h = r x v direction */
        vec3 x = v3(1, 0, 0);
        vec3 vdir = v3_norm(v3_cross(h, x));  /* prograde at the node */
        double vc = sqrt(mu / a);
        s.bodies[1].pos = v3(a, 0, 0);
        s.bodies[1].vel = v3_scale(vdir, vc);
        double t0 = 0.0, T = 2.0 * M_PI / n;
        double t1 = t0 + 30.0 * T;   /* 30 orbits */
        Trail tr[2];
        for (int i = 0; i < 2; i++) trail_init(&tr[i], 1 << 16);
        s.sim_time = t0;
        /* Initial RAAN (the ship starts on the node, r = a·x̂). */
        OrbitElements el0;
        orbit_elements(v3_sub(s.bodies[1].pos, s.bodies[0].pos),
                       v3_sub(s.bodies[1].vel, s.bodies[0].vel), mu, &el0);
        system_warp(&s, t1, tr);
        /* Measure the node drift: the change in RAAN after the integration. */
        vec3 rv = v3_sub(s.bodies[1].pos, s.bodies[0].pos);
        vec3 vv = v3_sub(s.bodies[1].vel, s.bodies[0].vel);
        OrbitElements el;
        orbit_elements(rv, vv, mu, &el);
        double dt = t1 - t0;
        double meas = el.raan - el0.raan;   /* change (unwrap near ±π) */
        double expect = Omega_dot * dt;
        while (meas - expect > M_PI) meas -= 2.0 * M_PI;
        while (meas - expect < -M_PI) meas += 2.0 * M_PI;
        check(fabs(meas - expect) < 0.05 * fabs(expect),
              "j2: RAAN precesses at the secular rate (got %.4f rad, want "
              "%.4f rad over %.1f days)",
              meas, expect, dt / 86400.0);
        for (int i = 0; i < 2; i++) trail_free(&tr[i]);
    }

    system_free(&s);
}
static void test_finite_burns(void) {
    const double r = 7.0e6, mu = 6.67430e-11 * 5.972e24;
    System s;
    system_init(&s);
    s.count = 2;
    s.bodies = (Body *)calloc(2, sizeof(Body));
    snprintf(s.bodies[0].def.name, sizeof(s.bodies[0].def.name), "Earth");
    s.bodies[0].def.type = BODY_PLANET;
    s.bodies[0].def.mass = 5.972e24;
    s.bodies[0].def.radius = 6.371e6;
    s.bodies[0].mass = s.bodies[0].def.mass;
    snprintf(s.bodies[1].def.name, sizeof(s.bodies[1].def.name), "Ship");
    s.bodies[1].def.type = BODY_SHIP;
    s.bodies[1].def.mass = 6000.0;      /* wet mass (dry 1000 + fuel 5000) */
    s.bodies[1].def.thrust = 8e5;       /* N */
    s.bodies[1].def.isp = 300.0;        /* s (reserved model parameter) */
    s.bodies[1].def.fuel_kg = 5000.0;
    s.bodies[1].mass = 6000.0;
    s.bodies[1].pos = v3(r, 0, 0);
    s.bodies[1].vel = v3(0, sqrt(mu / r), 0);
    s.anchor = (Body *)malloc(sizeof(Body) * 2);
    memcpy(s.anchor, s.bodies, sizeof(Body) * 2);
    system_setup_ships(&s);

    double thrust, isp, dry;
    check(system_ship_engine(&s, &thrust, &isp, &dry, NULL, NULL),
          "burn: engine detected");
    double m0 = s.bodies[1].mass;
    double acc = thrust / m0;
    double t_burn = system_burn_duration_centered(&s, 1000.0);
    check(fabs(t_burn - 1000.0 / acc) < 1e-6, "burn: duration = dv / a");

    /* Scheduled (centered) burn: +1000 m/s prograde at T+0.  The plan node's
     * HCI impulse is resolved from the live state by the integrator's
     * fallback (equatorial orbit: the tangent axis T is +y).  The mass never
     * changes and dv_used records the delivered impulse. */
    const double dv = 1000.0;
    FlightPlan *pl = plan_selected(&s);
    plan_insert_manoeuvre(pl, 0, 0.0, v3(dv, 0, 0), -1);   /* tangent: prograde */
    Trail tr[2];
    for (int i = 0; i < 2; i++) trail_init(&tr[i], 1 << 16);
    system_warp(&s, s.sim_time + 20.0, tr);
    check(fabs(s.bodies[1].mass - m0) < 1e-9,
          "burn: mass constant (unlimited fuel)");
    check(system_active_ship(&s)->burn_result == 1, "burn: result completed");
    check(pl->m[0].executed, "burn: maneuver consumed");
    check(fabs(system_active_ship(&s)->dv_used - dv) < 0.02 * dv,
          "burn: dv_used records the scheduled burn");
    double v_end = v3_len(s.bodies[1].vel), v0 = sqrt(mu / r);
    check(fabs((v_end - v0) - dv) < 0.02 * dv, "burn: prograde dv applied");
    double a_new = 1.0 / (2.0 / v3_len(s.bodies[1].pos) -
                          v_end * v_end / mu);
    check(a_new > 8.5e6, "burn: orbit grew (Ap rises)");
    int mono = 1;
    for (int i = 1; i < tr[1].count; i++)
        if (tr[1].t[i] <= tr[1].t[i - 1]) mono = 0;
    check(mono, "burn: trail times strictly increasing");
    for (int i = 0; i < 2; i++) trail_free(&tr[i]);

    /* Manual burn: throttle = 1, prograde, 3 s -> dv_used grows by a * t. */
    memcpy(s.bodies, s.anchor, sizeof(Body) * 2);
    s.sim_time = 0.0;
    system_active_ship(&s)->dv_used = 0.0;
    system_active_ship(&s)->firing_center = 0;              /* Earth-centred */
    /* SAS targets resolve in the burn-plot frame: with Earth as the centre,
     * prograde = tangential, radial-out along the radius, normal out of the
     * orbit plane (an equatorial orbit: the plane normal is +z, so normal is
     * +z and prograde is tangential in-plane). */
    vec3 rad = v3_norm(s.bodies[1].pos);      /* Earth sits at the origin */
    vec3 vh  = v3_norm(s.bodies[1].vel);
    vec3 tgt;
    ShipState *mash = system_active_ship(&s);
    mash->burn_direction = BURN_DIR_PROGRADE;
    check(system_attitude_resolve(&s, mash, &tgt) &&
          fabs(v3_dot(tgt, rad)) < 1e-9,
          "burn: prograde is tangential (firing frame)");
    mash->burn_direction = BURN_DIR_RADIAL_OUT;
    check(system_attitude_resolve(&s, mash, &tgt) &&
          fabs(v3_dot(tgt, rad) - 1.0) < 1e-9,
          "burn: radial-out is along the radius (firing frame)");
    mash->burn_direction = BURN_DIR_NORMAL;
    check(system_attitude_resolve(&s, mash, &tgt) &&
          fabs(v3_dot(tgt, rad)) < 1e-9 &&
          fabs(v3_dot(tgt, vh)) < 1e-9,
          "burn: normal is out of plane (firing frame)");
    mash->burn_direction = BURN_DIR_PROGRADE;
    system_active_ship(&s)->burn_direction = BURN_DIR_PROGRADE;
    system_active_ship(&s)->throttle = 1.0;
    system_start_manual_burn(&s);
    system_integrate(&s, s.sim_time, s.sim_time + 3.0, false, NULL, NULL);
    check(fabs(system_active_ship(&s)->dv_used - acc * 3.0) < 0.5,
          "burn: manual dv_used = a * t");
    check(fabs(s.bodies[1].mass - m0) < 1e-9,
          "burn: manual burn does not consume fuel");
    system_stop_manual_burn(&s);
    check(!system_active_ship(&s)->burning, "burn: manual stops on throttle cut");

    /* Unlimited firing: a long manual burn never runs out of fuel. */
    memcpy(s.bodies, s.anchor, sizeof(Body) * 2);
    s.sim_time = 0.0;
    system_active_ship(&s)->dv_used = 0.0;
    system_active_ship(&s)->throttle = 1.0;
    system_start_manual_burn(&s);
    system_warp(&s, s.sim_time + 1000.0, NULL);
    check(fabs(s.bodies[1].mass - m0) < 1e-9, "burn: mass constant after 1000 s");
    check(system_active_ship(&s)->burning, "burn: engine never runs out");
    check(system_active_ship(&s)->dv_used > acc * 990.0,
          "burn: dv_used keeps accumulating");

    /* Predictions never touch the live ship's dv_used. */
    memcpy(s.bodies, s.anchor, sizeof(Body) * 2);
    s.sim_time = 0.0;
    system_active_ship(&s)->dv_used = 0.0;
    plan_clear(plan_selected(&s));
    plan_insert_manoeuvre(plan_selected(&s), 0, 60.0, v3(0, dv, 0), -1);
    Prediction pred = {0};
    check(prediction_compute(&s, 86400.0, 86400.0, 86400.0, &pred, NULL),
          "burn: prediction compute");
    check(fabs(s.bodies[1].mass - m0) < 1e-9,
          "burn: prediction does not touch live fuel");
    check(fabs(system_active_ship(&s)->dv_used) < 1e-9,
          "burn: prediction does not record dv_used");
    prediction_free(&pred);

    /* Burn line (KSP-style per-frame refresh): ship-only re-integration
     * against the base cache, aligned grids, non-destructive. */
    plan_clear(plan_selected(&s));
    Prediction base = {0};
    check(prediction_compute(&s, 86400.0, 86400.0, 86400.0, &base, NULL),
          "burn line: base cache");
    system_active_ship(&s)->throttle = 1.0;
    system_active_ship(&s)->burn_direction = BURN_DIR_PROGRADE;
    system_start_manual_burn(&s);
    check(system_active_ship(&s)->burning, "burn line: manual burn active");
    Prediction line = {0};
    check(prediction_burn_line(&s, &base, 86400.0, &line),
          "burn line: fast refresh");
    check(line.unperturbed && line.unperturbed[1].count > 2,
          "burn line: ship trail recorded");
    check(line.unperturbed[0].count == line.unperturbed[1].count,
          "burn line: aligned grids");
    check(fabs(s.bodies[1].mass - m0) < 1e-9,
          "burn line: live fuel untouched");
    prediction_free(&base);
    prediction_free(&line);

    system_free(&s);
}

/* Atmosphere: drag, re-entry heating, overheat death and surface impact.
 * Uses a tiny two-body system (Earth + ship) so the physics is exact. */
static void test_atmosphere_drag_heat_crash(void) {
    const double R = 6.371e6, mu = 6.67430e-11 * 5.972e24;
    const double m0 = 6000.0;
    System s;
    system_init(&s);
    s.count = 2;
    s.bodies = (Body *)calloc(2, sizeof(Body));
    snprintf(s.bodies[0].def.name, sizeof(s.bodies[0].def.name), "Earth");
    s.bodies[0].def.type = BODY_PLANET;
    s.bodies[0].def.mass = 5.972e24;
    s.bodies[0].def.radius = R;
    s.bodies[0].def.atmo_density = 1.225;   /* sea-level rho0 (kg/m^3) */
    s.bodies[0].def.atmo_scale_h = 8500.0;
    s.bodies[0].mass = s.bodies[0].def.mass;
    snprintf(s.bodies[1].def.name, sizeof(s.bodies[1].def.name), "Ship");
    s.bodies[1].def.type = BODY_SHIP;
    s.bodies[1].def.mass = m0;
    s.bodies[1].def.radius = 2.0;
    s.bodies[1].def.max_skin_temp = 10000.0;   /* no death in the rise tests */
    s.bodies[1].mass = m0;
    s.bodies[1].pos = v3(R + 9.0e4, 0, 0);     /* 90 km: hot re-entry regime */
    s.bodies[1].vel = v3(0, sqrt(mu / (R + 9.0e4)), 0);
    s.anchor = (Body *)malloc(sizeof(Body) * 2);
    memcpy(s.anchor, s.bodies, sizeof(Body) * 2);
    system_setup_ships(&s);

    /* Local density helper matches the integrator's profile. */
    double rho0 = system_atmo_density_at(&s, s.bodies[1].pos);
    check(rho0 > 0.0 && rho0 < 1.225, "atmo: density profile at 90 km");
    /* In vacuum the density is zero.  Deep copy: System owns bodies/ships. */
    System svac = s;
    svac.bodies = (Body *)malloc(sizeof(Body) * 2);
    memcpy(svac.bodies, s.bodies, sizeof(Body) * 2);
    svac.ships = (ShipState *)malloc(sizeof(ShipState) * svac.n_ships);
    memcpy(svac.ships, s.ships, sizeof(ShipState) * svac.n_ships);
    svac.work = NULL;
    svac.work_n = 0;
    svac.anchor = NULL;
    svac.bodies[0].def.atmo_density = 0.0;
    svac.sim_time = 0.0;
    system_setup_ships(&svac);
    check(system_atmo_density_at(&svac, svac.bodies[1].pos) == 0.0,
          "atmo: no density without an atmosphere");

    /* Drag: the same state decelerates with the atmosphere and does not
     * without it. */
    const double v0 = v3_len(s.bodies[1].vel);
    system_integrate(&s, s.sim_time, s.sim_time + 300.0, false, NULL, NULL);
    system_integrate(&svac, svac.sim_time, svac.sim_time + 300.0, false,
                     NULL, NULL);
    double v_atmo = v3_len(s.bodies[1].vel);
    double v_vac  = v3_len(svac.bodies[1].vel);
    check(v_vac > v0 * 0.98, "atmo: orbit holds in vacuum");
    check(v_atmo < v_vac - 50.0,
          "atmo: drag decelerates the ship (atmo %.1f vs vac %.1f m/s)",
          v_atmo, v_vac);

    /* Heating: the skin temperature rose inside the atmosphere. */
    double temp_after = system_active_ship(&s)->skin_temp;
    check(temp_after > 500.0, "atmo: re-entry heats the skin (%.0f K)",
          temp_after);
    check(fabs(s.bodies[1].mass - m0) < 1e-9,
          "atmo: drag/heating does not consume fuel");

    /* Cooling: with the atmosphere gone the skin relaxes back toward ambient. */
    s.bodies[0].def.atmo_density = 0.0;
    double t_before_cool = system_active_ship(&s)->skin_temp;
    system_integrate(&s, s.sim_time, s.sim_time + 900.0, false, NULL, NULL);
    double t_after_cool = system_active_ship(&s)->skin_temp;
    check(t_after_cool < t_before_cool - 50.0 &&
          t_after_cool < SHIP_SKIN_TEMP_START + 100.0,
          "atmo: skin cools toward ambient in vacuum (%.0f -> %.0f K)",
          t_before_cool, t_after_cool);

    /* Overheat death: a low max_skin_temp lets the re-entry melt the vessel,
     * halting the integration exactly at the melt point. */
    {
        System so = s;
        so.bodies = (Body *)malloc(sizeof(Body) * 2);
        memcpy(so.bodies, s.anchor, sizeof(Body) * 2);   /* fresh 90 km state */
        so.ships = (ShipState *)malloc(sizeof(ShipState) * so.n_ships);
        memcpy(so.ships, s.ships, sizeof(ShipState) * so.n_ships);
        so.work = NULL;
        so.work_n = 0;
        so.anchor = NULL;
        so.bodies[0].def.atmo_density = 1.225;
        so.bodies[1].def.max_skin_temp = 1200.0;
        so.bodies[1].mass = m0;
        so.sim_time = 0.0;
        system_setup_ships(&so);
        system_integrate(&so, 0.0, 600.0, false, NULL, NULL);
        ShipState *sho = system_active_ship(&so);
        check(system_ship_dead(&so, sho), "atmo: overheat death triggered");
        check(!sho->crashed, "atmo: overheat is not a crash");
        check(sho->skin_temp >= 1199.0,
              "atmo: skin parked at the lethal limit (%.0f K)", sho->skin_temp);
        check(so.sim_time < 600.0, "atmo: integration halted at the melt time");
        check(system_any_ship_dead(&so), "atmo: system_any_ship_dead sees it");
        system_free(&so);
    }

    /* Crash: a ship diving into the body is parked exactly on the surface. */
    {
        System sc = s;
        sc.bodies = (Body *)malloc(sizeof(Body) * 2);
        memcpy(sc.bodies, s.anchor, sizeof(Body) * 2);
        sc.ships = (ShipState *)malloc(sizeof(ShipState) * sc.n_ships);
        memcpy(sc.ships, s.ships, sizeof(ShipState) * sc.n_ships);
        sc.work = NULL;
        sc.work_n = 0;
        sc.anchor = NULL;
        sc.bodies[0].def.atmo_density = 0.0;   /* no drag: clean impact */
        sc.bodies[1].pos = v3(R + 2.0e5, 0, 0);
        sc.bodies[1].vel = v3(0, -1000.0, 0);
        sc.bodies[1].def.max_skin_temp = 10000.0;
        sc.bodies[1].mass = m0;
        sc.sim_time = 0.0;
        system_setup_ships(&sc);
        system_integrate(&sc, 0.0, 4000.0, false, NULL, NULL);
        ShipState *shc = system_active_ship(&sc);
        check(shc->crashed, "crash: surface impact detected");
        check(system_ship_dead(&sc, shc), "crash: dead after impact");
        check(sc.sim_time < 4000.0, "crash: integration halted at impact");
        double dist = v3_len(sc.bodies[1].pos);
        check(fabs(dist - (R + 2.0)) < 100.0,
              "crash: ship parked on the surface (%.0f m)", dist - R);
        check(fabs(system_active_ship(&sc)->dv_used) < 1e-9,
              "crash: no burn, no dv_used");
        system_free(&sc);
    }

    system_free(&svac);
    system_free(&s);
}

/* Multi-manoeuvre flight plan: two burns in one plan are resolved and
 * integrated into a single index-aligned plan trail, the live sim executes
 * both nodes during one warp (with exact Tsiolkovsky mass bookkeeping across
 * the two burns), and the achieved end state matches the plan trail. */
static void test_flight_plan(void) {
    const double r = 7.0e6, mu = 6.67430e-11 * 5.972e24;
    System s;
    system_init(&s);
    s.count = 2;
    s.bodies = (Body *)calloc(2, sizeof(Body));
    snprintf(s.bodies[0].def.name, sizeof(s.bodies[0].def.name), "Earth");
    s.bodies[0].def.type = BODY_PLANET;
    s.bodies[0].def.mass = 5.972e24;
    s.bodies[0].def.radius = 6.371e6;
    s.bodies[0].mass = s.bodies[0].def.mass;
    snprintf(s.bodies[1].def.name, sizeof(s.bodies[1].def.name), "Ship");
    s.bodies[1].def.type = BODY_SHIP;
    s.bodies[1].def.mass = 6000.0;
    s.bodies[1].def.thrust = 8e5;
    s.bodies[1].def.isp = 300.0;
    s.bodies[1].def.fuel_kg = 5000.0;
    s.bodies[1].mass = 6000.0;
    s.bodies[1].pos = v3(r, 0, 0);
    s.bodies[1].vel = v3(0, sqrt(mu / r), 0);
    s.anchor = (Body *)malloc(sizeof(Body) * 2);
    memcpy(s.anchor, s.bodies, sizeof(Body) * 2);
    system_setup_ships(&s);

    /* Two nodes: +1000 m/s prograde now, +500 m/s prograde an hour later. */
    FlightPlan *pl = plan_selected(&s);
    plan_insert_manoeuvre(pl, 0, 0.0, v3(1000.0, 0, 0), -1);
    plan_insert_manoeuvre(pl, 1, 3600.0, v3(500.0, 0, 0), -1);
    check(pl->n == 2 && plan_count_unexecuted(pl) == 2,
          "plan: two unexecuted nodes");

    /* Prediction resolves both nodes and builds the plan trail. */
    Prediction pred = {0};
    check(prediction_compute(&s, 86400.0, 86400.0, 86400.0, &pred, NULL),
          "plan: prediction compute");
    check(pred.has_maneuver && pred.plan_n == 2,
          "plan: both nodes in the prediction");
    check(v3_len(pl->m[0].dv) > 990.0 && v3_len(pl->m[1].dv) > 490.0,
          "plan: both nodes resolved to HCI impulses");
    check(pred.perturbed && pred.perturbed[1].count > 2,
          "plan: plan trail recorded");
    /* The plan trail diverges from the coasting path after burn 1. */
    vec3 plan_at, coast_at;
    check(trail_position_at(&pred.perturbed[1], 1800.0, &plan_at) &&
          trail_position_at(&pred.unperturbed[1], 1800.0, &coast_at),
          "plan: trail sample at mid");
    check(v3_dist(plan_at, coast_at) > 1.0,
          "plan: trail diverges from coast after burn 1");
    /* Per-coast analysis caches are filled (feed the optimizer + panel). */
    check(pl->coast_pe_r[1] > 0.0, "plan: coast 1 periapsis analysed");
    check(!isnan(pl->coast_inc[1]) && pl->coast_inc[1] >= 0.0,
          "plan: coast 1 inclination analysed");
    check(pred.perturbed[0].count == pred.perturbed[1].count,
          "plan: plan trail index-aligned across bodies");

    /* Live execution of the whole plan: warp through both nodes.  The mass
     * stays at the wet mass (unlimited propellant) and the recorded dv_used
     * equals the sum of the two planned burns; the final ship state must
     * match the plan trail (the live sim burns along the same resolved
     * impulses). */
    system_warp(&s, 7200.0, NULL);
    check(fabs(s.bodies[1].mass - 6000.0) < 1e-9,
          "plan: mass constant across both burns");
    check(pl->m[0].executed && pl->m[1].executed,
          "plan: both nodes executed by the warp");
    check(system_active_ship(&s)->burn_result == 1, "plan: burn completed cleanly");
    check(fabs(system_active_ship(&s)->dv_used - 1500.0) < 20.0,
          "plan: dv_used records both burns");
    vec3 pred_end;
    check(trail_position_at(&pred.perturbed[1], 7200.0, &pred_end),
          "plan: plan-trail endpoint");
    check(v3_dist(s.bodies[1].pos, pred_end) < 1e4,
          "plan: live end state matches the plan trail");

    /* Executed nodes stay in the plan (reference-style history); REBASE
     * (plan_clear) starts a fresh plan from the live state. */
    check(pl->n == 2 && plan_count_unexecuted(pl) == 0,
          "plan: executed nodes kept as history");
    plan_clear(pl);
    check(pl->n == 0, "plan: clear drops all nodes");

    prediction_free(&pred);
    system_free(&s);
}

/* Flight-plan optimizer: coordinate descent over a node's (time, T, N, B)
 * to hit a target periapsis altitude of the coast that follows it.  Ship in
 * LEO with a prograde raise burn at T+0, then a second prograde burn near the
 * new orbit's apocentre; the optimizer scales the second burn so the
 * resulting orbit's periapsis lands on the target altitude. */
static void test_optimizer(void) {
    const double r = 7.0e6, mu = 6.67430e-11 * 5.972e24;
    System s;
    system_init(&s);
    s.count = 2;
    s.bodies = (Body *)calloc(2, sizeof(Body));
    snprintf(s.bodies[0].def.name, sizeof(s.bodies[0].def.name), "Earth");
    s.bodies[0].def.type = BODY_PLANET;
    s.bodies[0].def.mass = 5.972e24;
    s.bodies[0].def.radius = 6.371e6;
    s.bodies[0].mass = s.bodies[0].def.mass;
    snprintf(s.bodies[1].def.name, sizeof(s.bodies[1].def.name), "Ship");
    s.bodies[1].def.type = BODY_SHIP;
    s.bodies[1].def.mass = 6000.0;
    s.bodies[1].def.thrust = 8e5;
    s.bodies[1].def.isp = 300.0;
    s.bodies[1].def.fuel_kg = 5000.0;
    s.bodies[1].mass = 6000.0;
    s.bodies[1].pos = v3(r, 0, 0);
    s.bodies[1].vel = v3(0, sqrt(mu / r), 0);
    s.anchor = (Body *)malloc(sizeof(Body) * 2);
    memcpy(s.anchor, s.bodies, sizeof(Body) * 2);
    system_setup_ships(&s);

    FlightPlan *pl = plan_selected(&s);
    plan_insert_manoeuvre(pl, 0, 0.0, v3(500.0, 0, 0), -1);
    /* Apocentre of the +500 m/s orbit: a ~2 r, e ~ 0.14 ellipse, so the
     * apocentre comes about half a period after the burn. */
    double a0 = 1.0 / (2.0 / r - (sqrt(mu / r) + 500.0) *
                       (sqrt(mu / r) + 500.0) / mu);
    double t_ap = 0.5 * 2.0 * M_PI * sqrt(a0 * a0 * a0 / mu);
    plan_insert_manoeuvre(pl, 1, t_ap, v3(400.0, 0, 0), -1);

    /* Target: periapsis altitude 800 km above the LEO orbit (r_pe = 7.8e6). */
    double target_alt = 1.429e6;   /* above Earth's 6.371e6 surface: r_pe 7.8e6 */
    double progress = 0.0;
    bool ok = plan_optimize(&s, 1, 0, 6.371e6 + target_alt, -1, NULL, &progress);
    check(ok, "opt: optimizer ran");
    check(progress >= 0.999, "opt: progress completed");
    check(fabs(pl->m[1].dv_tnb.x - 400.0) > 1.0 ||
          fabs(pl->m[1].dv_tnb.y) > 1.0 || fabs(pl->m[1].dv_tnb.z) > 1.0,
          "opt: node was adjusted");

    /* Re-run the plan analysis on the optimised node: the coast after node 1
     * must reach the target periapsis. */
    Prediction pred = {0};
    check(prediction_compute(&s, 30.0 * 86400.0, 30.0 * 86400.0, 30.0 * 86400.0, &pred, NULL),
          "opt: recompute after optimize");
    double pe_r = pl->coast_pe_r[2];
    check(pe_r > 0.0, "opt: coast 2 analysed");
    if (pe_r > 0.0)
        check(fabs(pe_r - (6.371e6 + target_alt)) < 0.03 * (6.371e6 + target_alt),
              "opt: achieved periapsis altitude near the target");
    prediction_free(&pred);
    system_free(&s);
}

/* Curvature-aware adaptive trail thinning: keeps trails index-aligned
 * (shared time grid), bounds the count by cap, and preserves the trajectory
 * shape within the per-body tolerance. */
static void test_trail_thinning(void) {
    const int n = 4000, cap = 2048;
    const double R = 1e6;   /* ship: circular orbit */
    const double PI2 = 2.0 * acos(-1.0);
    Trail tr[2];
    trail_init(&tr[0], n);     /* build roomy (trail_append never thins) */
    trail_init(&tr[1], n);
    for (int i = 0; i < n; i++) {
        double th = PI2 * 2.0 * (double)i / (double)n;   /* two orbits */
        trail_append(&tr[0], v3(R * cos(th), R * sin(th), 0.0), (double)i);
        trail_append(&tr[1], v3(1e7 * (double)i / (double)n, 0.0, 0.0),
                     (double)i);
    }
    tr[0].cap = tr[1].cap = cap;   /* now impose the budget we test */
    double tau[2] = {50.0, 1e12};   /* ship tight, planet loose */
    trail_thin_adaptive(tr, 2, tau);

    const int c = tr[0].count;
    check(tr[1].count == c, "thin: shared time grid (equal counts)");
    check(c <= cap, "thin: count bounded by cap");
    check(c >= 2 && tr[0].t[0] == 0.0 && tr[0].t[c - 1] == (double)(n - 1),
          "thin: endpoints preserved");
    int mono = 1, aligned = 1;
    for (int i = 1; i < c; i++) {
        if (tr[0].t[i] <= tr[0].t[i - 1]) mono = 0;
        if (tr[0].t[i] != tr[1].t[i]) aligned = 0;
    }
    check(mono, "thin: times strictly increasing");
    check(aligned, "thin: time grids identical across trails");

    /* Ship: every kept point within the sampling sagitta (~1 m) + tolerance
     * of the true circle. */
    double maxdev = 0.0;
    for (int i = 0; i < c; i++) {
        double dev = fabs(v3_len(tr[0].p[i]) - R);
        if (dev > maxdev) maxdev = dev;
    }
    check(maxdev < 60.0, "thin: circle preserved within tolerance");

    /* Planet: kept points all lie on the line. */
    int online = 1;
    for (int i = 0; i < c; i++)
        if (fabs(tr[1].p[i].y) > 1e-6 || fabs(tr[1].p[i].z) > 1e-6) online = 0;
    check(online, "thin: straight trail stays straight");

    trail_free(&tr[0]);
    trail_free(&tr[1]);
}


/* Prediction trail truncation at ground contact: a launch arc (pad up,
 * apoapsis, back down to the surface) must end at the impact point, not ride
 * the ground; an orbiting ship must be left untouched. */
static void test_ground_truncation(void) {
    const double R = 6371000.0;
    System sys;
    system_init(&sys);
    sys.count = 2;
    sys.bodies = (Body *)calloc(2, sizeof(Body));
    strcpy(sys.bodies[0].def.name, "Earth");
    sys.bodies[0].def.type = BODY_PLANET;
    sys.bodies[0].def.radius = R;
    strcpy(sys.bodies[1].def.name, "Ship");
    sys.bodies[1].def.type = BODY_SHIP;
    sys.bodies[1].def.radius = 2.0;
    Trail tr[2];
    trail_init(&tr[0], 16);
    trail_init(&tr[1], 16);

    /* Launch arc: pad (0 m), climb, apoapsis, fall back, impact (the ship
     * centre at radius R + 2, exactly how the ground clamp pins it), then
     * two ground-ride samples.  Altitudes in metres. */
    const double alt[] = {0.0, 100.0, 4e5, 6e5, 3e5, 2.0, 2.0, 2.0};
    const int n_alt = 8;
    for (int i = 0; i < n_alt; i++) {
        trail_append(&tr[0], v3(0, 0, 0), (double)i * 10.0);   /* Earth fixed */
        trail_append(&tr[1], v3(0, R + alt[i], 0), (double)i * 10.0);
    }
    trail_truncate_at_ground(&sys, tr, 2, NULL);
    check(tr[1].count == 6, "truncate: launch arc ends at the impact point");
    check(fabs(v3_len(tr[1].p[tr[1].count - 1]) - (R + 2.0)) < 1.0,
          "truncate: last point sits on the surface");
    check(tr[0].count == n_alt, "truncate: other trails keep full length");
    int aligned = tr[0].count >= tr[1].count;
    for (int i = 1; i < tr[1].count && aligned; i++)
        if (tr[0].t[i] != tr[1].t[i]) aligned = 0;
    check(aligned, "truncate: shared prefix stays time-aligned");
    trail_free(&tr[0]);
    trail_free(&tr[1]);

    /* Sub-orbital descent from orbit: impacts and stops. */
    Trail s0[2];
    trail_init(&s0[0], 16);
    trail_init(&s0[1], 16);
    const double alt2[] = {4e5, 3e5, 2e5, 1e5, 0.0, 0.0, 0.0};
    for (int i = 0; i < 7; i++) {
        trail_append(&s0[0], v3(0, 0, 0), (double)i * 10.0);
        trail_append(&s0[1], v3(0, R + alt2[i], 0), (double)i * 10.0);
    }
    trail_truncate_at_ground(&sys, s0, 2, NULL);
    check(s0[1].count == 5, "truncate: suborbital descent stops at impact");
    trail_free(&s0[0]);
    trail_free(&s0[1]);

    /* Stable orbit: no truncation at all. */
    Trail o0[2];
    trail_init(&o0[0], 16);
    trail_init(&o0[1], 16);
    for (int i = 0; i < 6; i++) {
        trail_append(&o0[0], v3(0, 0, 0), (double)i * 10.0);
        trail_append(&o0[1], v3(R + 4e5, 0, 0), (double)i * 10.0);
    }
    trail_truncate_at_ground(&sys, o0, 2, NULL);
    check(o0[1].count == 6, "truncate: orbit untouched");
    trail_free(&o0[0]);
    trail_free(&o0[1]);

    system_free(&sys);
}


int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "config/solar_system.json";
    System sys;
    ViewConfig view;
    if (!config_load(path, &sys, &view)) return 1;

    /* Mixed mode: open the kernel set when the config has ephemeris bodies and
     * refresh them (and the t=0 anchor) so they are at their real positions,
     * exactly like the game does. */
    SpkSet spk;
    bool need_ephem = false;
    for (int i = 0; i < sys.count; i++)
        if (sys.bodies[i].def.ephemeris) { need_ephem = true; break; }
    if (need_ephem) {
        if (!system_ephemeris_open(&sys, &spk)) return 1;
        system_refresh_ephemeris(&sys);
    }

    int earth = body_index(&sys, "Earth");
    int ship = body_index(&sys, "Ship");
    if (earth < 0 || ship < 0) {
        fprintf(stderr, "test: Earth/Ship not found\n");
        return 1;
    }

    /* The config ship snapshot is a legacy interplanetary state (the game
     * never uses it raw - the launch screen replaces it with a circular
     * LEO).  With collision physics a suborbital snapshot would crash into
     * Earth on the first step, so park the test ship in a stable circular
     * LEO around Earth for the long integrations below. */
    {
        vec3 r = v3_sub(sys.bodies[ship].pos, sys.bodies[earth].pos);
        vec3 vrel = v3_sub(sys.bodies[ship].vel, sys.bodies[earth].vel);
        double r_orb = sys.bodies[earth].def.radius + 4.0e5;
        vec3 rhat = v3_len(r) > 1e-9 ? v3_norm(r) : v3(1, 0, 0);
        vec3 h = v3_cross(r, vrel);
        vec3 t = v3_len(h) > 1e-9 ? v3_norm(v3_cross(h, rhat))
                                  : v3_norm(v3_cross(v3(0, 0, 1), rhat));
        double vc = sqrt(system_body_mu(&sys, earth) / r_orb);
        sys.bodies[ship].pos = v3_add(sys.bodies[earth].pos,
                                      v3_scale(rhat, r_orb));
        sys.bodies[ship].vel = v3_add(sys.bodies[earth].vel,
                                      v3_scale(t, vc));
        memcpy(sys.anchor, sys.bodies, sizeof(Body) * (size_t)sys.count);
        system_setup_ships(&sys);
    }

    /* Two-body energy conservation: a config-independent integrator check.
     * (The full config's total energy is NOT conserved in the mixed mode:
     * the kernel-driven planets move along a prescribed ephemeris, so their
     * mutual potential changes without the integrator acting on them.) */
    {
        System two;
        system_init(&two);
        two.count = 2;
        two.bodies = (Body *)calloc(2, sizeof(Body));
        double a = 149.598e9;                    /* 1 AU circular orbit */
        double mu = two.G * sys.bodies[earth].def.mass;
        double vc = sqrt(mu / a);
        two.bodies[0].def.mass = sys.bodies[earth].def.mass;
        two.bodies[0].mass = two.bodies[0].def.mass;
        two.bodies[1].def.mass = 1.0;            /* test particle */
        two.bodies[1].mass = two.bodies[1].def.mass;
        two.bodies[1].pos = v3(a, 0, 0);
        two.bodies[1].vel = v3(0, vc, 0);
        double e0 = system_energy(&two);
        system_integrate(&two, 0.0, 365.0 * 86400.0, false, NULL, NULL);
        double e1 = system_energy(&two);
        double dE = fabs((e1 - e0) / e0);
        printf("2-body 1-year energy drift: %.3e\n", dE);
        check(dE < 1e-7, "energy conserved (|dE/E| < 1e-7)");
        system_free(&two);
    }

    /* Mixed-mode 1-year integration: with 11 kernel-driven planets plus the
     * integrated moons and ship, the full-system energy is not a conserved
     * quantity (the planets follow a prescribed ephemeris).  Instead check
     * the simulated bodies stay bound: the ship must remain near Earth. */
    clock_t t0 = clock();
    system_integrate(&sys, 0.0, 365.0 * 86400.0, false, NULL, NULL);
    clock_t t1 = clock();
    double dt_sec = (double)(t1 - t0) / CLOCKS_PER_SEC;
    double ship_earth = v3_dist(sys.bodies[ship].pos, sys.bodies[earth].pos);
    printf("1-year mixed integration took %.2fs\n", dt_sec);
    printf("ship-Earth distance after 1 year: %.3e m (0.01 AU = %.3e m)\n",
           ship_earth, 0.01 * 149.598e9);
    check(ship_earth < 0.01 * 149.598e9,
          "ship still bound to Earth after 1 year (mixed mode)");

    /* Impulse maneuver test: rewind to t=0, schedule +100 m/s in +x at +5
     * days. Compare the ship's velocity at burn time with and without the
     * impulse applied — the difference must be exactly dv.  The engine is
     * zeroed here so this exercises the legacy INSTANT impulse path (ships
     * with an engine get the finite burn, tested separately). */
    memcpy(sys.bodies, sys.anchor, sizeof(Body) * sys.count);
    sys.sim_time = 0.0;
    sys.bodies[ship].def.thrust = 0.0;   /* no engine: instant impulse */
    sys.bodies[ship].def.isp = 0.0;

    double burn_t = 5.0 * 86400.0;
    vec3 dv = v3(100.0, 0.0, 0.0);

    System ref = sys; /* shallow copy; only bodies are deep-copied below */
    ref.bodies = (Body *)malloc(sizeof(Body) * sys.count);
    memcpy(ref.bodies, sys.bodies, sizeof(Body) * sys.count);
    system_integrate(&ref, 0.0, burn_t, false, NULL, NULL);
    vec3 v_ref = ref.bodies[ship].vel;

    FlightPlan *pl = plan_selected(&sys);
    plan_clear(pl);
    plan_insert_manoeuvre(pl, 0, burn_t, dv, -1);
    pl->m[0].dv = dv;   /* pre-resolved HCI impulse (no engine / no worker) */
    system_integrate(&sys, 0.0, burn_t, true, NULL, NULL);
    vec3 dvel = v3_sub(sys.bodies[ship].vel, v_ref);
    check(fabs(v3_len(dvel) - 100.0) < 1e-3, "impulse adds exactly 100 m/s at burn time");
    check(pl->m[0].executed, "maneuver consumed after burn");
    free(ref.bodies);

    /* --- Reference-frame tests --- */
    int si = body_index(&sys, "Sun");
    int ei = body_index(&sys, "Earth");
    int mi = body_index(&sys, "Moon");
    int ship_i = body_index(&sys, "Ship");
    if (si < 0 || ei < 0 || mi < 0) {
        check(false, "frame test bodies present");
        return 1;
    }

    Frame hci = {FRAME_HCI, 0, 0, 0, 0, 0};
    Frame eci = {FRAME_BCI, ei, 0, 0, 0, 0};
    FrameData fd;
    check(frame_data_init(&fd, &hci, &sys, NULL), "HCI frame data");
    frame_data_free(&fd);
    check(frame_data_init(&fd, &eci, &sys, NULL), "ECI frame data");
    vec3 earth_origin = frame_apply(&fd, &sys, sys.bodies[ei].pos);
    check(v3_len(earth_origin) < 1.0, "ECI: Earth at origin");
    vec3 s0 = frame_apply(&fd, &sys, sys.bodies[si].pos);
    vec3 expect = v3_sub(sys.bodies[si].pos, sys.bodies[ei].pos);
    check(v3_dist(s0, expect) < 1.0, "ECI: Sun offset = Sun - Earth");
    double d_world = v3_dist(sys.bodies[ei].pos, sys.bodies[mi].pos);
    double d_frame = v3_dist(frame_apply(&fd, &sys, sys.bodies[ei].pos),
                             frame_apply(&fd, &sys, sys.bodies[mi].pos));
    check(fabs(d_world - d_frame) < 1.0, "ECI: distances preserved (translation)");
    frame_data_free(&fd);

    char fname[64];
    frame_name(&hci, &sys, fname, sizeof(fname));
    check(strstr(fname, "HCI") != NULL, "HCI frame name");
    frame_name(&eci, &sys, fname, sizeof(fname));
    check(strstr(fname, "ECI") != NULL && strstr(fname, "Earth") != NULL, "ECI frame name");

    /* Index-aligned trail transform: two trails pushed at the same times. */
    Trail tarr[2];
    trail_init(&tarr[0], 8);
    trail_init(&tarr[1], 8);
    for (int k = 0; k < 4; k++) {
        trail_push(&tarr[0], v3(k * 100.0, 0.0, 0.0), k);
        trail_push(&tarr[1], v3(k * 100.0 + 50.0, 10.0, 0.0), k);
    }
    Frame fbc = {FRAME_BCI, 0, 0, 0, 0, 0};
    int ok_trail = 1;
    frame_data_init(&fd, &fbc, &sys, tarr);
    for (int k = 0; k < 4; k++) {
        vec3 p = frame_apply_trail(&fd, tarr, 1, k); /* body 1 minus body 0 */
        if (fabs(p.x - 50.0) > 1e-9 || fabs(p.y - 10.0) > 1e-9) ok_trail = 0;
    }
    /* frame_apply_time: body 0 at t=1.5 is at x=150 -> offset -150. */
    vec3 pt = frame_apply_time(&fd, tarr, v3(0, 0, 0), 1.5);
    if (fabs(pt.x + 150.0) > 1e-9) ok_trail = 0;
    /* HCI is a pass-through. */
    frame_data_init(&fd, &hci, &sys, tarr);
    vec3 ph = frame_apply_trail(&fd, tarr, 1, 2);
    if (fabs(ph.x - 250.0) > 1e-9) ok_trail = 0;
    trail_free(&tarr[0]);
    trail_free(&tarr[1]);
    frame_data_free(&fd);
    check(ok_trail, "trail frame transform (index-aligned)");

    /* --- Orbital frame: parent heuristic + orbit flattening --- */
    Frame orb_moon = {FRAME_ORBITAL, 0, mi, 0, 0, 0};
    frame_name(&orb_moon, &sys, fname, sizeof(fname));
    check(strstr(fname, "Moon") != NULL && strstr(fname, "Earth") != NULL,
          "ORB: Moon's parent is Earth");
    Frame orb_earth = {FRAME_ORBITAL, 0, ei, 0, 0, 0};
    frame_name(&orb_earth, &sys, fname, sizeof(fname));
    check(strstr(fname, "Earth") != NULL && strstr(fname, "Sun") != NULL,
          "ORB: Earth's parent is Sun");
    if (ship_i >= 0) {
        Frame orb_ship = {FRAME_ORBITAL, 0, ship_i, 0, 0, 0};
        frame_name(&orb_ship, &sys, fname, sizeof(fname));
        check(strstr(fname, "Ship") != NULL && strstr(fname, "Earth") != NULL,
              "ORB: Ship's parent is Earth");
    }
    check(frame_data_init(&fd, &orb_moon, &sys, NULL), "ORB: Moon frame data");
    vec3 moon_fp = frame_apply(&fd, &sys, sys.bodies[mi].pos);
    vec3 parent_fp = frame_apply(&fd, &sys, sys.bodies[ei].pos);
    double d_me = v3_dist(sys.bodies[mi].pos, sys.bodies[ei].pos);
    check(fabs(moon_fp.z) < 1e-3 * v3_len(moon_fp) + 1.0,
          "ORB: Moon's orbit flattened (z~0)");
    check(fabs(v3_dist(moon_fp, parent_fp) - d_me) < 1e-3 * d_me,
          "ORB: distances preserved (rotation)");
    frame_data_free(&fd);

    /* --- Body-fixed (xCxF) frames: body-centred, rotating with the spin --- */
    {
        char fname3[64];
        /* The Sun's fixed frame spins about its REAL pole (cfg RA/Dec - the
         * gravity model carries it) with the prime-meridian phase th0.  The
         * checks below are axis-agnostic: they compare against the analytic
         * rotating transform built from the frame's own basis + rate, so they
         * hold for any tilt / W0. */
        Frame fx = {FRAME_BODYFIXED, si, 0, 0, 0, 0};
        frame_name(&fx, &sys, fname3, sizeof(fname3));
        check(strstr(fname3, "SC") != NULL && strstr(fname3, "Sun") != NULL &&
              strstr(fname3, "Fixed") != NULL, "Sun-fixed frame name");
        double T_sun = 25.38 * 86400.0;
        double saved_time = sys.sim_time;
        sys.sim_time = 0.0;
        check(frame_data_init(&fd, &fx, &sys, NULL), "Sun-fixed frame data");
        vec3 origin = frame_apply(&fd, &sys, sys.bodies[si].pos);
        check(v3_len(origin) < 1.0, "Sun-fixed: Sun at origin");
        vec3 p = v3_add(sys.bodies[si].pos, v3(1e6, 0, 0));
        vec3 fp0 = frame_apply(&fd, &sys, p);
        /* Expected: b = (rx·rel, ry·rel, rz·rel); R(-th0). */
        {
            vec3 rel = v3_sub(p, sys.bodies[si].pos);
            double bx = v3_dot(fd.rx, rel), by = v3_dot(fd.ry, rel);
            double bz = v3_dot(fd.rz, rel);
            double c0 = cos(fd.th0), s0 = sin(fd.th0);
            vec3 exp0 = v3(c0 * bx + s0 * by, -s0 * bx + c0 * by, bz);
            check(v3_dist(fp0, exp0) < 1.0 &&
                      fabs(v3_len(fp0) - 1e6) < 1.0,
                  "Sun-fixed: t=0 matches the rotating transform "
                  "(|fp0|=%.1f)", v3_len(fp0));
        }
        sys.sim_time = T_sun / 4.0;
        vec3 fp1 = frame_apply(&fd, &sys, p);
        {
            vec3 rel = v3_sub(p, sys.bodies[si].pos);
            double bx = v3_dot(fd.rx, rel), by = v3_dot(fd.ry, rel);
            double bz = v3_dot(fd.rz, rel);
            double th1 = fd.th0 + fd.spin_omega * (T_sun / 4.0);
            double c1 = cos(th1), s1 = sin(th1);
            vec3 exp1 = v3(c1 * bx + s1 * by, -s1 * bx + c1 * by, bz);
            check(v3_dist(fp1, exp1) < 1.0 &&
                      fabs(v3_len(fp1) - 1e6) < 1.0,
                  "Sun-fixed: rotates through -90 deg (real pole) "
                  "(|fp1|=%.1f)", v3_len(fp1));
        }
        /* The trail transform evaluates the rotation at each point's time. */
        Trail st[2];
        trail_init(&st[0], 8);
        trail_init(&st[1], 8);
        for (int k = 0; k < 4; k++) {
            double tt = k * T_sun / 4.0;
            trail_push(&st[0], sys.bodies[si].pos, tt);
            trail_push(&st[1], v3_add(sys.bodies[si].pos, v3(1e6, 0, 0)), tt);
        }
        check(frame_data_init(&fd, &fx, &sys, st), "Sun-fixed trail data");
        vec3 tp0 = frame_apply_trail(&fd, st, 1, 0);
        vec3 tp1 = frame_apply_trail(&fd, st, 1, 1);
        vec3 tp2 = frame_apply_trail(&fd, st, 1, 2);
        {
            vec3 rel = v3(1e6, 0, 0);
            double bx = v3_dot(fd.rx, rel), by = v3_dot(fd.ry, rel);
            double bz = v3_dot(fd.rz, rel);
            double c0 = cos(fd.th0), s0 = sin(fd.th0);
            vec3 e0 = v3(c0 * bx + s0 * by, -s0 * bx + c0 * by, bz);
            double th1 = fd.th0 + fd.spin_omega * (T_sun / 4.0);
            double c1 = cos(th1), s1 = sin(th1);
            vec3 e1 = v3(c1 * bx + s1 * by, -s1 * bx + c1 * by, bz);
            double th2 = fd.th0 + fd.spin_omega * (2.0 * T_sun / 4.0);
            double c2 = cos(th2), s2 = sin(th2);
            vec3 e2 = v3(c2 * bx + s2 * by, -s2 * bx + c2 * by, bz);
            check(v3_dist(tp0, e0) < 1.0 && v3_dist(tp1, e1) < 1.0 &&
                      v3_dist(tp2, e2) < 1.0,
                  "Sun-fixed trail: rotates per point time");
        }
        trail_free(&st[0]);
        trail_free(&st[1]);
        /* ECEF (Earth-Centred Earth-Fixed): origin + rigid transform. */
        Frame fx2 = {FRAME_BODYFIXED, ei, 0, 0, 0, 0};
        frame_name(&fx2, &sys, fname3, sizeof(fname3));
        check(strstr(fname3, "ECEF") != NULL && strstr(fname3, "Earth") != NULL,
              "ECEF frame name");
        check(frame_data_init(&fd, &fx2, &sys, NULL), "ECEF frame data");
        vec3 eo = frame_apply(&fd, &sys, sys.bodies[ei].pos);
        check(v3_len(eo) < 1.0, "ECEF: Earth at origin");
        vec3 pe = v3_add(sys.bodies[ei].pos, v3(1e7, 0, 0));
        vec3 qe = v3_add(sys.bodies[ei].pos, v3(0, 1e7, 0));
        vec3 fpe = frame_apply(&fd, &sys, pe);
        vec3 fqe = frame_apply(&fd, &sys, qe);
        check(fabs(v3_dist(fpe, fqe) - sqrt(2.0) * 1e7) < 1.0,
              "ECEF: distances preserved (rotation)");
        sys.sim_time = saved_time;
        frame_data_free(&fd);
    }

    /* --- Warp-target math: time to a given anomaly --- */
    {
        System two;
        system_init(&two);
        two.count = 2;
        two.bodies = (Body *)calloc(2, sizeof(Body));
        snprintf(two.bodies[0].def.name, sizeof(two.bodies[0].def.name),
                 "Earth");
        two.bodies[0].def.type = BODY_PLANET;
        two.bodies[0].def.mass = 5.9722e24;
        two.bodies[0].mass = two.bodies[0].def.mass;
        snprintf(two.bodies[1].def.name, sizeof(two.bodies[1].def.name),
                 "Ship");
        two.bodies[1].def.type = BODY_SHIP;
        two.bodies[1].mass = 1000.0;
        /* Circular orbit in the ecliptic: u = 0 (at the node) at t = 0. */
        const double R = 7.0e6;
        const double mu = two.G * two.bodies[0].def.mass;
        const double vc = sqrt(mu / R);
        two.bodies[1].pos = v3(R, 0, 0);
        two.bodies[1].vel = v3(0, vc, 0);
        OrbitElements cel;
        orbit_elements(two.bodies[1].pos, two.bodies[1].vel, mu, &cel);
        check(cel.valid, "circular elements valid");
        if (cel.valid) {
            /* Circular: the target is an argument of latitude. */
            double t_an = orbit_time_to_anomaly(&cel, 0.0);
            double t_dn = orbit_time_to_anomaly(&cel, M_PI);
            check(fabs(t_an) < 1e-9, "circular: AN at t=0");
            check(fabs(t_dn - 0.5 * cel.period) < 1e-6 * cel.period,
                  "circular: DN at half period");
            check(orbit_time_to_anomaly(&cel, 3.0 * M_PI / 2.0) >
                      0.25 * cel.period,
                  "circular: u=3pi/2 after quarter period");
        }
        /* Elliptic (the Moon): periapsis/apoapsis times match t_pe/t_ap, and
         * the node times land inside the period. */
        int moon_e = body_index(&sys, "Moon");
        int parent_e = moon_e >= 0 ? frame_find_parent(&sys, moon_e) : -1;
        if (moon_e >= 0 && parent_e >= 0) {
            vec3 rel = v3_sub(sys.bodies[moon_e].pos, sys.bodies[parent_e].pos);
            vec3 vv = v3_sub(sys.bodies[moon_e].vel, sys.bodies[parent_e].vel);
            double mmu = sys.G * (sys.bodies[parent_e].def.mass +
                                  sys.bodies[moon_e].def.mass);
            OrbitElements mel;
            orbit_elements(rel, vv, mmu, &mel);
            if (mel.valid && mel.e < 1.0) {
                double tp = orbit_time_to_anomaly(&mel, 0.0);
                double ta = orbit_time_to_anomaly(&mel, M_PI);
                check(fabs(tp - mel.t_pe) < 1e-3 * fmax(1.0, mel.t_pe),
                      "elliptic: time to PE matches t_pe");
                check(fabs(ta - mel.t_ap) < 1e-3 * fmax(1.0, mel.t_ap),
                      "elliptic: time to AP matches t_ap");
                double nu_an = (mel.argp == mel.argp)
                                   ? fmod(2.0 * M_PI - mel.argp, 2.0 * M_PI)
                                   : 0.0;
                double nu_dn = (mel.argp == mel.argp)
                                   ? fmod(M_PI - mel.argp, 2.0 * M_PI)
                                   : M_PI;
                double t_an = orbit_time_to_anomaly(&mel, nu_an);
                double t_dn = orbit_time_to_anomaly(&mel, nu_dn);
                check(t_an >= 0.0 && t_an < mel.period,
                      "elliptic: AN time in [0,T)");
                check(t_dn >= 0.0 && t_dn < mel.period,
                      "elliptic: DN time in [0,T)");
            }
        }
        system_free(&two);
    }

    /* --- Lagrange-point frames --- */
    double d_es = v3_dist(sys.bodies[ei].pos, sys.bodies[si].pos);
    for (int l = 1; l <= 5; l++) {
        Frame lf = {FRAME_LPOINT, 0, 0, si, ei, l};
        char what[64];
        snprintf(what, sizeof(what), "L%d frame data", l);
        check(frame_data_init(&fd, &lf, &sys, NULL), what);
        vec3 f_sun = frame_apply(&fd, &sys, sys.bodies[si].pos);
        vec3 f_ear = frame_apply(&fd, &sys, sys.bodies[ei].pos);
        double d_f = v3_dist(f_sun, f_ear);
        check(fabs(d_f - d_es) < 1e-3 * d_es, "L: distances preserved (synodic)");
        if (l == 1) {
            check(f_ear.x > 0.0 && f_sun.x < 0.0 &&
                  fabs(f_ear.y) < 1e-3 * d_es + 1.0,
                  "L1: primaries on the x-axis, L1 between them");
        } else if (l == 2) {
            check(f_ear.x < 0.0 && f_sun.x < 0.0 && f_ear.x > f_sun.x,
                  "L2: both primaries on the -x side (Earth between L2 and Sun)");
        } else if (l == 3) {
            check(f_ear.x > 0.0 && f_sun.x > 0.0 && f_ear.x > f_sun.x,
                  "L3: primaries on the +x side (beyond Sun)");
        } else if (l == 4) {
            check(fabs(v3_len(f_sun) - d_es) < 1e-3 * d_es &&
                  fabs(v3_len(f_ear) - d_es) < 1e-3 * d_es,
                  "L4: equilateral (|L4-Sun| = |L4-Earth| = d)");
        }
        frame_data_free(&fd);
    }

    /* L-point trail cache: synodic transform preserves distances per index. */
    Trail lt[3];
    for (int i = 0; i < 3; i++) trail_init(&lt[i], 8);
    for (int k = 0; k < 4; k++) {
        double a = 1.5e11 * (1.0 + 0.001 * k);
        trail_push(&lt[0], v3(0, 0, 0), k);
        trail_push(&lt[1], v3(a, 0, 0), k);
        trail_push(&lt[2], v3(a + 3.84e8, 2.0e7, 0), k); /* "ship" near Earth */
    }
    Frame lf1 = {FRAME_LPOINT, 0, 0, 0, 1, 1};
    int ok_lcache = frame_data_init(&fd, &lf1, &sys, lt);
    if (ok_lcache) {
        for (int k = 0; k < 4; k++) {
            vec3 f0 = frame_apply_trail(&fd, lt, 0, k);
            vec3 f2 = frame_apply_trail(&fd, lt, 2, k);
            double d0 = v3_dist(lt[0].p[k], lt[2].p[k]);
            double d1 = v3_dist(f0, f2);
            if (fabs(d0 - d1) > 1e-3 * d0) ok_lcache = 0;
        }
        frame_data_free(&fd);
    }
    for (int i = 0; i < 3; i++) trail_free(&lt[i]);
    check(ok_lcache, "L1 trail cache: distances preserved (synodic)");

    test_finite_burns();
    test_rcs();
    test_attitude_directions();
    test_frame_ship_speeds();
    test_j2_gravity();
    test_atmosphere_drag_heat_crash();
    test_flight_plan();
    test_optimizer();
    test_trail_thinning();
    test_ground_truncation();

    if (need_ephem) system_ephemeris_close(&sys, &spk);
    printf(failures == 0 ? "ALL TESTS PASSED\n" : "%d TEST(S) FAILED\n", failures);
    return failures == 0 ? 0 : 1;
}
