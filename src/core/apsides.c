#include "apsides.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ------------------------------------------------------------------ */
/* Trail interpolation (local copy; frame.c keeps its own).            */
/* ------------------------------------------------------------------ */
static vec3 trail_interp(const Trail *tr, double t) {
    if (!tr || tr->count <= 0) return v3(0, 0, 0);
    if (tr->count == 1) return tr->p[0];
    if (t <= tr->t[0]) return tr->p[0];
    if (t >= tr->t[tr->count - 1]) return tr->p[tr->count - 1];
    int lo = 0, hi = tr->count - 1;
    while (lo + 1 < hi) {
        int mid = (lo + hi) >> 1;
        if (tr->t[mid] <= t) lo = mid;
        else hi = mid;
    }
    double denom = tr->t[hi] - tr->t[lo];
    double f = denom > 0 ? (t - tr->t[lo]) / denom : 0.0;
    return v3_add(v3_scale(tr->p[lo], 1.0 - f), v3_scale(tr->p[hi], f));
}

/* Parabolic refinement of the extremum bracketed by samples (t0,r0)..(t2,r2);
 * returns the vertex (t*, r*) clamped to [t0, t2]. */
static void refine_peak(double t0, double t1, double t2,
                        double r0, double r1, double r2,
                        double *t_out, double *r_out) {
    double d = (t0 - t1) * (t0 - t2) * (t1 - t2);
    if (fabs(d) < 1e-30) {
        *t_out = t1;
        *r_out = r1;
        return;
    }
    double A = (t2 * (r1 - r0) + t1 * (r0 - r2) + t0 * (r2 - r1)) / d;
    double B = (t2 * t2 * (r0 - r1) + t1 * t1 * (r2 - r0) + t0 * t0 * (r1 - r2)) / d;
    double t = -B / (2.0 * A);
    if (t < t0) t = t0;
    if (t > t2) t = t2;
    double C = r0 - (A * t0 * t0 + B * t0);
    *t_out = t;
    *r_out = A * t * t + B * t + C;
}

/* Single O(n) pass over the ship's trail (index-aligned with the centre
 * body's trail): collect the next APSIDES_MAX local maxima/minima of the
 * centre-to-ship distance.
 *
 * The `>=` on one side makes detection robust when the sampler lands
 * exactly on/off an extremum (the adaptive integrator phase-locks its
 * steps, so strict comparisons can miss every peak of a weak signal).
 * Prominence is measured against ~100x the integrator's local position
 * accuracy, so numerical noise can never fabricate an apsis while real
 * eccentricity (which is orders of magnitude larger) is always kept. */
static void scan_apsides(const System *sys, const Trail *arr, int ship,
                         int center, double win_start, double win_end,
                         int src, int cap, Apsides *a) {
    const Trail *st = &arr[ship];
    const Trail *ct = &arr[center];
    /* Scan only the display window [win_start, win_end] (the trails are a
     * long-horizon cache; apsides must not leak in from beyond the horizon). */
    int i0 = trail_lower_bound(st, win_start);
    int i1 = trail_upper_bound(st, win_end);
    if (i1 - i0 < 3) return;

    const double atol = sys->icfg.atol_pos;
    const double rtol = sys->icfg.rtol;

    double r_prev = v3_dist(st->p[i0], ct->p[i0]);
    double r_cur  = v3_dist(st->p[i0 + 1], ct->p[i0 + 1]);

    /* Global extrema of the range, so the closest / farthest approach still
     * shows when it sits at the far end of the window (e.g. a monotonic
     * approach to a lunar flyby: its minimum is the trail's last sample,
     * which the bracketed test below cannot detect). */
    int gmin = i0, gmax = i0;
    double gmin_r = r_prev, gmax_r = r_prev;

    /* Reserve two slots per kind for the closest / farthest approach of the
     * whole range (emitted after the loop): a lunar flyby or the highest
     * apoapsis of the prediction must never be crowded out by the many
     * per-orbit markers. */
    int lcap = cap - 2;
    if (lcap < 1) lcap = 1;

    for (int k = i0 + 1; k + 1 < i1; k++) {
        double r_next = v3_dist(st->p[k + 1], ct->p[k + 1]);
        if (r_cur < gmin_r) { gmin_r = r_cur; gmin = k; }
        if (r_cur > gmax_r) { gmax_r = r_cur; gmax = k; }
        const double thresh = 100.0 * fmax(atol, rtol * fabs(r_cur));
        const bool is_max = r_cur >= r_prev && r_cur > r_next &&
                            ((r_cur - r_prev) > thresh ||
                             (r_cur - r_next) > thresh);
        const bool is_min = r_cur <= r_prev && r_cur < r_next &&
                            ((r_prev - r_cur) > thresh ||
                             (r_next - r_cur) > thresh);

        /* The two kinds are checked independently: filling the apoapsis cap
         * must not stop periapsis detection (or vice versa). */
        if (is_max && a->n_apo < lcap) {
            double t_star, r_star;
            refine_peak(st->t[k - 1], st->t[k], st->t[k + 1],
                        r_prev, r_cur, r_next, &t_star, &r_star);
            vec3 rel_p = v3_sub(st->p[k - 1], ct->p[k - 1]);
            vec3 rel_n = v3_sub(st->p[k + 1], ct->p[k + 1]);
            double dt = st->t[k + 1] - st->t[k - 1];
            double speed =
                dt > 0.0 ? v3_len(v3_scale(v3_sub(rel_n, rel_p), 1.0 / dt)) : 0.0;
            vec3 pos = trail_interp(st, t_star);
            int i = a->n_apo++;
            a->apo_pos[i] = pos;
            a->apo_t[i] = t_star;
            a->apo_r[i] = r_star;
            a->apo_speed[i] = speed;
            a->apo_src[i] = src;
        }
        if (is_min && a->n_peri < lcap) {
            double t_star, r_star;
            refine_peak(st->t[k - 1], st->t[k], st->t[k + 1],
                        r_prev, r_cur, r_next, &t_star, &r_star);
            vec3 rel_p = v3_sub(st->p[k - 1], ct->p[k - 1]);
            vec3 rel_n = v3_sub(st->p[k + 1], ct->p[k + 1]);
            double dt = st->t[k + 1] - st->t[k - 1];
            double speed =
                dt > 0.0 ? v3_len(v3_scale(v3_sub(rel_n, rel_p), 1.0 / dt)) : 0.0;
            vec3 pos = trail_interp(st, t_star);
            int i = a->n_peri++;
            a->peri_pos[i] = pos;
            a->peri_t[i] = t_star;
            a->peri_r[i] = r_star;
            a->peri_speed[i] = speed;
            a->peri_src[i] = src;
        }
        r_prev = r_cur;
        r_cur = r_next;

        if (a->n_apo >= lcap && a->n_peri >= lcap) break;
    }
    /* The last sample of the range. */
    {
        double r_last = v3_dist(st->p[i1 - 1], ct->p[i1 - 1]);
        if (r_last < gmin_r) { gmin_r = r_last; gmin = i1 - 1; }
        if (r_last > gmax_r) { gmax_r = r_last; gmax = i1 - 1; }
    }
    /* Closest approach of the whole range: emit it (refined) unless a
     * bracketed Pe already sits at the same place; skip the window-start
     * sample (that is just the current position of a receding leg). */
    if (gmin > i0 && a->n_peri < cap) {
        double r_before = v3_dist(st->p[gmin - 1], ct->p[gmin - 1]);
        double r_after = gmin + 1 < i1 ? v3_dist(st->p[gmin + 1], ct->p[gmin + 1])
                                       : 1e300;
        if (fmax(r_before, r_after) - gmin_r >
            100.0 * fmax(atol, rtol * gmin_r)) {
            double t_star = st->t[gmin], r_star = gmin_r, speed = 0.0;
            if (gmin + 1 < i1) {
                double t0v = st->t[gmin - 1], t1v = st->t[gmin],
                       t2v = st->t[gmin + 1];
                refine_peak(t0v, t1v, t2v, r_before, gmin_r, r_after,
                            &t_star, &r_star);
                double dt = t2v - t0v;
                vec3 rel_p = v3_sub(st->p[gmin - 1], ct->p[gmin - 1]);
                vec3 rel_n = v3_sub(st->p[gmin + 1], ct->p[gmin + 1]);
                speed = dt > 0.0
                            ? v3_len(v3_scale(v3_sub(rel_n, rel_p), 1.0 / dt))
                            : 0.0;
            } else {
                double dt = st->t[gmin] - st->t[gmin - 1];
                speed = dt > 0.0
                            ? v3_len(v3_scale(
                                  v3_sub(st->p[gmin], st->p[gmin - 1]), 1.0 / dt))
                            : 0.0;
            }
            bool dup = false;
            for (int i = 0; i < a->n_peri && !dup; i++)
                if (fabs(a->peri_t[i] - t_star) <
                    (st->t[gmin] - st->t[gmin - 1]) * 0.5)
                    dup = true;
            if (!dup) {
                vec3 pos = trail_interp(st, t_star);
                int i = a->n_peri++;
                a->peri_pos[i] = pos;
                a->peri_t[i] = t_star;
                a->peri_r[i] = r_star;
                a->peri_speed[i] = speed;
                a->peri_src[i] = src;
            }
        }
    }
    /* Farthest point, same treatment. */
    if (gmax > i0 && a->n_apo < cap) {
        double r_before = v3_dist(st->p[gmax - 1], ct->p[gmax - 1]);
        double r_after = gmax + 1 < i1 ? v3_dist(st->p[gmax + 1], ct->p[gmax + 1])
                                       : -1e300;
        if (gmax_r - fmin(r_before, r_after) >
            100.0 * fmax(atol, rtol * gmax_r)) {
            double t_star = st->t[gmax], r_star = gmax_r, speed = 0.0;
            if (gmax + 1 < i1) {
                double t0v = st->t[gmax - 1], t1v = st->t[gmax],
                       t2v = st->t[gmax + 1];
                refine_peak(t0v, t1v, t2v, r_before, gmax_r, r_after,
                            &t_star, &r_star);
                double dt = t2v - t0v;
                vec3 rel_p = v3_sub(st->p[gmax - 1], ct->p[gmax - 1]);
                vec3 rel_n = v3_sub(st->p[gmax + 1], ct->p[gmax + 1]);
                speed = dt > 0.0
                            ? v3_len(v3_scale(v3_sub(rel_n, rel_p), 1.0 / dt))
                            : 0.0;
            } else {
                double dt = st->t[gmax] - st->t[gmax - 1];
                speed = dt > 0.0
                            ? v3_len(v3_scale(
                                  v3_sub(st->p[gmax], st->p[gmax - 1]), 1.0 / dt))
                            : 0.0;
            }
            bool dup = false;
            for (int i = 0; i < a->n_apo && !dup; i++)
                if (fabs(a->apo_t[i] - t_star) <
                    (st->t[gmax] - st->t[gmax - 1]) * 0.5)
                    dup = true;
            if (!dup) {
                vec3 pos = trail_interp(st, t_star);
                int i = a->n_apo++;
                a->apo_pos[i] = pos;
                a->apo_t[i] = t_star;
                a->apo_r[i] = r_star;
                a->apo_speed[i] = speed;
                a->apo_src[i] = src;
            }
        }
    }
}

static Apsides g_cache;

static OrbitNodes g_nodes_cache;

/* Single O(n) pass over the ship's trail: collect the next NODES_MAX
 * crossings of the equatorial plane of the body the ship orbits (its parent:
 * through the parent, perpendicular to its spin axis, approximated by its
 * orbital angular momentum about its own parent, or the ecliptic pole for
 * the Sun), ascending and descending.  For an orbit around the Sun this is
 * exactly the old world-ecliptic behaviour; for an orbit around a planet it
 * finds the twice-per-orbit crossings that a small (or Earth-offset) orbit
 * always has.  The crossing time/position are the linear interpolation of
 * the bracketing samples. */
static void scan_nodes(const System *sys, const Trail *arr, int ship, int ref,
                       vec3 n, double win_start, double win_end, int src,
                       int cap, OrbitNodes *nd) {
    (void)sys;
    const Trail *st = &arr[ship];
    const Trail *rt = &arr[ref];
    int i0 = trail_lower_bound(st, win_start);
    int i1 = trail_upper_bound(st, win_end);
    if (i1 - i0 < 2) return;

    /* Orbit-plane basis at the window start was previously used for the old
     * "argument-of-latitude-like phase" node angle; the node angle is now the
     * velocity-vs-equator climb angle (window-start independent), so only the
     * bracket samples and the reference normal `n` are needed. */
    double s0 = v3_dot(v3_sub(st->p[i0], rt->p[i0]), n);
    for (int k = i0; k + 1 < i1; k++) {
        const double s1 = v3_dot(v3_sub(st->p[k + 1], rt->p[k + 1]), n);
        if (s0 * s1 < 0.0) {
            const double f = s0 / (s0 - s1);          /* s = 0 between them */
            if (f >= 0.0 && f <= 1.0) {
                const double t = st->t[k] + f * (st->t[k + 1] - st->t[k]);
                const vec3 pos = v3_add(st->p[k],
                                        v3_scale(v3_sub(st->p[k + 1], st->p[k]),
                                                 f));
                /* Node angle: the angle between the ship's relative velocity
                 * AT the crossing and the reference equatorial plane (how
                 * steeply the orbit climbs through it at this node).  For a
                 * Keplerian orbit this is exactly the inclination; real
                 * orbits make it vary slightly node to node.  The relative
                 * velocity is the constant-segment finite difference across
                 * the bracket (position-only trails; the integrator's steps
                 * are dense enough that the segment average is accurate). */
                double dtseg = st->t[k + 1] - st->t[k];
                vec3 vk = dtseg > 0.0
                              ? v3_scale(v3_sub(
                                    v3_sub(st->p[k + 1], rt->p[k + 1]),
                                    v3_sub(st->p[k], rt->p[k])), 1.0 / dtseg)
                              : v3(0, 0, 0);
                double vl = v3_len(vk);
                /* Out-of-plane speed: the slope of rel.n through the crossing
                 * (d(rel.n)/dt = (v_ship - v_parent) . n). */
                double vn = (s1 - s0) / dtseg;
                double ang = vl > 1e-12 ? asin(fmin(1.0, fabs(vn) / vl)) : 0.0;
                if (s0 < s1) {                        /* - -> + : ascending */
                    if (nd->n_an < cap) {
                        int i = nd->n_an++;
                        nd->an_pos[i] = pos;
                        nd->an_t[i] = t;
                        nd->an_angle[i] = ang;
                        nd->an_vn[i] = vn;
                        nd->an_src[i] = src;
                    }
                } else if (nd->n_dn < cap) {
                    int i = nd->n_dn++;
                    nd->dn_pos[i] = pos;
                    nd->dn_t[i] = t;
                    nd->dn_angle[i] = ang;
                    nd->dn_vn[i] = vn;
                    nd->dn_src[i] = src;
                }
            }
        }
        s0 = s1;
        if (nd->n_an >= cap && nd->n_dn >= cap) break;
    }
}

const OrbitNodes *nodes_get(const System *sys, const Prediction *pred,
                            int ship, int center) {
    if (!pred || !pred->unperturbed) return NULL;
    if (ship < 0 || ship >= sys->count) return NULL;
    if (center < 0 || center >= sys->count || center == ship) return NULL;
    int ref = center;   /* the frame's centric body, per the user's request */

    /* Reference normal: the centric body's equatorial plane (through the
     * body, perpendicular to the axis the body-fixed frames spin about). */
    int gp = system_find_parent(sys, ref);
    vec3 n = v3(0, 0, 1);                            /* ecliptic pole */
    if (gp >= 0) {
        vec3 r = v3_sub(sys->bodies[ref].pos, sys->bodies[gp].pos);
        vec3 v = v3_sub(sys->bodies[ref].vel, sys->bodies[gp].vel);
        vec3 h = v3_cross(r, v);
        if (v3_len(h) > 1e-9) n = v3_norm(h);
    }

    const Trail *arr = pred->unperturbed;
    double win_start = pred->win_start;
    double win_end = pred->win_end;
    if (win_end <= win_start && arr[0].count > 0) {
        win_start = arr[0].t[0];
        win_end = arr[0].t[arr[0].count - 1];
    }

    if (g_nodes_cache.valid && g_nodes_cache.arr == arr &&
        g_nodes_cache.ref_body == ref &&
        g_nodes_cache.pred_id == pred->id)
        return &g_nodes_cache;

    memset(&g_nodes_cache, 0, sizeof(g_nodes_cache));
    g_nodes_cache.valid = true;
    g_nodes_cache.arr = arr;
    g_nodes_cache.ref_body = ref;
    g_nodes_cache.pred_id = pred->id;
    /* The PLAN path is scanned first when armed (its markers are the ones
     * the user is planning), then the current orbit fills what is left. */
    if (pred->perturbed && pred->has_maneuver &&
        pred->perturbed != pred->unperturbed)
        scan_nodes(sys, pred->perturbed, ship, ref, n, win_start, win_end, 1,
                   NODES_MAX, &g_nodes_cache);
    scan_nodes(sys, arr, ship, ref, n, win_start, win_end, 0,
               pred->perturbed && pred->has_maneuver ? 6 : NODES_MAX,
               &g_nodes_cache);
    return &g_nodes_cache;
}

/* When the trail scan finds no local extrema (a circular, or near-circular,
 * orbit, or one that is still drifting monotonically), fall back to the
 * osculating orbit of the current state: Ap/Pe radii from the two-body
 * elements.  The periapsis marker sits at the current position and the
 * apoapsis marker at the opposite point of the orbit, i.e. half an orbital
 * period ahead on the trail (for a Keplerian orbit the true anomaly
 * advances by exactly pi over half a period, so the two are antipodal). */
static void osculating_fallback(const System *sys, const Trail *arr, int ship,
                                int center, double win_start, double win_end,
                                Apsides *a) {
    vec3 rv = v3_sub(sys->bodies[ship].pos, sys->bodies[center].pos);
    vec3 vv = v3_sub(sys->bodies[ship].vel, sys->bodies[center].vel);
    double r = v3_len(rv);
    if (r <= 0.0) return;
    double v = v3_len(vv);
    double mu = system_body_mu(sys, ship) + system_body_mu(sys, center);
    if (mu <= 0.0) return;
    double eps = 0.5 * v * v - mu / r;
    if (eps >= 0.0) return;              /* unbound: no closed orbit */
    double a_sma = -mu / (2.0 * eps);
    vec3 h = v3_cross(rv, vv);
    double h2 = v3_dot(h, h);
    double e = sqrt(fmax(0.0, 1.0 - h2 / (mu * a_sma)));
    double r_pe = a_sma * (1.0 - e);
    double r_ap = a_sma * (1.0 + e);

    const Trail *st = &arr[ship];
    vec3 pos_now = v3(0, 0, 0);
    if (st->count > 0) trail_position_at(st, win_start, &pos_now);

    /* Opposite point: win_start + T/2 along the trail. */
    double t_opp = win_start + M_PI * sqrt(a_sma * a_sma * a_sma / mu);
    vec3 pos_opp = pos_now;
    double t_apo = win_start;
    if (st->count > 0 && t_opp <= win_end) {
        trail_position_at(st, t_opp, &pos_opp);
        t_apo = t_opp;
    }

    a->n_peri = 1;
    a->peri_pos[0] = pos_now;
    a->peri_t[0] = a->t_start;
    a->peri_r[0] = r_pe;
    a->peri_speed[0] = v;
    a->n_apo = 1;
    a->apo_pos[0] = pos_opp;
    a->apo_t[0] = t_apo;
    a->apo_r[0] = r_ap;
    a->apo_speed[0] = v;
}

const Apsides *apsides_get(const System *sys, const Prediction *pred, int ship,
                           int center) {
    if (!pred || !pred->unperturbed) return NULL;
    if (ship < 0 || ship >= sys->count) return NULL;
    if (center < 0 || center >= sys->count || center == ship) return NULL;

    const Trail *arr = pred->unperturbed;

    /* Display window; a degenerate (unset) window means the whole trail
     * (hand-built predictions, e.g. in tests, never set win_start/win_end). */
    double win_start = pred->win_start;
    double win_end = pred->win_end;
    if (win_end <= win_start && pred->unperturbed &&
        pred->unperturbed[0].count > 0) {
        win_start = pred->unperturbed[0].t[0];
        win_end = pred->unperturbed[0].t[pred->unperturbed[0].count - 1];
    }

    if (g_cache.valid && g_cache.center_body == center && g_cache.arr == arr &&
        g_cache.pred_id == pred->id &&
        fabs(g_cache.t_start - win_start) < 1.0)
        return &g_cache;

    memset(&g_cache, 0, sizeof(g_cache));
    g_cache.valid = true;
    g_cache.center_body = center;
    g_cache.arr = arr;
    g_cache.pred_id = pred->id;
    g_cache.t_start = win_start;
    /* The PLAN path is scanned first when armed (its markers are the ones
     * the user is planning - e.g. the TCI orbit's lunar flyby Pe), then the
     * current orbit fills what is left (capped so the plan is never crowded
     * out).  Ap/Pe are always relative to the frame's centric body. */
    if (pred->perturbed && pred->has_maneuver &&
        pred->perturbed != pred->unperturbed)
        scan_apsides(sys, pred->perturbed, ship, center, win_start, win_end, 1,
                     APSIDES_MAX, &g_cache);
    scan_apsides(sys, arr, ship, center, win_start, win_end, 0,
                 pred->perturbed && pred->has_maneuver ? 6 : APSIDES_MAX,
                 &g_cache);
    if (g_cache.n_apo == 0 && g_cache.n_peri == 0)
        osculating_fallback(sys, arr, ship, center, win_start, win_end,
                            &g_cache);
    return &g_cache;
}
