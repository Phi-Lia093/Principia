#include "planopt.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* The optimisation variables are the DELTAS applied to the node: (Δt [s],
 * ΔT, ΔN, ΔB [m/s]).  A metric evaluation rewrites the node with the current
 * deltas, re-integrates the plan trail and reads the coast analysis that
 * follows the node. */

#define PLANOPT_ITER_MAX 60
#define PLANOPT_FH 30.0 * 86400.0   /* metric trail horizon after the node */

typedef struct {
    System *ws;            /* working system (owns bodies) */
    Trail *trails;         /* scratch plan trail (n trails, reused) */
    int n;
    int center;            /* reference body for the coast analysis (-1 = parent) */
    const volatile bool *cancel;   /* teardown: abort a mid-metric integrate */
    /* The optimised node's ORIGINAL parameters (deltas are relative to these,
     * and the final write-back adds the best deltas to them). */
    double orig_t;
    vec3 orig_dv;
} OptCtx;

/* Metric: squared deviation of the coast-after-node analysis from the target.
 * `achieved_out` receives the achieved periapsis radius (m) or inclination
 * (rad) so the caller can report it.  Returns INFINITY when the coast cannot
 * be analysed. */
static double metric_eval(OptCtx *ctx, int node, int kind, double target,
                          double *achieved_out) {
    System *ws = ctx->ws;
    for (int i = 0; i < ctx->n; i++) trail_clear(&ctx->trails[i]);
    system_integrate_plan(ws, 86400.0, PLANOPT_FH, ctx->trails, ctx->cancel);
    FlightPlan *pl = plan_selected(ws);
    if (!pl || node + 1 > pl->n) return INFINITY;
    /* Re-run the coast analysis relative to the chosen reference body (the
     * integrate uses the ship's parent by default). */
    plan_analyze_coasts(ws, pl, ctx->trails, ctx->center);
    double achieved;
    if (kind == 0) {
        achieved = pl->coast_pe_r[node + 1];
        if (!(achieved > 0.0)) return INFINITY;
    } else {
        achieved = pl->coast_inc[node + 1];
        if (!(achieved == achieved)) return INFINITY;   /* NaN */
    }
    if (achieved_out) *achieved_out = achieved;
    double d = achieved - target;
    return d * d;
}

/* Apply deltas x[4] = (Δt, ΔT, ΔN, ΔB) to the node RELATIVE TO ITS ORIGINAL
 * parameters, keeping its burn time strictly increasing (clamped between its
 * neighbours). */
static void apply_deltas(OptCtx *ctx, FlightPlan *pl, int node,
                         const double x[4]) {
    Manoeuvre *mn = &pl->m[node];
    double lo = node > 0 ? pl->m[node - 1].burn_time + 1.0 : -1e300;
    double hi = node + 1 < pl->n ? pl->m[node + 1].burn_time - 1.0 : 1e300;
    double t = ctx->orig_t + x[0];
    if (t < lo) t = lo;
    if (t > hi) t = hi;
    mn->burn_time = t;
    mn->dv_tnb = v3(ctx->orig_dv.x + x[1], ctx->orig_dv.y + x[2],
                    ctx->orig_dv.z + x[3]);
}
/* Normalisation: the two optimisation parameters (Δt in seconds and the
 * driving Δv component in m/s) are mapped to comparable units so the simplex
 * is well-conditioned.  Periapsis-altitude targets drive ΔT (prograde);
 * inclination targets drive ΔN (normal) - the physically meaningful burns
 * for each objective. */
#define PSCALE_TIME 300.0   /* s per unit  */
#define PSCALE_DV    50.0   /* m/s per unit */

/* Metric on the normalised coordinates y[2] = (Δt/300, Δv/50).  Rewrites the
 * node, re-integrates the plan, reads the coast analysis.  `comp` selects the
 * Δv component that y[1] drives (1 = T for altitude, 2 = N for inclination). */
static double metric_norm(OptCtx *ctx, FlightPlan *pl, int node, int kind,
                          double target, const double y[2]) {
    int comp = (kind == 0) ? 1 : 2;
    double x[4] = {0, 0, 0, 0};
    x[0] = y[0] * PSCALE_TIME;
    x[comp] = y[1] * PSCALE_DV;
    apply_deltas(ctx, pl, node, x);
    return metric_eval(ctx, node, kind, target, NULL);
}

bool plan_optimize(System *sys, int node, int kind, double target, int center,
                   volatile const bool *cancel, double *progress) {
    FlightPlan *pl = plan_selected(sys);
    if (!pl || node < 0 || node >= pl->n || pl->m[node].executed) return false;
    if (kind != 0 && kind != 1) return false;
    int n = sys->count;
    if (n <= 0) return false;
    if (progress) *progress = 0.0;

    /* Working copy of the system (the plan lives inside). */
    System ws;
    system_init(&ws);
    ws.G = sys->G;
    ws.icfg = sys->icfg;
    ws.epoch_jd = sys->epoch_jd;
    ws.ephem = sys->ephem;
    ws.count = n;
    ws.bodies = (Body *)malloc(sizeof(Body) * (size_t)n);
    memcpy(ws.bodies, sys->bodies, sizeof(Body) * (size_t)n);
    /* Deep copy of the vessels: the optimizer rewrites the active ship's
     * plan and integrates it, and must not touch the live system's. */
    if (sys->n_ships > 0) {
        ws.ships = (ShipState *)malloc(sizeof(ShipState) * (size_t)sys->n_ships);
        memcpy(ws.ships, sys->ships, sizeof(ShipState) * (size_t)sys->n_ships);
        /* Deep-copy the plan sets so system_free(&ws) never touches the
         * live system's dynamic plan arrays (the optimizer mutates them). */
        for (int i = 0; i < sys->n_ships; i++) {
            memset(&ws.ships[i].plan_set, 0, sizeof(FlightPlans));
            plan_set_copy_into(&ws.ships[i].plan_set, &sys->ships[i].plan_set);
        }
    }
    ws.n_ships = sys->n_ships;
    ws.active_ship = sys->active_ship;

    Trail *scratch = (Trail *)calloc((size_t)n, sizeof(Trail));
    if (!scratch) {
        system_free(&ws);
        return false;
    }
    int cap = sys->icfg.trail_cap_min > 0 ? sys->icfg.trail_cap_min : 8192;
    for (int i = 0; i < n; i++) trail_init(&scratch[i], cap);

    FlightPlan *wpl = plan_selected(&ws);
    if (!wpl) {
        for (int i = 0; i < n; i++) trail_free(&scratch[i]);
        free(scratch);
        system_free(&ws);
        return false;
    }
    OptCtx ctx = {&ws, scratch, n, center, cancel, wpl->m[node].burn_time,
                  wpl->m[node].dv_tnb};

    /* Steepest descent on the 2 normalised deltas with a small-Δv prior: the
     * objective is (coast-analysis deviation)²/S + λ·‖y‖² (S = the initial
     * metric, so the descent starts at 1), which prefers the minimal
     * adjustment that hits the target.  Central-difference gradients drive a
     * unit-step line search along -∇f (a unit step = 300 s or 50 m/s), so
     * the search cannot explode on the steep, ridge-y landscape. */
    double y[2] = {0, 0};
    double fbest = metric_norm(&ctx, wpl, node, kind, target, y);
    if (!(fbest < 1e300)) {
        for (int i = 0; i < n; i++) trail_free(&scratch[i]);
        free(scratch);
        system_free(&ws);
        return false;
    }
    const double S = fbest < 1.0 ? 1.0 : fbest;
    const double lam = 1e-4;   /* prior weight (in normalised units) */
    const double h = 0.05;     /* finite-difference step (15 s / 2.5 m/s) */
    bool improved = false;
    for (int iter = 0; iter < PLANOPT_ITER_MAX && !(cancel && *cancel); iter++) {
        if (progress) *progress = (double)(iter + 1) / (double)PLANOPT_ITER_MAX;

        /* Central-difference gradient of the normalised objective. */
        double grad[2];
        for (int p = 0; p < 2; p++) {
            double yp[2] = {y[0], y[1]}, ym[2] = {y[0], y[1]};
            yp[p] += h; ym[p] -= h;
            double fp = metric_norm(&ctx, wpl, node, kind, target, yp);
            double fm = metric_norm(&ctx, wpl, node, kind, target, ym);
            grad[p] = (fp - fm) / (2.0 * h * S) + 2.0 * lam * y[p];
        }
        double gn = sqrt(grad[0] * grad[0] + grad[1] * grad[1]);
        if (gn < 1e-6) break;   /* flat: converged */

        /* Unit-step line search along -grad. */
        double dir[2] = {-grad[0] / gn, -grad[1] / gn};
        double step = 1.0;
        bool stepped = false;
        for (int ls = 0; ls < 14; ls++) {
            double yt[2] = {y[0] + step * dir[0], y[1] + step * dir[1]};
            double ft = metric_norm(&ctx, wpl, node, kind, target, yt) / S +
                        lam * (yt[0] * yt[0] + yt[1] * yt[1]);
            if (ft < fbest / S) {
                y[0] = yt[0]; y[1] = yt[1];
                fbest = ft * S;
                improved = true;
                stepped = true;
                break;
            }
            step *= 0.5;
        }
        if (!stepped) break;
    }
    if (progress) *progress = 1.0;

    /* Write the best point back into the live plan (time must stay within
     * the plan's ordering; only the driving Δv component is touched). */
    if (improved) {
        int comp = (kind == 0) ? 1 : 2;
        Manoeuvre *mn = &pl->m[node];
        double lo = node > 0 ? pl->m[node - 1].burn_time + 1.0 : -1e300;
        double hi = node + 1 < pl->n ? pl->m[node + 1].burn_time - 1.0 : 1e300;
        double t = ctx.orig_t + y[0] * PSCALE_TIME;
        if (t < lo) t = lo;
        if (t > hi) t = hi;
        mn->burn_time = t;
        if (comp == 1) mn->dv_tnb.x = ctx.orig_dv.x + y[1] * PSCALE_DV;
        else           mn->dv_tnb.y = ctx.orig_dv.y + y[1] * PSCALE_DV;
    }

    for (int i = 0; i < n; i++) trail_free(&scratch[i]);
    free(scratch);
    system_free(&ws);
    return improved;
}

