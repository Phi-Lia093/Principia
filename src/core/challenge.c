#include "challenge.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "vfs.h"
#include "lang.h"
#include "orbit.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ------------------------------------------------------------------ */
/* Small cJSON helpers (the challenge file is small; parse defensively) */
/* ------------------------------------------------------------------ */

static cJSON *j_get(cJSON *o, const char *k) {
    return cJSON_GetObjectItemCaseSensitive(o, k);
}
static double j_num(cJSON *o, const char *k, double def) {
    cJSON *v = j_get(o, k);
    return (v && cJSON_IsNumber(v)) ? v->valuedouble : def;
}
static bool j_bool(cJSON *o, const char *k, bool def) {
    cJSON *v = j_get(o, k);
    return (v && cJSON_IsBool(v)) ? cJSON_IsTrue(v) : def;
}
static void j_str(cJSON *o, const char *k, char *out, size_t n, const char *def) {
    cJSON *v = j_get(o, k);
    if (v && cJSON_IsString(v))
        snprintf(out, n, "%s", v->valuestring);
    else
        snprintf(out, n, "%s", def);
}

const char *challenge_resolve_text(const char *s) {
    if (s && strncmp(s, "key:", 4) == 0) return T(s + 4);
    return s ? s : "";
}

static void set_msg_page(ChallengeTrigger *tr, int i, const char *s) {
    if (tr->msg_pages[i]) free(tr->msg_pages[i]);
    size_t n = strlen(s ? s : "") + 1;
    char *p = (char *)malloc(n);
    if (p) memcpy(p, s ? s : "", n);
    tr->msg_pages[i] = p;
}

static int element_index(const char *name) {
    static const char *names[6] = {"a", "e", "inc", "raan", "argp", "nu"};
    for (int i = 0; i < 6; i++)
        if (strcmp(name, names[i]) == 0) return i;
    return -1;
}

/* Read a whole JSON file into a cJSON tree (NULL + stderr on failure).
 * Static campaign data comes from the packed resource archive via the VFS
 * when present; progress files fall back to disk (they are never packed). */
static cJSON *json_read_file(const char *path) {
    unsigned char *buf = NULL;
    size_t len = 0;
    if (!vfs_read(path, &buf, &len)) {
        fprintf(stderr, "challenge: cannot open %s\n", path);
        return NULL;
    }
    cJSON *root = cJSON_Parse((const char *)buf);
    free(buf);
    if (!root) fprintf(stderr, "challenge: JSON parse error in %s\n", path);
    return root;
}

/* ------------------------------------------------------------------ */
/* Parsing                                                             */
/* ------------------------------------------------------------------ */

bool challenge_load(const char *path, ChallengeCampaign *camp) {
    cJSON *root = json_read_file(path);
    if (!root) {
        fprintf(stderr, "challenge: cannot parse %s\n", path);
        return false;
    }
    camp->unlock_sequential = j_bool(root, "unlock_sequential", false);
    cJSON *levels = j_get(root, "levels");
    if (!cJSON_IsArray(levels) || cJSON_GetArraySize(levels) < 1) {
        fprintf(stderr, "challenge: %s has no \"levels\" array\n", path);
        cJSON_Delete(root);
        return false;
    }
    int n = cJSON_GetArraySize(levels);
    if (n > CH_MAX_LEVELS) n = CH_MAX_LEVELS;
    for (int i = 0; i < n; i++) {
        cJSON *lj = cJSON_GetArrayItem(levels, i);
        ChallengeLevel *lv = &camp->levels[i];
        memset(lv, 0, sizeof(*lv));
        j_str(lj, "id", lv->id, sizeof(lv->id), "level");
        j_str(lj, "title", lv->title, sizeof(lv->title), "Level");
        j_str(lj, "desc", lv->desc, sizeof(lv->desc), "");
        j_str(lj, "config", lv->config, sizeof(lv->config), "solar_system.json");
        j_str(lj, "center", lv->center, sizeof(lv->center), "Earth");
        lv->fail_on_death = j_bool(lj, "fail_on_death", true);
        cJSON *elj = j_get(lj, "elements");
        if (cJSON_IsArray(elj)) {
            int en = cJSON_GetArraySize(elj);
            for (int k = 0; k < en; k++) {
                cJSON *ev = cJSON_GetArrayItem(elj, k);
                const char *nm = (j_get(ev, "el") && cJSON_IsString(j_get(ev, "el")))
                                     ? j_get(ev, "el")->valuestring : "";
                int e = element_index(nm);
                if (e < 0) continue;
                lv->el_value[e] = j_num(ev, "value", 0.0);
                lv->el_editable[e] = j_bool(ev, "editable", false);
                lv->el_step[e] = j_num(ev, "step", 0.0);
            }
        }
        /* Validate the elements here (cheap): a must be positive and e in
         * [0,1).  Angles are degrees in the config; radians internally. */
        if (lv->el_value[0] <= 0.0 || lv->el_value[1] < 0.0 ||
            lv->el_value[1] >= 1.0) {
            fprintf(stderr, "challenge: %s: bad elements (a>0, 0<=e<1)\n", lv->id);
            cJSON_Delete(root);
            return false;
        }
        lv->el_value[2] *= M_PI / 180.0;
        lv->el_value[3] *= M_PI / 180.0;
        lv->el_value[4] *= M_PI / 180.0;
        lv->el_value[5] *= M_PI / 180.0;
        cJSON *trj = j_get(lj, "triggers");
        if (cJSON_IsArray(trj)) {
            int tn = cJSON_GetArraySize(trj);
            if (tn > CH_MAX_TRIGGERS) tn = CH_MAX_TRIGGERS;
            for (int t = 0; t < tn; t++) {
                cJSON *tj = cJSON_GetArrayItem(trj, t);
                ChallengeTrigger *tr = &lv->triggers[lv->n_triggers];
                memset(tr, 0, sizeof(*tr));
                tr->once = j_bool(tj, "once", true);
                j_str(tj, "body", tr->body, sizeof(tr->body), "");
                const char *typ = (j_get(tj, "type") && cJSON_IsString(j_get(tj, "type")))
                                      ? j_get(tj, "type")->valuestring : "";
                if (!strcmp(typ, "soi")) tr->type = CH_TRIG_SOI;
                else if (!strcmp(typ, "orbit")) tr->type = CH_TRIG_ORBIT;
                else if (!strcmp(typ, "time")) tr->type = CH_TRIG_TIME;
                else if (!strcmp(typ, "dv")) tr->type = CH_TRIG_DV;
                else if (!strcmp(typ, "alt")) tr->type = CH_TRIG_ALT;
                else {
                    fprintf(stderr, "challenge: %s: unknown trigger type \"%s\"\n",
                            lv->id, typ);
                    cJSON_Delete(root);
                    return false;
                }
                tr->target = j_num(tj, "target", 0.0);
                /* Orbit-element targets: {"a": [value, tol], "inc": [45, 0.1]} */
                cJSON *orb = j_get(tj, "elements");
                if (cJSON_IsObject(orb)) {
                    for (int e = 0; e < 6; e++) {
                        static const char *names[6] =
                            {"a", "e", "inc", "raan", "argp", "nu"};
                        cJSON *ov = cJSON_GetObjectItemCaseSensitive(orb, names[e]);
                        if (!cJSON_IsArray(ov) || cJSON_GetArraySize(ov) < 1) continue;
                        cJSON *v0 = cJSON_GetArrayItem(ov, 0);
                        if (!cJSON_IsNumber(v0)) continue;
                        tr->orbit[e].enabled = true;
                        tr->orbit[e].value = v0->valuedouble;
                        tr->orbit[e].tol =
                            (cJSON_GetArraySize(ov) >= 2 &&
                             cJSON_IsNumber(cJSON_GetArrayItem(ov, 1)))
                                ? cJSON_GetArrayItem(ov, 1)->valuedouble : 0.0;
                        if (e >= 2) tr->orbit[e].value *= M_PI / 180.0;
                    }
                }



                cJSON *aj = j_get(tj, "actions");
                if (cJSON_IsArray(aj)) {
                    int an = cJSON_GetArraySize(aj);
                    if (an > CH_MAX_ACTIONS) an = CH_MAX_ACTIONS;
                    for (int a = 0; a < an; a++) {
                        cJSON *av = cJSON_GetArrayItem(aj, a);
                        const char *at = (j_get(av, "type") && cJSON_IsString(j_get(av, "type")))
                                             ? j_get(av, "type")->valuestring : "";
                        ChallengeActionType act;
                        if (!strcmp(at, "message")) act = CH_ACT_MESSAGE;
                        else if (!strcmp(at, "complete")) act = CH_ACT_COMPLETE;
                        else if (!strcmp(at, "fail")) act = CH_ACT_FAIL;
                        else if (!strcmp(at, "feedback")) act = CH_ACT_FEEDBACK;
                        else {
                            fprintf(stderr, "challenge: %s: unknown action \"%s\"\n",
                                    lv->id, at);
                            cJSON_Delete(root);
                            return false;
                        }
                        tr->actions[tr->n_actions++] = act;
                        if (act == CH_ACT_MESSAGE) {
                            cJSON *pg = j_get(av, "pages");
                            if (cJSON_IsArray(pg)) {
                                int pn = cJSON_GetArraySize(pg);
                                if (pn > CH_MAX_PAGES) pn = CH_MAX_PAGES;
                                for (int p = 0; p < pn; p++) {
                                    cJSON *pv = cJSON_GetArrayItem(pg, p);
                                    if (cJSON_IsString(pv))
                                        set_msg_page(tr, tr->n_msg_pages++, pv->valuestring);
                                }
                            }
                        } else if (act == CH_ACT_FEEDBACK) {
                            j_str(av, "text", tr->feedback, sizeof(tr->feedback), "");
                        }
                    }
                }
                if (tr->n_actions <= 0) {
                    fprintf(stderr, "challenge: %s: trigger %d has no actions\n",
                            lv->id, t);
                    cJSON_Delete(root);
                    return false;
                }
                lv->n_triggers++;
            }
        }
        cJSON *rt = j_get(lj, "rating");
        if (cJSON_IsObject(rt)) {
            cJSON *st = j_get(rt, "stars");
            if (cJSON_IsArray(st)) {
                int sn = cJSON_GetArraySize(st);
                if (sn > 3) sn = 3;
                for (int s = 0; s < sn; s++) {
                    cJSON *sv = cJSON_GetArrayItem(st, s);
                    lv->star_time[s] = j_num(sv, "time", 0.0);
                    lv->star_dv[s] = j_num(sv, "dv", 0.0);
                }
                lv->n_star_tiers = sn;
            }
        }
    }
    camp->n_levels = n;
    cJSON_Delete(root);
    printf("challenge: %d level(s) from %s\n", n, path);
    return true;
}

void challenge_free(ChallengeCampaign *camp) {
    for (int i = 0; i < camp->n_levels; i++) {
        ChallengeLevel *lv = &camp->levels[i];
        for (int t = 0; t < lv->n_triggers; t++) {
            ChallengeTrigger *tr = &lv->triggers[t];
            for (int p = 0; p < tr->n_msg_pages; p++) {
                free(tr->msg_pages[p]);
                tr->msg_pages[p] = NULL;
            }
            tr->n_msg_pages = 0;
        }
    }
    memset(camp, 0, sizeof(*camp));
}

/* ------------------------------------------------------------------ */
/* Launch / runtime                                                     */
/* ------------------------------------------------------------------ */

static int find_body(const System *s, const char *name) {
    for (int i = 0; i < s->count; i++)
        if (strcmp(s->bodies[i].def.name, name) == 0) return i;
    return -1;
}

bool challenge_launch(const ChallengeLevel *lv, System *sys,
                      const BodyDef *rocket, const double el[6]) {
    if (!rocket || rocket->mass <= 0.0) {
        fprintf(stderr, "challenge: %s: no ship template\n", lv->id);
        return false;
    }
    double ev[6];
    for (int i = 0; i < 6; i++)
        ev[i] = (el && !isnan(el[i])) ? el[i] : lv->el_value[i];
    /* Drop any existing ships: the level spawns exactly one. */
    {
        int k = 0;
        for (int i = 0; i < sys->count; i++)
            if (sys->bodies[i].def.type != BODY_SHIP)
                sys->bodies[k++] = sys->bodies[i];
        sys->count = k;
        free(sys->anchor);
        sys->anchor = (Body *)malloc(sizeof(Body) * (size_t)sys->count);
        memcpy(sys->anchor, sys->bodies, sizeof(Body) * (size_t)sys->count);
        sys->anchor_time = 0.0;
    }
    int cidx = find_body(sys, lv->center);
    if (cidx < 0) {
        fprintf(stderr, "challenge: %s: no body named %s\n", lv->id, lv->center);
        return false;
    }
    double mu = sys->G * (sys->bodies[cidx].def.mass + rocket->mass);
    vec3 rel, relv;
    if (!orbit_state_from_elements(mu, ev[0], ev[1], ev[2], ev[3], ev[4],
                                   ev[5], &rel, &relv)) {
        fprintf(stderr, "challenge: %s: cannot place the ship on the "
                "configured orbit\n", lv->id);
        return false;
    }
    /* The ship must spawn above the centre body's surface. */
    if (v3_len(rel) <= sys->bodies[cidx].def.radius) {
        fprintf(stderr, "challenge: %s: orbit intersects %s\n",
                lv->id, lv->center);
        return false;
    }


    int old = sys->count;
    Body *nb = (Body *)realloc(sys->bodies, sizeof(Body) * (size_t)(old + 1));
    if (!nb) return false;
    sys->bodies = nb;
    Body *b = &sys->bodies[old];
    memset(b, 0, sizeof(*b));
    b->def = *rocket;
    b->def.type = BODY_SHIP;
    b->def.parent[0] = 0;   /* no hard parent: the SOI is dynamic (nearest
                             * massive body) so SOI triggers fire correctly */
    b->pos = v3_add(sys->bodies[cidx].pos, rel);
    b->vel = v3_add(sys->bodies[cidx].vel, relv);
    b->mass = b->def.mass;
    sys->count = old + 1;
    if (system_setup_ships(sys) < 1) { system_free(sys); return false; }
    system_set_attitude(sys, old, b->vel, v3(0, 0, 1));
    sys->ships[0].burn_direction = BURN_DIR_PROGRADE;
    Body *na = (Body *)realloc(sys->anchor, sizeof(Body) * (size_t)sys->count);
    if (na) {
        sys->anchor = na;
        sys->anchor[old] = *b;
        sys->anchor_time = 0.0;
    }
    return true;
}

void challenge_start(ChallengeState *st, int level, const System *sys) {
    memset(st, 0, sizeof(*st));
    st->active = true;
    st->level = level;
    st->start_time = sys->sim_time;
    const ShipState *sh = system_active_ship_c(sys);
    st->start_dv = sh ? sh->dv_used : 0.0;
    for (int i = 0; i < 6; i++) st->editable[i] = NAN;
}

/* Does the ship's orbit around `center` match every enabled element target
 * within its relative tolerance? */
static bool orbit_matches(const System *sys, const char *center,
                          const ChallengeOrbitTarget *tgt) {
    int si = system_ship_index(sys);
    int cidx = center[0] ? find_body(sys, center) : system_find_parent(sys, si);
    if (si < 0 || cidx < 0) return false;
    vec3 r = v3_sub(sys->bodies[si].pos, sys->bodies[cidx].pos);
    vec3 v = v3_sub(sys->bodies[si].vel, sys->bodies[cidx].vel);
    double mu = sys->G * (sys->bodies[cidx].def.mass +
                          sys->bodies[si].def.mass);
    OrbitElements el;
    orbit_elements(r, v, mu, &el);
    if (!el.valid) return false;
    double cur[6];
    cur[0] = el.a;
    cur[1] = el.e;
    cur[2] = el.inc;
    cur[3] = el.raan;
    cur[4] = el.argp;
    cur[5] = el.nu;
    if (isnan(cur[4])) cur[4] = el.u;   /* near-circular: argument of latitude */
    if (isnan(cur[5])) cur[5] = el.u;
    for (int e = 0; e < 6; e++) {
        if (!tgt[e].enabled) continue;
        double target = tgt[e].value;
        /* Angles are periodic; measure the shortest circular distance. */
        double diff;
        if (e >= 2) {
            double d = fmod(cur[e] - target, 2.0 * M_PI);
            if (d < -M_PI) d += 2.0 * M_PI;
            if (d > M_PI) d -= 2.0 * M_PI;
            diff = fabs(d);
        } else {
            diff = fabs(cur[e] - target);
        }
        double base = fabs(target);
        double tol = tgt[e].tol;
        if (tol <= 0.0) tol = 1e-3;
        if (diff > tol * (base > 1e-12 ? base : 1.0))
            return false;
    }
    return true;
}


/* Fire one trigger's actions.  Returns true when the level finished
 * (complete/failed) so the loop can stop evaluating the frame. */
static bool fire_actions(ChallengeState *st, const ChallengeCampaign *camp,
                         const System *sys, const ChallengeTrigger *tr) {
    int base = (int)(tr - &camp->levels[st->level].triggers[0]);
    for (int a = 0; a < tr->n_actions; a++) {
        switch (tr->actions[a]) {
        case CH_ACT_MESSAGE:
            if (tr->n_msg_pages > 0 && st->queue_n < CH_MAX_MSG) {
                st->queue[st->queue_n++] = base;
                if (!st->modal_open) {
                    st->modal_open = true;
                    st->queue_i = st->queue_n - 1;
                    st->page = 0;
                    st->n_pages = tr->n_msg_pages;
                }
            }
            break;
        case CH_ACT_COMPLETE:
            if (!st->complete && !st->failed) {
                st->complete = true;
                st->used_time = sys->sim_time - st->start_time;
                const ShipState *sh = system_active_ship_c(sys);
                st->used_dv = (sh ? sh->dv_used : 0.0) - st->start_dv;
                st->stars = challenge_stars(&camp->levels[st->level],
                                            st->used_time, st->used_dv);
            }
            return true;
        case CH_ACT_FAIL:
            if (!st->complete && !st->failed) {
                st->failed = true;
                st->used_time = sys->sim_time - st->start_time;
            }
            return true;
        case CH_ACT_FEEDBACK:
            break;   /* the game layer emits the toast (needs UIState) */
        }
    }
    return false;
}

void challenge_check(ChallengeState *st, ChallengeCampaign *camp,
                     const System *sys) {
    if (!st->active || st->complete || st->failed) return;
    ChallengeLevel *lv = &camp->levels[st->level];
    int si = system_ship_index(sys);
    if (si < 0) return;
    const ShipState *sh = system_active_ship_c(sys);
    for (int t = 0; t < lv->n_triggers; t++) {
        ChallengeTrigger *tr = &lv->triggers[t];
        if (tr->fired && tr->once) continue;
        bool hit = false;
        switch (tr->type) {
        case CH_TRIG_SOI: {
            int p = system_find_parent(sys, si);
            hit = p >= 0 && strcmp(sys->bodies[p].def.name, tr->body) == 0;
            break;
        }
        case CH_TRIG_ORBIT:
            hit = orbit_matches(sys, tr->body, tr->orbit);
            break;
        case CH_TRIG_TIME:
            hit = sys->sim_time - st->start_time >= tr->target;
            break;
        case CH_TRIG_DV:
            hit = sh && (sh->dv_used - st->start_dv) >= tr->target;
            break;
        case CH_TRIG_ALT:
            hit = system_ship_radar_alt(sys, sh) <= tr->target;
            break;
        }
        if (!hit) continue;
        tr->fired = true;
        if (fire_actions(st, camp, sys, tr)) return;   /* level finished */
    }
}

int challenge_stars(const ChallengeLevel *lv, double used_time, double used_dv) {
    for (int s = 0; s < lv->n_star_tiers && s < 3; s++) {
        if (lv->star_time[s] > 0.0 && used_time > lv->star_time[s]) continue;
        if (lv->star_dv[s] > 0.0 && used_dv > lv->star_dv[s]) continue;
        return lv->n_star_tiers - s;   /* best tier first in the config */
    }
    return 0;
}

const char *challenge_msg_text(const ChallengeState *st,
                               const ChallengeCampaign *camp) {
    if (!st->modal_open || st->queue_i < 0 || st->queue_i >= st->queue_n)
        return NULL;
    int ti = st->queue[st->queue_i];
    const ChallengeLevel *lv = &camp->levels[st->level];
    if (ti < 0 || ti >= lv->n_triggers || st->page < 0 ||
        st->page >= lv->triggers[ti].n_msg_pages)
        return NULL;
    return challenge_resolve_text(lv->triggers[ti].msg_pages[st->page]);
}

bool challenge_modal_close(ChallengeState *st, const ChallengeCampaign *camp) {
    if (!st->modal_open) return false;
    /* Advance to the next queued message, if any. */
    st->queue_i++;
    st->page = 0;
    while (st->queue_i < st->queue_n) {
        int ti = st->queue[st->queue_i];
        const ChallengeLevel *lv = &camp->levels[st->level];
        if (ti >= 0 && ti < lv->n_triggers &&
            lv->triggers[ti].n_msg_pages > 0) {
            st->n_pages = lv->triggers[ti].n_msg_pages;
            return true;
        }
        st->queue_i++;
    }
    st->modal_open = false;
    st->queue_n = 0;
    st->queue_i = 0;
    st->n_pages = 0;
    return false;
}

void challenge_modal_next(ChallengeState *st, const ChallengeCampaign *camp) {
    (void)camp;
    if (!st->modal_open) return;
    if (st->page < st->n_pages - 1) st->page++;
}
void challenge_modal_prev(ChallengeState *st, const ChallengeCampaign *camp) {
    (void)camp;
    if (!st->modal_open) return;
    if (st->page > 0) st->page--;
}

/* ------------------------------------------------------------------ */
/* Progress persistence (saves/progress.json)                          */
/* ------------------------------------------------------------------ */

int challenge_progress_load(const char *path, const ChallengeCampaign *camp,
                            int *stars, int n_levels) {
    cJSON *root = json_read_file(path);
    if (!root) return 0;
    cJSON *lv = j_get(root, "levels");
    if (!cJSON_IsObject(lv)) { cJSON_Delete(root); return 0; }
    int n = 0;
    cJSON *it = NULL;
    cJSON_ArrayForEach(it, lv) {
        if (!cJSON_IsString(it)) continue;
        int idx = -1;
        for (int i = 0; i < n_levels && i < camp->n_levels; i++)
            if (strcmp(camp->levels[i].id, it->string) == 0) { idx = i; break; }
        if (idx >= 0) {
            stars[idx] = atoi(it->valuestring);
            if (idx + 1 > n) n = idx + 1;
        }
    }
    cJSON_Delete(root);
    return n;
}

void challenge_progress_save(const char *path, const ChallengeCampaign *camp,
                             const int *stars, int n_levels) {
    cJSON *root = cJSON_CreateObject();
    cJSON *lv = cJSON_CreateObject();
    for (int i = 0; i < n_levels && i < camp->n_levels; i++) {
        char buf[16];
        snprintf(buf, sizeof(buf), "%d", stars[i]);
        cJSON_AddStringToObject(lv, camp->levels[i].id, buf);
    }
    cJSON_AddItemToObject(root, "levels", lv);
    /* mkdir saves/ if needed (caller usually does). */
    FILE *f = fopen(path, "w");
    if (!f) {
        fprintf(stderr, "challenge: cannot write progress to %s\n", path);
        cJSON_Delete(root);
        return;
    }
    char *s = cJSON_Print(root);
    if (s) { fprintf(f, "%s\n", s); free(s); }
    fclose(f);
    cJSON_Delete(root);
}
