#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "challenge.h"
#include "config.h"
#include "orbit.h"
#include "save.h"
#include "spk.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static int g_fail = 0;
static SpkSet g_spk;
static bool g_spk_open = false;

/* Load the scenario config and attach the ephemeris kernel set (the real game
 * does the same; without it the ephemeris planets sit at the origin). */
static bool load_scenario(System *s, ViewConfig *view) {
    if (!config_load("config/solar_system.json", s, view)) return false;
    if (!g_spk_open) {
        if (!system_ephemeris_open(s, &g_spk)) return false;
        g_spk_open = true;
    }
    s->ephem = &g_spk;
    system_refresh_ephemeris(s);
    return true;
}
#define CHECK(cond, msg)                                                    \
    do {                                                                    \
        if (!(cond)) {                                                      \
            fprintf(stderr, "FAIL %s (line %d)\n", msg, __LINE__);          \
            g_fail++;                                                       \
        }                                                                   \
    } while (0)

/* 1. orbit_state_from_elements round-trips through orbit_elements. */
static void test_elements_roundtrip(void) {
    const double mu = 3.986004418e14;
    const double a = 7.0e6, e = 0.05, inc = 0.5, raan = 1.2, argp = 0.8;
    const double nu = 1.1;
    vec3 r, v;
    CHECK(orbit_state_from_elements(mu, a, e, inc, raan, argp, nu, &r, &v),
          "elements->state");
    OrbitElements el;
    orbit_elements(r, v, mu, &el);
    CHECK(el.valid, "roundtrip valid");
    CHECK(fabs(el.a - a) / a < 1e-9, "roundtrip a");
    CHECK(fabs(el.e - e) < 1e-9, "roundtrip e");
    CHECK(fabs(el.inc - inc) < 1e-9, "roundtrip inc");
    CHECK(fabs(el.raan - raan) < 1e-9, "roundtrip raan");
    CHECK(fabs(el.argp - argp) < 1e-9, "roundtrip argp");
    CHECK(fabs(el.nu - nu) < 1e-9, "roundtrip nu");
    /* Degenerate input must be rejected. */
    vec3 r2, v2;
    CHECK(!orbit_state_from_elements(mu, -1.0, 0.0, 0, 0, 0, 0, &r2, &v2),
          "reject a<=0");
    CHECK(!orbit_state_from_elements(mu, a, 1.5, 0, 0, 0, 0, &r2, &v2),
          "reject e>=1");
    printf("elements roundtrip: OK\n");
}

/* Helper: build a synthetic Earth-LEO ship on top of the scenario config
 * (the config's own ship is stripped like the interactive launch path). */
static void place_leo_ship(System *s) {
    int k = 0;
    for (int i = 0; i < s->count; i++)
        if (s->bodies[i].def.type != BODY_SHIP) s->bodies[k++] = s->bodies[i];
    s->count = k;
    int earth = -1;
    for (int i = 0; i < s->count; i++)
        if (!strcmp(s->bodies[i].def.name, "Earth")) { earth = i; break; }
    double R = s->bodies[earth].def.radius + 400000.0;
    double vc = sqrt(s->G * s->bodies[earth].def.mass / R);
    BodyDef rocket;
    memset(&rocket, 0, sizeof(rocket));
    rocket.mass = 5000.0;
    rocket.type = BODY_SHIP;
    rocket.parent[0] = 0;   /* no hard parent: system_find_parent falls back
                             * to the nearest massive body (real SOI) */
    int old = s->count;
    Body *nb = (Body *)realloc(s->bodies, sizeof(Body) * (size_t)(old + 1));
    CHECK(nb != NULL, "realloc ship");
    s->bodies = nb;
    Body *b = &s->bodies[old];
    memset(b, 0, sizeof(*b));
    b->def = rocket;
    b->pos = v3_add(s->bodies[earth].pos, v3(R, 0, 0));
    b->vel = v3_add(s->bodies[earth].vel, v3(0, vc, 0));
    b->mass = b->def.mass;
    s->count = old + 1;
    CHECK(system_setup_ships(s) >= 1, "setup ships");
}

/* 2. SOI trigger fires when the ship's parent becomes the target body. */
static void test_soi_trigger(void) {
    System s;
    ViewConfig view;
    CHECK(load_scenario(&s, &view), "load config");
    int moon = -1;
    for (int i = 0; i < s.count; i++)
        if (!strcmp(s.bodies[i].def.name, "Moon")) { moon = i; break; }
    CHECK(moon >= 0, "moon present");
    place_leo_ship(&s);
    /* Reposition the ship 100 km above the Moon so parent = Moon. */
    int si = system_ship_index(&s);
    s.bodies[si].pos = v3_add(s.bodies[moon].pos, v3(1.0e6, 0, 0));
    s.bodies[si].vel = s.bodies[moon].vel;
    /* Level with a SOI -> Moon trigger ending in COMPLETE. */
    ChallengeCampaign camp;
    memset(&camp, 0, sizeof(camp));
    camp.n_levels = 1;
    ChallengeLevel *lv = &camp.levels[0];
    snprintf(lv->id, sizeof(lv->id), "t_soi");
    lv->n_triggers = 1;
    lv->triggers[0].type = CH_TRIG_SOI;
    snprintf(lv->triggers[0].body, sizeof(lv->triggers[0].body), "Moon");
    lv->triggers[0].once = true;
    lv->triggers[0].n_actions = 1;
    lv->triggers[0].actions[0] = CH_ACT_COMPLETE;
    ChallengeState st;
    challenge_start(&st, 0, &s);
    challenge_check(&st, &camp, &s);
    CHECK(st.complete, "SOI trigger completes");
    system_free(&s);
    printf("soi trigger: OK\n");
}

/* 2b. challenge_launch places the ship on the configured orbit around the
 * centre body and the SOI trigger fires for the real parent. */
static void test_challenge_launch(void) {
    System s;
    ViewConfig view;
    CHECK(load_scenario(&s, &view), "load config");
    BodyDef rocket;
    memset(&rocket, 0, sizeof(rocket));
    rocket.mass = 5000.0;
    rocket.thrust = 8.0e5;
    rocket.radius = 2.0;
    snprintf(rocket.name, sizeof(rocket.name), "TestShip");
    ChallengeLevel lv;
    memset(&lv, 0, sizeof(lv));
    snprintf(lv.id, sizeof(lv.id), "t_launch");
    snprintf(lv.config, sizeof(lv.config), "solar_system.json");
    snprintf(lv.center, sizeof(lv.center), "Earth");
    lv.el_value[0] = 7.0e6;   /* a = 7000 km */
    lv.el_value[1] = 0.02;
    lv.el_value[2] = 0.5;     /* rad */
    lv.el_value[3] = 1.2;
    lv.el_value[4] = 0.8;
    lv.el_value[5] = 0.0;
    double chosen[6];
    for (int i = 0; i < 6; i++) chosen[i] = lv.el_value[i];
    chosen[0] = 7.5e6;        /* the player edited a */
    CHECK(challenge_launch(&lv, &s, &rocket, chosen), "challenge_launch");
    CHECK(system_ship_count(&s) == 1, "exactly one ship");
    int earth = -1;
    for (int i = 0; i < s.count; i++)
        if (!strcmp(s.bodies[i].def.name, "Earth")) { earth = i; break; }
    int si = system_ship_index(&s);
    vec3 rel = v3_sub(s.bodies[si].pos, s.bodies[earth].pos);
    vec3 relv = v3_sub(s.bodies[si].vel, s.bodies[earth].vel);
    double mu = s.G * (s.bodies[earth].def.mass + rocket.mass);
    OrbitElements el;
    orbit_elements(rel, relv, mu, &el);
    CHECK(el.valid && fabs(el.a - 7.5e6) / 7.5e6 < 1e-6, "a placed correctly");
    CHECK(el.valid && fabs(el.e - 0.02) < 1e-6, "e placed correctly");
    CHECK(el.valid && fabs(el.inc - 0.5) < 1e-6, "inc placed correctly");
    /* SOI trigger fires: parent must now be Earth. */
    int parent = system_find_parent(&s, si);
    CHECK(parent == earth, "parent is Earth");
    ChallengeCampaign camp;
    memset(&camp, 0, sizeof(camp));
    camp.n_levels = 1;
    ChallengeLevel *clv = &camp.levels[0];
    snprintf(clv->id, sizeof(clv->id), "t_soi2");
    clv->n_triggers = 1;
    clv->triggers[0].type = CH_TRIG_SOI;
    snprintf(clv->triggers[0].body, sizeof(clv->triggers[0].body), "Earth");
    clv->triggers[0].once = true;
    clv->triggers[0].n_actions = 1;
    clv->triggers[0].actions[0] = CH_ACT_COMPLETE;
    ChallengeState st;
    challenge_start(&st, 0, &s);
    challenge_check(&st, &camp, &s);
    CHECK(st.complete, "SOI->Earth fires after launch");
    system_free(&s);
    printf("challenge_launch: OK\n");
}

/* 3. Orbit-element trigger tolerance: match within 5%, reject at 6%. */
static void test_orbit_trigger_tolerance(void) {
    System s;
    ViewConfig view;
    CHECK(load_scenario(&s, &view), "load config");
    int earth = -1;
    for (int i = 0; i < s.count; i++)
        if (!strcmp(s.bodies[i].def.name, "Earth")) { earth = i; break; }
    place_leo_ship(&s);
    int si = system_ship_index(&s);
    double R = v3_dist(s.bodies[si].pos, s.bodies[earth].pos);
    ChallengeCampaign camp;
    memset(&camp, 0, sizeof(camp));
    camp.n_levels = 1;
    ChallengeLevel *lv = &camp.levels[0];
    snprintf(lv->id, sizeof(lv->id), "t_orbit");
    lv->n_triggers = 1;
    lv->triggers[0].type = CH_TRIG_ORBIT;
    snprintf(lv->triggers[0].body, sizeof(lv->triggers[0].body), "Earth");
    lv->triggers[0].orbit[0].enabled = true;
    lv->triggers[0].orbit[0].value = R;
    lv->triggers[0].orbit[0].tol = 0.05;
    lv->triggers[0].n_actions = 1;
    lv->triggers[0].actions[0] = CH_ACT_COMPLETE;
    ChallengeState st;
    challenge_start(&st, 0, &s);
    challenge_check(&st, &camp, &s);
    CHECK(st.complete, "orbit match within 5%");
    /* A target 6% away must not match. */
    memset(&st, 0, sizeof(st));
    challenge_start(&st, 0, &s);
    lv->triggers[0].orbit[0].value = R * 1.06;
    challenge_check(&st, &camp, &s);
    CHECK(!st.complete, "orbit mismatch beyond 6%");
    system_free(&s);
    printf("orbit trigger tolerance: OK\n");
}


/* 5. Save/load round-trips the challenge context (level id, baselines,
 * editable choices) so a mid-level quicksave resumes the same challenge. */
static void test_save_challenge_ctx(void) {
    System s;
    ViewConfig view;
    CHECK(load_scenario(&s, &view), "load config");
    place_leo_ship(&s);
    SaveContext sc;
    memset(&sc, 0, sizeof(sc));
    sc.cam_yaw = 0.3; sc.cam_pitch = 1.0; sc.cam_dist = 1e7;
    sc.cam_focus = v3(0, 0, 0);
    sc.frame_slot = 1;
    sc.pred_exp = 4;
    sc.history_seconds = 1200.0;
    sc.fire_predict_seconds = 600.0;
    snprintf(sc.scenario, sizeof(sc.scenario), "solar_system.json");
    sc.level = 2;
    sc.level_start_time = 12345.0;
    sc.level_start_dv = 77.5;
    sc.editable[0] = 7.5e6;
    sc.editable[2] = 0.7;
    sc.editable[1] = sc.editable[3] = sc.editable[4] = sc.editable[5] = NAN;
    CHECK(save_write(&s, &sc, "/tmp/ch_save.pwz"), "save with challenge ctx");
    System s2;
    SaveContext sc2;
    memset(&s2, 0, sizeof(s2));
    memset(&sc2, 0, sizeof(sc2));
    CHECK(save_read("/tmp/ch_save.pwz", NULL, &s2, &sc2),
          "load challenge save");
    CHECK(sc2.level == 2, "level id round-trips");
    CHECK(fabs(sc2.level_start_time - 12345.0) < 1e-9, "start time round-trips");
    CHECK(fabs(sc2.level_start_dv - 77.5) < 1e-9, "start dv round-trips");
    CHECK(!isnan(sc2.editable[0]) && fabs(sc2.editable[0] - 7.5e6) < 1.0,
          "editable a round-trips");
    CHECK(!isnan(sc2.editable[2]) && fabs(sc2.editable[2] - 0.7) < 1e-9,
          "editable inc round-trips");
    CHECK(isnan(sc2.editable[1]), "unset editable stays NaN");
    system_free(&s);
    system_free(&s2);
    printf("save challenge ctx: OK\n");
}

/* 4. dv trigger, star rating, and progress persistence. */
static void test_dv_stars_progress(void) {
    System s;
    ViewConfig view;
    CHECK(load_scenario(&s, &view), "load config");
    place_leo_ship(&s);
    ChallengeCampaign camp;
    memset(&camp, 0, sizeof(camp));
    camp.n_levels = 1;
    ChallengeLevel *lv = &camp.levels[0];
    snprintf(lv->id, sizeof(lv->id), "t_stars");
    lv->n_star_tiers = 3;
    lv->star_time[0] = 1000.0; lv->star_dv[0] = 500.0;
    lv->star_time[1] = 2000.0; lv->star_dv[1] = 1000.0;
    lv->star_time[2] = 5000.0; lv->star_dv[2] = 2000.0;
    CHECK(challenge_stars(lv, 500.0, 100.0) == 3, "3 stars");
    CHECK(challenge_stars(lv, 1500.0, 600.0) == 2, "2 stars");
    CHECK(challenge_stars(lv, 3000.0, 1200.0) == 1, "1 star");
    CHECK(challenge_stars(lv, 6000.0, 600.0) == 0, "0 stars (time over)");
    /* dv trigger with a COMPLETE action. */
    lv->n_triggers = 1;
    lv->triggers[0].type = CH_TRIG_DV;
    lv->triggers[0].target = 100.0;
    lv->triggers[0].once = true;
    lv->triggers[0].n_actions = 1;
    lv->triggers[0].actions[0] = CH_ACT_COMPLETE;
    ChallengeState st;
    challenge_start(&st, 0, &s);
    s.ships[0].dv_used = 50.0;
    challenge_check(&st, &camp, &s);
    CHECK(!st.complete, "dv below threshold");
    s.ships[0].dv_used = 100.0;   /* exactly the threshold */
    challenge_check(&st, &camp, &s);
    CHECK(st.complete, "dv trigger fires");
    CHECK(st.used_dv == 100.0, "used dv recorded");
    /* Progress persistence round-trip. */
    int stars[2] = {0, 0};
    CHECK(challenge_progress_load("no_such_file.json", &camp, stars, 1) == 0,
          "missing progress is empty");
    camp.n_levels = 2;
    snprintf(camp.levels[1].id, sizeof(camp.levels[1].id), "second");
    int saved[2] = {3, 1};
    challenge_progress_save("/tmp/ch_progress.json", &camp, saved, 2);
    int loaded[2] = {0, 0};
    CHECK(challenge_progress_load("/tmp/ch_progress.json", &camp, loaded, 2) == 2,
          "progress loaded");
    CHECK(loaded[0] == 3 && loaded[1] == 1, "progress values");
    system_free(&s);
    printf("dv/stars/progress: OK\n");
}

int main(void) {
    test_elements_roundtrip();
    test_challenge_launch();
    test_soi_trigger();
    test_orbit_trigger_tolerance();
    test_dv_stars_progress();
    test_save_challenge_ctx();
    if (g_fail) {
        printf("test_challenge: %d FAILURE(S)\n", g_fail);
        return 1;
    }
    printf("test_challenge: ALL PASSED\n");
    return 0;
}
