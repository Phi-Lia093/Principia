#ifndef PREDWORKER_H
#define PREDWORKER_H

#include <SDL2/SDL.h>

#include <stdbool.h>

#include "physics.h"
#include "prediction.h"

/* Background prediction compute.
 *
 * prediction_compute() integrates up to a year of orbital dynamics and took
 * the game thread out of action for a second or two after every arm / Δv /
 * frame change - the "lag" when playing.  This worker runs those integrates
 * on a dedicated thread against a snapshot of the live state, producing a
 * double-buffered Prediction that the game swaps in when it is ready:
 *
 *   - game thread:  pred_worker_request() copies the live System (deep body
 *                   copy) and asks for a recompute; pred_worker_take()
 *                   adopts the newest finished result (never blocks);
 *                   pred_worker_flush() waits for any in-flight compute,
 *                   used right before a burn so the resolved HCI impulse
 *                   (which prediction_compute writes back) is current.
 *   - worker:       integrates, resolves the maneuver's TNB components into
 *                   the HCI impulse, and stores it in resolved_dv.
 */
typedef struct {
    SDL_mutex *mu;
    SDL_cond  *cv;
    SDL_Thread *th;
    bool running;
    bool want;             /* a compute is requested (snapshot is current) */
    bool busy;             /* the worker is integrating */
    volatile bool cancel;  /* teardown: stop the in-flight integrate ASAP */
    System snap;           /* snapshot of the live state */
    Body *snap_bodies;     /* deep copy of the snapshot's bodies */
    ShipState *snap_ships; /* deep copy of the snapshot's vessels */
    int snap_cap_bodies;   /* allocated size of snap_bodies (>= sys.count) */
    int snap_cap_ships;    /* allocated size of snap_ships (>= sys.n_ships) */
    /* Triple-buffered results: the game renders pred[game]; the worker
     * computes into pred[work], which is ALWAYS the buffer that is neither
     * the game's current one nor a completed-but-unadopted one, so a long
     * render can never race a background compute. */
    Prediction pred[3];
    int game;              /* the buffer the game renders */
    int ready;             /* a completed compute awaiting adoption, or -1 */
    int work;              /* the buffer the worker computes into */
    vec3 resolved_dv;      /* resolved HCI impulse of the newest result */
    double horizon;        /* unperturbed-prediction length, seconds */
    double body_horizon;   /* BODY-trail prediction length, seconds */
    double fire_horizon;   /* post-burn ("fire") prediction length, seconds */
} PredWorker;

/* Create the worker and compute the initial prediction synchronously
 * (startup; the game has nothing else to do yet).  `sys` is the live state;
 * the worker keeps its own snapshot of it. */
void pred_worker_start(PredWorker *w, const System *sys,
                       double horizon, double body_horizon,
                       double fire_horizon);

/* Stop the worker thread and free everything. */
void pred_worker_stop(PredWorker *w);

/* Request a recompute from the current live state with the given prediction
 * lengths (the predict step, body-predict step and fire-predict time can be
 * changed from the panels, so every request carries them).  Non-blocking: the
 * snapshot is copied under the lock; the worker picks it up asynchronously. */
void pred_worker_request(PredWorker *w, const System *sys,
                         double horizon, double body_horizon,
                         double fire_horizon);

/* Wait for any requested/in-flight compute to finish.  Used before a burn
 * applies the resolved impulse (see pred_worker_take). */
void pred_worker_flush(PredWorker *w);

/* Adopt the newest finished result: copies its resolved impulse into
 * sys->dv (when a maneuver is armed) and returns true if the prediction the
 * game renders has changed.  Never blocks. */
bool pred_worker_take(PredWorker *w, System *sys);

/* The prediction to render.  The returned pointer is stable until the next
 * pred_worker_request()/take() cycle (the worker writes only the buffer the
 * game is not using). */
Prediction *pred_worker_pred(PredWorker *w);

#endif /* PREDWORKER_H */
