/* golden_gen.c - M0 golden-baseline generator (LEGACY, builds against the v1
 * C core).  Produces plain-text golden data under tests/golden/:
 *
 *   scenarios/<id>/scenario.json       scenario + integrator + initial config
 *   scenarios/<id>/initial_bodies.csv  every body's state at t=0
 *   scenarios/<id>/trajectory.csv      sampled ship state along the run
 *   scenarios/<id>/events.json         impact / overheat events (if any)
 *   scenarios/<id>/summary.json        final state + energy/altitude summary
 *   scenarios/<id>/plan.json           resolved flight plan (burn scenario)
 *   frames/frames.csv                  reference-frame transform samples
 *   frames/inputs.csv                  world-space inputs for those samples
 *   saves/world_a.pwz, world_b.pwz     legacy PRAAR archive samples
 *   saves/*.state.json                 semantic state dump (format-independent)
 *   saves/*.history.csv                decoded ship history (plain text)
 *   saves/roundtrip.json               save_write -> save_read comparison
 *   predictions/*.csv, prediction.json forward-prediction samples
 *   scenarios/index.json               scenario list
 *
 * All doubles are printed with "%.17g" so they round-trip through text.
 * This file is deleted with the rest of the legacy tree at M7.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "frame.h"
#include "physics.h"
#include "platform.h"
#include "prediction.h"
#include "save.h"
#include "spk.h"
#include "trail.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static const char *g_root = "tests/golden";

typedef struct {
    const char *id;
    const char *desc;
    const char *center;      /* body name the ship orbits at t=0 */
    int    kind;             /* 0 = Kepler elements, 1 = altitude+speed */
    double a, e, inc_deg, raan_deg, argp_deg, nu_deg;   /* kind 0, metres */
    double alt, speed, fpa_deg;                          /* kind 1: m, m/s, deg (negative = inward) */
    double duration, sample_dt;
    int    overheat;         /* set max_skin_temp = 1200 K */
    int    burn;             /* insert a resolved node before t=1800 s */
} Scenario;

static int fail(const char *what) {
    fprintf(stderr, "golden_gen: FAIL: %s\n", what);
    return 0;
}

static int body_index(const System *s, const char *name) {
    for (int i = 0; i < s->count; i++)
        if (strcmp(s->bodies[i].def.name, name) == 0) return i;
    return -1;
}

static int load_world(System *sys, SpkSet *spk, ViewConfig *view) {
    if (!config_load("config/solar_system.json", sys, view)) return 0;
    int need = 0;
    for (int i = 0; i < sys->count; i++)
        if (sys->bodies[i].def.ephemeris) { need = 1; break; }
    if (need) {
        if (!system_ephemeris_open(sys, spk)) return 0;
        system_refresh_ephemeris(sys);
    }
    return 1;
}

/* Right-handed rotation matrix R = Rz(raan) * Rx(inc) * Rz(argp). */
static void rot_elements(double raan, double inc, double argp, double R[3][3]) {
    double cO = cos(raan), sO = sin(raan);
    double ci = cos(inc), si = sin(inc);
    double cw = cos(argp), sw = sin(argp);
    R[0][0] = cO * cw - sO * sw * ci;
    R[0][1] = -cO * sw - sO * cw * ci;
    R[0][2] = sO * si;
    R[1][0] = sO * cw + cO * sw * ci;
    R[1][1] = -sO * sw + cO * cw * ci;
    R[1][2] = -cO * si;
    R[2][0] = sw * si;
    R[2][1] = cw * si;
    R[2][2] = ci;
}

static void set_kepler(System *s, int body, int center, double a, double e,
                       double inc_deg, double raan_deg, double argp_deg,
                       double nu_deg) {
    double mu = system_body_mu(s, center);
    double p = a * (1.0 - e * e);
    double nu = nu_deg * M_PI / 180.0;
    double r = p / (1.0 + e * cos(nu));
    double rp[3] = {r * cos(nu), r * sin(nu), 0.0};
    double vp[3] = {-sqrt(mu / p) * sin(nu), sqrt(mu / p) * (e + cos(nu)), 0.0};
    double R[3][3];
    rot_elements(raan_deg * M_PI / 180.0, inc_deg * M_PI / 180.0,
                 argp_deg * M_PI / 180.0, R);
    vec3 pos = v3(0, 0, 0), vel = v3(0, 0, 0);
    for (int i = 0; i < 3; i++) {
        pos = v3_add(pos, v3_scale(v3(R[i][0], R[i][1], R[i][2]), rp[i]));
        vel = v3_add(vel, v3_scale(v3(R[i][0], R[i][1], R[i][2]), vp[i]));
    }
    s->bodies[body].pos = v3_add(s->bodies[center].pos, pos);
    s->bodies[body].vel = v3_add(s->bodies[center].vel, vel);
}

static void set_alt_speed(System *s, int body, int center, double alt,
                          double speed, double fpa_deg) {
    vec3 rhat = v3_sub(s->bodies[body].pos, s->bodies[center].pos);
    rhat = v3_len(rhat) > 1e-9 ? v3_norm(rhat) : v3(1, 0, 0);
    vec3 that = v3_norm(v3_cross(rhat, v3(0, 0, 1)));
    double R = s->bodies[center].def.radius + alt;
    double g = fpa_deg * M_PI / 180.0;
    vec3 vdir = v3_add(v3_scale(that, cos(g)), v3_scale(rhat, sin(g)));
    s->bodies[body].pos = v3_add(s->bodies[center].pos, v3_scale(rhat, R));
    s->bodies[body].vel = v3_add(s->bodies[center].vel, v3_scale(vdir, speed));
}

static double rel_energy(const System *s, int body, int center) {
    vec3 r = v3_sub(s->bodies[body].pos, s->bodies[center].pos);
    vec3 v = v3_sub(s->bodies[body].vel, s->bodies[center].vel);
    return 0.5 * v3_dot(v, v) - system_body_mu(s, center) / v3_len(r);
}

static double ship_alt(const System *s, const ShipState *sh) {
    return system_ship_radar_alt(s, sh);
}

static void jstr(FILE *f, const char *s) {
    fputc('"', f);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        if (*p == '"' || *p == '\\') fprintf(f, "\\%c", *p);
        else if (*p == '\n') fputs("\\n", f);
        else if (*p < 0x20) fprintf(f, "\\u%04x", *p);
        else fputc(*p, f);
    }
    fputc('"', f);
}

static void jvec(FILE *f, vec3 v) {
    fprintf(f, "[%.17g, %.17g, %.17g]", v.x, v.y, v.z);
}

static void write_bodies_csv(const char *path, const System *s) {
    FILE *f = fopen(path, "w");
    if (!f) { fail(path); return; }
    fprintf(f, "index,name,naif,type,parent,mass,gm,radius,posx,posy,posz,velx,vely,velz\n");
    for (int i = 0; i < s->count; i++) {
        const Body *b = &s->bodies[i];
        fprintf(f, "%d,", i);
        fprintf(f, "%s,", b->def.name);
        fprintf(f, "%d,%d,", b->def.naif_id, b->def.type);
        fprintf(f, "%s,", b->def.parent);
        fprintf(f, "%.17g,%.17g,%.17g,%.17g,%.17g,%.17g,%.17g,%.17g,%.17g,%.17g\n",
                b->def.mass, b->def.gm, b->def.radius,
                b->pos.x, b->pos.y, b->pos.z, b->vel.x, b->vel.y, b->vel.z);
    }
    fclose(f);
}

static void write_scenario_json(const char *path, const Scenario *sc,
                                const System *s, int ship, int center,
                                const char *parent_name) {
    FILE *f = fopen(path, "w");
    if (!f) { fail(path); return; }
    fprintf(f, "{\n");
    fprintf(f, "  \"id\": "); jstr(f, sc->id); fprintf(f, ",\n");
    fprintf(f, "  \"description\": "); jstr(f, sc->desc); fprintf(f, ",\n");
    fprintf(f, "  \"config\": \"config/solar_system.json\",\n");
    fprintf(f, "  \"epoch_jd\": %.17g,\n", s->epoch_jd);
    fprintf(f, "  \"G\": %.17g,\n", s->G);
    fprintf(f, "  \"center\": "); jstr(f, s->bodies[center].def.name); fprintf(f, ",\n");
    fprintf(f, "  \"parent\": "); jstr(f, parent_name); fprintf(f, ",\n");
    fprintf(f, "  \"ship_index\": %d,\n", ship);
    fprintf(f, "  \"duration\": %.17g,\n", sc->duration);
    fprintf(f, "  \"sample_dt\": %.17g,\n", sc->sample_dt);
    fprintf(f, "  \"integrator\": {\"rtol\": %.17g, \"atol_pos\": %.17g, \"atol_vel\": %.17g, \"h_initial\": %.17g, \"h_max\": %.17g, \"trail_dt_min\": %.17g, \"trail_dt_pow\": %.17g, \"h_max_local_live\": %s},\n",
            s->icfg.rtol, s->icfg.atol_pos, s->icfg.atol_vel, s->icfg.h_initial,
            s->icfg.h_max, s->icfg.trail_dt_min, s->icfg.trail_dt_pow,
            s->icfg.h_max_local_live ? "true" : "false");
    fprintf(f, "  \"ship\": {\"mass\": %.17g, \"radius\": %.17g, \"thrust\": %.17g, \"max_skin_temp\": %.17g},\n",
            s->bodies[ship].def.mass, s->bodies[ship].def.radius,
            s->bodies[ship].def.thrust, s->bodies[ship].def.max_skin_temp);
    fprintf(f, "  \"files\": [\"initial_bodies.csv\", \"trajectory.csv\", \"events.json\", \"summary.json\"%s]\n",
            sc->burn ? ", \"plan.json\"" : "");
    fprintf(f, "}\n");
    fclose(f);
}

static void write_plan_json(const char *path, const System *s, int ship,
                            const char *id) {
    FILE *f = fopen(path, "w");
    if (!f) { fail(path); return; }
    const FlightPlan *pl = plan_selected_c(s);
    fprintf(f, "{\"scenario\": \"%s\", \"ship\": %d, \"flight_plan\": [", id, ship);
    if (pl) {
        for (int i = 0; i < pl->n; i++) {
            const Manoeuvre *m = &pl->m[i];
            if (i) fputc(',', f);
            fprintf(f, "\n  {\"index\": %d, \"burn_time\": %.17g, \"firing_center\": %d, \"dv_tnb\": ",
                    i, m->burn_time, m->firing_center);
            jvec(f, m->dv_tnb);
            fprintf(f, ", \"executed\": %s, \"anomalous\": %s, \"dv\": ",
                    m->executed ? "true" : "false", m->anomalous ? "true" : "false");
            jvec(f, m->dv);
            fprintf(f, ", \"dv_axes\": [");
            for (int k = 0; k < 3; k++) { if (k) fputc(',', f); jvec(f, m->dv_axes[k]); }
            fprintf(f, "]}");
        }
    }
    fprintf(f, "\n]}\n");
    fclose(f);
}

static void run_scenario(const Scenario *sc) {
    char dir[512], path[600];
    snprintf(dir, sizeof(dir), "%s/scenarios/%s", g_root, sc->id);
    plat_mkdir(dir);
    System sys;
    ViewConfig view;
    SpkSet spk;
    memset(&spk, 0, sizeof(spk));
    if (!load_world(&sys, &spk, &view)) { fail("load world"); return; }
    int ship = body_index(&sys, "Ship");
    int center = body_index(&sys, sc->center);
    if (ship < 0 || center < 0) { fail("ship/center missing"); system_free(&sys); return; }
    if (sc->kind == 0)
        set_kepler(&sys, ship, center, sc->a, sc->e, sc->inc_deg,
                   sc->raan_deg, sc->argp_deg, sc->nu_deg);
    else
        set_alt_speed(&sys, ship, center, sc->alt, sc->speed, sc->fpa_deg);
    if (sc->overheat) sys.bodies[ship].def.max_skin_temp = 1200.0;
    system_setup_ships(&sys);
    ShipState *sh = system_active_ship(&sys);
    int parent = system_find_parent(&sys, ship);
    const char *parent_name = parent >= 0 ? sys.bodies[parent].def.name : "";
    if (sc->burn) {
        FlightPlan *pl = plan_selected(&sys);
        if (pl) plan_insert_manoeuvre(pl, 0, 1800.0, v3(300.0, 0.0, 50.0), center);
        /* Resolve the node from the predicted trajectory at the burn time (the
         * game does this via the prediction worker; the live fallback resolves
         * from the CURRENT state and would point the burn the wrong way). */
        Prediction rp;
        memset(&rp, 0, sizeof(rp));
        prediction_compute(&sys, 2.0 * 86400.0, 2.0 * 86400.0, 86400.0, &rp, NULL);
        prediction_free(&rp);
    }
    snprintf(path, sizeof(path), "%s/scenario.json", dir);
    write_scenario_json(path, sc, &sys, ship, center, parent_name);
    snprintf(path, sizeof(path), "%s/initial_bodies.csv", dir);
    write_bodies_csv(path, &sys);

    snprintf(path, sizeof(path), "%s/trajectory.csv", dir);
    FILE *csv = fopen(path, "w");
    if (!csv) { fail("trajectory.csv"); system_free(&sys); return; }
    fprintf(csv, "t,px,py,pz,vx,vy,vz,alt\n");
    fprintf(csv, "%.17g,%.17g,%.17g,%.17g,%.17g,%.17g,%.17g,%.17g\n", 0.0,
            sys.bodies[ship].pos.x, sys.bodies[ship].pos.y, sys.bodies[ship].pos.z,
            sys.bodies[ship].vel.x, sys.bodies[ship].vel.y, sys.bodies[ship].vel.z,
            ship_alt(&sys, sh));

    double e0 = rel_energy(&sys, ship, parent);
    double min_alt = ship_alt(&sys, sh), max_alt = min_alt;
    int samples = 1, dead = 0;
    double t_prev = 0.0, t_end = 0.0;
    while (t_prev < sc->duration) {
        double next = t_prev + sc->sample_dt;
        if (next > sc->duration) next = sc->duration;
        system_integrate(&sys, t_prev, next, true, NULL, NULL);
        double t = sys.sim_time;
        double alt = ship_alt(&sys, sh);
        if (alt < min_alt) min_alt = alt;
        if (alt > max_alt) max_alt = alt;
        fprintf(csv, "%.17g,%.17g,%.17g,%.17g,%.17g,%.17g,%.17g,%.17g\n", t,
                sys.bodies[ship].pos.x, sys.bodies[ship].pos.y, sys.bodies[ship].pos.z,
                sys.bodies[ship].vel.x, sys.bodies[ship].vel.y, sys.bodies[ship].vel.z,
                alt);
        samples++;
        t_end = t;
        if (system_any_ship_dead(&sys)) { dead = 1; t_prev = t; break; }
        if (t <= t_prev + 1e-9) break;   /* no progress: avoid spin */
        t_prev = t;
    }
    fclose(csv);

    snprintf(path, sizeof(path), "%s/events.json", dir);
    FILE *ef = fopen(path, "w");
    if (!ef) { fail("events.json"); } else {
        fprintf(ef, "{\"scenario\": \"%s\", \"events\": [", sc->id);
        if (dead) {
            fprintf(ef, "\n  {\"type\": \"%s\", \"t\": %.17g, \"body\": %d, \"pos\": ",
                    sh->crashed ? "impact" : "overheat", t_end, parent);
            jvec(ef, sys.bodies[ship].pos);
            fprintf(ef, ", \"skin_temp\": %.17g}", sh->skin_temp);
        }
        fprintf(ef, "\n]}\n");
        fclose(ef);
    }

    double e1 = rel_energy(&sys, ship, parent);
    snprintf(path, sizeof(path), "%s/summary.json", dir);
    FILE *sf = fopen(path, "w");
    if (!sf) { fail("summary.json"); } else {
        fprintf(sf, "{\n");
        fprintf(sf, "  \"final_t\": %.17g,\n", t_end);
        fprintf(sf, "  \"samples\": %d,\n", samples);
        fprintf(sf, "  \"dead\": %s,\n", dead ? "true" : "false");
        fprintf(sf, "  \"crashed\": %s,\n", sh->crashed ? "true" : "false");
        fprintf(sf, "  \"skin_temp\": %.17g,\n", sh->skin_temp);
        fprintf(sf, "  \"dv_used\": %.17g,\n", sh->dv_used);
        fprintf(sf, "  \"final_pos\": "); jvec(sf, sys.bodies[ship].pos); fprintf(sf, ",\n");
        fprintf(sf, "  \"final_vel\": "); jvec(sf, sys.bodies[ship].vel); fprintf(sf, ",\n");
        fprintf(sf, "  \"energy_start\": %.17g,\n", e0);
        fprintf(sf, "  \"energy_end\": %.17g,\n", e1);
        fprintf(sf, "  \"energy_drift_rel\": %.17g,\n", fabs((e1 - e0) / e0));
        fprintf(sf, "  \"min_alt\": %.17g,\n", min_alt);
        fprintf(sf, "  \"max_alt\": %.17g\n", max_alt);
        fprintf(sf, "}\n");
        fclose(sf);
    }
    if (sc->burn) {
        snprintf(path, sizeof(path), "%s/plan.json", dir);
        write_plan_json(path, &sys, ship, sc->id);
    }
    printf("scenario %-20s t_end=%-12.1f samples=%-4d dead=%d\n", sc->id, t_end,
           samples, dead);
    system_ephemeris_close(&sys, &spk);
    system_free(&sys);
}

static void gen_frames(void) {
    System sys;
    ViewConfig view;
    SpkSet spk;
    memset(&spk, 0, sizeof(spk));
    if (!load_world(&sys, &spk, &view)) { fail("frames: load"); return; }
    int ship = body_index(&sys, "Ship");
    int earth = body_index(&sys, "Earth");
    int moon = body_index(&sys, "Moon");
    int sun = body_index(&sys, "Sun");
    if (ship < 0 || earth < 0 || moon < 0 || sun < 0) { fail("frames: bodies"); goto out; }
    set_kepler(&sys, ship, earth, 6.771e6, 0.0, 51.6, 20.0, 0.0, 0.0);
    system_setup_ships(&sys);
    int n = sys.count;
    vec3 *p0 = calloc((size_t)n, sizeof(vec3));
    vec3 *p1 = calloc((size_t)n, sizeof(vec3));
    if (!p0 || !p1) { fail("frames: alloc"); free(p0); free(p1); goto out; }
    for (int i = 0; i < n; i++) p0[i] = sys.bodies[i].pos;
    system_integrate(&sys, 0.0, 3600.0, true, NULL, NULL);
    for (int i = 0; i < n; i++) p1[i] = sys.bodies[i].pos;
    Trail tr[64];
    for (int i = 0; i < n; i++) {
        trail_init(&tr[i], 2);
        trail_append(&tr[i], p0[i], 0.0);
        trail_append(&tr[i], p1[i], 3600.0);
    }
    vec3 P = v3_add(sys.bodies[earth].pos, v3(1e6, 2e5, 3e4));
    char path[600];
    snprintf(path, sizeof(path), "%s/frames/inputs.csv", g_root);
    FILE *inf = fopen(path, "w");
    if (inf) {
        fprintf(inf, "name,t,x,y,z\n");
        fprintf(inf, "ship_t0,0,%.17g,%.17g,%.17g\n", p0[ship].x, p0[ship].y, p0[ship].z);
        fprintf(inf, "ship_t1,3600,%.17g,%.17g,%.17g\n", p1[ship].x, p1[ship].y, p1[ship].z);
        fprintf(inf, "fixed_world_point,3600,%.17g,%.17g,%.17g\n", P.x, P.y, P.z);
        fprintf(inf, "earth_t0,0,%.17g,%.17g,%.17g\n", p0[earth].x, p0[earth].y, p0[earth].z);
        fprintf(inf, "earth_t1,3600,%.17g,%.17g,%.17g\n", p1[earth].x, p1[earth].y, p1[earth].z);
        fclose(inf);
    }
    snprintf(path, sizeof(path), "%s/frames/frames.csv", g_root);
    FILE *f = fopen(path, "w");
    if (!f) { fail("frames.csv"); } else {
        fprintf(f, "frame,kind,valid,center_body,query,x,y,z\n");
        Frame frames[12];
        int nf = 0;
        frames[nf++] = (Frame){FRAME_HCI, -1, -1, -1, -1, 0};
        frames[nf++] = (Frame){FRAME_BCI, earth, -1, -1, -1, 0};
        frames[nf++] = (Frame){FRAME_BODYFIXED, earth, -1, -1, -1, 0};
        frames[nf++] = (Frame){FRAME_BCI, moon, -1, -1, -1, 0};
        frames[nf++] = (Frame){FRAME_ORBITAL, -1, moon, -1, -1, 0};
        for (int l = 1; l <= 5; l++)
            frames[nf++] = (Frame){FRAME_LPOINT, -1, -1, sun, earth, l};
        for (int i = 0; i < nf; i++) {
            FrameData fd;
            memset(&fd, 0, sizeof(fd));
            if (!frame_data_init(&fd, &frames[i], &sys, tr)) {
                fprintf(f, "?\n");
                continue;
            }
            char name[160];
            frame_name(&frames[i], &sys, name, sizeof(name));
            int center_b = frame_center_body(&frames[i], &sys);
            vec3 live = frame_apply(&fd, &sys, P);
            vec3 t0 = frame_apply_trail(&fd, tr, ship, 0);
            vec3 t1 = frame_apply_trail(&fd, tr, ship, 1);
            fprintf(f, "%s,%d,%d,%d,live,%.17g,%.17g,%.17g\n", name, (int)frames[i].kind,
                    fd.valid ? 1 : 0, center_b, live.x, live.y, live.z);
            fprintf(f, "%s,%d,%d,%d,trail0,%.17g,%.17g,%.17g\n", name, (int)frames[i].kind,
                    fd.valid ? 1 : 0, center_b, t0.x, t0.y, t0.z);
            fprintf(f, "%s,%d,%d,%d,trail1,%.17g,%.17g,%.17g\n", name, (int)frames[i].kind,
                    fd.valid ? 1 : 0, center_b, t1.x, t1.y, t1.z);
            frame_data_free(&fd);
        }
        fclose(f);
    }
    for (int i = 0; i < n; i++) trail_free(&tr[i]);
    free(p0);
    free(p1);
    printf("frames done\n");
out:
    system_ephemeris_close(&sys, &spk);
    system_free(&sys);
}

static void write_semantic_state(const char *path, const System *s, int ship) {
    FILE *f = fopen(path, "w");
    if (!f) { fail(path); return; }
    const ShipState *sh = system_active_ship_c(s);
    fprintf(f, "{\n  \"sim_time\": %.17g,\n", s->sim_time);
    fprintf(f, "  \"ship\": {\n");
    fprintf(f, "    \"pos\": "); jvec(f, s->bodies[ship].pos); fprintf(f, ",\n");
    fprintf(f, "    \"vel\": "); jvec(f, s->bodies[ship].vel); fprintf(f, ",\n");
    fprintf(f, "    \"dv_used\": %.17g,\n", sh ? sh->dv_used : 0.0);
    fprintf(f, "    \"skin_temp\": %.17g\n", sh ? sh->skin_temp : 0.0);
    fprintf(f, "  },\n");
    const FlightPlan *pl = plan_selected_c(s);
    fprintf(f, "  \"plan_nodes\": %d\n", pl ? pl->n : 0);
    fprintf(f, "}\n");
    fclose(f);
}

static void gen_saves(void) {
    System sys;
    ViewConfig view;
    SpkSet spk;
    memset(&spk, 0, sizeof(spk));
    if (!load_world(&sys, &spk, &view)) { fail("saves: load"); return; }
    int ship = body_index(&sys, "Ship");
    int earth = body_index(&sys, "Earth");
    if (ship < 0 || earth < 0) { fail("saves: bodies"); goto out; }
    set_kepler(&sys, ship, earth, 6.771e6, 0.0, 51.6, 20.0, 0.0, 0.0);
    system_setup_ships(&sys);
    ShipState *sh = system_active_ship(&sys);
    sh->dv_used = 1234.5;
    sh->skin_temp = 987.3;
    int n = sys.count;
    Trail tr[64];
    for (int i = 0; i < n; i++) trail_init(&tr[i], 8192);
    system_integrate(&sys, 0.0, 86400.0, true, tr, NULL);

    SaveContext ctx;
    memset(&ctx, 0, sizeof(ctx));
    ctx.cam_yaw = 0.5;
    ctx.cam_pitch = 0.9;
    ctx.cam_dist = 7.0e9;
    ctx.cam_focus = v3(1e8, 2e8, 3e8);
    ctx.cam_track = -1;
    ctx.frame_slot = 3;
    ctx.firing_frame_slot = 1;
    ctx.pred_exp = 17;
    ctx.body_pred_exp = 17;
    ctx.history_seconds = 86400.0;
    ctx.fire_predict_seconds = 86400.0;
    snprintf(ctx.scenario, sizeof(ctx.scenario), "config/solar_system.json");
    snprintf(ctx.name, sizeof(ctx.name), "Golden LEO");
    ctx.level = -1;
    ctx.history = &tr[ship];

    char path[600];
    snprintf(path, sizeof(path), "%s/saves/world_a.pwz", g_root);
    snprintf(ctx.savepoint, sizeof(ctx.savepoint), "latest");
    int ok_a = save_write(&sys, &ctx, path);
    snprintf(path, sizeof(path), "%s/saves/world_a.state.json", g_root);
    write_semantic_state(path, &sys, ship);

    /* world_b: one resolved node + prediction. */
    FlightPlan *pl = plan_selected(&sys);
    if (pl) plan_insert_manoeuvre(pl, 0, sys.sim_time + 3600.0, v3(100.0, 0.0, 0.0), earth);
    Prediction pred;
    memset(&pred, 0, sizeof(pred));
    prediction_compute(&sys, 86400.0, 86400.0, 86400.0, &pred, NULL);
    prediction_free(&pred);
    snprintf(path, sizeof(path), "%s/saves/world_b.pwz", g_root);
    snprintf(ctx.savepoint, sizeof(ctx.savepoint), "latest");
    snprintf(ctx.name, sizeof(ctx.name), "Golden LEO with node");
    int ok_b = save_write(&sys, &ctx, path);
    snprintf(path, sizeof(path), "%s/saves/world_b.state.json", g_root);
    write_semantic_state(path, &sys, ship);

    /* Round-trip: read both archives back and compare semantic state. */
    snprintf(path, sizeof(path), "%s/saves/roundtrip.json", g_root);
    FILE *rf = fopen(path, "w");
    if (!rf) { fail("roundtrip.json"); } else {
        fprintf(rf, "{\n");
        const char *files[2] = {"world_a.pwz", "world_b.pwz"};
        int oks[2] = {ok_a, ok_b};
        for (int k = 0; k < 2; k++) {
            char spath[600];
            snprintf(spath, sizeof(spath), "%s/saves/%s", g_root, files[k]);
            System loaded;
            SaveContext lctx;
            memset(&loaded, 0, sizeof(loaded));
            memset(&lctx, 0, sizeof(lctx));
            int read_ok = save_read(spath, NULL, &loaded, &lctx);
            double dt = 0.0, dp = 0.0, dv = 0.0;
            int lship = body_index(&loaded, "Ship");
            if (read_ok && lship >= 0) {
                dt = loaded.sim_time - sys.sim_time;
                dp = v3_len(v3_sub(loaded.bodies[lship].pos, sys.bodies[ship].pos));
                dv = v3_len(v3_sub(loaded.bodies[lship].vel, sys.bodies[ship].vel));
            }
            double probe_t = 0.0;
            int probe_n = -1;
            char probe_scen[256] = "", probe_name[128] = "";
            int probe_ok = save_probe(spath, NULL, &probe_t, &probe_n, probe_scen,
                                      sizeof(probe_scen), probe_name, sizeof(probe_name));
            fprintf(rf, "  \"%s\": {\"write_ok\": %s, \"read_ok\": %s, \"probe_ok\": %s, \"dt\": %.17g, \"dpos\": %.17g, \"dvel\": %.17g, \"probe_sim_time\": %.17g, \"probe_n_ships\": %d, \"probe_scenario\": ",
                    files[k], oks[k] ? "true" : "false", read_ok ? "true" : "false",
                    probe_ok ? "true" : "false", dt, dp, dv, probe_t, probe_n);
            jstr(rf, probe_scen);
            fprintf(rf, "}%s", k == 0 ? ",\n" : "\n");
            if (read_ok) {
                if (k == 0 && lctx.history_loaded.count > 0) {
                    char hp[600];
                    snprintf(hp, sizeof(hp), "%s/saves/world_a.history.csv", g_root);
                    FILE *hf = fopen(hp, "w");
                    if (hf) {
                        fprintf(hf, "t,x,y,z\n");
                        for (int i = 0; i < lctx.history_loaded.count; i++)
                            fprintf(hf, "%.17g,%.17g,%.17g,%.17g\n",
                                    lctx.history_loaded.t[i],
                                    lctx.history_loaded.p[i].x,
                                    lctx.history_loaded.p[i].y,
                                    lctx.history_loaded.p[i].z);
                        fclose(hf);
                    }
                }
                trail_free(&lctx.history_loaded);
                system_free(&loaded);
            }
        }
        fprintf(rf, "}\n");
        fclose(rf);
    }
    for (int i = 0; i < n; i++) trail_free(&tr[i]);
    printf("saves done (write_a=%d write_b=%d)\n", ok_a, ok_b);
out:
    system_ephemeris_close(&sys, &spk);
    system_free(&sys);
}

static void gen_prediction(void) {
    System sys;
    ViewConfig view;
    SpkSet spk;
    memset(&spk, 0, sizeof(spk));
    if (!load_world(&sys, &spk, &view)) { fail("pred: load"); return; }
    int ship = body_index(&sys, "Ship");
    int earth = body_index(&sys, "Earth");
    if (ship < 0 || earth < 0) { fail("pred: bodies"); goto out; }
    set_kepler(&sys, ship, earth, 6.771e6, 0.0, 51.6, 20.0, 0.0, 0.0);
    system_setup_ships(&sys);
    FlightPlan *pl = plan_selected(&sys);
    if (pl) plan_insert_manoeuvre(pl, 0, 3600.0, v3(100.0, 0.0, 0.0), earth);
    Prediction pred;
    memset(&pred, 0, sizeof(pred));
    if (!prediction_compute(&sys, 2.0 * 86400.0, 2.0 * 86400.0, 86400.0, &pred, NULL)) {
        fail("pred: compute");
        goto out;
    }
    char path[600];
    snprintf(path, sizeof(path), "%s/predictions/coast.csv", g_root);
    FILE *cf = fopen(path, "w");
    if (cf) {
        fprintf(cf, "t,x,y,z\n");
        for (double t = 0.0; t <= 2.0 * 86400.0 + 1e-6; t += 600.0) {
            vec3 p;
            if (trail_position_at(&pred.unperturbed[ship], t, &p))
                fprintf(cf, "%.17g,%.17g,%.17g,%.17g\n", t, p.x, p.y, p.z);
        }
        fclose(cf);
    }
    snprintf(path, sizeof(path), "%s/predictions/plan.csv", g_root);
    FILE *pf = fopen(path, "w");
    if (pf) {
        fprintf(pf, "t,x,y,z\n");
        if (pred.perturbed) {
            for (double t = 0.0; t <= 2.0 * 86400.0 + 1e-6; t += 600.0) {
                vec3 p;
                if (trail_position_at(&pred.perturbed[ship], t, &p))
                    fprintf(pf, "%.17g,%.17g,%.17g,%.17g\n", t, p.x, p.y, p.z);
            }
        }
        fclose(pf);
    }
    snprintf(path, sizeof(path), "%s/predictions/prediction.json", g_root);
    FILE *jf = fopen(path, "w");
    if (!jf) { fail("prediction.json"); } else {
        fprintf(jf, "{\n  \"has_maneuver\": %s,\n", pred.has_maneuver ? "true" : "false");
        fprintf(jf, "  \"plan_n\": %d,\n", pred.plan_n);
        fprintf(jf, "  \"burn_time\": %.17g,\n", pred.burn_time);
        fprintf(jf, "  \"t_start\": %.17g,\n  \"t_end\": %.17g,\n", pred.t_start, pred.t_end);
        fprintf(jf, "  \"impact\": {\"hit\": %s, \"body\": %d, \"pos\": ",
                pred.impact.hit ? "true" : "false", pred.impact.body);
        jvec(jf, pred.impact.pos);
        fprintf(jf, "},\n  \"plan_impact\": {\"hit\": %s, \"body\": %d, \"pos\": ",
                pred.plan_impact.hit ? "true" : "false", pred.plan_impact.body);
        jvec(jf, pred.plan_impact.pos);
        fprintf(jf, "},\n  \"resolved_dv\": ");
        if (pl && pl->n > 0) jvec(jf, pl->m[0].dv); else fprintf(jf, "[0,0,0]");
        fprintf(jf, ",\n  \"plan_markers\": [");
        for (int i = 0; i < pred.plan_n; i++) {
            if (i) fputc(',', jf);
            fprintf(jf, "\n    {\"t\": %.17g, \"pos\": ", pred.plan_t[i]);
            jvec(jf, pred.plan_pos[i]);
            fprintf(jf, ", \"dv\": ");
            jvec(jf, pred.plan_dv[i]);
            fprintf(jf, ", \"anomalous\": %s}",
                    pred.plan_anomalous[i] ? "true" : "false");
        }
        fprintf(jf, "\n  ]\n}\n");
        fclose(jf);
    }
    prediction_free(&pred);
    printf("prediction done\n");
out:
    system_ephemeris_close(&sys, &spk);
    system_free(&sys);
}

int main(int argc, char **argv) {
    if (argc > 1) g_root = argv[1];
    printf("golden_gen: root=%s\n", g_root);
    static const Scenario scenarios[] = {
        {"01_leo_coast", "Circular 400 km LEO, 51.6 deg, 30 days coast",
         "Earth", 0, 6.771e6, 0.0, 51.6, 20.0, 0.0, 0.0, 0, 0, 0,
         30 * 86400.0, 21600.0, 0, 0},
        {"02_eccentric", "Eccentric Earth orbit a=12000 km e=0.35, 30 days",
         "Earth", 0, 1.2e7, 0.35, 28.0, 45.0, 60.0, 0.0, 0, 0, 0,
         30 * 86400.0, 21600.0, 0, 0},
        {"03_node_burn", "LEO + one finite node burn (300,0,50 m/s) at t=1800 s, 7 days",
         "Earth", 0, 6.771e6, 0.0, 51.6, 20.0, 0.0, 0.0, 0, 0, 0,
         7 * 86400.0, 3600.0, 0, 1},
        {"04_reentry_crash", "150 km, 7400 m/s, -10 deg entry: atmosphere + impact, 2 h cap",
         "Earth", 1, 0, 0, 0, 0, 0, 0, 150000.0, 7400.0, -10.0,
         7200.0, 60.0, 0, 0},
        {"05_reentry_overheat", "120 km, 11000 m/s, -30 deg entry, max_skin_temp=1200 K: overheat",
         "Earth", 1, 0, 0, 0, 0, 0, 0, 120000.0, 11000.0, -30.0,
         3600.0, 30.0, 1, 0},
        {"06_heliocentric", "Heliocentric a=1.5 AU e=0.2, 1 year",
         "Sun", 0, 1.5 * 1.495978707e11, 0.2, 5.0, 30.0, 10.0, 0.0, 0, 0, 0,
         365.0 * 86400.0, 86400.0, 0, 0},
    };
    int nsc = (int)(sizeof(scenarios) / sizeof(scenarios[0]));
    for (int i = 0; i < nsc; i++) run_scenario(&scenarios[i]);
    gen_frames();
    gen_saves();
    gen_prediction();

    char path[600];
    snprintf(path, sizeof(path), "%s/scenarios/index.json", g_root);
    FILE *f = fopen(path, "w");
    if (f) {
        fprintf(f, "{\"scenarios\": [\n");
        for (int i = 0; i < nsc; i++) {
            fprintf(f, "  {\"id\": "); jstr(f, scenarios[i].id);
            fprintf(f, ", \"description\": "); jstr(f, scenarios[i].desc);
            fprintf(f, "}%s\n", i + 1 < nsc ? "," : "");
        }
        fprintf(f, "]}\n");
        fclose(f);
    }
    printf("golden_gen: done\n");
    return 0;
}
