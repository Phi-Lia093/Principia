#include "config.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

#include "cJSON.h"
#include "vfs.h"

/* Program-lifetime registry of spherical-harmonic gravity models, keyed by
 * body name.  config_load fills it from the JSON bodies; save.c re-attaches
 * `def.grav` pointers by name after loading a world (the models themselves
 * never live inside a System, so the pointer copies in snapshots / anchors
 * stay valid). */
#define GRAVITY_MODEL_MAX 64
static GravityModel g_gravity_models[GRAVITY_MODEL_MAX];
static char g_gravity_names[GRAVITY_MODEL_MAX][64];
static int g_gravity_n = 0;

/* Return the registered model for `name` (or NULL), creating one if it does
 * not exist yet.  The returned model is zeroed but NOT filled - the caller
 * writes the coefficients and rotation data. */
static GravityModel *gravity_model_register(const char *name, int nmax) {
    for (int i = 0; i < g_gravity_n; i++)
        if (strcmp(g_gravity_names[i], name) == 0)
            return &g_gravity_models[i];
    if (g_gravity_n >= GRAVITY_MODEL_MAX) return NULL;
    GravityModel *mg = &g_gravity_models[g_gravity_n];
    memset(mg, 0, sizeof(*mg));
    mg->nmax = nmax;
    snprintf(g_gravity_names[g_gravity_n],
             sizeof(g_gravity_names[0]), "%s", name);
    g_gravity_n++;
    return mg;
}

/* Re-attach gravity models (def.grav) to a System's bodies by name - used
 * after save_read, whose bodies come from the save JSON and therefore carry
 * no pointers.  Bodies without a registered model stay point masses. */
void gravity_models_attach(System *sys) {
    if (!sys) return;
    for (int i = 0; i < sys->count; i++) {
        sys->bodies[i].def.grav = NULL;
        for (int k = 0; k < g_gravity_n; k++)
            if (strcmp(g_gravity_names[k],
                       sys->bodies[i].def.name) == 0) {
                sys->bodies[i].def.grav = &g_gravity_models[k];
                break;
            }
    }
}

static bool read_vec3(cJSON *obj, const char *key, vec3 *out) {
    cJSON *arr = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!cJSON_IsArray(arr) || cJSON_GetArraySize(arr) != 3) return false;
    cJSON *x = cJSON_GetArrayItem(arr, 0);
    cJSON *y = cJSON_GetArrayItem(arr, 1);
    cJSON *z = cJSON_GetArrayItem(arr, 2);
    out->x = x->valuedouble;
    out->y = y->valuedouble;
    out->z = z->valuedouble;
    return true;
}

static const char *read_string(cJSON *obj, const char *key, const char *dflt) {
    cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (cJSON_IsString(v)) return v->valuestring;
    return dflt;
}

static int body_type_from_string(const char *s) {
    if (strcmp(s, "star") == 0) return BODY_STAR;
    if (strcmp(s, "ship") == 0) return BODY_SHIP;
    return BODY_PLANET;
}

/* Resolve a possibly-relative reference against the directory of the file
 * that references it (e.g. "planets.json" next to config/solar_system.json). */
static void resolve_path(const char *base_path, const char *rel, char *out,
                         size_t n) {
    if (rel[0] == '/' || !base_path) {
        snprintf(out, n, "%s", rel);
        return;
    }
    const char *slash = strrchr(base_path, '/');
    if (!slash) {
        snprintf(out, n, "%s", rel);
        return;
    }
    size_t dl = (size_t)(slash - base_path) + 1;
    snprintf(out, n, "%.*s%s", (int)dl, base_path, rel);
}

/* Read a whole JSON file into a cJSON tree (NULL + stderr on failure).
 * Static config comes from the packed resource archive (res00.dat) via
 * the VFS when present, falling back to loose files on disk. */
static cJSON *json_read_opt(const char *path, bool loud);

static cJSON *json_read_file(const char *path) {
    return json_read_opt(path, true);
}

/* Like json_read_file, but silent when the file is missing (used for the
 * optional external settings.json). */
static cJSON *json_read_opt(const char *path, bool loud) {
    unsigned char *buf = NULL;
    size_t len = 0;
    if (!vfs_read(path, &buf, &len)) {
        if (loud) fprintf(stderr, "config: cannot open %s\n", path);
        return NULL;
    }
    cJSON *root = cJSON_Parse((const char *)buf);
    free(buf);
    if (!root && loud)
        fprintf(stderr, "config: JSON parse error in %s at %s\n", path,
                cJSON_GetErrorPtr());
    return root;
}

/* ------------------------------------------------------------------ */
/* App-level settings: static part in config/static.json (packed) + external
 * settings.json language item (cwd).                                   */
/* ------------------------------------------------------------------ */

void settings_default(Settings *s) {
    memset(s, 0, sizeof(*s));
    snprintf(s->window_title, sizeof(s->window_title), "Principia");
    s->window_w = 1280;
    s->window_h = 800;
    s->cam_fovy_deg = 45.0;
    s->cam_yaw = 0.6;
    s->cam_pitch = 0.95;
    s->cam_dist_min = 500.0;
    s->cam_dist_max = 1e16;
    s->history_trail_cap = 16384;
    s->prediction_cap_total = 65536 * 7;
    s->prediction_cap_min = 8192;
    s->ui_history_seconds = 86400.0;
    s->ui_fire_predict_seconds = 86400.0;
    s->ui_show_orbit_labels = true;
    s->language[0] = 0;
    for (int a = 0; a < HK_COUNT; a++) s->keys[a] = hk_default(a);
    s->bench_warp_rate = 0.0;
    snprintf(s->default_config, sizeof(s->default_config),
             "config/solar_system.json");
}

bool settings_load(const char *path, Settings *s) {
    settings_default(s);

    /* Static settings (packed in res00.dat / loose config/static.json):
     * window, camera, trails, UI defaults, debug/bench, default_config. */
    cJSON *root = json_read_opt("config/static.json", true);
    if (!root) return true;   /* missing static: built-in defaults + env win */

    cJSON *v;
    const char *df = read_string(root, "default_config", NULL);
    if (df) snprintf(s->default_config, sizeof(s->default_config), "%s", df);

    cJSON *w = cJSON_GetObjectItemCaseSensitive(root, "window");
    if (cJSON_IsObject(w)) {
        if ((v = cJSON_GetObjectItemCaseSensitive(w, "title")) && cJSON_IsString(v))
            snprintf(s->window_title, sizeof(s->window_title), "%s", v->valuestring);
        if ((v = cJSON_GetObjectItemCaseSensitive(w, "width")) && cJSON_IsNumber(v))
            s->window_w = (int)v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(w, "height")) && cJSON_IsNumber(v))
            s->window_h = (int)v->valuedouble;
    }
    cJSON *cam = cJSON_GetObjectItemCaseSensitive(root, "camera");
    if (cJSON_IsObject(cam)) {
        if ((v = cJSON_GetObjectItemCaseSensitive(cam, "fovy_deg")) && cJSON_IsNumber(v))
            s->cam_fovy_deg = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(cam, "yaw")) && cJSON_IsNumber(v))
            s->cam_yaw = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(cam, "pitch")) && cJSON_IsNumber(v))
            s->cam_pitch = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(cam, "dist_min")) && cJSON_IsNumber(v))
            s->cam_dist_min = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(cam, "dist_max")) && cJSON_IsNumber(v))
            s->cam_dist_max = v->valuedouble;
    }
    cJSON *tr = cJSON_GetObjectItemCaseSensitive(root, "trails");
    if (cJSON_IsObject(tr)) {
        if ((v = cJSON_GetObjectItemCaseSensitive(tr, "history_cap")) && cJSON_IsNumber(v))
            s->history_trail_cap = (int)v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(tr, "prediction_cap_total")) && cJSON_IsNumber(v))
            s->prediction_cap_total = (int)v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(tr, "prediction_cap_min")) && cJSON_IsNumber(v))
            s->prediction_cap_min = (int)v->valuedouble;
    }
    cJSON *ui = cJSON_GetObjectItemCaseSensitive(root, "ui");
    if (cJSON_IsObject(ui)) {
        if ((v = cJSON_GetObjectItemCaseSensitive(ui, "history_seconds")) && cJSON_IsNumber(v))
            s->ui_history_seconds = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(ui, "fire_predict_seconds")) && cJSON_IsNumber(v))
            s->ui_fire_predict_seconds = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(ui, "show_orbit_labels")) && cJSON_IsBool(v))
            s->ui_show_orbit_labels = cJSON_IsTrue(v);
    }
    cJSON *dbg = cJSON_GetObjectItemCaseSensitive(root, "debug");
    if (cJSON_IsObject(dbg)) {
        if ((v = cJSON_GetObjectItemCaseSensitive(dbg, "verbose")) && cJSON_IsBool(v))
            s->debug = cJSON_IsTrue(v);
        if ((v = cJSON_GetObjectItemCaseSensitive(dbg, "bench")) && cJSON_IsBool(v))
            s->bench = cJSON_IsTrue(v);
        if ((v = cJSON_GetObjectItemCaseSensitive(dbg, "warp_rate")) && cJSON_IsNumber(v))
            s->bench_warp_rate = v->valuedouble;
    }
    cJSON_Delete(root);

    /* External settings (cwd, `path`): the language item + the hotkey
     * bindings.  Everything else is static and lives in the packed
     * config/static.json.  Missing keys fall back to the defaults. */
    cJSON *ext = json_read_opt(path, false);
    if (ext) {
        const char *lc = read_string(ext, "language", NULL);
        if (lc) snprintf(s->language, sizeof(s->language), "%s", lc);
        cJSON *keys = cJSON_GetObjectItemCaseSensitive(ext, "keys");
        if (cJSON_IsObject(keys)) {
            for (int a = 0; a < HK_COUNT; a++) {
                cJSON *kv = cJSON_GetObjectItemCaseSensitive(
                    keys, hk_json_name((HotkeyAction)a));
                if (cJSON_IsNumber(kv) && kv->valueint > 0)
                    s->keys[a] = kv->valueint;
            }
        }
        cJSON_Delete(ext);
    }
    return true;
}

bool settings_save(const char *path, const Settings *s) {
    cJSON *root = cJSON_CreateObject();
    if (!root) return false;
    /* The external settings.json carries the language + the hotkey bindings;
     * every other setting is static and packed into res00.dat. */
    cJSON_AddStringToObject(root, "language", s->language);
    cJSON *keys = cJSON_AddObjectToObject(root, "keys");
    if (keys)
        for (int a = 0; a < HK_COUNT; a++)
            cJSON_AddNumberToObject(keys, hk_json_name((HotkeyAction)a),
                                    s->keys[a]);

    char *text = cJSON_Print(root);
    cJSON_Delete(root);
    if (!text) return false;
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "settings: cannot open %s\n", path);
        free(text);
        return false;
    }
    fputs(text, f);
    fclose(f);
    free(text);
    return true;
}

/* ------------------------------------------------------------------ */
/* One body definition from a JSON object.  Ephemeris bodies (kernel   */
/* driven) do not need pos/vel: their state is re-queried at load.     */
/* ------------------------------------------------------------------ */

static bool parse_body_entry(cJSON *bj, Body *b, bool force_ephemeris,
                             bool state_required) {
    const char *nm = read_string(bj, "name", "?");
    snprintf(b->def.name, sizeof(b->def.name), "%s", nm);
    const char *par = read_string(bj, "parent", "");
    snprintf(b->def.parent, sizeof(b->def.parent), "%s", par);
    b->def.type = body_type_from_string(read_string(bj, "type", "planet"));
    cJSON *v;
    b->def.mass = ((v = cJSON_GetObjectItemCaseSensitive(bj, "mass")) &&
                   cJSON_IsNumber(v)) ? v->valuedouble : 0.0;
    b->def.radius = ((v = cJSON_GetObjectItemCaseSensitive(bj, "radius")) &&
                     cJSON_IsNumber(v)) ? v->valuedouble : 1.0;
    if ((v = cJSON_GetObjectItemCaseSensitive(bj, "ephemeris")) && cJSON_IsBool(v))
        b->def.ephemeris = cJSON_IsTrue(v);
    if (force_ephemeris) b->def.ephemeris = true;
    if ((v = cJSON_GetObjectItemCaseSensitive(bj, "naif_id")) && cJSON_IsNumber(v))
        b->def.naif_id = (int)v->valuedouble;
    /* Single-stage engine (optional): thrust / isp / fuel capacity on the
     * ship.  The propellant is unlimited at runtime (firing never depletes
     * the tanks), but the wet/dry/Isp model is kept for the readouts. */
    if ((v = cJSON_GetObjectItemCaseSensitive(bj, "thrust")) && cJSON_IsNumber(v))
        b->def.thrust = v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(bj, "isp")) && cJSON_IsNumber(v))
        b->def.isp = v->valuedouble;
    if ((v = cJSON_GetObjectItemCaseSensitive(bj, "fuel")) && cJSON_IsNumber(v))
        b->def.fuel_kg = v->valuedouble;
    if (b->def.fuel_kg > b->def.mass) b->def.fuel_kg = b->def.mass;
    /* Reaction-wheel torque (optional per body; 0 = no attitude control). */
    b->def.torque = 0.0;
    if ((v = cJSON_GetObjectItemCaseSensitive(bj, "torque")) && cJSON_IsNumber(v))
        b->def.torque = v->valuedouble;
    /* RCS translation thrust (optional; 0 = no RCS thrusters).  If a ship has
     * a main engine but no explicit rcs_thrust, default to a usable fraction
     * of the main thrust (0.25%, at least 500 N) so RCS always works. */
    b->def.rcs_thrust = 0.0;
    if ((v = cJSON_GetObjectItemCaseSensitive(bj, "rcs_thrust")) && cJSON_IsNumber(v))
        b->def.rcs_thrust = v->valuedouble;
    if (b->def.rcs_thrust <= 0.0 && b->def.thrust > 0.0) {
        double defr = b->def.thrust * 0.0025;
        b->def.rcs_thrust = defr > 500.0 ? defr : 500.0;
    }
    /* Atmosphere (drag / re-entry heating): surface density (kg/m^3) and
     * exponential scale height (m); <= 0 / missing = airless.  Planets ship
     * their profiles in planets.json. */
    b->def.atmo_density = 0.0;
    if ((v = cJSON_GetObjectItemCaseSensitive(bj, "atmo_density")) && cJSON_IsNumber(v))
        b->def.atmo_density = v->valuedouble;
    b->def.atmo_scale_h = 0.0;
    if ((v = cJSON_GetObjectItemCaseSensitive(bj, "atmo_scale_h")) && cJSON_IsNumber(v))
        b->def.atmo_scale_h = v->valuedouble;
    /* Drag coefficient (0 = default) and skin-temperature limit (K, 0 =
     * default) of a ship; ignored on planets. */
    b->def.drag_cd = 0.0;
    if ((v = cJSON_GetObjectItemCaseSensitive(bj, "drag_cd")) && cJSON_IsNumber(v))
        b->def.drag_cd = v->valuedouble;
    b->def.max_skin_temp = 0.0;
    if ((v = cJSON_GetObjectItemCaseSensitive(bj, "max_skin_temp")) && cJSON_IsNumber(v))
        b->def.max_skin_temp = v->valuedouble;
    /* Gravity model: gm override + spherical harmonics. */
    b->def.gm = 0.0;
    if ((v = cJSON_GetObjectItemCaseSensitive(bj, "gm")) && cJSON_IsNumber(v))
        b->def.gm = v->valuedouble;
    b->def.grav = NULL;
    cJSON *gm = cJSON_GetObjectItemCaseSensitive(bj, "n_harm");
    cJSON *hc = cJSON_GetObjectItemCaseSensitive(bj, "harmonics");
    if (cJSON_IsNumber(gm) && gm->valueint >= 2 && cJSON_IsArray(hc)) {
        int nmax = gm->valueint;
        int need = (nmax + 1) * (nmax + 2) / 2 - 3;
        if (need > GRAV_HARM_MAX_COEF) {
            fprintf(stderr, "config: %s: %d harmonic coefficients exceed "
                    "the table (%d)\n", nm, need, GRAV_HARM_MAX_COEF);
        } else {
            /* Register (or re-use) the per-name model so saves can re-attach
             * by body name after load. */
            GravityModel *mg = gravity_model_register(nm, nmax);
            if (mg) {
                int n = cJSON_GetArraySize(hc);
                for (int i = 0; i < n && i < 2 * need; i += 2) {
                    cJSON *c1 = cJSON_GetArrayItem(hc, i);
                    cJSON *c2 = cJSON_GetArrayItem(hc, i + 1);
                    if (cJSON_IsNumber(c1) && cJSON_IsNumber(c2)) {
                        mg->C[i / 2] = c1->valuedouble;
                        mg->S[i / 2] = c2->valuedouble;
                    }
                }
                b->def.grav = mg;
            }
        }
    }
    /* Rotation axis / spin (the field rides this frame).  The cfg gives the
     * pole in ecliptic RA/Dec at the reference instant and the sidereal rate
     * in deg/day; the game's frame.c falls back to a hardcoded table when the
     * model is absent. */
    {
        double ra = 0.0, dec = 0.0, w0 = 0.0, spin = 0.0, jd = 2451545.0;
        if ((v = cJSON_GetObjectItemCaseSensitive(bj, "pole_ra_deg")) && cJSON_IsNumber(v))
            ra = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(bj, "pole_dec_deg")) && cJSON_IsNumber(v))
            dec = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(bj, "ref_angle_deg")) && cJSON_IsNumber(v))
            w0 = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(bj, "spin_deg_per_day")) && cJSON_IsNumber(v))
            spin = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(bj, "ref_epoch_jd")) && cJSON_IsNumber(v))
            jd = v->valuedouble;
        if (b->def.grav && spin != 0.0) {
            /* The gravity field needs the pole/spin too: store them in the
             * shared model so physics + xCxF agree. */
            GravityModel *mg = (GravityModel *)b->def.grav;
            double ra_r = ra * M_PI / 180.0, dec_r = dec * M_PI / 180.0;
            mg->pole[0] = cos(dec_r) * cos(ra_r);
            mg->pole[1] = cos(dec_r) * sin(ra_r);
            mg->pole[2] = sin(dec_r);
            mg->w0 = w0 * M_PI / 180.0;
            mg->spin = spin * M_PI / 180.0 / 86400.0;
            mg->ref_epoch_s = (jd - 2451545.0) * 86400.0;
            if ((v = cJSON_GetObjectItemCaseSensitive(bj, "ref_radius")) && cJSON_IsNumber(v))
                mg->ref_radius = v->valuedouble;
            else
                mg->ref_radius = b->def.radius;
        }
    }
    b->mass = b->def.mass;   /* full tanks at spawn */
    if (b->def.ephemeris && b->def.type == BODY_SHIP) {
        fprintf(stderr, "config: %s: the ship cannot be an ephemeris body\n",
                b->def.name);
        return false;
    }
    /* Ephemeris bodies are re-queried from the kernel at load, so a missing
     * state never counts as "missing".  When BOTH pos and vel are present the
     * state is kept as the initial state: it enables the integrator FALLBACK
     * if the kernel is missing on disk or out of coverage (see physics.h). */
    if (b->def.ephemeris) state_required = false;
    bool pos_ok = read_vec3(bj, "pos", &b->pos);
    if (!pos_ok) {
        if (state_required) {
            fprintf(stderr, "config: %s missing pos\n", b->def.name);
            return false;
        }
        b->pos = v3(0, 0, 0);   /* the kernel supplies the real state */
    }
    bool vel_ok = read_vec3(bj, "vel", &b->vel);
    if (!vel_ok) {
        if (state_required) {
            fprintf(stderr, "config: %s missing vel\n", b->def.name);
            return false;
        }
        b->vel = v3(0, 0, 0);
    }
    b->def.has_state = pos_ok && vel_ok;
    if (!read_vec3(bj, "color", &b->def.color)) b->def.color = v3(0.7, 0.7, 0.7);
    return true;
}

bool config_load(const char *path, System *sys, ViewConfig *view) {
    cJSON *root = json_read_file(path);
    if (!root) return false;

    system_init(sys);

    cJSON *Gj = cJSON_GetObjectItemCaseSensitive(root, "G");
    if (cJSON_IsNumber(Gj)) sys->G = Gj->valuedouble;
    cJSON *ejd = cJSON_GetObjectItemCaseSensitive(root, "epoch_jd");
    if (cJSON_IsNumber(ejd)) sys->epoch_jd = ejd->valuedouble;
    const char *ef = read_string(root, "ephemeris_file", NULL);
    if (ef) snprintf(sys->ephemeris_file, sizeof(sys->ephemeris_file), "%s", ef);

    /* Multi-kernel list: "kernels": ["data/de440s.bsp", ...].  Paths are used
     * as written (CWD-relative, like the legacy ephemeris_file - the game runs
     * from the repo root); absolute paths (e.g. ~/kernels) work as-is.  The
     * primary kernel (ephemeris_file) is kept first for backward
     * compatibility. */
    sys->n_ephemeris_files = 0;
    cJSON *kernels = cJSON_GetObjectItemCaseSensitive(root, "kernels");
    if (cJSON_IsArray(kernels)) {
        int nk = cJSON_GetArraySize(kernels);
        if (nk > 12) nk = 12;
        for (int i = 0; i < nk; i++) {
            cJSON *kj = cJSON_GetArrayItem(kernels, i);
            if (!cJSON_IsString(kj)) continue;
            snprintf(sys->ephemeris_files[sys->n_ephemeris_files],
                     sizeof(sys->ephemeris_files[0]), "%s", kj->valuestring);
            if (sys->n_ephemeris_files == 0)
                snprintf(sys->ephemeris_file, sizeof(sys->ephemeris_file),
                         "%s", kj->valuestring);
            sys->n_ephemeris_files++;
        }
    }
    if (sys->n_ephemeris_files <= 0) {
        /* No explicit list: fall back to ephemeris_file alone. */
        snprintf(sys->ephemeris_files[0], sizeof(sys->ephemeris_files[0]),
                 "%s", sys->ephemeris_file);
        sys->n_ephemeris_files = 1;
    }

    cJSON *icfg = cJSON_GetObjectItemCaseSensitive(root, "integrator");
    if (cJSON_IsObject(icfg)) {
        cJSON *v;
        if ((v = cJSON_GetObjectItemCaseSensitive(icfg, "rtol")) && cJSON_IsNumber(v)) sys->icfg.rtol = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(icfg, "atol_pos")) && cJSON_IsNumber(v)) sys->icfg.atol_pos = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(icfg, "atol_vel")) && cJSON_IsNumber(v)) sys->icfg.atol_vel = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(icfg, "h_initial")) && cJSON_IsNumber(v)) sys->icfg.h_initial = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(icfg, "h_max")) && cJSON_IsNumber(v)) sys->icfg.h_max = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(icfg, "max_steps")) && cJSON_IsNumber(v)) sys->icfg.max_steps = (int)v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(icfg, "trail_dt_min")) && cJSON_IsNumber(v)) sys->icfg.trail_dt_min = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(icfg, "trail_dt_pow")) && cJSON_IsNumber(v)) sys->icfg.trail_dt_pow = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(icfg, "h_max_local_live")) && cJSON_IsBool(v)) sys->icfg.h_max_local_live = cJSON_IsTrue(v);
    }

    memset(view, 0, sizeof(*view));
    view->horizon_seconds = 90.0 * 86400.0;
    view->prediction_cache_mult = 4.0;
    view->dv_increment = 10.0;
    /* Time-warp rate ladder: sim-seconds per realtime second, 0 = frozen.
     * Power-of-ten notches; the top notch (~115 days/s) may drop below 60 fps
     * on slower machines, so the cap is tunable in the config. */
    const double default_rates[] = {0, 1, 10, 100, 1000, 10000, 100000, 1000000, 10000000};
    view->n_warp_rates = 9;
    for (int i = 0; i < 9; i++) view->warp_rates[i] = default_rates[i];
    view->default_frame[0] = 0; /* HCI */

    cJSON *viewj = cJSON_GetObjectItemCaseSensitive(root, "view");
    if (cJSON_IsObject(viewj)) {
        cJSON *v;
        if ((v = cJSON_GetObjectItemCaseSensitive(viewj, "horizon_seconds")) && cJSON_IsNumber(v))
            view->horizon_seconds = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(viewj, "prediction_cache_mult")) && cJSON_IsNumber(v))
            view->prediction_cache_mult = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(viewj, "dv_increment")) && cJSON_IsNumber(v))
            view->dv_increment = v->valuedouble;
        const char *df = read_string(viewj, "default_frame", "");
        snprintf(view->default_frame, sizeof(view->default_frame), "%s", df);
        cJSON *rates = cJSON_GetObjectItemCaseSensitive(viewj, "warp_rates");
        if (cJSON_IsArray(rates)) {
            int n = cJSON_GetArraySize(rates);
            if (n > 16) n = 16;
            view->n_warp_rates = n;
            for (int i = 0; i < n; i++) view->warp_rates[i] = cJSON_GetArrayItem(rates, i)->valuedouble;
        }
    }

    /* i18n: top-level "language" code selects lang/<code>.lang at startup
     * ("" = built-in English). */
    const char *lc = read_string(root, "language", "");
    snprintf(view->language, sizeof(view->language), "%s", lc);

    /* input / camera tuning */
    view->orbit_invert_x = true;   /* intuitive: drag right -> scene follows the mouse */
    view->orbit_invert_y = true;
    view->orbit_sensitivity = 0.006;
    view->wheel_zoom_factor = 1.25;
    view->burn_warp_max = 10.0;
    view->ship_leo_altitude = 400000.0;   /* the sandbox launch altitude */
    cJSON *inpj = cJSON_GetObjectItemCaseSensitive(root, "input");
    if (cJSON_IsObject(inpj)) {
        cJSON *v;
        if ((v = cJSON_GetObjectItemCaseSensitive(inpj, "orbit_invert_x")) && cJSON_IsBool(v))
            view->orbit_invert_x = cJSON_IsTrue(v);
        if ((v = cJSON_GetObjectItemCaseSensitive(inpj, "orbit_invert_y")) && cJSON_IsBool(v))
            view->orbit_invert_y = cJSON_IsTrue(v);
        if ((v = cJSON_GetObjectItemCaseSensitive(inpj, "orbit_sensitivity")) && cJSON_IsNumber(v))
            view->orbit_sensitivity = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(inpj, "wheel_zoom_factor")) && cJSON_IsNumber(v))
            view->wheel_zoom_factor = v->valuedouble;
        if ((v = cJSON_GetObjectItemCaseSensitive(inpj, "burn_warp_max")) && cJSON_IsNumber(v))
            view->burn_warp_max = v->valuedouble;
    }
    /* Scenario-level launch altitude (also read by tools/gen_scenario.py). */
    {
        cJSON *v = cJSON_GetObjectItemCaseSensitive(root, "ship_leo_altitude");
        if (cJSON_IsNumber(v)) view->ship_leo_altitude = v->valuedouble;
    }

    /* Bodies: either a "bodies" key - a legacy flat ARRAY of body entries, or
     * a STRING naming the merged bodies file (the shipped scenario uses
     * "bodies": "bodies.json", one file with every non-ship body: the 11
     * planets + the 22 moons) - or the split "planets" / "moons" / "ship"
     * keys (old format), where the ship may also be a "ships" ARRAY of several
     * vessels.  Ephemeris bodies (kernel driven) do not need pos/vel in the
     * file - the kernel supplies them; when they DO carry pos/vel the state is
     * kept as the initial state for the integrator fallback (missing kernel /
     * out of coverage -> the body is integrated instead of kernel-driven). */
    cJSON *legacy_bodies = cJSON_GetObjectItemCaseSensitive(root, "bodies");
    cJSON *bodies_tree = NULL;
    cJSON *planets_file = cJSON_GetObjectItemCaseSensitive(root, "planets");
    cJSON *moons_file = cJSON_GetObjectItemCaseSensitive(root, "moons");
    cJSON *ship_obj = cJSON_GetObjectItemCaseSensitive(root, "ship");
    cJSON *ships_arr = cJSON_GetObjectItemCaseSensitive(root, "ships");

    cJSON *planets = NULL, *moons = NULL;
    cJSON *planets_tree = NULL, *moons_tree = NULL;
    int n = 0;   /* total bodies, including the ship(s) */
    int nb = 0;  /* non-ship bodies (the flat array / merged file) */
    if (cJSON_IsArray(legacy_bodies)) {
        nb = cJSON_GetArraySize(legacy_bodies);
        n = nb;
    } else if (cJSON_IsString(legacy_bodies)) {
        /* Merged bodies file: "bodies": "bodies.json". */
        char sub[512];
        resolve_path(path, legacy_bodies->valuestring, sub, sizeof(sub));
        bodies_tree = json_read_file(sub);
        if (!bodies_tree) { cJSON_Delete(root); return false; }
        cJSON *bb = cJSON_GetObjectItemCaseSensitive(bodies_tree, "bodies");
        if (!cJSON_IsArray(bb)) {
            fprintf(stderr, "config: %s: no bodies array\n", sub);
            cJSON_Delete(bodies_tree);
            cJSON_Delete(root);
            return false;
        }
        n = nb = cJSON_GetArraySize(bb);
        /* The merged list parses exactly like the legacy flat array below:
         * each entry carries its own ephemeris flag and (optionally) a full
         * initial state. */
        legacy_bodies = bb;
    } else {
        char sub[512];
        if (cJSON_IsString(planets_file)) {
            resolve_path(path, planets_file->valuestring, sub, sizeof(sub));
            planets_tree = json_read_file(sub);
            if (!planets_tree) { cJSON_Delete(root); return false; }
            planets = cJSON_GetObjectItemCaseSensitive(planets_tree, "bodies");
            if (!cJSON_IsArray(planets)) {
                fprintf(stderr, "config: %s: no bodies array\n", sub);
                cJSON_Delete(planets_tree);
                cJSON_Delete(root);
                return false;
            }
            n += cJSON_GetArraySize(planets);
        }
        if (cJSON_IsString(moons_file)) {
            resolve_path(path, moons_file->valuestring, sub, sizeof(sub));
            moons_tree = json_read_file(sub);
            if (!moons_tree) {
                cJSON_Delete(planets_tree);
                cJSON_Delete(root);
                return false;
            }
            moons = cJSON_GetObjectItemCaseSensitive(moons_tree, "bodies");
            if (!cJSON_IsArray(moons)) {
                fprintf(stderr, "config: %s: no bodies array\n", sub);
                cJSON_Delete(moons_tree);
                cJSON_Delete(planets_tree);
                cJSON_Delete(root);
                return false;
            }
            n += cJSON_GetArraySize(moons);
        }
    }
    /* The ship(s) may ride next to any body layout (the shipped scenario
     * carries them in solar_system.json next to "bodies": "bodies.json"). */
    if (cJSON_IsArray(ships_arr))
        n += cJSON_GetArraySize(ships_arr);
    else if (cJSON_IsObject(ship_obj))
        n++;
    if (n <= 0) {
        fprintf(stderr, "config_load: no bodies (bodies/planets/moons/ship)\n");
        cJSON_Delete(bodies_tree);
        cJSON_Delete(planets_tree);
        cJSON_Delete(moons_tree);
        cJSON_Delete(root);
        return false;
    }

    sys->count = n;
    sys->bodies = (Body *)calloc(n, sizeof(Body));
    int k = 0;
    bool has_ship = false;

    if (cJSON_IsArray(legacy_bodies)) {
        for (int i = 0; i < nb; i++) {
            cJSON *bj = cJSON_GetArrayItem(legacy_bodies, i);
            Body *b = &sys->bodies[k];
            /* state is required unless the body is kernel-driven */
            cJSON *ef = cJSON_GetObjectItemCaseSensitive(bj, "ephemeris");
            if (!parse_body_entry(bj, b, false, !cJSON_IsTrue(ef))) goto fail;
            if (b->def.type == BODY_SHIP) has_ship = true;
            k++;
        }
    } else {
        if (planets) {
            int np = cJSON_GetArraySize(planets);
            for (int i = 0; i < np; i++) {
                if (!parse_body_entry(cJSON_GetArrayItem(planets, i),
                                      &sys->bodies[k], true, false))
                    goto fail;
                k++;
            }
        }
        if (moons) {
            int nm = cJSON_GetArraySize(moons);
            for (int i = 0; i < nm; i++) {
                if (!parse_body_entry(cJSON_GetArrayItem(moons, i),
                                      &sys->bodies[k], false, true))
                    goto fail;
                k++;
            }
        }
    }
    /* The ship(s) next to any body layout (see the count above). */
    if (cJSON_IsArray(ships_arr)) {
        int ns = cJSON_GetArraySize(ships_arr);
        for (int i = 0; i < ns; i++) {
            if (!parse_body_entry(cJSON_GetArrayItem(ships_arr, i),
                                  &sys->bodies[k], false, true))
                goto fail;
            if (sys->bodies[k].def.type == BODY_SHIP) has_ship = true;
            k++;
        }
    } else if (cJSON_IsObject(ship_obj)) {
        if (!parse_body_entry(ship_obj, &sys->bodies[k], false, true)) goto fail;
        has_ship = true;
        k++;
    }
    if (!has_ship) fprintf(stderr, "config_load: warning: no ship body\n");

    /* Validate the "parent" hierarchy: every configured parent must resolve
     * to an existing body (a typo would silently fall back to the dynamic
     * rule and misplace the frame-panel subtree). */
    for (int i = 0; i < n; i++) {
        const char *par = sys->bodies[i].def.parent;
        if (!par[0]) continue;
        bool found = false;
        for (int j = 0; j < n; j++)
            if (j != i && strcmp(sys->bodies[j].def.name, par) == 0) { found = true; break; }
        if (!found)
            fprintf(stderr, "config_load: %s: parent '%s' not found\n",
                    sys->bodies[i].def.name, par);
    }

    /* Anchor = immutable copy of the t=0 state (needed for rewinding). */
    sys->anchor = (Body *)malloc(sizeof(Body) * n);
    memcpy(sys->anchor, sys->bodies, sizeof(Body) * n);
    sys->anchor_time = 0.0;
    sys->sim_time = 0.0;

    /* One ShipState per ship body (plans, burn state, throttle). */
    system_setup_ships(sys);

    cJSON_Delete(bodies_tree);
    cJSON_Delete(planets_tree);
    cJSON_Delete(moons_tree);
    cJSON_Delete(root);
    return true;

fail:
    sys->count = 0;
    free(sys->bodies);
    sys->bodies = NULL;
    free(sys->anchor);
    sys->anchor = NULL;
    free(sys->ships);
    sys->ships = NULL;
    cJSON_Delete(bodies_tree);
    cJSON_Delete(planets_tree);
    cJSON_Delete(moons_tree);
    cJSON_Delete(root);
    return false;
}
