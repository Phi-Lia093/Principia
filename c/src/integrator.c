#include "core_internal.h"

/* Single-ship Dormand-Prince RK45 (same 5(4) tableau and step control as the
 * v1 kernel), with ephemeris source caching / per-step freshness flags and
 * event detection (impact bisection, exponential skin heating). */

static double h_cap(const pc_sim *s, pc_vec3 q) {
    const pc_integrator_cfg *c = &s->w->icfg;
    double fixed = c->h_max > 0.0 ? c->h_max : 0.0;
    int local = s->prediction_mode ? 1 : c->h_max_local_live;
    if (!local) return fixed;

    int best = -1;
    double bd = 1e300;
    for (int32_t j = 0; j < s->w->n_bodies; j++) {
        if (j == s->w->ship_body || s->w->bodies[j].type == PC_BODY_SHIP) continue;
        double d = pcv_dist(s->body_pos[j], q);
        if (d < bd) {
            bd = d;
            best = (int)j;
        }
    }
    if (best < 0) return fixed > 86400.0 ? fixed : 86400.0;
    double mu = pc_body_mu(s->w, best);
    if (bd <= 0.0 || mu <= 0.0) return fixed;
    double T = 2.0 * M_PI * sqrt(bd * bd * bd / mu);
    double h = 0.02 * T;
    if (h < fixed) h = fixed;
    if (h > 86400.0) h = 86400.0;
    return h;
}

int pc_refresh_body_cache(pc_sim *s, double t, pc_error *err) {
    const pc_world *w = s->w;
    double tdb = pc_sim_to_tdb(w, t);
    for (int32_t j = 0; j < w->n_bodies; j++) {
        if (j == w->ship_body) {
            s->body_pos[j] = pcv3(s->st.pos[0], s->st.pos[1], s->st.pos[2]);
            s->body_vel[j] = pcv3(s->st.vel[0], s->st.vel[1], s->st.vel[2]);
            continue;
        }
        int32_t naif = w->bodies[j].naif;
        if (naif < 0) {
            return pc_fail(err, PC_ERR_EPHEMERIS,
                           "ephemeris: body %d has no NAIF id (D006: no fallback)", j);
        }
        pc_vec3 p, v;
        if (!pc_ephem_state(w, naif, tdb, &s->hints[j], &p, &v)) {
            return pc_fail(err, PC_ERR_EPHEMERIS,
                           "ephemeris: body %d (NAIF %d) has no state at t=%.3f s", j,
                           naif, t);
        }
        s->body_pos[j] = p;
        s->body_vel[j] = v;
    }
    return PC_OK;
}

/* Build the per-stage source state.  Fresh bodies are re-queried at the stage
 * time; the rest reuse the step-start cache (exactly like the v1 kernel). */
static pc_status build_stage(pc_sim *s, double t, const double y[6], pc_error *err) {
    const pc_world *w = s->w;
    int32_t ship = w->ship_body;
    s->stage_pos[ship] = pcv3(y[0], y[1], y[2]);
    s->stage_vel[ship] = pcv3(y[3], y[4], y[5]);
    double tdb = pc_sim_to_tdb(w, t);
    for (int32_t j = 0; j < w->n_bodies; j++) {
        if (j == ship) continue;
        if (s->stage_fresh[j]) {
            pc_vec3 p, v;
            int32_t naif = w->bodies[j].naif;
            if (naif < 0 || !pc_ephem_state(w, naif, tdb, &s->hints[j], &p, &v)) {
                return pc_fail(err, PC_ERR_EPHEMERIS,
                               "ephemeris: body %d lost at t=%.3f s", j, t);
            }
            s->stage_pos[j] = p;
            s->stage_vel[j] = v;
        } else {
            s->stage_pos[j] = s->body_pos[j];
            s->stage_vel[j] = s->body_vel[j];
        }
    }
    return PC_OK;
}

/* dy/dt for the single ship state (pos, vel packed in y). */
static void derivs(pc_sim *s, double t, const double y[6], double dy[6],
                   double recv_lim) {
    const pc_world *w = s->w;
    int32_t ship = w->ship_body;
    pc_vec3 q = pcv3(y[0], y[1], y[2]);
    pc_vec3 vq = pcv3(y[3], y[4], y[5]);
    dy[0] = vq.x;
    dy[1] = vq.y;
    dy[2] = vq.z;
    dy[3] = dy[4] = dy[5] = 0.0;

    for (int32_t j = 0; j < w->n_bodies; j++) {
        if (j == ship || w->bodies[j].type == PC_BODY_SHIP) continue;
        double mu = pc_body_mu(w, j);
        if (mu <= 0.0) continue;
        pc_vec3 d = pcv_sub(s->stage_pos[j], q);
        double r2 = pcv_dot(d, d);
        if (r2 <= 1e-30) continue;
        /* Source pruning: forces below the receiver's error tolerance are
         * dropped (the v1 kernel's optimization; a no-op when recv_lim==0). */
        if (recv_lim > 0.0 && mu / r2 < recv_lim) continue;
        double inv3 = mu / (r2 * sqrt(r2));
        dy[3] += inv3 * d.x;
        dy[4] += inv3 * d.y;
        dy[5] += inv3 * d.z;
        if (w->bodies[j].grav >= 0) {
            pc_vec3 ah = pc_harmonic_accel(w, j, s->stage_pos[j], q, t);
            dy[3] += ah.x;
            dy[4] += ah.y;
            dy[5] += ah.z;
        }
    }

    pc_vec3 drag = pc_drag_accel(w, q, vq, s->stage_pos, s->stage_vel);
    dy[3] += drag.x;
    dy[4] += drag.y;
    dy[5] += drag.z;

    if (s->thrust_accel > 0.0) {
        dy[3] += s->thrust_dir[0] * s->thrust_accel;
        dy[4] += s->thrust_dir[1] * s->thrust_accel;
        dy[5] += s->thrust_dir[2] * s->thrust_accel;
    }
}

static double max_skin_temp(const pc_world *w) {
    double m = w->bodies[w->ship_body].max_skin_temp;
    return m > 0.0 ? m : PC_SHIP_SKIN_TEMP_MAX_DEFAULT;
}

pc_status pc_sim_step(pc_sim *s, double t_to, pc_event *events, int32_t max_events,
                      int32_t *n_events, pc_error *err) {
    if (n_events) *n_events = 0;
    if (!s) return pc_fail(err, PC_ERR_ARGUMENT, "step: null sim");
    const pc_world *w = s->w;
    if (s->dead) return PC_OK;
    if (!(t_to > s->st.t)) {
        return PC_OK;
    }
    const pc_integrator_cfg *c = &w->icfg;

    double t = s->st.t;
    double y[6] = {s->st.pos[0], s->st.pos[1], s->st.pos[2],
                   s->st.vel[0], s->st.vel[1], s->st.vel[2]};
    for (int32_t j = 0; j < w->n_bodies; j++) s->stage_fresh[j] = 1;

    pc_status rc = pc_refresh_body_cache(s, t, err);
    if (rc != PC_OK) return rc;

    double h = c->h_initial > 0.0 ? c->h_initial : 60.0;
    double cap = h_cap(s, pcv3(y[0], y[1], y[2]));
    if (cap > 0.0 && h > cap) h = cap;
    if (h > t_to - t) h = t_to - t;

    double recv_lim = 0.0;
    double k1[6], k2[6], k3[6], k4[6], k5[6], k6[6], k7[6], y5[6], yprev[6];
    rc = build_stage(s, t, y, err);
    if (rc != PC_OK) return rc;
    derivs(s, t, y, k1, recv_lim);

    int steps = 0;
    while (t < t_to) {
        if (++steps > c->max_steps) {
            s->st.t = t;
            s->st.pos[0] = y[0]; s->st.pos[1] = y[1]; s->st.pos[2] = y[2];
            s->st.vel[0] = y[3]; s->st.vel[1] = y[4]; s->st.vel[2] = y[5];
            return pc_fail(err, PC_ERR_MAX_STEPS, "integrator: max steps at t=%.3f", t);
        }
        memcpy(yprev, y, sizeof(y));
        double he = h;
        if (t + he > t_to) he = t_to - t;

#define STAGE(c1, c2, c3, c4, c5, c6)                                          \
    do {                                                                       \
        for (int i = 0; i < 6; i++)                                            \
            y5[i] = y[i] + he * ((c1) * k1[i] + (c2) * k2[i] + (c3) * k3[i] + \
                                 (c4) * k4[i] + (c5) * k5[i] + (c6) * k6[i]);  \
    } while (0)
        for (int i = 0; i < 6; i++) y5[i] = y[i] + he * (0.2 * k1[i]);
        rc = build_stage(s, t + 0.2 * he, y5, err);
        if (rc != PC_OK) return rc;
        derivs(s, t + 0.2 * he, y5, k2, recv_lim);
        for (int i = 0; i < 6; i++)
            y5[i] = y[i] + he * (3.0 / 40.0 * k1[i] + 9.0 / 40.0 * k2[i]);
        rc = build_stage(s, t + 0.3 * he, y5, err);
        if (rc != PC_OK) return rc;
        derivs(s, t + 0.3 * he, y5, k3, recv_lim);
        for (int i = 0; i < 6; i++)
            y5[i] = y[i] + he * (44.0 / 45.0 * k1[i] - 56.0 / 15.0 * k2[i] +
                                 32.0 / 9.0 * k3[i]);
        rc = build_stage(s, t + 0.8 * he, y5, err);
        if (rc != PC_OK) return rc;
        derivs(s, t + 0.8 * he, y5, k4, recv_lim);
        for (int i = 0; i < 6; i++)
            y5[i] = y[i] + he * (19372.0 / 6561.0 * k1[i] -
                                 25360.0 / 2187.0 * k2[i] +
                                 64448.0 / 6561.0 * k3[i] - 212.0 / 729.0 * k4[i]);
        rc = build_stage(s, t + (8.0 / 9.0) * he, y5, err);
        if (rc != PC_OK) return rc;
        derivs(s, t + (8.0 / 9.0) * he, y5, k5, recv_lim);
        for (int i = 0; i < 6; i++)
            y5[i] = y[i] + he * (9017.0 / 3168.0 * k1[i] -
                                 355.0 / 33.0 * k2[i] +
                                 46732.0 / 5247.0 * k3[i] + 49.0 / 176.0 * k4[i] -
                                 5103.0 / 18656.0 * k5[i]);
        rc = build_stage(s, t + he, y5, err);
        if (rc != PC_OK) return rc;
        derivs(s, t + he, y5, k6, recv_lim);
        for (int i = 0; i < 6; i++)
            y5[i] = y[i] + he * (35.0 / 384.0 * k1[i] + 500.0 / 1113.0 * k3[i] +
                                 125.0 / 192.0 * k4[i] -
                                 2187.0 / 6784.0 * k5[i] + 11.0 / 84.0 * k6[i]);
        rc = build_stage(s, t + he, y5, err);
        if (rc != PC_OK) return rc;
        derivs(s, t + he, y5, k7, recv_lim);
#undef STAGE

        const double D1 = 35.0 / 384.0 - 5179.0 / 57600.0;
        const double D3 = 500.0 / 1113.0 - 7571.0 / 16695.0;
        const double D4 = 125.0 / 192.0 - 393.0 / 640.0;
        const double D5 = -2187.0 / 6784.0 + 92097.0 / 339200.0;
        const double D6 = 11.0 / 84.0 - 187.0 / 2100.0;
        const double D7 = -1.0 / 40.0;
        double sum = 0.0;
        for (int i = 0; i < 6; i++) {
            double e = he * (D1 * k1[i] + D3 * k3[i] + D4 * k4[i] + D5 * k5[i] +
                             D6 * k6[i] + D7 * k7[i]);
            double atol = i < 3 ? c->atol_pos : c->atol_vel;
            double sc = atol + c->rtol * fabs(y5[i]);
            double r = e / sc;
            sum += r * r;
        }
        double err_norm = sqrt(sum / 6.0);
        double factor = err_norm > 0.0 ? 0.9 * pow(err_norm, -0.2) : 5.0;
        if (factor < 0.2) factor = 0.2;
        if (factor > 5.0) factor = 5.0;

        if (err_norm <= 1.0) {
            memcpy(y, y5, sizeof(y));
            double t_prev = t;
            t += he;

            if (s->thrust_accel > 0.0) {
                double d = s->thrust_accel * he;
                s->st.dv_used += d;
                s->thrust_dv += d;
            }

            rc = pc_refresh_body_cache(s, t, err);
            if (rc != PC_OK) return rc;

            /* Impact / heating, exactly like the v1 accepted-step block. */
            {
                pc_vec3 q = pcv3(y[0], y[1], y[2]);
                pc_vec3 vq = pcv3(y[3], y[4], y[5]);
                int nb = -1;
                double nd = 1e300;
                for (int32_t j = 0; j < w->n_bodies; j++) {
                    if (j == w->ship_body || w->bodies[j].type == PC_BODY_SHIP) continue;
                    double d = pcv_dist(q, s->body_pos[j]);
                    if (d < nd) { nd = d; nb = (int)j; }
                }
                if (nb >= 0) {
                    const pc_body_desc *cb = &w->bodies[nb];
                    double limit = cb->radius + w->bodies[w->ship_body].radius;
                    if (nd < limit) {
                        pc_vec3 q0 = pcv3(yprev[0], yprev[1], yprev[2]);
                        double lo = 0.0, hi = 1.0;
                        for (int it = 0; it < 60; it++) {
                            double mid = 0.5 * (lo + hi);
                            pc_vec3 qm = pcv_add(pcv_scale(q0, 1.0 - mid), pcv_scale(q, mid));
                            /* Body position at the candidate event time (the v1
                             * kernel used the end-of-step position, which parks
                             * the ship hundreds of metres off the surface). */
                            double tm = t_prev + he * mid;
                            pc_vec3 bm = s->body_pos[nb];
                            pc_vec3 bv;
                            int32_t bhint = s->hints[nb];
                            if (!pc_ephem_state(w, w->bodies[nb].naif,
                                                pc_sim_to_tdb(w, tm), &bhint, &bm, &bv)) {
                                break;
                            }
                            s->hints[nb] = bhint;
                            if (pcv_dist(qm, bm) < limit) hi = mid; else lo = mid;
                        }
                        double simp = hi;
                        t = t_prev + he * simp;
                        for (int i = 0; i < 6; i++)
                            y[i] = yprev[i] + simp * (y[i] - yprev[i]);
                        s->st.t = t;
                        s->st.pos[0] = y[0]; s->st.pos[1] = y[1]; s->st.pos[2] = y[2];
                        s->st.vel[0] = y[3]; s->st.vel[1] = y[4]; s->st.vel[2] = y[5];
                        s->dead = 1;
                        if (events && max_events > 0) {
                            events[0].type = PC_EVENT_IMPACT;
                            events[0].t = t;
                            events[0].body = nb;
                            events[0].pos[0] = y[0];
                            events[0].pos[1] = y[1];
                            events[0].pos[2] = y[2];
                            if (n_events) *n_events = 1;
                        }
                        return PC_OK;
                    }
                    double alt = nd - cb->radius;
                    if (alt < 0.0) alt = 0.0;
                    double rho = pc_atmo_rho(cb, alt);
                    pc_vec3 vrel = pcv_sub(vq, s->body_vel[nb]);
                    double vmag = pcv_len(vrel);
                    double flux = 0.5 * rho * vmag * vmag * vmag;
                    double tmax = max_skin_temp(w);
                    double teq = PC_SHIP_SKIN_TEMP_START +
                                 PC_HEAT_EQ_MAX_DELTA * flux / (flux + PC_HEAT_FLUX_REF);
                    s->st.skin_temp = teq + (s->st.skin_temp - teq) * exp(-he / PC_HEAT_TAU);
                    if (s->st.skin_temp >= tmax) {
                        s->st.skin_temp = tmax;
                        s->st.t = t;
                        s->st.pos[0] = y[0]; s->st.pos[1] = y[1]; s->st.pos[2] = y[2];
                        s->st.vel[0] = y[3]; s->st.vel[1] = y[4]; s->st.vel[2] = y[5];
                        s->dead = 1;
                        if (events && max_events > 0) {
                            events[0].type = PC_EVENT_OVERHEAT;
                            events[0].t = t;
                            events[0].body = -1;
                            events[0].pos[0] = y[0];
                            events[0].pos[1] = y[1];
                            events[0].pos[2] = y[2];
                            if (n_events) *n_events = 1;
                        }
                        return PC_OK;
                    }
                }
            }

            if (s->thrust_accel > 0.0 && s->thrust_dv_target > 0.0 &&
                s->thrust_dv >= s->thrust_dv_target) {
                s->st.t = t;
                s->st.pos[0] = y[0]; s->st.pos[1] = y[1]; s->st.pos[2] = y[2];
                s->st.vel[0] = y[3]; s->st.vel[1] = y[4]; s->st.vel[2] = y[5];
                if (events && max_events > 0) {
                    events[0].type = PC_EVENT_DV_REACHED;
                    events[0].t = t;
                    events[0].body = -1;
                    events[0].pos[0] = y[0];
                    events[0].pos[1] = y[1];
                    events[0].pos[2] = y[2];
                    if (n_events) *n_events = 1;
                }
                return PC_OK;
            }

            h = he * factor;
            cap = h_cap(s, pcv3(y[0], y[1], y[2]));
            if (cap > 0.0 && h > cap) h = cap;

            /* Recompute the source pruning threshold + freshness flags for
             * the next step from the fresh cache at t. */
            {
                pc_vec3 q = pcv3(y[0], y[1], y[2]);
                double amax = 0.0;
                for (int32_t j = 0; j < w->n_bodies; j++) {
                    if (j == w->ship_body || w->bodies[j].type == PC_BODY_SHIP) continue;
                    double mu = pc_body_mu(w, j);
                    double dx = s->body_pos[j].x - q.x;
                    double dy = s->body_pos[j].y - q.y;
                    double dz = s->body_pos[j].z - q.z;
                    double d2 = dx * dx + dy * dy + dz * dz;
                    if (d2 <= 1e-30) continue;
                    double a = mu / d2;
                    if (a > amax) amax = a;
                }
                if (amax <= 0.0) amax = 1.0;
                recv_lim = c->rtol * amax;
                double hh = cap > 0.0 ? cap : h;
                if (hh <= 0.0) hh = 1.0;
                for (int32_t j = 0; j < w->n_bodies; j++) {
                    s->stage_fresh[j] = 0;
                    if (j == w->ship_body || w->bodies[j].type == PC_BODY_SHIP) continue;
                    double mu = pc_body_mu(w, j);
                    double dx = s->body_pos[j].x - q.x;
                    double dy = s->body_pos[j].y - q.y;
                    double dz = s->body_pos[j].z - q.z;
                    double d2 = dx * dx + dy * dy + dz * dz;
                    if (d2 <= 1e-30) {
                        s->stage_fresh[j] = 1;
                        continue;
                    }
                    double d3 = d2 * sqrt(d2);
                    double src_err = pcv_len(s->body_vel[j]) * hh * mu / d3;
                    if (src_err > recv_lim) s->stage_fresh[j] = 1;
                }
                s->stage_fresh[w->ship_body] = 0;
            }
            memcpy(k1, k7, sizeof(k1)); /* FSAL */
        } else {
            h = he * factor;
            cap = h_cap(s, pcv3(y[0], y[1], y[2]));
            if (cap > 0.0 && h > cap) h = cap;
        }
    }

    s->st.t = t;
    s->st.pos[0] = y[0]; s->st.pos[1] = y[1]; s->st.pos[2] = y[2];
    s->st.vel[0] = y[3]; s->st.vel[1] = y[4]; s->st.vel[2] = y[5];
    return PC_OK;
}
