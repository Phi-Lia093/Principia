#include "core_internal.h"

#include <stdarg.h>

pc_status pc_fail(pc_error *err, pc_status code, const char *fmt, ...) {
    if (err) {
        va_list ap;
        va_start(ap, fmt);
        err->code = (int32_t)code;
        vsnprintf(err->message, sizeof(err->message), fmt, ap);
        va_end(ap);
    }
    return code;
}

static int desc_valid(const pc_world_desc *d, pc_error *err) {
    if (!d || !d->bodies || d->n_bodies <= 0) {
        return pc_fail(err, PC_ERR_ARGUMENT, "world: missing body table") == PC_OK;
    }
    if (d->ship_body < 0 || d->ship_body >= d->n_bodies ||
        d->bodies[d->ship_body].type != PC_BODY_SHIP) {
        return pc_fail(err, PC_ERR_ARGUMENT, "world: ship_body is not a ship") == PC_OK;
    }
    if (d->n_gravs < 0 || (d->n_gravs > 0 && !d->gravs)) {
        return pc_fail(err, PC_ERR_ARGUMENT, "world: bad gravity table") == PC_OK;
    }
    for (int32_t i = 0; i < d->n_bodies; i++) {
        if (d->bodies[i].grav >= d->n_gravs) {
            return pc_fail(err, PC_ERR_ARGUMENT, "world: body %d grav index out of range", i) == PC_OK;
        }
    }
    if (d->n_segs < 0 || (d->n_segs > 0 && !d->segs)) {
        return pc_fail(err, PC_ERR_ARGUMENT, "world: bad segment table") == PC_OK;
    }
    for (int32_t i = 0; i < d->n_segs; i++) {
        const pc_ephem_seg *s = &d->segs[i];
        if (s->type != 2 && s->type != 3) {
            return pc_fail(err, PC_ERR_ARGUMENT, "world: segment %d bad type", i) == PC_OK;
        }
        if (s->nrec < 1 || s->rsize < 3 || s->ncoef < 1 || s->intlen <= 0.0 ||
            !s->base || s->t1 < s->t0) {
            return pc_fail(err, PC_ERR_ARGUMENT, "world: segment %d malformed", i) == PC_OK;
        }
    }
    if (d->n_naifs < 0 || (d->n_naifs > 0 && !d->naifs)) {
        return pc_fail(err, PC_ERR_ARGUMENT, "world: bad naif map") == PC_OK;
    }
    for (int32_t i = 0; i < d->n_naifs; i++) {
        const pc_naif_map *m = &d->naifs[i];
        if (m->first_seg < 0 || m->seg_count < 0 ||
            m->first_seg + m->seg_count > d->n_segs) {
            return pc_fail(err, PC_ERR_ARGUMENT, "world: naif map %d out of range", i) == PC_OK;
        }
        if (i > 0 && d->naifs[i - 1].naif >= m->naif) {
            return pc_fail(err, PC_ERR_ARGUMENT, "world: naif map not sorted") == PC_OK;
        }
    }
    if (!(d->G > 0.0) || !isfinite(d->epoch_jd)) {
        return pc_fail(err, PC_ERR_ARGUMENT, "world: bad G/epoch") == PC_OK;
    }
    if (!(d->icfg.rtol > 0.0) || !(d->icfg.atol_pos > 0.0) ||
        !(d->icfg.atol_vel > 0.0) || d->icfg.max_steps <= 0) {
        return pc_fail(err, PC_ERR_ARGUMENT, "world: bad integrator config") == PC_OK;
    }
    return 1;
}

pc_world *pc_world_create(const pc_world_desc *d, pc_error *err) {
    if (!desc_valid(d, err)) return NULL;
    pc_world *w = (pc_world *)calloc(1, sizeof(*w));
    if (!w) {
        pc_fail(err, PC_ERR_NOMEM, "world: out of memory");
        return NULL;
    }
    w->n_bodies = d->n_bodies;
    w->ship_body = d->ship_body;
    w->n_gravs = d->n_gravs;
    w->n_segs = d->n_segs;
    w->n_naifs = d->n_naifs;
    w->G = d->G;
    w->epoch_jd = d->epoch_jd;
    w->icfg = d->icfg;
    w->bodies = (pc_body_desc *)calloc((size_t)w->n_bodies, sizeof(*w->bodies));
    w->gravs = (pc_grav_desc *)calloc((size_t)(w->n_gravs ? w->n_gravs : 1), sizeof(*w->gravs));
    w->segs = (pc_ephem_seg *)calloc((size_t)(w->n_segs ? w->n_segs : 1), sizeof(*w->segs));
    w->naifs = (pc_naif_map *)calloc((size_t)(w->n_naifs ? w->n_naifs : 1), sizeof(*w->naifs));
    if (!w->bodies || !w->gravs || !w->segs || !w->naifs) {
        pc_world_destroy(w);
        pc_fail(err, PC_ERR_NOMEM, "world: out of memory");
        return NULL;
    }
    memcpy(w->bodies, d->bodies, (size_t)w->n_bodies * sizeof(*w->bodies));
    if (w->n_gravs)
        memcpy(w->gravs, d->gravs, (size_t)w->n_gravs * sizeof(*w->gravs));
    if (w->n_segs)
        memcpy(w->segs, d->segs, (size_t)w->n_segs * sizeof(*w->segs));
    if (w->n_naifs)
        memcpy(w->naifs, d->naifs, (size_t)w->n_naifs * sizeof(*w->naifs));
    return w;
}

void pc_world_destroy(pc_world *w) {
    if (!w) return;
    free(w->bodies);
    free(w->gravs);
    free(w->segs);
    free(w->naifs);
    free(w);
}

int32_t pc_world_body_count(const pc_world *w) { return w ? w->n_bodies : 0; }
int32_t pc_world_ship_body(const pc_world *w) { return w ? w->ship_body : -1; }

double pc_body_mu(const pc_world *w, int32_t body) {
    if (!w || body < 0 || body >= w->n_bodies) return 0.0;
    double gm = w->bodies[body].gm;
    return gm > 0.0 ? gm : w->G * w->bodies[body].mass;
}

double pc_world_body_mu(const pc_world *w, int32_t body) { return pc_body_mu(w, body); }

double pc_sim_to_tdb(const pc_world *w, double sim_t) {
    return (w->epoch_jd - 2451545.0) * 86400.0 + sim_t;
}

pc_status pc_world_body_state(const pc_world *w, int32_t body, double t,
                              double pos[3], double vel[3], pc_error *err) {
    if (!w || body < 0 || body >= w->n_bodies || !pos || !vel) {
        return pc_fail(err, PC_ERR_ARGUMENT, "body_state: bad arguments");
    }
    if (body == w->ship_body) {
        return pc_fail(err, PC_ERR_ARGUMENT, "body_state: the ship is not an ephemeris body");
    }
    pc_vec3 p, v;
    if (!pc_ephem_state(w, w->bodies[body].naif, pc_sim_to_tdb(w, t), NULL, &p, &v)) {
        return pc_fail(err, PC_ERR_EPHEMERIS, "body_state: no ephemeris for body %d at t=%.6f",
                       body, t);
    }
    pos[0] = p.x; pos[1] = p.y; pos[2] = p.z;
    vel[0] = v.x; vel[1] = v.y; vel[2] = v.z;
    return PC_OK;
}

/* ---- simulation ------------------------------------------------------- */

static int sim_alloc(pc_sim *s, const pc_world *w) {
    size_t n = (size_t)w->n_bodies;
    s->body_pos = (pc_vec3 *)calloc(n, sizeof(*s->body_pos));
    s->body_vel = (pc_vec3 *)calloc(n, sizeof(*s->body_vel));
    s->stage_pos = (pc_vec3 *)calloc(n, sizeof(*s->stage_pos));
    s->stage_vel = (pc_vec3 *)calloc(n, sizeof(*s->stage_vel));
    s->stage_fresh = (unsigned char *)calloc(n, 1);
    s->hints = (int32_t *)malloc(n * sizeof(*s->hints));
    if (!s->body_pos || !s->body_vel || !s->stage_pos || !s->stage_vel ||
        !s->stage_fresh || !s->hints) {
        return 0;
    }
    for (int32_t i = 0; i < w->n_bodies; i++) s->hints[i] = -1;
    return 1;
}

static void sim_free(pc_sim *s) {
    free(s->body_pos);
    free(s->body_vel);
    free(s->stage_pos);
    free(s->stage_vel);
    free(s->stage_fresh);
    free(s->hints);
    free(s);
}

pc_sim *pc_sim_create(const pc_world *w, pc_error *err) {
    if (!w) {
        pc_fail(err, PC_ERR_ARGUMENT, "sim: null world");
        return NULL;
    }
    pc_sim *s = (pc_sim *)calloc(1, sizeof(*s));
    if (!s) {
        pc_fail(err, PC_ERR_NOMEM, "sim: out of memory");
        return NULL;
    }
    s->w = w;
    s->st.skin_temp = PC_SHIP_SKIN_TEMP_START;
    s->thrust_dv_target = 0.0;
    if (!sim_alloc(s, w)) {
        sim_free(s);
        pc_fail(err, PC_ERR_NOMEM, "sim: out of memory");
        return NULL;
    }
    return s;
}

pc_sim *pc_sim_clone(const pc_sim *src) {
    if (!src) return NULL;
    pc_sim *s = (pc_sim *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->w = src->w;
    s->st = src->st;
    memcpy(s->thrust_dir, src->thrust_dir, sizeof(s->thrust_dir));
    s->thrust_accel = src->thrust_accel;
    s->thrust_dv_target = src->thrust_dv_target;
    s->thrust_dv = src->thrust_dv;
    s->prediction_mode = src->prediction_mode;
    s->dead = src->dead;
    if (!sim_alloc(s, src->w)) {
        sim_free(s);
        return NULL;
    }
    size_t n = (size_t)src->w->n_bodies;
    memcpy(s->body_pos, src->body_pos, n * sizeof(*s->body_pos));
    memcpy(s->body_vel, src->body_vel, n * sizeof(*s->body_vel));
    memcpy(s->stage_pos, src->stage_pos, n * sizeof(*s->stage_pos));
    memcpy(s->stage_vel, src->stage_vel, n * sizeof(*s->stage_vel));
    memcpy(s->stage_fresh, src->stage_fresh, n);
    memcpy(s->hints, src->hints, n * sizeof(*s->hints));
    return s;
}

void pc_sim_destroy(pc_sim *s) {
    if (s) sim_free(s);
}

void pc_sim_set_state(pc_sim *s, const pc_ship_state *st) {
    if (!s || !st) return;
    s->st = *st;
    s->dead = 0;
    for (int32_t i = 0; i < s->w->n_bodies; i++) s->hints[i] = -1;
}

void pc_sim_get_state(const pc_sim *s, pc_ship_state *out) {
    if (s && out) *out = s->st;
}

double pc_sim_time(const pc_sim *s) { return s ? s->st.t : 0.0; }

void pc_sim_set_prediction_mode(pc_sim *s, int32_t on) {
    if (s) s->prediction_mode = on ? 1 : 0;
}

void pc_sim_set_thrust(pc_sim *s, const double dir[3], double accel,
                       double dv_target) {
    if (!s) return;
    if (accel > 0.0 && dir) {
        double len = sqrt(dir[0] * dir[0] + dir[1] * dir[1] + dir[2] * dir[2]);
        if (len > 1e-300) {
            s->thrust_dir[0] = dir[0] / len;
            s->thrust_dir[1] = dir[1] / len;
            s->thrust_dir[2] = dir[2] / len;
            s->thrust_accel = accel;
            s->thrust_dv_target = dv_target > 0.0 ? dv_target : 0.0;
            s->thrust_dv = 0.0;
            return;
        }
    }
    pc_sim_set_thrust_off(s);
}

void pc_sim_set_thrust_off(pc_sim *s) {
    if (!s) return;
    s->thrust_dir[0] = s->thrust_dir[1] = s->thrust_dir[2] = 0.0;
    s->thrust_accel = 0.0;
    s->thrust_dv_target = 0.0;
    s->thrust_dv = 0.0;
}
