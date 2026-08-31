#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "physics.h"
#include "prediction.h"
#include "spk.h"

/* Real solar-system mode: config/solar_system.json drives the Sun, the eight
 * planets, the Moon and Pluto from the JPL DE440s kernel, and ALL 22 moons /
 * asteroids from the multi-kernel set (mar099s, jup365, sat441, nep097,
 * ura111l, plu060, ceres, vesta) - the merged config/bodies.json carries every
 * body's generic data plus its full J2000 initial state.  Only the ship is
 * numerically integrated.  This test verifies the live states and the
 * prediction trails against the kernel set directly, and that a MISSING
 * kernel falls back to integrating the affected bodies (see the fallback
 * section at the end). */

static int failures = 0;
#define CHECK(cond, what) \
    do { if (!(cond)) { failures++; printf("FAIL: %s\n", what); } } while (0)

/* The kernel-driven bodies: name, NAIF id in data/de440s.bsp.  The outer
 * planets use their barycenter ids (4/5/6/7/8/9) - the kernel has no 499/599
 * style segments. */
static const char *KERNEL_NAMES[] = {
    "Sun", "Mercury", "Venus", "Earth", "Moon", "Mars", "Jupiter",
    "Saturn", "Uranus", "Neptune", "Pluto",
};
static const int KERNEL_NAIF[] = {10, 199, 299, 399, 301, 4, 5, 6, 7, 8, 9};
#define N_KERNEL 11

/* Integrated bodies (no kernel covers them): none. */
static const char *MOON_NAMES[] = { "" };
#define N_MOONS 0

/* Kernel-driven moons: name + NAIF id (the multi-kernel set). */
static const char *EPHEM_MOON_NAMES[] = {
    "Phobos", "Deimos", "Ceres", "Vesta", "Io", "Europa", "Ganymede",
    "Callisto", "Mimas", "Enceladus", "Tethys", "Dione", "Rhea", "Titan",
    "Iapetus", "Miranda", "Ariel", "Umbriel", "Titania", "Oberon", "Triton",
    "Charon",
};
static const int EPHEM_MOON_NAIF[] = {
    401, 402, 2000001, 2000004, 501, 502, 503, 504, 601, 602, 603, 604,
    605, 606, 608, 705, 701, 702, 703, 704, 801, 901,
};
#define N_EPHEM_MOONS 22

static int body_index(const System *s, const char *name) {
    for (int i = 0; i < s->count; i++)
        if (strcmp(s->bodies[i].def.name, name) == 0) return i;
    return -1;
}

int main(void) {
    System sys;
    ViewConfig view;
    if (!config_load("config/solar_system.json", &sys, &view)) return 1;

    SpkSet spk;
    if (!system_ephemeris_open(&sys, &spk)) return 1;
    system_refresh_ephemeris(&sys);

    int earth = body_index(&sys, "Earth");
    int moon  = body_index(&sys, "Moon");
    int ship  = body_index(&sys, "Ship");
    CHECK(earth >= 0 && moon >= 0 && ship >= 0, "real: bodies present");
    if (earth < 0 || moon < 0 || ship < 0) return 1;
    CHECK(sys.bodies[earth].def.ephemeris && !sys.bodies[ship].def.ephemeris,
          "real: Earth ephemeris, ship integrated");

    /* Config-driven parent hierarchy (frame panel / SOI tree).  The old
     * nearest-10x-mass heuristic put Uranus under Jupiter and Pluto/Charon
     * under Neptune whenever a giant planet sat on the same side of the Sun
     * as a smaller body; the "parent" config field is authoritative now. */
    {
        static const struct { const char *body, *parent; } HIER[] = {
            {"Sun", ""},      {"Mercury", "Sun"}, {"Venus", "Sun"},
            {"Earth", "Sun"}, {"Moon", "Earth"},  {"Mars", "Sun"},
            {"Jupiter", "Sun"}, {"Saturn", "Sun"}, {"Uranus", "Sun"},
            {"Neptune", "Sun"}, {"Pluto", "Sun"},
            {"Phobos", "Mars"}, {"Deimos", "Mars"},
            {"Ceres", "Sun"}, {"Vesta", "Sun"},
            {"Io", "Jupiter"}, {"Europa", "Jupiter"}, {"Ganymede", "Jupiter"},
            {"Callisto", "Jupiter"},
            {"Mimas", "Saturn"}, {"Enceladus", "Saturn"}, {"Tethys", "Saturn"},
            {"Dione", "Saturn"}, {"Rhea", "Saturn"}, {"Titan", "Saturn"},
            {"Iapetus", "Saturn"},
            {"Miranda", "Uranus"}, {"Ariel", "Uranus"}, {"Umbriel", "Uranus"},
            {"Titania", "Uranus"}, {"Oberon", "Uranus"},
            {"Triton", "Neptune"}, {"Charon", "Pluto"},
        };
        for (int i = 0; i < (int)(sizeof(HIER) / sizeof(HIER[0])); i++) {
            int idx = body_index(&sys, HIER[i].body);
            CHECK(idx >= 0, "real: hierarchy body present");
            if (idx < 0) continue;
            int par = system_find_parent(&sys, idx);
            const char *pname = par >= 0 ? sys.bodies[par].def.name : "";
            if (strcmp(pname, HIER[i].parent) != 0) {
                failures++;
                printf("FAIL: hierarchy %s -> %s (want %s)\n", HIER[i].body,
                       pname, HIER[i].parent[0] ? HIER[i].parent : "(root)");
            }
        }
        /* The ship has no configured parent: the dynamic nearest-10x rule
         * must resolve it to Earth (LEO). */
        CHECK(system_find_parent(&sys, ship) == earth,
              "real: ship parent = Earth (dynamic fallback)");
    }

    /* Every kernel-driven body must resolve in the kernel at the epoch and
     * its live position must equal the kernel state (catches wrong NAIF ids
     * - the old config used 499/599/... which do not exist in de440s). */
    double tdb = sim_to_tdb(&sys, sys.sim_time);
    for (int i = 0; i < N_KERNEL; i++) {
        int idx = body_index(&sys, KERNEL_NAMES[i]);
        CHECK(idx >= 0, "real: kernel body present");
        if (idx < 0) continue;
        CHECK(sys.bodies[idx].def.ephemeris &&
              sys.bodies[idx].def.naif_id == KERNEL_NAIF[i],
              "real: kernel body ephemeris + naif id");
        vec3 ep, ev;
        CHECK(spkset_state_u(&spk, KERNEL_NAIF[i], tdb, &ep, &ev),
              "real: kernel query resolves");
        double d = v3_dist(sys.bodies[idx].pos, ep);
        printf("real: %-8s naif %3d live-vs-kernel %.3f m\n",
               KERNEL_NAMES[i], KERNEL_NAIF[i], d);
        CHECK(d < 1.0, "real: kernel body live pos == kernel at epoch");
    }

    /* Every integrated body must be present, non-ephemeris and hold a state. */
    for (int i = 0; i < N_MOONS; i++) {
        int idx = body_index(&sys, MOON_NAMES[i]);
        CHECK(idx >= 0, "real: moon present");
        if (idx < 0) continue;
        CHECK(!sys.bodies[idx].def.ephemeris, "real: moon is integrated");
        CHECK(v3_len(sys.bodies[idx].pos) > 0.0, "real: moon has a state");
    }
    /* Every kernel-driven moon must resolve in the multi-kernel set. */
    for (int i = 0; i < N_EPHEM_MOONS; i++) {
        int idx = body_index(&sys, EPHEM_MOON_NAMES[i]);
        CHECK(idx >= 0, "real: ephem moon present");
        if (idx < 0) continue;
        CHECK(sys.bodies[idx].def.ephemeris &&
              sys.bodies[idx].def.naif_id == EPHEM_MOON_NAIF[i],
              "real: ephem moon ephemeris + naif id");
        vec3 ep, ev;
        CHECK(spkset_state_u(&spk, EPHEM_MOON_NAIF[i], tdb, &ep, &ev),
              "real: ephem moon kernel query resolves");
    }
    CHECK(sys.count == N_KERNEL + N_MOONS + N_EPHEM_MOONS + 1,
          "real: 11 + 22 + ship bodies");

    /* Live positions match the kernel at the epoch (also covered above for
     * every kernel body, kept here as the Earth-specific early check). */
    vec3 ep, ev;
    spkset_state_u(&spk, 399, tdb, &ep, &ev);
    double d_earth = v3_dist(sys.bodies[earth].pos, ep);
    CHECK(d_earth < 1.0, "real: Earth live pos == kernel at epoch");

    /* Prediction: 2 days, trails recorded for every body on one shared grid. */
    Prediction pred = {0};
    CHECK(prediction_compute(&sys, 2.0 * 86400.0, 2.0 * 86400.0, 2.0 * 86400.0, &pred, NULL),
          "real: prediction compute");
    int ne = pred.unperturbed[earth].count;
    int ns = pred.unperturbed[ship].count;
    int nm = pred.unperturbed[moon].count;
    printf("real: ship trail %d pts, Earth %d, Moon %d\n", ns, ne, nm);
    CHECK(ne == ns && nm == ns, "real: trails share one time grid");
    CHECK(ns >= 2, "real: ship trail recorded");

    /* Earth's trail points must equal the kernel's positions at their times. */
    double worst = 0.0;
    for (int i = 0; i < ne; i++) {
        double t = pred.unperturbed[earth].t[i];
        vec3 pe, pv;
        spkset_state_u(&spk, 399, sim_to_tdb(&sys, t), &pe, &pv);
        double d = v3_dist(pred.unperturbed[earth].p[i], pe);
        if (d > worst) worst = d;
    }
    printf("real: worst Earth trail-vs-kernel error %.3f m over %.1f days\n",
           worst, pred.unperturbed[earth].t[ne - 1] / 86400.0);
    CHECK(worst < 1e-6, "real: Earth trail == kernel everywhere");

    /* The ship is integrated: near the start it hugs Earth at LEO altitude. */
    double r0 = v3_dist(pred.unperturbed[ship].p[0],
                        pred.unperturbed[earth].p[0]);
    CHECK(fabs(r0 - 6.771e6) < 2.0e5, "real: ship starts in ~400 km LEO");

    /* The ship trail must differ from the (keplerian-ish) Earth trajectory. */
    double max_alt = 0.0;
    for (int i = 0; i < ns; i++) {
        double r = v3_dist(pred.unperturbed[ship].p[i],
                           pred.unperturbed[earth].p[i]);
        if (r > max_alt) max_alt = r;
    }
    printf("real: ship-Earth distance over 2 days: %.0f .. %.0f km\n",
           r0 / 1e3, max_alt / 1e3);
    CHECK(fabs(max_alt - r0) < 2.0e5, "real: ship stays near Earth over 2 days");

    /* Times strictly increase and the final point is the horizon. */
    int mono = 1;
    for (int i = 1; i < ns; i++)
        if (pred.unperturbed[ship].t[i] <= pred.unperturbed[ship].t[i - 1])
            mono = 0;
    CHECK(mono, "real: ship trail times increasing");
    CHECK(fabs(pred.unperturbed[ship].t[ns - 1] - 2.0 * 86400.0) < 1e-6,
          "real: final point at the horizon");

    /* Long-horizon cache semantics: main.c computes the unperturbed trail
     * over horizon x cache_mult and slides the display window inside it. */
    Prediction p2 = {0};
    CHECK(prediction_compute(&sys, 8.0 * 86400.0, 8.0 * 86400.0, 8.0 * 86400.0, &p2, NULL),
          "cache: compute over 8 days");
    CHECK(p2.t_end >= p2.t_start + 8.0 * 86400.0 - 1.0,
          "cache: t_end spans the full cache horizon");
    prediction_set_window(&p2, sys.sim_time, sys.sim_time + 2.0 * 86400.0);
    CHECK(fabs(p2.win_end - p2.win_start - 2.0 * 86400.0) < 1.0,
          "cache: window = display horizon");
    prediction_set_window(&p2, sys.sim_time + 1e9, sys.sim_time + 1e9 + 1.0);
    CHECK(p2.win_start <= p2.t_end, "cache: window clamped to the cache end");
    prediction_free(&p2);

    /* BODY PRED extension: bodies are kernel-sampled past the ship's own
     * horizon (body_horizon > horizon), so their trails run longer - at no
     * integration cost - and the display window clamps to the longer end. */
    {
        Prediction p3 = {0};
        CHECK(prediction_compute(&sys, 2.0 * 86400.0, 30.0 * 86400.0,
                                 2.0 * 86400.0, &p3, NULL),
              "bodypred: compute with extended body horizon");
        int ns3 = p3.unperturbed[ship].count;
        int nm3 = p3.unperturbed[moon].count;
        int ne3 = p3.unperturbed[earth].count;
        /* The ship trail stops at its 2-day horizon; bodies run to 30 days. */
        CHECK(nm3 > ns3 && ne3 > ns3,
              "bodypred: body trails extend past the ship trail");
        CHECK(fabs(p3.unperturbed[earth].t[ne3 - 1] - 30.0 * 86400.0) < 1.0,
              "bodypred: body trails reach their own horizon");
        CHECK(fabs(p3.unperturbed[ship].t[ns3 - 1] - 2.0 * 86400.0) < 1.0,
              "bodypred: ship trail still ends at its own horizon");
        /* The whole Earth trail (integrated prefix + kernel extension) must be
         * time-continuous and strictly increasing - a relative-vs-absolute
         * horizon mix used to append out-of-order times after a warp. */
        {
            int mono = 1, cont = 1;
            for (int i = 1; i < ne3; i++)
                if (p3.unperturbed[earth].t[i] <=
                    p3.unperturbed[earth].t[i - 1])
                    mono = 0;
            double gap = p3.unperturbed[earth].t[ns3] -
                         p3.unperturbed[earth].t[ns3 - 1];
            if (!(gap > 0.0 && gap < 2.0 * 86400.0)) cont = 0;
            CHECK(mono, "bodypred: extended trail times strictly increasing");
            CHECK(cont, "bodypred: extension continuous with the ship horizon");
        }
        prediction_set_window(&p3, sys.sim_time, sys.sim_time + 30.0 * 86400.0);
        CHECK(fabs(p3.win_end - (sys.sim_time + 30.0 * 86400.0)) < 1.0,
              "bodypred: window reaches the body horizon");
        prediction_free(&p3);
    }

    /* Instant perturbed-only refresh (the game's maneuver-change path): arm a
     * burn and check that prediction_recompute_fire re-resolves the impulse
     * and recomputes the fire trail without touching the unperturbed cache. */
    {
        Prediction pr = {0};
        CHECK(prediction_compute(&sys, 4.0 * 86400.0, 4.0 * 86400.0, 86400.0, &pr, NULL),
              "fire: base cache");
        int n0 = pr.unperturbed[ship].count;
        FlightPlan *pl = plan_selected(&sys);
        plan_clear(pl);
        plan_insert_manoeuvre(pl, 0, sys.sim_time + 3600.0, v3(30.0, 0, 0),
                              earth);
        CHECK(prediction_recompute_fire(&sys, &pr, 86400.0, NULL),
              "fire: instant recompute");
        CHECK(pr.has_maneuver && pr.perturbed && pr.perturbed[ship].count > 2,
              "fire: perturbed trail exists");
        CHECK(pr.unperturbed[ship].count == n0,
              "fire: unperturbed cache untouched");
        double dv1 = v3_len(pl->m[0].dv);
        pl->m[0].dv_tnb = v3(300.0, 0, 0);
        prediction_recompute_fire(&sys, &pr, 86400.0, NULL);
        CHECK(fabs(v3_len(pl->m[0].dv) - 300.0) < 1.0 &&
              fabs(v3_len(pl->m[0].dv) - dv1) > 1.0,
              "fire: dv re-resolved");
        /* fire horizon beyond the display window: the trail spans it */
        prediction_recompute_fire(&sys, &pr, 10.0 * 86400.0, NULL);
        CHECK(pr.perturbed[ship].t[pr.perturbed[ship].count - 1] > 5.0 * 86400.0,
              "fire: trail reaches the fire horizon");
        /* Recompute again with a different dv: the reused perturbed trails
         * must be CLEARED first (otherwise the new path appends onto the old
         * one and the non-monotonic times draw a flash segment). */
        pl->m[0].dv_tnb = v3(200.0, 0, 0);
        prediction_recompute_fire(&sys, &pr, 10.0 * 86400.0, NULL);
        int nf = pr.perturbed[ship].count;
        bool mono = true;
        for (int i = 1; i < nf; i++)
            if (pr.perturbed[ship].t[i] <= pr.perturbed[ship].t[i - 1]) mono = false;
        CHECK(mono, "fire: trail times stay strictly increasing on refresh");
        CHECK(nf < 2 * (pr.unperturbed[ship].count),
              "fire: no stale points appended on refresh");
        prediction_free(&pr);
        plan_clear(pl);
    }

    /* Trail helpers used by the windowed render. */
    Trail tt;
    trail_init(&tt, 16);
    for (int k = 0; k < 8; k++) trail_append(&tt, v3(k * 100.0, 0, 0), k * 10.0);
    CHECK(trail_lower_bound(&tt, 25.0) == 3, "trail: lower_bound");
    CHECK(trail_upper_bound(&tt, 30.0) == 4, "trail: upper_bound");
    vec3 at;
    trail_position_at(&tt, 25.0, &at);
    CHECK(fabs(at.x - 250.0) < 1e-9, "trail: interpolate at t=25");
    trail_trim_older_than(&tt, 30.0);
    CHECK(tt.count == 5 && tt.t[0] == 30.0, "trail: trim older than t_min");
    trail_free(&tt);

    prediction_free(&pred);

    /* Live warp: the same mixed integrator drives the sim forward, so the
     * ephemeris bodies must track the kernel and the ship must stay in LEO. */
    system_warp(&sys, 2.0 * 86400.0, NULL);
    printf("real: warp sim_time = %.6f (target %.6f)\n", sys.sim_time, 2.0 * 86400.0);
    CHECK(fabs(sys.sim_time - 2.0 * 86400.0) < 1e-6, "real: warp reaches target");
    spkset_state_u(&spk, 399, sim_to_tdb(&sys, sys.sim_time), &ep, &ev);
    d_earth = v3_dist(sys.bodies[earth].pos, ep);
    printf("real: after warp, Earth live-vs-kernel error %.3f m\n", d_earth);
    CHECK(d_earth < 1.0, "real: Earth live pos == kernel after warp");
    double r_warp = v3_dist(sys.bodies[ship].pos, sys.bodies[earth].pos);
    printf("real: after warp, ship-Earth distance %.0f km\n", r_warp / 1e3);
    CHECK(fabs(r_warp - 6.771e6) < 2.0e5, "real: ship in LEO after warp");

    /* BODY PRED with a NON-ZERO sim time: the extension appends ABSOLUTE
     * times (a relative/absolute mix used to break the trail's ordering). */
    {
        Prediction p4 = {0};
        CHECK(prediction_compute(&sys, 2.0 * 86400.0, 30.0 * 86400.0,
                                 2.0 * 86400.0, &p4, NULL),
              "bodypred: post-warp compute");
        const Trail *et4 = &p4.unperturbed[earth];
        int mono = 1;
        for (int i = 1; i < et4->count; i++)
            if (et4->t[i] <= et4->t[i - 1]) mono = 0;
        CHECK(mono, "bodypred: post-warp times strictly increasing");
        CHECK(fabs(et4->t[et4->count - 1] -
                   (sys.sim_time + 30.0 * 86400.0)) < 1.0,
              "bodypred: body trails reach the absolute body horizon");
        prediction_free(&p4);
    }

    /* While a MANUAL burn is active, the unperturbed prediction must be a
     * COAST (no extrapolated burn): the predicted Ap line rises as the live
     * burn reshapes the orbit, instead of jumping straight to the fuel-out
     * orbit.  Verify the predicted trail does not gain speed. */
    {
        int si = system_ship_index(&sys);
        ShipState *sh = system_active_ship(&sys);
        if (si >= 0 && sh) {
            sh->throttle = 1.0;
            sh->burn_direction = BURN_DIR_PROGRADE;
            if (!sh->burning) system_start_manual_burn(&sys);
            double v0 = v3_len(sys.bodies[si].vel);
            Prediction pr;
            memset(&pr, 0, sizeof(pr));
            CHECK(prediction_compute(&sys, 300.0, 300.0, 300.0, &pr, NULL),
                  "burn-pred: coast prediction computes");
            const Trail *tr = &pr.unperturbed[si];
            double vp = 0.0;
            for (int i = 1; i < tr->count; i++) {
                if (tr->t[i] >= sys.sim_time + 100.0) {
                    double dt = tr->t[i] - tr->t[i-1];
                    if (dt > 1e-9)
                        vp = v3_len(v3_scale(v3_sub(tr->p[i], tr->p[i-1]),
                                                 1.0 / dt));
                    break;
                }
            }
            printf("burn-pred: v0 %.0f m/s, predicted v %.0f m/s\n", v0, vp);
            CHECK(vp > 0.0 && vp < v0 + 3000.0,
                  "burn-pred: unperturbed prediction is a coast, not a burn");
            prediction_free(&pr);
            sh->throttle = 0.0;
            system_stop_manual_burn(&sys);
        }
    }

    /* FALLBACK: when a kernel is missing (or a warp leaves its time
     * coverage), the bodies it carries must drop the ephemeris flag and be
     * numerically integrated from their config initial states, instead of
     * freezing at a stale position.  Open a partial set (only de440s, which
     * has the 11 planets but none of the 22 moons) and check the demotion. */
    {
        System fb;
        ViewConfig fbv;
        if (!config_load("config/solar_system.json", &fb, &fbv)) return 1;
        fb.n_ephemeris_files = 1;
        snprintf(fb.ephemeris_file, sizeof(fb.ephemeris_file),
                 "data/de440s.bsp");
        snprintf(fb.ephemeris_files[0], sizeof(fb.ephemeris_files[0]),
                 "data/de440s.bsp");
        SpkSet fbspk;
        CHECK(system_ephemeris_open(&fb, &fbspk),
              "fallback: partial set opens");
        system_refresh_ephemeris(&fb);
        int ne = 0, nd = 0;
        for (int i = 0; i < fb.count; i++) {
            if (fb.bodies[i].def.type == BODY_SHIP) continue;
            if (fb.bodies[i].def.ephemeris) ne++; else nd++;
        }
        printf("fallback: %d ephemeris, %d integrated (of %d non-ship)\n",
               ne, nd, fb.count - 1);
        CHECK(ne == 11 && nd == 22,
              "fallback: moons demote, planets stay kernel-driven");
        int io = body_index(&fb, "Io");
        CHECK(io >= 0 && v3_len(fb.bodies[io].pos) > 1.0e9,
              "fallback: Io keeps its config initial state");
        int fbship = body_index(&fb, "Ship");
        int fbearth = body_index(&fb, "Earth");
        system_warp(&fb, 3600.0, NULL);
        CHECK(isfinite(fb.bodies[io].pos.x) && fb.sim_time > 0.0,
              "fallback: integration runs with demoted bodies");
        if (fbship >= 0 && fbearth >= 0)
            CHECK(fabs(v3_dist(fb.bodies[fbship].pos, fb.bodies[fbearth].pos)
                       - 6.771e6) < 2.0e5,
                  "fallback: ship stays in LEO under the partial set");
        system_ephemeris_close(&fb, &fbspk);
        system_free(&fb);
    }

    system_ephemeris_close(&sys, &spk);
    system_free(&sys);
    printf(failures == 0 ? "test_real: ALL PASSED\n" : "test_real: %d FAILED\n",
           failures);
    return failures == 0 ? 0 : 1;
}
