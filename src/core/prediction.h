#ifndef PREDICTION_H
#define PREDICTION_H

#include <stdbool.h>
#include <stdint.h>

#include "physics.h"
#include "trail.h"

/* The surface-contact point where a prediction line first touches a body:
 * `body` is the body index, `pos` the impact point on its surface (world
 * HCI).  `hit` is false when the line never reaches the ground. */
typedef struct {
    bool   hit;
    int    body;
    vec3   pos;
} TrailGroundHit;

/* Forward predictions from the live state. unperturbed: one trail per body
 * (what happens if nothing changes). perturbed: the SELECTED PLAN's trajectory
 * (coast + every unexecuted manoeuvre's finite burn), NULL when the plan has
 * no nodes.  Both arrays are index-aligned (index k = same sim time in every
 * body's trail), so frames / apsides / markers work unchanged. */
typedef struct {
    Trail *unperturbed;
    Trail *perturbed;
    int n;
    double t_start, t_end;
    /* End of the BODY trails (the unperturbed array's body trails are
     * kernel-sampled past the ship's own horizon, so they can be much longer
     * than t_end at no integration cost).  The display window clamps to
     * max(t_end, body_t_end). */
    double body_t_end;
    bool has_maneuver;
    /* The next (first unexecuted) node, for the HUD / single-node display. */
    double burn_time;
    vec3 dv;
    vec3 dv_axes[3];   /* T, N, B Frenet trihedron at the burn point (HCI) */
    bool has_burn_marker;
    vec3 burn_pos;
    /* All unexecuted nodes of the plan, resolved by the plan-trail
     * integration (numbered map markers + warp-to-node targets).  Dynamic
     * arrays (unlimited plan length). */
    int    plan_n;
    double *plan_t;
    vec3   *plan_pos;
    vec3   *plan_dv;
    bool   *plan_anomalous;
    int    plan_cap;
    /* First surface-contact points of the ship's predicted lines: `impact`
     * for the unperturbed coast, `plan_impact` for the plan (perturbed) line.
     * The lines stop at these points and the map draws an X there in a
     * body-fixed (xCxF) frame. */
    TrailGroundHit impact;
    TrailGroundHit plan_impact;
    uint64_t id;   /* generation counter, bumped on every prediction_compute */
    /* Display window (sim times): the trails are a long-horizon cache
     * (horizon x cache_mult, see main.c), and this is the sub-range that is
     * actually drawn / used for apsides.  The game loop slides it as the sim
     * advances and only re-computes when the ship approaches the cache end. */
    double win_start, win_end;
} Prediction;

/* Recompute predictions from the current state.  `horizon` is the length of
 * the SHIP's unperturbed trail; `body_horizon` the length of the BODY trails
 * (bodies are kernel-driven, so extending them past the ship's horizon costs
 * only ephemeris samples - set to horizon for no body extension); the
 * perturbed ("fire") trail continues for `fire_horizon` seconds after the
 * burn instead.  Free any previous contents. */
bool prediction_compute(System *sys, double horizon, double body_horizon,
                        double fire_horizon, Prediction *pred,
                        const volatile bool *cancel);
void prediction_free(Prediction *pred);

/* Narrow the display window to [win_start, win_end], clamped to the cache
 * bounds (the trail's first and last times).  Called every frame by the
 * game loop; the worker only re-anchors it when a fresh cache lands. */
void prediction_set_window(Prediction *pred, double win_start, double win_end);

/* Instant perturbed-only refresh after a maneuver-state change (arm / dv /
 * burn time / firing frame / fire horizon): recomputes just the post-burn
 * ("fire") trails and the resolved HCI impulse from the live state, reusing
 * the existing long unperturbed cache for the Frenet resolve.  The perturbed
 * integration is short (burn_time + fire_horizon) even when the cache is
 * long, so this is cheap enough for the game thread on every drag.  Resolves
 * src->dv.  Returns false when the existing cache does not cover burn_time
 * (caller falls back to a full prediction_compute). */
bool prediction_recompute_fire(System *src, Prediction *pred, double fire_horizon,
                               const volatile bool *cancel);

/* Fast burn line: while the engine is burning, re-integrates ONLY the ship
 * from the current live state against the planet trails of `base` (the long
 * cache) and swaps a fresh, index-aligned prediction into `pred` (which may
 * be the same object as `base`).  Cheap enough to run every frame, so the
 * predicted orbit tracks the burn in real time.  Returns false when there is
 * nothing to draw (no ship / base cache too short). */
bool prediction_burn_line(System *src, const Prediction *base, double horizon,
                          Prediction *pred);

/* End every SHIP trail in `trails` at its first ground-contact point.  The
 * integrator halts a crashing vessel exactly at the surface (crash death), so
 * the predicted line already stops at the touchdown point; this pass is a
 * belt-and-suspenders clip for tolerance / older trails, and it records the
 * first contact (body + surface position) into `hit` (NULL to skip) - the map
 * shows an X marker there in a body-fixed (xCxF) frame.  `trails` must be an
 * index-aligned trail array for `src` (one Trail per body, same time grid).
 * Exposed for the tests. */
void trail_truncate_at_ground(const System *src, Trail *trails, int n,
                              TrailGroundHit *hit);

#endif
