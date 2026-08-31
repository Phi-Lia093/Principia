#include "prediction.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "orbit.h"
#include "spk.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* Global prediction-generation counter.  `id` is written into every
 * Prediction on (re)compute so the apsis/node caches can tell a rebuilt
 * trail array from an identical-address one; it is global (not per struct)
 * so a fresh Prediction struct can never collide with a previous one. */
static uint64_t g_pred_generation = 0;
static void pred_bump_generation(Prediction *pred) {
    pred->id = ++g_pred_generation;
}

void prediction_free(Prediction *pred) {
    if (pred->unperturbed) {
        for (int i = 0; i < pred->n; i++) trail_free(&pred->unperturbed[i]);
        free(pred->unperturbed);
        pred->unperturbed = NULL;
    }
    if (pred->perturbed) {
        for (int i = 0; i < pred->n; i++) trail_free(&pred->perturbed[i]);
        free(pred->perturbed);
        pred->perturbed = NULL;
    }
    free(pred->plan_t);
    free(pred->plan_pos);
    free(pred->plan_dv);
    free(pred->plan_anomalous);
    pred->plan_t = NULL;
    pred->plan_pos = NULL;
    pred->plan_dv = NULL;
    pred->plan_anomalous = NULL;
    pred->plan_cap = 0;
    pred->plan_n = 0;
    pred->n = 0;
}

/* Grow the prediction's plan-marker arrays to `need` entries. */
static void pred_plan_ensure(Prediction *pred, int need) {
    if (need <= pred->plan_cap) return;
    int ncap = pred->plan_cap > 0 ? pred->plan_cap : 8;
    while (ncap < need) ncap *= 2;
    pred->plan_t = (double *)realloc(pred->plan_t, sizeof(double) * (size_t)ncap);
    pred->plan_pos = (vec3 *)realloc(pred->plan_pos, sizeof(vec3) * (size_t)ncap);
    pred->plan_dv = (vec3 *)realloc(pred->plan_dv, sizeof(vec3) * (size_t)ncap);
    pred->plan_anomalous =
        (bool *)realloc(pred->plan_anomalous, sizeof(bool) * (size_t)ncap);
    if (pred->plan_t && pred->plan_pos && pred->plan_dv && pred->plan_anomalous)
        pred->plan_cap = ncap;
}

/* End every SHIP trail in `trails` at its first ground-contact point.
 *
 * The integrator halts a crashing vessel exactly at the surface (crash death)
 * and parks the state there, so the predicted trajectory already stops at the
 * touchdown point - but the predicted line must stop there even if the ship
 * starts ON the surface or a tolerance slipped, and the apsis/node scans must
 * not analyse a surface-riding tail.  Each trail array keeps the shared prefix
 * (its first indices still mean the same sim times as every other body's), so
 * the frame transforms, windowing and scans on the remaining points are
 * unaffected.  `trails` must be an index-aligned trail array for `src` (one
 * Trail per body, same time grid) - the unperturbed/plan/burn-line prediction
 * arrays.  `hit` (optional) receives the first contact: the body index and a
 * surface point in world HCI coordinates. */
void trail_truncate_at_ground(const System *src, Trail *trails, int n,
                              TrailGroundHit *hit) {
    if (hit) { hit->hit = false; hit->body = -1; hit->pos = v3(0, 0, 0); }
    for (int ship_i = 0; ship_i < n; ship_i++) {
        if (src->bodies[ship_i].def.type != BODY_SHIP) continue;
        Trail *st = &trails[ship_i];
        if (!st || st->count < 3) continue;
        const double ship_r = src->bodies[ship_i].def.radius;
        /* Skip a start ON the surface (launch pad): the line rises from the
         * pad.  Once clearly above, the first sample at/below the nearest
         * body's surface is the impact - end the trail there.  The integrator
         * parks the vessel at exactly radius_body + radius_ship, so the
         * contact altitude is ~0 up to float error; allow a small tolerance. */
        bool above = false;
        int k = -1;
        int hit_body = -1;
        for (int i = 0; i < st->count; i++) {
            vec3 p = st->p[i];
            double alt = 1e300;
            for (int j = 0; j < n; j++) {
                if (j == ship_i || src->bodies[j].def.type == BODY_SHIP)
                    continue;
                double d = v3_dist(p, trails[j].p[i]);
                double a = d - src->bodies[j].def.radius - ship_r;
                if (a < alt) { alt = a; hit_body = j; }
            }
            if (above) {
                if (alt <= 1.0) { k = i; break; }
            } else if (alt > 0.0) {
                above = true;
            }
        }
        if (k > 0 && k + 1 < st->count) st->count = k + 1;
        if (hit && k >= 0 && k < st->count && hit_body >= 0 &&
            src->bodies[ship_i].def.type == BODY_SHIP) {
            /* Record the impact: the surface point on the body, in HCI. */
            vec3 bp = trails[hit_body].p[k];
            vec3 rv = v3_sub(st->p[k], bp);
            double d = v3_len(rv);
            double r = src->bodies[hit_body].def.radius + ship_r;
            hit->hit = true;
            hit->body = hit_body;
            hit->pos = d > 1e-9 ? v3_add(bp, v3_scale(rv, r / d)) : st->p[k];
        }
    }
}

/* Find the position at time bt on trail tr by linear interpolation
 * (binary search on the strictly-increasing time grid). */
static vec3 trail_interp(const Trail *tr, double bt, bool *found) {
    if (found) *found = false;
    if (!tr || tr->count < 1) return v3(0, 0, 0);
    if (tr->count == 1) { if (found) *found = true; return tr->p[0]; }
    if (bt <= tr->t[0]) { if (found) *found = true; return tr->p[0]; }
    if (bt >= tr->t[tr->count - 1]) { if (found) *found = true; return tr->p[tr->count - 1]; }
    int lo = 0, hi = tr->count - 1;
    while (lo + 1 < hi) {
        int mid = (lo + hi) >> 1;
        if (tr->t[mid] <= bt) lo = mid;
        else hi = mid;
    }
    double denom = tr->t[hi] - tr->t[lo];
    double f = denom > 0 ? (bt - tr->t[lo]) / denom : 0.0;
    if (found) *found = true;
    return v3_add(v3_scale(tr->p[lo], 1.0 - f), v3_scale(tr->p[hi], f));
}

/* Body-only extension of an unperturbed trail array: everything except the
 * ship is kernel-driven, so its future path past the ship's own horizon is a
 * cheap ephemeris sample (no integration - that is the whole point of the
 * separate BODY PRED control).  Appends points on the same adaptive grid the
 * integrator records on, so the extension is visually continuous with the
 * integrated prefix.  Only the BODY trails are extended; the ship's trail
 * (and any demoted, non-ephemeris body) stops at t_from.  The other
 * consumers tolerate the unequal lengths: the renderer draws each trail
 * within the display window (the ship's line simply ends at its horizon), and
 * the frame transforms read the centre/primary trails at each index, which
 * are all body trails. */
static void extend_body_trails(const System *src, Trail *trails, int n,
                               double t_from, double t_to,
                               const volatile bool *cancel) {
    if (t_to <= t_from) return;
    if (!src->ephem) return;   /* no kernels: nothing to sample */
    int si = system_ship_index(src);
    double t0 = src->sim_time;
    double dt_min = src->icfg.trail_dt_min > 0.0 ? src->icfg.trail_dt_min
                                                 : 100.0;
    SpkHint hints[64];
    for (int i = 0; i < n && i < 64; i++) hints[i] = (SpkHint){-1, -1};
    double t = t_from;
    while (t < t_to) {
        if (cancel && *cancel) return;
        double el = t - t0;
        double dt_t = dt_min;
        if (el > 86400.0 && src->icfg.trail_dt_pow > 0.0)
            dt_t = dt_min * pow(el / 86400.0, src->icfg.trail_dt_pow);
        if (dt_t < 1.0) dt_t = 1.0;
        double tn = t + dt_t;
        if (tn > t_to) tn = t_to;
        if (tn <= t) break;
        double tdb = sim_to_tdb(src, tn);
        for (int e = 0; e < n; e++) {
            if (e == si || !src->bodies[e].def.ephemeris) continue;
            vec3 pe, ve;
            if (spkset_state(src->ephem, src->bodies[e].def.naif_id, tdb,
                             &pe, &ve, &hints[e]))
                trail_append(&trails[e], pe, tn);
        }
        t = tn;
    }
}

static bool integrate_into(System *src, System *sc, double t_from, double t_to,
                           Trail *trails, const volatile bool *cancel) {
    memcpy(sc->bodies, src->bodies, sizeof(Body) * src->count);
    /* Copy the ship state too: the integrator iterates s->ships (burn state,
     * body mapping), so a prediction without the ships array would lose the
     * active ship entirely. */
    if (src->n_ships > 0) {
        sc->ships = (ShipState *)malloc(sizeof(ShipState) * (size_t)src->n_ships);
        memcpy(sc->ships, src->ships, sizeof(ShipState) * (size_t)src->n_ships);
        sc->n_ships = src->n_ships;
        sc->active_ship = src->active_ship;
        /* The unperturbed (coast) prediction must NOT keep burning: clearing
         * the live burn state stops derivs from extrapolating the ongoing
         * manual/scheduled burn.  The prediction then shows the orbit the
         * ship is on RIGHT NOW, whose Ap/Pe rise smoothly as the live burn
         * reshapes it (KSP-Principia plotter model). */
        for (int shi = 0; shi < sc->n_ships; shi++) {
            sc->ships[shi].burning = false;
            sc->ships[shi].burn_kind = 0;
            /* RCS is a live fine-tune input; the predictions must NOT
             * extrapolate it (the plan shows the orbit with no input). */
            sc->ships[shi].rcs_cmd = v3(0, 0, 0);
            for (int k = 0; k < 6; k++) sc->ships[shi].rcs_key[k] = false;
            /* This working copy is shallow (the memcpy above shares the LIVE
             * plan arrays): detach them so system_free(&sc) can never free
             * the live system's plans.  The unperturbed coast does not read
             * the plan, so dropping the pointer is safe. */
            memset(&sc->ships[shi].plan_set, 0, sizeof(FlightPlans));
        }
    }
    sc->sim_time = t_from;
    sc->epoch_jd = src->epoch_jd;
    sc->ephem = src->ephem;
    /* A prediction of the ship's future can take much larger steps than the
     * live sim (which keeps the LEO-stability cap): the cap scales with the
     * ship's local orbital period and is RE-DERIVED along the path, so long
     * horizons stay cheap even while escaping. */
    sc->icfg.h_max = system_prediction_h_max(src);
    sc->icfg.h_max_local = true;
    system_integrate(sc, t_from, t_to, false, trails, cancel);
    return true;
}

bool prediction_compute(System *src, double horizon, double body_horizon,
                        double fire_horizon, Prediction *pred,
                        const volatile bool *cancel) {
    prediction_free(pred);
    pred_bump_generation(pred);   /* new generation: invalidates apsides */
    int n = src->count;
    pred->n = n;
    pred->t_start = src->sim_time;

    const FlightPlan *pl = plan_selected_c(src);
    int plan_n = pl ? plan_count_unexecuted(pl) : 0;
    pred->plan_n = plan_n;
    pred->has_maneuver = plan_n > 0;
    pred->has_burn_marker = false;
    if (plan_n > 0)
        pred->burn_time = pl->m[plan_first_unexecuted(pl)].burn_time;

    double end = src->sim_time + horizon;   /* the coast (unperturbed) cache */
    double plan_end = end;                  /* the plan trail: independent of
                                               the PRED window - it reaches the
                                               last node + the FIRE PREDICT
                                               horizon, exactly like the old
                                               single-node fire trail */
    if (plan_n > 0) {
        double last = pl->m[pl->n - 1].burn_time;
        plan_end = last + fire_horizon;
        if (plan_end > end) end = plan_end;
    }
    pred->t_end = end;
    /* The BODY trails may run further than the ship's: bodies are
     * kernel-sampled past `horizon` (see extend_body_trails below), so the
     * cache bound the display window clamps to is the longer of the two. */
    pred->body_t_end = src->sim_time +
                       (body_horizon > horizon ? body_horizon : horizon);
    pred->win_start = src->sim_time;
    pred->win_end = pred->body_t_end;

    pred->unperturbed = (Trail *)calloc(n, sizeof(Trail));
    pred->perturbed = (Trail *)calloc(n, sizeof(Trail));
    /* Per-body trail cap scaled with the body count so the total across the
     * system stays bounded (~2^19 points per trail array; the predworker
     * keeps three Prediction buffers, so this matters).  The 7-body stock
     * config keeps the historical 65536 cap; a 34-body solar system drops
     * to ~13k points per body, which the renderer's 1px screen-space
     * decimation makes visually indistinguishable.  The budget comes from
     * the static app settings (config/static.json "trails", packed). */
    int cap_total = src->icfg.trail_cap_total > 0 ? src->icfg.trail_cap_total
                                                  : 65536 * 7;
    int cap_min = src->icfg.trail_cap_min > 0 ? src->icfg.trail_cap_min : 8192;
    int cap = cap_total / n;
    if (cap < cap_min) cap = cap_min;
    for (int i = 0; i < n; i++) {
        trail_init(&pred->unperturbed[i], cap);
        trail_init(&pred->perturbed[i], cap);
    }

    /* Unperturbed trajectory: always the coasting (no-thrust) path from the
     * live state.  While a manual burn is running this is deliberately NOT
     * "keep burning to fuel-out" (which would extrapolate a huge escape):
     * the ship is already applying Δv in the live sim, so the prediction of
     * the current state is the orbit it is on RIGHT NOW, whose Ap/Pe rise
     * smoothly as the burn progresses - exactly the KSP feel, and stable. */
    {
        System sc;
        system_init(&sc);
        sc.G = src->G;
        sc.icfg = src->icfg;
        sc.epoch_jd = src->epoch_jd;
        sc.ephem = src->ephem;
        sc.count = n;
        sc.bodies = (Body *)malloc(sizeof(Body) * (size_t)n);
        integrate_into(src, &sc, src->sim_time, src->sim_time + horizon,
                       pred->unperturbed, cancel);
        free(sc.bodies);
        sc.bodies = NULL;
        system_free(&sc);
        /* The prediction line stops at the first ground contact instead of
         * riding the planet's surface for the rest of the horizon. */
        trail_truncate_at_ground(src, pred->unperturbed, n, &pred->impact);
        /* BODY PRED: extend the kernel-driven body trails past the ship's
         * horizon - cheap ephemeris samples, no integration.  Times are
         * absolute sim times (the trails record absolute times). */
        if (body_horizon > horizon)
            extend_body_trails(src, pred->unperturbed, n,
                               src->sim_time + horizon,
                               src->sim_time + body_horizon, cancel);
    }

    if (plan_n > 0) {
        /* Plan trajectory: the coast + every unexecuted manoeuvre's centered
         * finite burn, resolved and integrated in one pass (see
         * system_integrate_plan).  Its length is the last node + the FIRE
         * PREDICT horizon - independent of the PRED window.  On success the
         * resolved impulses and node positions are copied into pred for the
         * numbered map markers. */
        int applied = system_integrate_plan(src, 0.0, fire_horizon,
                                            pred->perturbed, cancel);
        if (applied > 0) {
            trail_truncate_at_ground(src, pred->perturbed, n,
                                     &pred->plan_impact);
            const FlightPlan *rpl = plan_selected_c(src);
            int si = system_ship_index(src);
            int m = 0;
            for (int k = 0; k < rpl->n; k++) {
                const Manoeuvre *mn = &rpl->m[k];
                if (mn->executed) continue;
                pred_plan_ensure(pred, m + 1);
                pred->plan_t[m] = mn->burn_time;
                pred->plan_dv[m] = mn->dv;
                pred->plan_anomalous[m] = mn->anomalous;
                vec3 p;
                if (si >= 0 &&
                    trail_position_at(&pred->perturbed[si], mn->burn_time, &p))
                    pred->plan_pos[m] = p;
                m++;
            }
            pred->plan_n = m;
            pred->has_maneuver = m > 0;
            if (m > 0) {
                pred->burn_time = pred->plan_t[0];
                pred->dv = pred->plan_dv[0];
                pred->burn_pos = pred->plan_pos[0];
                pred->has_burn_marker = true;
                const Manoeuvre *first = &rpl->m[plan_first_unexecuted(rpl)];
                for (int ax = 0; ax < 3; ax++)
                    pred->dv_axes[ax] = first->dv_axes[ax];
            }
        } else {
            for (int i = 0; i < n; i++) trail_free(&pred->perturbed[i]);
            free(pred->perturbed);
            pred->perturbed = NULL;
            pred->has_maneuver = false;
            pred->plan_n = 0;
        }
    } else {
        for (int i = 0; i < n; i++) trail_free(&pred->perturbed[i]);
        free(pred->perturbed);
        pred->perturbed = NULL;
        pred->dv_axes[0] = pred->dv_axes[1] = pred->dv_axes[2] = v3(0, 0, 0);
        pred->dv = v3(0, 0, 0);
        pred->has_maneuver = false;
        pred->plan_impact.hit = false;
    }
    return true;
}

bool prediction_recompute_fire(System *src, Prediction *pred, double fire_horizon,
                               const volatile bool *cancel) {
    if (!pred || !pred->unperturbed || pred->n != src->count) return false;
    int n = src->count;
    pred_bump_generation(pred);             /* new generation: invalidates apsides */

    const FlightPlan *pl = plan_selected_c(src);
    int plan_n = pl ? plan_count_unexecuted(pl) : 0;
    pred->has_maneuver = plan_n > 0;
    pred->plan_n = 0;

    if (!pred->has_maneuver) {
        if (pred->perturbed) {
            for (int i = 0; i < n; i++) trail_free(&pred->perturbed[i]);
            free(pred->perturbed);
            pred->perturbed = NULL;
        }
        pred->plan_impact.hit = false;
        return true;
    }

    if (!pred->perturbed) {
        pred->perturbed = (Trail *)calloc((size_t)n, sizeof(Trail));
        for (int i = 0; i < n; i++)
            trail_init(&pred->perturbed[i], pred->unperturbed[0].cap);
    }

    /* Re-run the plan-trajectory integration from the live state (the tail
     * recompute of the reference's PopSegmentsAffectedByManœuvre): the plan
     * trail is short (nodes are near), so this is cheap enough for the game
     * thread on every drag. */
    double horizon = fire_horizon;
    if (plan_n > 0) {
        double last = pl->m[pl->n - 1].burn_time;
        double d = last - src->sim_time + fire_horizon;
        if (d > horizon) horizon = d;
    }
    for (int i = 0; i < n; i++) trail_clear(&pred->perturbed[i]);
    int applied = system_integrate_plan(src, horizon, fire_horizon,
                                        pred->perturbed, cancel);
    if (applied <= 0) return false;
    trail_truncate_at_ground(src, pred->perturbed, pred->n,
                             &pred->plan_impact);

    const FlightPlan *rpl = plan_selected_c(src);
    int si = system_ship_index(src);
    int m = 0;
    for (int k = 0; k < rpl->n; k++) {
        const Manoeuvre *mn = &rpl->m[k];
        if (mn->executed) continue;
        pred_plan_ensure(pred, m + 1);
        pred->plan_t[m] = mn->burn_time;
        pred->plan_dv[m] = mn->dv;
        pred->plan_anomalous[m] = mn->anomalous;
        vec3 p;
        if (si >= 0 &&
            trail_position_at(&pred->perturbed[si], mn->burn_time, &p))
            pred->plan_pos[m] = p;
        m++;
    }
    pred->plan_n = m;
    pred->has_maneuver = m > 0;
    if (m > 0) {
        pred->burn_time = pred->plan_t[0];
        pred->dv = pred->plan_dv[0];
        pred->burn_pos = pred->plan_pos[0];
        pred->has_burn_marker = true;
        const Manoeuvre *first = &rpl->m[plan_first_unexecuted(rpl)];
        for (int ax = 0; ax < 3; ax++)
            pred->dv_axes[ax] = first->dv_axes[ax];
    }
    return true;
}


/* ------------------------------------------------------------------ */
/* Fast burn line (KSP-style live prediction during an active burn).  */
/*                                                                     */
/* While the engine burns, the orbit ahead changes every frame.  A full */
/* n-body recompute of every integrated body would be too slow, but    */
/* the burn only affects the SHIP: the planets' future positions (from */
/* the long cache) are untouched.  So the live line is a ship-only     */
/* adaptive RK45 against the cached planet trails, which is cheap      */
/* enough to re-run every frame - the smooth "Ap rises / the escape    */
/* orbit grows" effect of KSP-Principia.                               */
/* ------------------------------------------------------------------ */

/* Acceleration of the ship at q at time t from the base trails (never from
 * the ship's own trail).  Binary-search interpolation: a few us per body. */
static vec3 burn_gravity(const System *src, const Trail *base, double t,
                         vec3 q) {
    vec3 a = v3(0, 0, 0);
    int si = system_ship_index(src);
    for (int j = 0; j < src->count; j++) {
        if (j == si) continue;
        if (src->bodies[j].def.type == BODY_SHIP) continue;
        bool found;
        vec3 pj = trail_interp(&base[j], t, &found);
        if (!found) continue;
        vec3 d = v3_sub(pj, q);
        double r2 = v3_dot(d, d);
        if (r2 <= 1e-30) continue;
        double r = sqrt(r2);
        a = v3_add(a, v3_scale(d, system_body_mu(src, j) / (r2 * r)));
        /* Oblateness (J2 etc.): match the live integrator so the burn line
         * deorbits/precesses exactly like the sim.  The field centre is the
         * source's interpolated position at THIS time. */
        if (src->bodies[j].def.grav)
            a = v3_add(a, system_harmonic_at_center(src, j, pj, q, t));
    }
    return a;
}

/* Thrust direction of the burn line at the step-start state (t, y): a
 * MANUAL burn re-points each step from the line's own Frenet trihedron
 * relative to the burn-plot frame centre (the same steering the live
 * integrator applies); a scheduled burn keeps the fixed resolved direction.
 * Everything is relative to the ACTIVE ship. */
static vec3 burn_line_dir(const System *src, const Trail *base, double t,
                          const double y[6]) {
    const ShipState *sh = system_active_ship_c(src);
    int si = system_ship_index(src);
    vec3 q = v3(y[0], y[1], y[2]);
    vec3 v = v3(y[3], y[4], y[5]);
    if (sh && sh->burn_kind == 1) return sh->burn_dir;
    int c = sh ? sh->firing_center : -1;
    vec3 r, vv, a;
    if (c >= 0 && c < src->count && c != si) {
        vec3 pc = trail_interp(&base[c], t, NULL);
        /* Chord velocity of the centre body on the base trail. */
        double dt = 60.0;
        vec3 pc0 = trail_interp(&base[c], t - dt, NULL);
        vec3 pc1 = trail_interp(&base[c], t + dt, NULL);
        vec3 vc = v3_scale(v3_sub(pc1, pc0), 1.0 / (2.0 * dt));
        r = v3_sub(q, pc);
        vv = v3_sub(v, vc);
        a = v3_sub(burn_gravity(src, base, t, q),
                   burn_gravity(src, base, t, pc));
    } else {
        r = q;
        vv = v;
        a = burn_gravity(src, base, t, q);
    }
    vec3 axes[3];
    frenet_basis(r, vv, a, axes);
    vec3 rhat = v3_norm(r);
    int bd = sh ? sh->burn_direction : BURN_DIR_PROGRADE;
    switch (bd) {
    case BURN_DIR_PROGRADE:    return axes[0];
    case BURN_DIR_RETROGRADE:  return v3_neg(axes[0]);
    case BURN_DIR_NORMAL:      return axes[2];   /* out-of-plane orbit normal */
    case BURN_DIR_ANTINORMAL:  return v3_neg(axes[2]);
    case BURN_DIR_RADIAL_IN:   return v3_neg(rhat);
    case BURN_DIR_RADIAL_OUT:  return rhat;
    default:
        {
            const FlightPlan *pl = plan_selected_c(src);
            int k = plan_first_unexecuted(pl);
            if (k >= 0 && v3_len(pl->m[k].dv) > 1e-9)
                return v3_norm(pl->m[k].dv);
            return axes[0];
        }
    }
}

/* Step cap for the burn line at a point q: scales with the local orbital
 * period around the nearest massive body (see physics.h, system_local_h_max),
 * so the expensive LEO portion is sampled finely while an escape/heliocentric
 * leg integrates in minutes. */
#define burn_line_h_max(src, q) system_local_h_max((src), (q))

/* Adaptive Dormand-Prince RK45 for the ship only.  Records an index-aligned
 * trail for EVERY body at each accepted step: the ship's integrated state
 * plus each other body's position interpolated from the base cache at the
 * same time, so reference-frame transforms (which require aligned grids)
 * keep working.  Returns the final time reached (clamped to the base cache). */
static void burn_trail_tolerances(const System *s, double *tau);
/* Ground clamp for the burn line: keep the ship on top of the nearest
 * massive body (from the base trails), so a pad burn with low TWR cannot
 * sink the predicted line through the planet.  Touchdown rides the surface. */
static void burn_clamp_ground(const System *src, const Trail *base, double t,
                              double y[6]) {
    int n = src->count;
    int si = system_ship_index(src);
    if (si < 0) return;
    int best = -1;
    double bd = 1e300;
    vec3 bp = v3(0, 0, 0);
    for (int j = 0; j < n; j++) {
        if (j == si || src->bodies[j].def.type == BODY_SHIP) continue;
        vec3 p = trail_interp(&base[j], t, NULL);
        double d = v3_dist(v3(y[0], y[1], y[2]), p);
        if (d < bd) { bd = d; best = j; bp = p; }
    }
    if (best < 0) return;
    double limit = src->bodies[best].def.radius + src->bodies[si].def.radius;
    if (bd < limit) {
        vec3 rv = v3_sub(v3(y[0], y[1], y[2]), bp);
        vec3 rhat = bd > 1e-9 ? v3_norm(rv) : v3(0, 0, 1);
        y[0] = bp.x + rhat.x * limit;
        y[1] = bp.y + rhat.y * limit;
        y[2] = bp.z + rhat.z * limit;
        double dt = 60.0;
        vec3 p0 = trail_interp(&base[best], t - dt, NULL);
        vec3 p1 = trail_interp(&base[best], t + dt, NULL);
        vec3 vc = v3_scale(v3_sub(p1, p0), 1.0 / (2.0 * dt));
        y[3] = vc.x; y[4] = vc.y; y[5] = vc.z;
    }
}

static double burn_line_integrate(const System *src, const Trail *base,
                                  double t0, double t1, Trail *out) {
    int n = src->count;
    int si = system_ship_index(src);
    const Body *sb = &src->bodies[si];
    double y[6] = {sb->pos.x, sb->pos.y, sb->pos.z,
                   sb->vel.x, sb->vel.y, sb->vel.z};
    double k1[6], k2[6], k3[6], k4[6], k5[6], k6[6], k7[6], y5[6];
    const double atol_p = src->icfg.atol_pos, atol_v = src->icfg.atol_vel;
    const double rtol = src->icfg.rtol;
    double h = src->icfg.h_initial > 0 ? src->icfg.h_initial : 60.0;
    double h_max = burn_line_h_max(src, v3(y[0], y[1], y[2]));
    if (h > h_max) h = h_max;
    if (h > t1 - t0) h = t1 - t0;
    if (h <= 0.0) return t0;
    vec3 burn_dir = burn_line_dir(src, base, t0, y);
    int steps = 0;
    const int max_steps = 1000000;
    double t = t0;
    /* Record the start point. */
    trail_append(&out[si], v3(y[0], y[1], y[2]), t);
    for (int j = 0; j < n; j++) {
        if (j == si) continue;
        trail_append(&out[j], trail_interp(&base[j], t, NULL), t);
    }
    while (t < t1 && steps < max_steps) {
        if (++steps > max_steps) break;
        double he = h;
        if (t + he > t1) he = t1 - t;
        double dir[3] = {burn_dir.x, burn_dir.y, burn_dir.z};

        /* Derivative: gravity from the base trails + thrust (constant wet
         * mass - the propellant is unlimited).  Inlined closure over the RK45
         * stage state.  The burn is the ACTIVE ship's. */
        const ShipState *burn_sh = system_active_ship_c(src);
        #define BURN_DERIVS(tq, yq, outq)                                        \
            do {                                                                \
                vec3 a = burn_gravity(src, base, (tq), v3(yq[0], yq[1], yq[2]));\
                outq[0] = yq[3]; outq[1] = yq[4]; outq[2] = yq[5];              \
                outq[3] = a.x; outq[4] = a.y; outq[5] = a.z;                    \
                if (burn_sh && burn_sh->burning && sb->def.thrust > 0.0 &&      \
                    burn_sh->burn_start_mass > 0.0) {                           \
                    double acc = sb->def.thrust / burn_sh->burn_start_mass;     \
                    outq[3] += dir[0] * acc; outq[4] += dir[1] * acc;           \
                    outq[5] += dir[2] * acc;                                    \
                }                                                               \
                /* Atmospheric drag (same model as the live integrator): the    \
                 * nearest massive body's exponential profile, v_rel against    \
                 * the body's velocity (chord velocity from the base cache). */ \
                {                                                               \
                    int dj, dnb = -1;                                           \
                    double dd = 1e300;                                          \
                    for (dj = 0; dj < n; dj++) {                                \
                        if (dj == si || src->bodies[dj].def.type == BODY_SHIP)  \
                            continue;                                           \
                        vec3 dp = trail_interp(&base[dj], (tq), NULL);          \
                        double dist = v3_dist(v3(yq[0], yq[1], yq[2]), dp);     \
                        if (dist < dd) { dd = dist; dnb = dj; }                 \
                    }                                                           \
                    if (dnb >= 0 && src->bodies[dnb].def.atmo_density > 0.0) { \
                        double alt = dd - src->bodies[dnb].def.radius;          \
                        if (alt < 0.0) alt = 0.0;                               \
                        double H = src->bodies[dnb].def.atmo_scale_h > 0.0      \
                                       ? src->bodies[dnb].def.atmo_scale_h      \
                                       : ATMO_SCALE_H_DEFAULT;                  \
                        double rho = src->bodies[dnb].def.atmo_density *        \
                                     exp(-alt / H);                             \
                        vec3 bp0 = trail_interp(&base[dnb], (tq) - 60.0, NULL); \
                        vec3 bp1 = trail_interp(&base[dnb], (tq) + 60.0, NULL); \
                        vec3 bv = v3_scale(v3_sub(bp1, bp0), 1.0 / 120.0);      \
                        vec3 vrel = v3_sub(v3(yq[3], yq[4], yq[5]), bv);        \
                        double vmag = v3_len(vrel);                             \
                        if (rho > 0.0 && vmag > 1e-9) {                         \
                            double cd = sb->def.drag_cd > 0.0                   \
                                            ? sb->def.drag_cd                   \
                                            : DRAG_CD_DEFAULT;                  \
                            double A = M_PI * sb->def.radius * sb->def.radius;  \
                            double F = 0.5 * rho * cd * A * vmag * vmag /      \
                                       sb->mass;                                \
                            outq[3] -= vrel.x / vmag * F;                       \
                            outq[4] -= vrel.y / vmag * F;                       \
                            outq[5] -= vrel.z / vmag * F;                       \
                        }                                                       \
                    }                                                           \
                }                                                               \
            } while (0)

        for (int i = 0; i < 6; i++) y5[i] = y[i] + he * (0.2 * k1[i]);
        BURN_DERIVS(t + 0.2 * he, y5, k2);
        for (int i = 0; i < 6; i++)
            y5[i] = y[i] + he * (3.0 / 40.0 * k1[i] + 9.0 / 40.0 * k2[i]);
        BURN_DERIVS(t + 0.3 * he, y5, k3);
        for (int i = 0; i < 6; i++)
            y5[i] = y[i] + he * (44.0 / 45.0 * k1[i] - 56.0 / 15.0 * k2[i] +
                                 32.0 / 9.0 * k3[i]);
        BURN_DERIVS(t + 0.8 * he, y5, k4);
        for (int i = 0; i < 6; i++)
            y5[i] = y[i] + he * (19372.0 / 6561.0 * k1[i] -
                                 25360.0 / 2187.0 * k2[i] +
                                 64448.0 / 6561.0 * k3[i] - 212.0 / 729.0 * k4[i]);
        BURN_DERIVS(t + (8.0 / 9.0) * he, y5, k5);
        for (int i = 0; i < 6; i++)
            y5[i] = y[i] + he * (9017.0 / 3168.0 * k1[i] - 355.0 / 33.0 * k2[i] +
                                 46732.0 / 5247.0 * k3[i] + 49.0 / 176.0 * k4[i] -
                                 5103.0 / 18656.0 * k5[i]);
        BURN_DERIVS(t + he, y5, k6);
        for (int i = 0; i < 6; i++)
            y5[i] = y[i] + he * (35.0 / 384.0 * k1[i] + 500.0 / 1113.0 * k3[i] +
                                 125.0 / 192.0 * k4[i] - 2187.0 / 6784.0 * k5[i] +
                                 11.0 / 84.0 * k6[i]);
        BURN_DERIVS(t + he, y5, k7);
        #undef BURN_DERIVS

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
            double sc = (i < 3 ? atol_p : atol_v) + rtol * fabs(y5[i]);
            double rr = e / sc;
            sum += rr * rr;
        }
        double err = sqrt(sum / 6.0);
        double factor = err > 0.0 ? 0.9 * pow(err, -0.2) : 5.0;
        if (factor < 0.2) factor = 0.2;
        if (factor > 5.0) factor = 5.0;

        if (err <= 1.0) {
            for (int i = 0; i < 6; i++) y[i] = y5[i];
            t += he;
            /* Ground contact: a burning ship that reaches the surface rests
             * there instead of tunnelling through the planet. */
            burn_clamp_ground(src, base, t, y);
            for (int i = 0; i < 6; i++) k1[i] = k7[i];   /* FSAL */
            if (out[si].count >= out[si].cap) {
                double tau[64];
                burn_trail_tolerances(src, tau);
                trail_thin_adaptive(out, src->count, tau);
            }
            trail_append(&out[si], v3(y[0], y[1], y[2]), t);
            for (int j = 0; j < n; j++) {
                if (j == si) continue;
                trail_append(&out[j], trail_interp(&base[j], t, NULL), t);
            }
            /* Re-point a manual burn's thrust for the NEXT step, and re-derive
             * the step cap from the NEW local orbit (escaping/heliocentric
             * legs take progressively larger steps). */
            h_max = burn_line_h_max(src, v3(y[0], y[1], y[2]));
            if (burn_sh && burn_sh->burning && burn_sh->burn_kind != 1)
                burn_dir = burn_line_dir(src, base, t, y);
        }
        h = he * factor;
        if (h > h_max) h = h_max;
    }
    return t;
}

/* Per-body thinning tolerances for the burn-line trails (nearest massive
 * body, same formula as the integrator's trail_tolerances). */
static void burn_trail_tolerances(const System *s, double *tau) {
    const double tau_abs = 50.0;
    const double tau_rel = 3e-4;
    for (int i = 0; i < s->count; i++) {
        double r = 1e6;
        for (int j = 0; j < s->count; j++) {
            if (j == i || s->bodies[j].def.type == BODY_SHIP) continue;
            double d = v3_dist(s->bodies[i].pos, s->bodies[j].pos);
            if (d < r) r = d;
        }
        double t = tau_rel * r;
        if (t < tau_abs) t = tau_abs;
        tau[i] = t;
    }
}

/* Refresh the prediction line during an active burn: re-integrates only the
 * ship from the current live state against the planet trails of `base` (the
 * long cache, whose other bodies the burn does not affect), producing a
 * fresh index-aligned Prediction.  Cheap enough to run every frame, so the
 * orbit ahead tracks the burn in real time (the KSP "Ap rises / the escape
 * orbit grows" effect).  `pred` may equal `base` (the base trails are fully
 * consumed before the swap).  Returns false when there is nothing to draw. */
bool prediction_burn_line(System *src, const Prediction *base, double horizon,
                          Prediction *pred) {
    int n = src->count;
    int si = system_ship_index(src);
    if (si < 0 || !base || !base->unperturbed) return false;
    if (base->unperturbed[0].count < 2) return false;
    double t0 = src->sim_time;
    double base_last = base->unperturbed[0].t[base->unperturbed[0].count - 1];
    if (base_last <= t0) return false;
    double t1 = t0 + horizon;
    if (t1 > base_last - 1e-6) t1 = base_last - 1e-6;
    if (t1 <= t0) return false;

    int cap_total = src->icfg.trail_cap_total > 0 ? src->icfg.trail_cap_total
                                                  : 65536 * 7;
    int cap_min = src->icfg.trail_cap_min > 0 ? src->icfg.trail_cap_min : 8192;
    int cap = cap_total / n;
    if (cap < cap_min) cap = cap_min;
    Trail *fresh = (Trail *)calloc((size_t)n, sizeof(Trail));
    if (!fresh) return false;
    for (int i = 0; i < n; i++) trail_init(&fresh[i], cap);

    double t_end = burn_line_integrate(src, base->unperturbed, t0, t1, fresh);
    trail_truncate_at_ground(src, fresh, n, &pred->impact);
    if (t_end <= t0 || fresh[si].count < 2) {
        for (int i = 0; i < n; i++) trail_free(&fresh[i]);
        free(fresh);
        return false;
    }

    /* Swap the fresh line into pred (pred may be the same object as base:
     * the base trails have been fully consumed by now). */
    prediction_free(pred);
    pred_bump_generation(pred);
    pred->n = n;
    pred->t_start = t0;
    pred->t_end = t_end;
    pred->has_maneuver = false;
    {
        const FlightPlan *pl = plan_selected_c(src);
        int k = plan_first_unexecuted(pl);
        pred->burn_time = (k >= 0) ? pl->m[k].burn_time : t0;
    }
    pred->burn_pos = src->bodies[si].pos;
    pred->has_burn_marker =
        (system_active_ship_c(src) != NULL) &&
        system_active_ship_c(src)->burning;
    pred->unperturbed = fresh;
    pred->perturbed = NULL;
    pred->plan_impact.hit = false;   /* a live burn line has no plan trail */
    pred->win_start = t0;
    pred->win_end = t1;
    return true;
}

void prediction_set_window(Prediction *pred, double win_start, double win_end) {
    if (!pred) return;
    double s = pred->t_start, e = pred->t_end;
    if (pred->unperturbed && pred->unperturbed[0].count > 0) {
        s = pred->unperturbed[0].t[0];
        /* The BODY trails may extend past the ship's trail (BODY PRED):
         * clamp the display window to the LONGEST trail, so the extended
         * body lines stay visible beyond the ship's own horizon (the ship
         * line simply ends at its horizon). */
        e = pred->unperturbed[0].t[pred->unperturbed[0].count - 1];
        for (int i = 1; i < pred->n; i++) {
            const Trail *tr = &pred->unperturbed[i];
            if (tr->count > 0 && tr->t[tr->count - 1] > e)
                e = tr->t[tr->count - 1];
        }
    } else if (pred->body_t_end > e) {
        e = pred->body_t_end;
    }
    if (win_start < s) win_start = s;
    if (win_end > e) win_end = e;
    if (win_start > e) win_start = e;
    if (win_end < win_start) win_end = win_start;
    pred->win_start = win_start;
    pred->win_end = win_end;
}
