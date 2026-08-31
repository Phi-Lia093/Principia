#ifndef TRAIL_H
#define TRAIL_H

#include <stdbool.h>

#include "vec3.h"

/* A recorded sequence of world-space points, each with the sim time it was reached. */
typedef struct {
    vec3 *p;
    double *t;
    int count;
    int cap;
    /* When true, push/append GROW the backing arrays instead of dropping or
     * thinning once `cap` is reached: the trail is an unbounded history
     * (e.g. the ship's live flight path, kept for save/load even though the
     * renderer only draws the last history_window seconds).  Bounded trails
     * (predictions) keep cap as a hard limit. */
    bool unbounded;
} Trail;

void trail_init(Trail *tr, int cap);
void trail_push(Trail *tr, vec3 p, double t);

/* Raw append: never grows past `cap` unless `unbounded`, and never thins (the
 * integrator thins with trail_thin_adaptive BEFORE appending). */
void trail_append(Trail *tr, vec3 p, double t);

/* Make room for at least `need` points (grows `cap` if needed). */
void trail_ensure(Trail *tr, int need);

/* Curvature-aware thinning for an ALIGNED trail array (one Trail per body,
 * same count, same time grid).  Each body's polyline is simplified with
 * Douglas-Peucker at a per-body tolerance tau[b] (world metres): a kept
 * point is never more than tau[b] from the true trajectory.  The keep-mask
 * is the UNION of all bodies' simplifications plus the newest samples (and
 * the first samples), and it is applied to every trail identically, so index
 * k still means the same sim time in all of them (reference frames and
 * apsides depend on that).  The resulting count is always <= cap. */
void trail_thin_adaptive(Trail *trails, int n_trails, const double *tau);

void trail_clear(Trail *tr);
void trail_free(Trail *tr);

/* Binary searches on the strictly-increasing time grid (a window helper for
 * the long-horizon prediction cache / windowed rendering). */
int  trail_lower_bound(const Trail *tr, double t); /* first index with t[i] >= t */
int  trail_upper_bound(const Trail *tr, double t); /* first index with t[i] >  t */

/* Interpolate the position at time t; false if the trail is empty. */
bool trail_position_at(const Trail *tr, double t, vec3 *out);

/* Drop leading points older than t_min (bounds the live history trail to the
 * display window so it never needs the expensive adaptive thinning). */
void trail_trim_older_than(Trail *tr, double t_min);

#endif
