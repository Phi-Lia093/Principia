/* test_save.c - save/load round-trip: save a warped state with a multi-node
 * flight plan, load it back, assert the state is identical, then continue
 * warping the loaded system and compare against a save-free twin (proving
 * the load restores a deterministic session). */

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "config.h"
#include "cJSON.h"
#include "pack.h"
#include "physics.h"
#include "prediction.h"
#include "save.h"
#include "spk.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

static int failures = 0;
#define CHECK(cond, what)                                                   \
    do {                                                                    \
        if (!(cond)) {                                                      \
            printf("FAIL: %s\n", what);                                     \
            failures++;                                                     \
        } else {                                                            \
            printf("PASS: %s\n", what);                                     \
        }                                                                   \
    } while (0)

#define CHECK_NEAR(a, b, tol, what)                                         \
    do {                                                                    \
        double _a = (a), _b = (b);                                          \
        if (!isfinite(_a) || !isfinite(_b) || fabs(_a - _b) > (tol)) {      \
            printf("FAIL: %s (%.6e vs %.6e)\n", what, _a, _b);             \
            failures++;                                                     \
        } else {                                                            \
            printf("PASS: %s\n", what);                                     \
        }                                                                   \
    } while (0)

static int body_index(const System *s, const char *name) {
    for (int i = 0; i < s->count; i++)
        if (strcmp(s->bodies[i].def.name, name) == 0) return i;
    return -1;
}

int main(int argc, char **argv) {
    const char *path = argc > 1 ? argv[1] : "config/solar_system.json";
    System sys;
    ViewConfig view;
    if (!config_load(path, &sys, &view)) return 1;

    SpkSet spk;
    bool need_ephem = false;
    for (int i = 0; i < sys.count; i++)
        if (sys.bodies[i].def.ephemeris) { need_ephem = true; break; }
    if (need_ephem) {
        if (!system_ephemeris_open(&sys, &spk)) return 1;
        system_refresh_ephemeris(&sys);
    }

    int ship = body_index(&sys, "Ship");
    CHECK(ship >= 0, "save: ship present");
    if (ship < 0) return 1;

    /* Warp a couple of days and plan two burns; the plan-trail integration
     * resolves the nodes (so the save carries the resolved impulses). */
    system_warp(&sys, 2.0 * 86400.0, NULL);
    FlightPlan *pl = plan_selected(&sys);
    plan_insert_manoeuvre(pl, 0, sys.sim_time + 3600.0, v3(30.0, 0, 0), -1);
    plan_insert_manoeuvre(pl, 1, sys.sim_time + 7200.0, v3(20.0, 5.0, 0), -1);
    Prediction pred = {0};
    CHECK(prediction_compute(&sys, 86400.0, 86400.0, 86400.0, &pred, NULL),
          "save: plan trail computed");
    CHECK(v3_len(pl->m[0].dv) > 1.0, "save: node 0 resolved");
    CHECK(v3_len(pl->m[1].dv) > 1.0, "save: node 1 resolved");
    prediction_free(&pred);

    SaveContext ctx = {0};
    ctx.cam_yaw = 0.5;
    ctx.cam_pitch = 0.9;
    ctx.cam_dist = 7.0e9;
    ctx.cam_focus = v3(1e8, 2e8, 3e8);
    ctx.cam_track = -1;
    ctx.frame_slot = 3;
    ctx.firing_frame_slot = 1;
    ctx.pred_exp = 17;
    ctx.history_seconds = 3600.0;
    ctx.fire_predict_seconds = 7200.0;
    snprintf(ctx.scenario, sizeof(ctx.scenario), "%s", path);

    const char *save_path = "/tmp/principia_test_save.pwz";
    snprintf(ctx.savepoint, sizeof(ctx.savepoint), "latest");
    /* Give the ship a non-zero dv_used record + a hot skin so the save
     * carries them. */
    system_active_ship(&sys)->dv_used = 1234.5;
    system_active_ship(&sys)->skin_temp = 987.3;
    /* Give the ship a flight-history trail (unbounded, full-length) and ask
     * the writer to pack it into the archive's .hist entry. */
    {
        Trail hist;
        trail_init(&hist, 64);
        hist.unbounded = true;
        for (int k = 0; k < 5000; k++) {
            double tt = 100.0 * k;
            trail_append(&hist, v3(tt, 2.0 * tt, 3.0 * tt), tt);
        }
        ctx.history = &hist;
        CHECK(save_write(&sys, &ctx, save_path), "save: write");
        ctx.history = NULL;
        trail_free(&hist);
    }

    System loaded;
    SaveContext lctx;
    CHECK(save_read(save_path, NULL, &loaded, &lctx), "save: read");
    CHECK(loaded.count == sys.count, "save: body count");
    CHECK(body_index(&loaded, "Ship") >= 0, "save: ship index preserved");
    /* The ship's flight history must survive delta-code/decode exactly. */
    {
        const Trail *h = &lctx.history_loaded;
        CHECK(h->count == 5000, "save: history count round-trips");
        bool ok = h->count == 5000;
        for (int k = 0; k < 5000 && ok; k++) {
            vec3 want = v3(100.0 * k, 2.0 * 100.0 * k, 3.0 * 100.0 * k);
            if (v3_dist(h->p[k], want) > 1e-9) ok = false;
            if (fabs(h->t[k] - 100.0 * k) > 1e-9) ok = false;
        }
        CHECK(ok, "save: history points exact after round-trip");
        trail_free(&lctx.history_loaded);
    }

    /* Compare bodies: live pos/vel/mass for every body. */
    {
        bool ok = true;
        for (int i = 0; i < sys.count; i++) {
            double dp = v3_dist(sys.bodies[i].pos, loaded.bodies[i].pos);
            double dv = v3_dist(sys.bodies[i].vel, loaded.bodies[i].vel);
            double mscale = fabs(sys.bodies[i].def.mass) + 1.0;
            double dm = fabs(sys.bodies[i].mass - loaded.bodies[i].mass);
            if (dp > 1.0 || dv > 1e-3 || dm > mscale * 1e-12) { ok = false; break; }
        }
        CHECK(ok, "save: bodies identical (pos/vel/mass)");
    }
    CHECK_NEAR(loaded.sim_time, sys.sim_time, 1e-6, "save: sim_time");
    CHECK_NEAR(loaded.epoch_jd, sys.epoch_jd, 1e-9, "save: epoch_jd");
    {
        const ShipState *sa = system_active_ship_c(&sys);
        const ShipState *sb = system_active_ship_c(&loaded);
        CHECK(sa && sb && sa->firing_center == sb->firing_center,
              "save: firing_center");
        CHECK(sa && sb && fabs(sa->dv_used - sb->dv_used) < 1e-6,
              "save: dv_used round-trips");
        CHECK(sa && sb && fabs(sa->skin_temp - sb->skin_temp) < 1e-6,
              "save: skin_temp round-trips");
    }
    CHECK(loaded.icfg.h_max == sys.icfg.h_max, "save: integrator h_max");

    /* Compare the flight plan. */
    {
        const FlightPlan *a = plan_selected_c(&sys);
        const FlightPlan *b = plan_selected_c(&loaded);
        bool ok = a && b && a->n == b->n && a->focus == b->focus;
        for (int k = 0; ok && k < a->n; k++) {
            ok = fabs(a->m[k].burn_time - b->m[k].burn_time) < 1e-6 &&
                 fabs(a->m[k].dv_tnb.x - b->m[k].dv_tnb.x) < 1e-6 &&
                 fabs(a->m[k].dv_tnb.y - b->m[k].dv_tnb.y) < 1e-6 &&
                 fabs(a->m[k].dv_tnb.z - b->m[k].dv_tnb.z) < 1e-6 &&
                 a->m[k].firing_center == b->m[k].firing_center &&
                 a->m[k].executed == b->m[k].executed;
        }
        CHECK(ok, "save: flight plan identical");
    }
    CHECK_NEAR(lctx.cam_yaw, ctx.cam_yaw, 1e-9, "save: camera yaw");
    CHECK(lctx.frame_slot == ctx.frame_slot, "save: frame slot");
    CHECK(lctx.pred_exp == ctx.pred_exp, "save: pred exp");
    CHECK(strcmp(lctx.scenario, ctx.scenario) == 0, "save: scenario path");

    /* Determinism: continue warping the loaded system and a fresh twin of
     * the ORIGINAL state (same plan), then compare the end states. */
    {
        System twin;
        system_init(&twin);
        twin.G = sys.G;
        twin.icfg = sys.icfg;
        twin.epoch_jd = sys.epoch_jd;
        twin.ephem = sys.ephem;
        twin.count = sys.count;
        twin.sim_time = sys.sim_time;
        twin.bodies = (Body *)malloc(sizeof(Body) * (size_t)sys.count);
        memcpy(twin.bodies, sys.bodies, sizeof(Body) * (size_t)sys.count);
        if (sys.n_ships > 0) {
            twin.ships = (ShipState *)malloc(sizeof(ShipState) * (size_t)sys.n_ships);
            memcpy(twin.ships, sys.ships,
                   sizeof(ShipState) * (size_t)sys.n_ships);
            /* Deep-copy the plan sets so freeing the twin never touches the
             * original system's dynamic plan arrays. */
            for (int shi = 0; shi < sys.n_ships; shi++) {
                memset(&twin.ships[shi].plan_set, 0, sizeof(FlightPlans));
                plan_set_copy_into(&twin.ships[shi].plan_set,
                                   &sys.ships[shi].plan_set);
            }
        }
        twin.n_ships = sys.n_ships;
        twin.active_ship = sys.active_ship;
        snprintf(twin.ephemeris_file, sizeof(twin.ephemeris_file), "%s",
                 sys.ephemeris_file);

        /* Attach the kernel set to the loaded system first (the resolution
         * below must treat the ephemeris planets as kernel-driven). */
        SpkSet spk2;
        if (need_ephem) {
            if (!system_ephemeris_open(&loaded, &spk2)) return 1;
            system_refresh_ephemeris(&loaded);
        }

        /* Resolve the loaded plan's nodes the same way the game's prediction
         * worker does on load (the twin already carries resolved impulses). */
        Prediction lpred = {0};
        prediction_compute(&loaded, 86400.0, 86400.0, 86400.0, &lpred, NULL);
        prediction_free(&lpred);

        system_warp(&twin, twin.sim_time + 4.0 * 86400.0, NULL);
        system_warp(&loaded, loaded.sim_time + 4.0 * 86400.0, NULL);

        bool ok = fabs(twin.sim_time - loaded.sim_time) < 1e-6;
        for (int i = 0; ok && i < sys.count; i++) {
            double dp = v3_dist(twin.bodies[i].pos, loaded.bodies[i].pos);
            double dv = v3_dist(twin.bodies[i].vel, loaded.bodies[i].vel);
            if (dp > 1e3 || dv > 0.1) { ok = false; break; }
        }
        CHECK(ok, "save: loaded session continues deterministically");
        const FlightPlan *a = plan_selected_c(&twin);
        const FlightPlan *b = plan_selected_c(&loaded);
        CHECK(a && b && a->n == b->n && a->m[0].executed && a->m[1].executed,
              "save: plan nodes executed by the continued warp");

        if (need_ephem) system_ephemeris_close(&loaded, &spk2);
        system_free(&twin);
    }

    /* Damage detection: flipping a payload byte must make the archive
     * unreadable (the payload CRC fails), not silently corrupt the state. */
    {
        FILE *f = fopen(save_path, "r+b");
        CHECK(f != NULL, "save: corrupt-test open");
        if (f) {
            fseek(f, 0, SEEK_END);
            long len = ftell(f);
            if (len > 200) {
                fseek(f, len - 30, SEEK_SET);   /* deep inside the payload */
                char b = 0;
                if (fread(&b, 1, 1, f) == 1) {
                    fseek(f, len - 30, SEEK_SET);
                    b = (char)(b ^ 0x5A);
                    fwrite(&b, 1, 1, f);
                    fflush(f);
                }
            }
            fclose(f);
        }
        System bad;
        SaveContext bctx;
        CHECK(!save_read(save_path, NULL, &bad, &bctx),
              "save: corrupted payload is rejected");
        if (bad.count > 0) system_free(&bad);
        /* Restore a clean archive for the forward-compat check below. */
        remove(save_path);
        CHECK(save_write(&sys, &ctx, save_path), "save: restore after corrupt");
    }

    /* Unknown keys must be ignored (forward compatibility): rewrite the
     * archive's state entry with an extra top-level section and load again. */
    /* Unknown keys must be ignored (forward compatibility): rewrite the
     * archive's state entry with an extra top-level section and load again. */
    {
        PackArchive a;
        CHECK(pack_open(save_path, &a), "save: forward-compat pack_open");
        if (a.n_entries > 0) {
            size_t slen = 0;
            if (pack_get(&a, "latest.state", &slen)) {
                const void *sdata = pack_get(&a, "latest.state", &slen);
                char *buf = (char *)malloc(slen + 1);
                memcpy(buf, sdata, slen);
                buf[slen] = 0;
                cJSON *root = cJSON_Parse(buf);
                free(buf);
                CHECK(root != NULL, "save: forward-compat state parse");
                if (root) {
                    cJSON *fut = cJSON_CreateObject();
                    cJSON_AddNumberToObject(fut, "answer", 42);
                    cJSON_AddItemToObject(root, "future_feature", fut);
                    char *text = cJSON_Print(root);
                    cJSON_Delete(root);
                    PackBlob upd[1] = {{"latest.state", PACK_T_STATE, text,
                                        strlen(text)}};
                    CHECK(pack_update(save_path, upd, 1, pck_fresh_salt(),
                                      true),
                          "save: forward-compat pack_update");
                    free(text);
                }
            }
            pack_close(&a);
        }
        System fwd;
        SaveContext fctx;
        CHECK(save_read(save_path, NULL, &fwd, &fctx),
              "save: forward-compat (unknown key ignored)");
        if (fwd.count > 0) {
            CHECK(fabs(fwd.sim_time - sys.sim_time) < 1e-6,
                  "save: forward-compat state preserved");
            system_free(&fwd);
        }
    }

    if (need_ephem) system_ephemeris_close(&sys, &spk);
    system_free(&sys);
    system_free(&loaded);

    /* Unlimited plan: a plan may hold far more than the old fixed 16-node
     * cap, and every node (executed history included) survives save/load. */
    {
        System big;
        system_init(&big);
        if (!config_load(path, &big, &view)) return 1;
        SpkSet bigspk;
        if (need_ephem) {
            if (!system_ephemeris_open(&big, &bigspk)) return 1;
            system_refresh_ephemeris(&big);
        }
        FlightPlan *bpl = plan_selected(&big);
        const int N = 40;   /* > the old 16-node fixed cap */
        for (int k = 0; k < N; k++)
            plan_insert_manoeuvre(bpl, k, 1000.0 + 100.0 * k,
                                  v3(10.0 + k, 0, 0), -1);
        CHECK(bpl->n == N, "plan: unlimited node list grows past the old cap");
        SaveContext bctx = {0};
        snprintf(bctx.scenario, sizeof(bctx.scenario), "%s", path);
        const char *big_save = "/tmp/principia_big_plan.pwz";
        CHECK(save_write(&big, &bctx, big_save), "plan: big-plan save writes");
        System bload;
        SaveContext blctx;
        CHECK(save_read(big_save, NULL, &bload, &blctx),
              "plan: big-plan load reads");
        const FlightPlan *lb = plan_selected_c(&bload);
        bool ok = lb && lb->n == N;
        for (int k = 0; ok && k < N; k++) {
            ok = fabs(lb->m[k].burn_time - (1000.0 + 100.0 * k)) < 1e-6 &&
                 fabs(lb->m[k].dv_tnb.x - (10.0 + k)) < 1e-6;
        }
        CHECK(ok, "plan: all 40 nodes round-trip through save/load");
        system_free(&bload);
        if (need_ephem) system_ephemeris_close(&big, &bigspk);
        system_free(&big);
    }

    if (failures) {
        printf("test_save: %d check(s) FAILED\n", failures);
        return 1;
    }
    printf("test_save: ALL PASSED\n");
    return 0;
}
