#include "save.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "config.h"   /* gravity_models_attach: re-attach models by name */
#include "histenc.h"
#include "pack.h"
#include "platform.h"

/* A savepoint slot is folded into the archive entry name "<slot>.state" /
 * "<slot>.hist"; PACK_NAME_MAX limits the entry name, so long player-chosen
 * slots are truncated here (state and history truncate identically). */
#define SAVE_SLOT_MAX (PACK_NAME_MAX - 6)   /* room for ".state" / ".hist" */

static const char *body_type_str(int type) {
    if (type == BODY_STAR) return "star";
    if (type == BODY_SHIP) return "ship";
    return "planet";
}

static void vec3_to_json(cJSON *obj, const char *key, vec3 v) {
    cJSON *arr = cJSON_CreateArray();
    cJSON_AddItemToArray(arr, cJSON_CreateNumber(v.x));
    cJSON_AddItemToArray(arr, cJSON_CreateNumber(v.y));
    cJSON_AddItemToArray(arr, cJSON_CreateNumber(v.z));
    cJSON_AddItemToObject(obj, key, arr);
}

/* Sanitize a savepoint slot into a safe archive-entry name (same rule as the
 * world id: lowercase, spaces -> '_', alnum/'-'/'_'/'.' kept, else dropped). */
static void sanitize_slot(const char *name, char *out, size_t n) {
    size_t j = 0;
    if (!name) name = "";
    for (size_t i = 0; name[i] && j + 1 < n; i++) {
        unsigned char c = (unsigned char)name[i];
        if (c == ' ') { out[j++] = '_'; }
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9'))
            out[j++] = (char)c;
        else if (c >= 'A' && c <= 'Z')
            out[j++] = (char)(c - 'A' + 'a');
        else if (c == '-' || c == '_' || c == '.')
            out[j++] = (char)c;
    }
    out[j] = 0;
    if (j == 0) snprintf(out, n, "latest");
}

static void state_entry_name(const char *slot, char *out, size_t n) {
    snprintf(out, n, "%.*s.state", (int)SAVE_SLOT_MAX, slot);
}

static void hist_entry_name(const char *slot, char *out, size_t n) {
    snprintf(out, n, "%.*s.hist", (int)SAVE_SLOT_MAX, slot);
}

static cJSON *plan_to_json(const FlightPlan *pl) {
    cJSON *p = cJSON_CreateObject();
    cJSON_AddNumberToObject(p, "final_time", pl->final_time);
    cJSON_AddNumberToObject(p, "focus", pl->focus);
    cJSON *mn = cJSON_CreateArray();
    for (int k = 0; k < pl->n; k++) {
        const Manoeuvre *m = &pl->m[k];
        cJSON *mo = cJSON_CreateObject();
        cJSON_AddNumberToObject(mo, "burn_time", m->burn_time);
        vec3_to_json(mo, "dv_tnb", m->dv_tnb);
        cJSON_AddNumberToObject(mo, "firing_center", m->firing_center);
        cJSON_AddBoolToObject(mo, "executed", m->executed);
        cJSON_AddItemToArray(mn, mo);
    }
    cJSON_AddItemToObject(p, "manoeuvres", mn);
    return p;
}

/* ------------------------------------------------------------------ */
/* Writer                                                              */
/* ------------------------------------------------------------------ */

bool save_write(const System *sys, const SaveContext *ctx, const char *path) {
    if (!path || !ctx) return false;
    char sp[128];
    snprintf(sp, sizeof(sp), "%s", ctx->savepoint[0] ? ctx->savepoint : "latest");
    char ssp[96];
    sanitize_slot(sp, ssp, sizeof(ssp));

    cJSON *root = cJSON_CreateObject();
    if (!root) return false;

    cJSON_AddNumberToObject(root, "save_version", SAVE_VERSION);

    /* meta: what produced this save + the master clock + world identity. */
    cJSON *meta = cJSON_CreateObject();
    cJSON_AddStringToObject(meta, "scenario", ctx->scenario);
    cJSON_AddStringToObject(meta, "name", ctx->name);
    cJSON_AddStringToObject(meta, "savepoint", sp);
    cJSON_AddNumberToObject(meta, "epoch_jd", sys->epoch_jd);
    cJSON_AddNumberToObject(meta, "sim_time", sys->sim_time);
    cJSON_AddItemToObject(root, "meta", meta);

    /* system: physics constants, integrator, bodies, per-vessel state. */
    cJSON *system = cJSON_CreateObject();
    cJSON_AddNumberToObject(system, "G", sys->G);
    cJSON_AddNumberToObject(system, "active_ship", sys->active_ship);
    cJSON_AddStringToObject(system, "ephemeris_file", sys->ephemeris_file);
    {
        cJSON *kernels = cJSON_CreateArray();
        int nk = sys->n_ephemeris_files > 0 ? sys->n_ephemeris_files : 1;
        if (nk > 12) nk = 12;
        for (int i = 0; i < nk; i++) {
            const char *kp = sys->ephemeris_files[i][0]
                                 ? sys->ephemeris_files[i]
                                 : sys->ephemeris_file;
            cJSON_AddItemToArray(kernels, cJSON_CreateString(kp));
        }
        cJSON_AddItemToObject(system, "kernels", kernels);
    }
    cJSON *icfg = cJSON_CreateObject();
    cJSON_AddNumberToObject(icfg, "rtol", sys->icfg.rtol);
    cJSON_AddNumberToObject(icfg, "atol_pos", sys->icfg.atol_pos);
    cJSON_AddNumberToObject(icfg, "atol_vel", sys->icfg.atol_vel);
    cJSON_AddNumberToObject(icfg, "h_initial", sys->icfg.h_initial);
    cJSON_AddNumberToObject(icfg, "h_max", sys->icfg.h_max);
    cJSON_AddBoolToObject(icfg, "h_max_local_live",
                          sys->icfg.h_max_local_live);
    cJSON_AddNumberToObject(icfg, "trail_dt_min", sys->icfg.trail_dt_min);
    cJSON_AddNumberToObject(icfg, "trail_dt_pow", sys->icfg.trail_dt_pow);
    cJSON_AddNumberToObject(icfg, "trail_cap_total", sys->icfg.trail_cap_total);
    cJSON_AddNumberToObject(icfg, "trail_cap_min", sys->icfg.trail_cap_min);
    cJSON_AddItemToObject(system, "integrator", icfg);
    cJSON *bodies = cJSON_CreateArray();
    for (int i = 0; i < sys->count; i++) {
        const Body *b = &sys->bodies[i];
        cJSON *bj = cJSON_CreateObject();
        cJSON_AddStringToObject(bj, "name", b->def.name);
        cJSON_AddStringToObject(bj, "type", body_type_str(b->def.type));
        cJSON_AddStringToObject(bj, "parent", b->def.parent);
        cJSON_AddNumberToObject(bj, "mass", b->def.mass);
        cJSON_AddNumberToObject(bj, "radius", b->def.radius);
        cJSON_AddNumberToObject(bj, "gm", b->def.gm);
        vec3_to_json(bj, "color", b->def.color);
        cJSON_AddNumberToObject(bj, "thrust", b->def.thrust);
        cJSON_AddNumberToObject(bj, "isp", b->def.isp);
        cJSON_AddNumberToObject(bj, "fuel_kg", b->def.fuel_kg);
        cJSON_AddNumberToObject(bj, "atmo_density", b->def.atmo_density);
        cJSON_AddNumberToObject(bj, "atmo_scale_h", b->def.atmo_scale_h);
        cJSON_AddNumberToObject(bj, "drag_cd", b->def.drag_cd);
        cJSON_AddNumberToObject(bj, "max_skin_temp", b->def.max_skin_temp);
        cJSON_AddNumberToObject(bj, "torque", b->def.torque);
        cJSON_AddNumberToObject(bj, "rcs_thrust", b->def.rcs_thrust);
        cJSON_AddBoolToObject(bj, "ephemeris", b->def.ephemeris);
        cJSON_AddNumberToObject(bj, "naif_id", b->def.naif_id);
        vec3_to_json(bj, "pos", b->pos);
        vec3_to_json(bj, "vel", b->vel);
        cJSON_AddNumberToObject(bj, "mass_now", b->mass);
        cJSON_AddItemToArray(bodies, bj);
    }
    cJSON_AddItemToObject(system, "bodies", bodies);
    /* Per-vessel state: plan sets, burn-plot frames, throttle/direction.
     * The ship's flight history is NOT in the JSON anymore - it lives in the
     * archive's "<slot>.hist" entry (delta-coded, compressed + obfuscated). */
    cJSON *ships = cJSON_CreateArray();
    for (int i = 0; i < sys->n_ships; i++) {
        const ShipState *sh = &sys->ships[i];
        cJSON *sj = cJSON_CreateObject();
        cJSON_AddStringToObject(sj, "body", sys->bodies[sh->body].def.name);
        cJSON_AddNumberToObject(sj, "firing_center", sh->firing_center);
        cJSON_AddNumberToObject(sj, "throttle", sh->throttle);
        cJSON_AddNumberToObject(sj, "rcs_mode", sh->rcs_mode ? 1 : 0);
        cJSON_AddNumberToObject(sj, "burn_direction", sh->burn_direction);
        cJSON_AddNumberToObject(sj, "dv_used", sh->dv_used);
        cJSON_AddNumberToObject(sj, "skin_temp", sh->skin_temp);
        vec3_to_json(sj, "att_fwd", sh->att_fwd);
        vec3_to_json(sj, "att_up", sh->att_up);
        vec3_to_json(sj, "angvel", sh->angvel);
        cJSON_AddNumberToObject(sj, "torque_max", sh->torque_max);
        cJSON *fps = cJSON_CreateObject();
        cJSON_AddNumberToObject(fps, "selected", sh->plan_set.selected);
        cJSON *plans = cJSON_CreateArray();
        for (int p = 0; p < sh->plan_set.n; p++)
            cJSON_AddItemToArray(plans, plan_to_json(&sh->plan_set.p[p]));
        cJSON_AddItemToObject(fps, "plans", plans);
        cJSON_AddItemToObject(sj, "plan_set", fps);
        cJSON_AddItemToArray(ships, sj);
    }
    cJSON_AddItemToObject(system, "ships", ships);
    cJSON_AddItemToObject(root, "system", system);

    /* view: frames + prediction/UI windows. */
    cJSON *view = cJSON_CreateObject();
    cJSON_AddNumberToObject(view, "frame_slot", ctx->frame_slot);
    cJSON_AddNumberToObject(view, "firing_frame_slot", ctx->firing_frame_slot);
    cJSON_AddNumberToObject(view, "pred_exp", ctx->pred_exp);
    cJSON_AddNumberToObject(view, "body_pred_exp", ctx->body_pred_exp);
    cJSON_AddNumberToObject(view, "history_seconds", ctx->history_seconds);
    cJSON_AddNumberToObject(view, "fire_predict_seconds",
                            ctx->fire_predict_seconds);
    /* Challenge/campaign context (optional). */
    cJSON *ch = cJSON_CreateObject();
    cJSON_AddNumberToObject(ch, "level", ctx->level);
    cJSON_AddNumberToObject(ch, "level_start_time", ctx->level_start_time);
    cJSON_AddNumberToObject(ch, "level_start_dv", ctx->level_start_dv);
    cJSON *ed = cJSON_CreateArray();
    for (int i = 0; i < 6; i++)
        cJSON_AddItemToArray(ed, cJSON_CreateNumber(ctx->editable[i]));
    cJSON_AddItemToObject(ch, "editable", ed);
    cJSON_AddItemToObject(root, "challenge", ch);
    cJSON_AddItemToObject(root, "view", view);

    /* camera pose. */
    cJSON *cam = cJSON_CreateObject();
    cJSON_AddNumberToObject(cam, "yaw", ctx->cam_yaw);
    cJSON_AddNumberToObject(cam, "pitch", ctx->cam_pitch);
    cJSON_AddNumberToObject(cam, "dist", ctx->cam_dist);
    vec3_to_json(cam, "focus", ctx->cam_focus);
    cJSON_AddNumberToObject(cam, "track_body", ctx->cam_track);
    cJSON_AddItemToObject(root, "camera", cam);

    char *text = cJSON_Print(root);
    cJSON_Delete(root);
    if (!text) return false;

    /* History: delta-coded bin (or NULL -> remove a stale .hist entry). */
    uint8_t *hist = NULL;
    size_t hist_len = 0;
    bool has_hist = ctx->history && ctx->history->count > 0;
    if (has_hist && !hist_encode(ctx->history, &hist, &hist_len)) {
        free(text);
        fprintf(stderr, "save: history encode failed\n");
        return false;
    }

    char sn[PACK_NAME_MAX + 1], hn[PACK_NAME_MAX + 1];
    state_entry_name(ssp, sn, sizeof(sn));
    hist_entry_name(ssp, hn, sizeof(hn));

    PackBlob blobs[2];
    blobs[0].name = sn;
    blobs[0].type = PACK_T_STATE;
    blobs[0].data = text;
    blobs[0].len = strlen(text);
    blobs[1].name = hn;
    blobs[1].type = PACK_T_HISTORY;
    blobs[1].data = has_hist ? hist : NULL;
    blobs[1].len = hist_len;

    bool ok;
    if (plat_file_exists(path))
        ok = pack_update(path, blobs, 2, pck_fresh_salt(), true);
    else
        ok = pack_write(path, blobs, has_hist ? 2 : 1, pck_fresh_salt(),
                        true);
    free(text);
    free(hist);
    if (!ok) fprintf(stderr, "save: write failed for %s\n", path);
    return ok;
}

/* ------------------------------------------------------------------ */
/* Reader                                                              */
/* ------------------------------------------------------------------ */

static double read_num(const cJSON *obj, const char *key, double dflt) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsNumber(v)) return v->valuedouble;
    return dflt;
}

static bool read_bool(const cJSON *obj, const char *key, bool dflt) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsBool(v)) return v->valueint != 0;
    return dflt;
}

static int read_int(const cJSON *obj, const char *key, int dflt) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsNumber(v)) return v->valueint;
    return dflt;
}

static void read_string(const cJSON *obj, const char *key, const char *dflt,
                        char *out, size_t n) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    const char *src = cJSON_IsString(v) ? v->valuestring : (dflt ? dflt : "");
    if (!n) return;
    size_t sl = strlen(src);
    size_t c = sl < n - 1 ? sl : n - 1;
    memcpy(out, src, c);
    out[c] = 0;
}

static const char *read_str_ret(const cJSON *obj, const char *key,
                                const char *dflt) {
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(v)) return v->valuestring;
    return dflt;
}

static vec3 read_vec3(const cJSON *obj, const char *key, vec3 dflt) {
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsArray(arr) && cJSON_GetArraySize(arr) == 3) {
        return v3(cJSON_GetArrayItem(arr, 0)->valuedouble,
                  cJSON_GetArrayItem(arr, 1)->valuedouble,
                  cJSON_GetArrayItem(arr, 2)->valuedouble);
    }
    return dflt;
}

static int type_from_string(const char *s) {
    if (strcmp(s, "star") == 0) return BODY_STAR;
    if (strcmp(s, "ship") == 0) return BODY_SHIP;
    return BODY_PLANET;
}

static bool read_plan(const cJSON *pj, FlightPlan *pl) {
    plan_free(pl);   /* release any existing dynamic arrays, then re-init */
    memset(pl, 0, sizeof(*pl));
    pl->focus = -1;
    pl->opt_node = -1;
    pl->final_time = read_num(pj, "final_time", 0.0);
    int focus = read_int(pj, "focus", -1);
    const cJSON *mn = cJSON_GetObjectItemCaseSensitive(pj, "manoeuvres");
    if (!cJSON_IsArray(mn)) return true;   /* an empty plan is fine */
    int n = cJSON_GetArraySize(mn);
    plan_ensure_cap(pl, n);
    for (int k = 0; k < n; k++) {
        const cJSON *mo = cJSON_GetArrayItem(mn, k);
        if (!cJSON_IsObject(mo)) continue;
        Manoeuvre *m = &pl->m[pl->n];
        memset(m, 0, sizeof(*m));
        m->burn_time = read_num(mo, "burn_time", 0.0);
        m->dv_tnb = read_vec3(mo, "dv_tnb", v3(0, 0, 0));
        m->firing_center = read_int(mo, "firing_center", -1);
        m->executed = read_bool(mo, "executed", false);
        pl->n++;
    }
    if (focus >= 0 && focus < pl->n) pl->focus = focus;
    return true;
}

/* Parse the state JSON document embedded in the archive.  Returns a cJSON
 * root (owned by the caller) or NULL. */
static cJSON *save_state_parse(PackArchive *a, const char *slot) {
    char sn[PACK_NAME_MAX + 1];
    state_entry_name(slot, sn, sizeof(sn));
    int si = pack_find(a, sn);
    if (si < 0) return NULL;
    const void *sdata = NULL;
    size_t slen = 0;
    if (!pack_get_idx(a, si, &sdata, &slen)) return NULL;
    char *buf = (char *)malloc(slen + 1);
    if (!buf) return NULL;
    memcpy(buf, sdata, slen);
    buf[slen] = 0;
    cJSON *root = cJSON_Parse(buf);
    free(buf);
    return root;
}
bool save_read(const char *path, const char *savepoint, System *sys,
               SaveContext *ctx) {
    memset(ctx, 0, sizeof(*ctx));
    system_init(sys);
    if (!path) return false;
    const char *sp = (savepoint && savepoint[0]) ? savepoint : "latest";
    char ssp[96];
    sanitize_slot(sp, ssp, sizeof(ssp));

    PackArchive a;
    if (!pack_open(path, &a)) {
        fprintf(stderr, "save: cannot open archive %s\n", path);
        return false;
    }
    cJSON *root = save_state_parse(&a, ssp);
    if (!root) {
        fprintf(stderr, "save: no savepoint '%s' in %s\n", ssp, path);
        pack_close(&a);
        return false;
    }

    int version = read_int(root, "save_version", 1);
    if (version > SAVE_VERSION) {
        fprintf(stderr,
                "save: %s is version %d, this build understands up to %d\n",
                path, version, SAVE_VERSION);
        cJSON_Delete(root);
        pack_close(&a);
        return false;
    }

    snprintf(ctx->savepoint, sizeof(ctx->savepoint), "%s", sp);

    const cJSON *meta = cJSON_GetObjectItemCaseSensitive(root, "meta");
    if (cJSON_IsObject(meta)) {
        read_string(meta, "scenario", "", ctx->scenario, sizeof(ctx->scenario));
        read_string(meta, "name", "", ctx->name, sizeof(ctx->name));
        sys->epoch_jd = read_num(meta, "epoch_jd", sys->epoch_jd);
        sys->sim_time = read_num(meta, "sim_time", 0.0);
    }

    const cJSON *system = cJSON_GetObjectItemCaseSensitive(root, "system");
    if (cJSON_IsObject(system)) {
        sys->G = read_num(system, "G", sys->G);
        read_string(system, "ephemeris_file", sys->ephemeris_file,
                    sys->ephemeris_file, sizeof(sys->ephemeris_file));
        sys->n_ephemeris_files = 0;
        const cJSON *kernels = cJSON_GetObjectItemCaseSensitive(system,
                                                                "kernels");
        if (cJSON_IsArray(kernels)) {
            int nk = cJSON_GetArraySize(kernels);
            if (nk > 12) nk = 12;
            for (int i = 0; i < nk; i++) {
                const cJSON *kj = cJSON_GetArrayItem(kernels, i);
                if (cJSON_IsString(kj)) {
                    snprintf(sys->ephemeris_files[sys->n_ephemeris_files],
                             sizeof(sys->ephemeris_files[0]), "%s",
                             kj->valuestring);
                    if (sys->n_ephemeris_files == 0)
                        snprintf(sys->ephemeris_file,
                                 sizeof(sys->ephemeris_file), "%s",
                                 kj->valuestring);
                    sys->n_ephemeris_files++;
                }
            }
        }
        if (sys->n_ephemeris_files <= 0) {
            snprintf(sys->ephemeris_files[0], sizeof(sys->ephemeris_files[0]),
                     "%s", sys->ephemeris_file);
            sys->n_ephemeris_files = 1;
        }
        const cJSON *icfg = cJSON_GetObjectItemCaseSensitive(system, "integrator");
        if (cJSON_IsObject(icfg)) {
            sys->icfg.rtol = read_num(icfg, "rtol", sys->icfg.rtol);
            sys->icfg.atol_pos = read_num(icfg, "atol_pos", sys->icfg.atol_pos);
            sys->icfg.atol_vel = read_num(icfg, "atol_vel", sys->icfg.atol_vel);
            sys->icfg.h_initial = read_num(icfg, "h_initial",
                                           sys->icfg.h_initial);
            sys->icfg.h_max = read_num(icfg, "h_max", sys->icfg.h_max);
            sys->icfg.h_max_local_live =
                read_bool(icfg, "h_max_local_live",
                          sys->icfg.h_max_local_live);
            sys->icfg.trail_dt_min = read_num(icfg, "trail_dt_min",
                                              sys->icfg.trail_dt_min);
            sys->icfg.trail_dt_pow = read_num(icfg, "trail_dt_pow",
                                              sys->icfg.trail_dt_pow);
            sys->icfg.trail_cap_total = read_int(icfg, "trail_cap_total", 0);
            sys->icfg.trail_cap_min = read_int(icfg, "trail_cap_min", 0);
        }

        const cJSON *bodies = cJSON_GetObjectItemCaseSensitive(system, "bodies");
        if (cJSON_IsArray(bodies) && cJSON_GetArraySize(bodies) > 0) {
            int n = cJSON_GetArraySize(bodies);
            sys->count = n;
            sys->bodies = (Body *)calloc((size_t)n, sizeof(Body));
            for (int i = 0; i < n; i++) {
                const cJSON *bj = cJSON_GetArrayItem(bodies, i);
                if (!cJSON_IsObject(bj)) continue;
                Body *b = &sys->bodies[i];
                read_string(bj, "name", "?", b->def.name, sizeof(b->def.name));
                read_string(bj, "parent", "", b->def.parent,
                            sizeof(b->def.parent));
                b->def.type = type_from_string(read_str_ret(bj, "type", "planet"));
                b->def.mass = read_num(bj, "mass", 0.0);
                b->def.radius = read_num(bj, "radius", 0.0);
                b->def.gm = read_num(bj, "gm", 0.0);
                b->def.color = read_vec3(bj, "color", v3(0.7, 0.7, 0.7));
                b->def.thrust = read_num(bj, "thrust", 0.0);
                b->def.isp = read_num(bj, "isp", 0.0);
                b->def.fuel_kg = read_num(bj, "fuel_kg", 0.0);
                b->def.atmo_density = read_num(bj, "atmo_density", 0.0);
                b->def.atmo_scale_h = read_num(bj, "atmo_scale_h", 0.0);
                b->def.drag_cd = read_num(bj, "drag_cd", 0.0);
                b->def.max_skin_temp = read_num(bj, "max_skin_temp", 0.0);
                b->def.torque = read_num(bj, "torque", 0.0);
                b->def.rcs_thrust = read_num(bj, "rcs_thrust", 0.0);
                if (b->def.rcs_thrust <= 0.0 && b->def.thrust > 0.0) {
                    double defr = b->def.thrust * 0.0025;
                    b->def.rcs_thrust = defr > 500.0 ? defr : 500.0;
                }
                b->def.ephemeris = read_bool(bj, "ephemeris", false);
                b->def.naif_id = read_int(bj, "naif_id", 0);
                b->pos = read_vec3(bj, "pos", v3(0, 0, 0));
                b->vel = read_vec3(bj, "vel", v3(0, 0, 0));
                b->mass = read_num(bj, "mass_now", b->def.mass);
            }
            gravity_models_attach(sys);
        }
        system_setup_ships(sys);
        const cJSON *ships = cJSON_GetObjectItemCaseSensitive(system, "ships");
        if (cJSON_IsArray(ships) && sys->n_ships > 0) {
            int ns = cJSON_GetArraySize(ships);
            if (ns > 1)
                fprintf(stderr, "save: %d ships in save - keeping only the "
                        "first (single-ship worlds)\n", ns);
            for (int i = 0; i < ns && i < 1; i++) {
                const cJSON *sj = cJSON_GetArrayItem(ships, i);
                const char *nm = read_str_ret(sj, "body", "");
                int ship_idx = -1;
                for (int q = 0; q < sys->n_ships; q++) {
                    if (strcmp(sys->bodies[sys->ships[q].body].def.name, nm) == 0) {
                        ship_idx = q;
                        break;
                    }
                }
                if (ship_idx < 0) continue;
                ShipState *sh = &sys->ships[ship_idx];
                sh->firing_center = read_int(sj, "firing_center", -1);
                sh->throttle = read_num(sj, "throttle", 0.0);
                sh->rcs_mode = read_int(sj, "rcs_mode", 0) != 0;
                sh->burn_direction = read_int(sj, "burn_direction",
                                              BURN_DIR_PROGRADE);
                sh->dv_used = read_num(sj, "dv_used", 0.0);
                sh->skin_temp = read_num(sj, "skin_temp",
                                         SHIP_SKIN_TEMP_START);
                sh->att_fwd = read_vec3(sj, "att_fwd", v3(0, 0, 0));
                sh->att_up = read_vec3(sj, "att_up", v3(0, 0, 1));
                sh->angvel = read_vec3(sj, "angvel", v3(0, 0, 0));
                sh->torque_max = read_num(sj, "torque_max", 0.0);
                if (v3_len(sh->att_fwd) < 1e-9) {
                    system_set_attitude(sys, sh->body, sys->bodies[sh->body].vel,
                                        v3(0, 0, 1));
                }
                const cJSON *fps = cJSON_GetObjectItemCaseSensitive(sj, "plan_set");
                if (cJSON_IsObject(fps)) {
                    sh->plan_set.selected = read_int(fps, "selected", 0);
                    const cJSON *plans =
                        cJSON_GetObjectItemCaseSensitive(fps, "plans");
                    if (cJSON_IsArray(plans)) {
                        int np = cJSON_GetArraySize(plans);
                        if (np > PLAN_MAX_PLANS) np = PLAN_MAX_PLANS;
                        sh->plan_set.n = np;
                        for (int p = 0; p < np; p++)
                            read_plan(cJSON_GetArrayItem(plans, p),
                                      &sh->plan_set.p[p]);
                    } else {
                        sh->plan_set.n = 1;
                    }
                }
                if (sh->plan_set.n <= 0) sh->plan_set.n = 1;
                if (sh->plan_set.selected < 0 ||
                    sh->plan_set.selected >= sh->plan_set.n)
                    sh->plan_set.selected = 0;
            }
            sys->active_ship = read_int(system, "active_ship", 0);
            if (sys->active_ship < 0 || sys->active_ship >= sys->n_ships)
                sys->active_ship = 0;
        }
    }

    const cJSON *view = cJSON_GetObjectItemCaseSensitive(root, "view");
    if (cJSON_IsObject(view)) {
        ctx->frame_slot = read_int(view, "frame_slot", 0);
        ctx->firing_frame_slot = read_int(view, "firing_frame_slot", 0);
        ctx->pred_exp = read_int(view, "pred_exp", 0);
        ctx->body_pred_exp = read_int(view, "body_pred_exp", -1);
        ctx->history_seconds = read_num(view, "history_seconds", 0.0);
        ctx->fire_predict_seconds = read_num(view, "fire_predict_seconds", 0.0);
    }

    /* Challenge/campaign context (optional; defaults to no level). */
    ctx->level = -1;
    const cJSON *ch = cJSON_GetObjectItemCaseSensitive(root, "challenge");
    if (cJSON_IsObject(ch)) {
        ctx->level = read_int(ch, "level", -1);
        ctx->level_start_time = read_num(ch, "level_start_time", 0.0);
        ctx->level_start_dv = read_num(ch, "level_start_dv", 0.0);
        const cJSON *ed = cJSON_GetObjectItemCaseSensitive(ch, "editable");
        for (int i = 0; i < 6; i++) ctx->editable[i] = NAN;
        if (cJSON_IsArray(ed)) {
            int n = cJSON_GetArraySize(ed);
            for (int i = 0; i < 6 && i < n; i++) {
                const cJSON *v = cJSON_GetArrayItem(ed, i);
                if (cJSON_IsNumber(v)) ctx->editable[i] = v->valuedouble;
            }
        }
    }

    const cJSON *cam = cJSON_GetObjectItemCaseSensitive(root, "camera");
    if (cJSON_IsObject(cam)) {
        ctx->cam_yaw = read_num(cam, "yaw", 0.0);
        ctx->cam_pitch = read_num(cam, "pitch", 1.0);
        ctx->cam_dist = read_num(cam, "dist", 1e10);
        ctx->cam_focus = read_vec3(cam, "focus", v3(0, 0, 0));
        ctx->cam_track = read_int(cam, "track_body", -1);
    }

    cJSON_Delete(root);

    /* History: decode the archive's "<slot>.hist" entry (optional). */
    {
        char hn[PACK_NAME_MAX + 1];
        hist_entry_name(ssp, hn, sizeof(hn));
        int hi = pack_find(&a, hn);
        if (hi >= 0) {
            const void *hdata = NULL;
            size_t hlen = 0;
            if (pack_get_idx(&a, hi, &hdata, &hlen)) {
                if (!hist_decode(hdata, hlen, &ctx->history_loaded))
                    fprintf(stderr, "save: history bin corrupt in %s\n", path);
            }
        }
    }
    pack_close(&a);

    /* The anchor is the loaded state: rewinding goes back to where the save
     * was taken (a save is the new "start of the session"). */
    if (sys->count > 0) {
        sys->anchor = (Body *)malloc(sizeof(Body) * (size_t)sys->count);
        memcpy(sys->anchor, sys->bodies, sizeof(Body) * (size_t)sys->count);
        sys->anchor_time = sys->sim_time;
    }
    return sys->count > 0;
}

/* ------------------------------------------------------------------ */
/* Probe / list / rename                                               */
/* ------------------------------------------------------------------ */

bool save_probe(const char *path, const char *savepoint, double *sim_time,
                int *n_ships, char *scenario, size_t scen_len,
                char *name, size_t name_len) {
    if (!path) return false;
    const char *sp = (savepoint && savepoint[0]) ? savepoint : "latest";
    char ssp[96];
    sanitize_slot(sp, ssp, sizeof(ssp));

    PackArchive a;
    if (!pack_open(path, &a)) return false;
    cJSON *root = save_state_parse(&a, ssp);
    if (!root) {
        pack_close(&a);
        return false;
    }
    const cJSON *meta = cJSON_GetObjectItemCaseSensitive(root, "meta");
    if (sim_time) *sim_time = read_num(meta, "sim_time", 0.0);
    if (name && name_len) read_string(meta, "name", "", name, name_len);
    if (scenario && scen_len)
        read_string(meta, "scenario", "", scenario, scen_len);
    if (n_ships) {
        *n_ships = 0;
        const cJSON *system = cJSON_GetObjectItemCaseSensitive(root, "system");
        const cJSON *bodies = cJSON_GetObjectItemCaseSensitive(system, "bodies");
        if (cJSON_IsArray(bodies)) {
            int n = cJSON_GetArraySize(bodies);
            for (int i = 0; i < n; i++) {
                const cJSON *bj = cJSON_GetArrayItem(bodies, i);
                if (cJSON_IsObject(bj) &&
                    strcmp(read_str_ret(bj, "type", ""), "ship") == 0)
                    (*n_ships)++;
            }
        }
    }
    cJSON_Delete(root);
    pack_close(&a);
    return true;
}




int save_list_savepoints(const char *path, char out[][128], int cap) {
    if (!path || !out || cap <= 0) return 0;
    PackArchive a;
    if (!pack_open(path, &a)) return 0;
    int n = 0;
    for (int i = 0; i < a.n_entries && n < cap; i++) {
        const PackEntry *e = &a.entries[i];
        if (e->type != PACK_T_STATE) continue;
        const char *nm = e->name;
        size_t l = strlen(nm);
        if (l < 6 || strcmp(nm + l - 6, ".state") != 0) continue;
        if (l == 6) continue;              /* no name before ".state" */
        snprintf(out[n], 128, "%.*s", (int)(l - 6), nm);
        n++;
    }
    /* Stable order: "latest" first, then the rest alphabetically. */
    for (int i = 0; i < n; i++)
        for (int j = i + 1; j < n; j++) {
            bool ai = strcmp(out[i], "latest") == 0;
            bool aj = strcmp(out[j], "latest") == 0;
            if ((!ai && aj) || (ai == aj && strcmp(out[j], out[i]) < 0)) {
                char t[128];
                snprintf(t, sizeof(t), "%s", out[i]);
                snprintf(out[i], 128, "%s", out[j]);
                snprintf(out[j], 128, "%s", t);
            }
        }
    pack_close(&a);
    return n;
}

bool save_rename(const char *from, const char *to, const char *name) {
    if (!from || !to || !name) return false;
    PackArchive a;
    if (!pack_open(from, &a)) return false;

    PackBlob merged[PACK_ENTRIES_MAX];
    char *new_texts[PACK_ENTRIES_MAX] = {NULL};
    int m = 0, nt = 0;
    bool ok = false;
    for (int i = 0; i < a.n_entries && m < PACK_ENTRIES_MAX; i++) {
        const PackEntry *e = &a.entries[i];
        if (e->type == PACK_T_STATE) {
            char *buf = (char *)malloc((size_t)e->len + 1);
            if (!buf) goto done;
            memcpy(buf, a.payload + e->offset, (size_t)e->len);
            buf[e->len] = 0;
            cJSON *root = cJSON_Parse(buf);
            free(buf);
            if (!root) goto done;
            cJSON *meta = cJSON_GetObjectItemCaseSensitive(root, "meta");
            if (!cJSON_IsObject(meta)) {
                meta = cJSON_AddObjectToObject(root, "meta");
                if (!meta) {
                    cJSON_Delete(root);
                    goto done;
                }
            }
            cJSON_DeleteItemFromObject(meta, "name");
            cJSON_AddStringToObject(meta, "name", name);
            char *text = cJSON_Print(root);
            cJSON_Delete(root);
            if (!text) goto done;
            new_texts[nt++] = text;
            merged[m].name = e->name;
            merged[m].type = e->type;
            merged[m].data = text;
            merged[m].len = strlen(text);
            m++;
        } else {
            merged[m].name = e->name;
            merged[m].type = e->type;
            merged[m].data = a.payload + e->offset;
            merged[m].len = (size_t)e->len;
            m++;
        }
    }
    ok = pack_write(to, merged, m, pck_fresh_salt(), true);
    if (ok && strcmp(from, to) != 0) remove(from);
done:
    for (int i = 0; i < nt; i++) free(new_texts[i]);
    pack_close(&a);
    return ok;
}
