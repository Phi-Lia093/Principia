#include "predworker.h"

#include <stdlib.h>
#include <string.h>

static int pred_worker_main(void *arg) {
    PredWorker *w = (PredWorker *)arg;
    SDL_LockMutex(w->mu);
    while (w->running) {
        while (w->running && !w->want) SDL_CondWait(w->cv, w->mu);
        if (!w->running) break;
        w->want = false;
        w->busy = true;

        /* Deep-copy the snapshot's bodies AND vessels while holding the lock
         * (the game may overwrite or REALLOC the snapshot's buffers for a
         * newer request - e.g. an in-session launch grows the body/ship
         * arrays - only under the lock, so this copy is race-free and the
         * in-flight compute never references the shared buffers). */
        System snap = w->snap;
        Body *bodies = NULL;
        ShipState *ships = NULL;
        if (snap.count > 0) {
            bodies = (Body *)malloc(sizeof(Body) * (size_t)snap.count);
            if (bodies)
                memcpy(bodies, w->snap_bodies, sizeof(Body) * (size_t)snap.count);
        }
        if (snap.n_ships > 0) {
            ships = (ShipState *)malloc(sizeof(ShipState) * (size_t)snap.n_ships);
            if (ships) {
                memcpy(ships, w->snap_ships,
                       sizeof(ShipState) * (size_t)snap.n_ships);
                /* Deep-copy the plan sets into the LOCAL buffer too: the
                 * compute runs with the lock RELEASED, and a concurrent
                 * pred_worker_request frees + re-deep-copies w->snap_ships'
                 * dynamic plan arrays.  Sharing those pointers here would be
                 * a use-after-free inside prediction_compute. */
                for (int i = 0; i < snap.n_ships; i++) {
                    memset(&ships[i].plan_set, 0, sizeof(FlightPlans));
                    plan_set_copy_into(&ships[i].plan_set,
                                       &w->snap_ships[i].plan_set);
                }
            }
        }
        snap.bodies = bodies;
        snap.ships = ships;
        double horizon = w->horizon;
        double body_horizon = w->body_horizon;
        double fire_horizon = w->fire_horizon;
        /* Compute into the buffer that is neither the game's current one nor
         * a completed-but-unadopted one (the "third" of three). */
        w->work = (w->game != 0 && w->ready != 0) ? 0 :
                  (w->game != 1 && w->ready != 1) ? 1 : 2;
        int out = w->work;
        SDL_UnlockMutex(w->mu);

        bool ok = bodies && prediction_compute(&snap, horizon, body_horizon,
                                               fire_horizon, &w->pred[out],
                                               &w->cancel);
        free(bodies);

        SDL_LockMutex(w->mu);
        if (ok) {
            w->ready = out;
            w->resolved_dv = w->pred[out].dv;
            /* The prediction resolved the plan's node impulses + coast
             * analyses on its LOCAL snapshot copy; carry them into w->snap so
             * pred_worker_take can push them into the live system. */
            if (snap.n_ships > 0 && w->snap.n_ships > 0 &&
                snap.active_ship >= 0 && snap.active_ship < snap.n_ships &&
                w->snap.active_ship >= 0 &&
                w->snap.active_ship < w->snap.n_ships) {
                FlightPlans *sp = &snap.ships[snap.active_ship].plan_set;
                FlightPlans *wp = &w->snap.ships[w->snap.active_ship].plan_set;
                if (sp->n > 0 && wp->n > 0 && sp->selected >= 0 &&
                    sp->selected < sp->n && wp->selected >= 0 &&
                    wp->selected < wp->n) {
                    /* Deep copy: the resolved node impulses / axes / coast
                     * analyses are carried into the shared snapshot (the dst
                     * arrays already exist from the request's deep copy, so
                     * plan_copy_into reuses their capacity). */
                    plan_copy_into(&wp->p[wp->selected], &sp->p[sp->selected]);
                }
            }
        }
        /* The local plan sets are deep copies; release them with the buffer
         * AFTER the write-back above (which read them). */
        if (ships) {
            for (int i = 0; i < snap.n_ships; i++)
                plan_set_free(&ships[i].plan_set);
            free(ships);
        }
        w->busy = false;
        SDL_CondSignal(w->cv);
    }
    SDL_UnlockMutex(w->mu);
    return 0;
}

void pred_worker_start(PredWorker *w, const System *sys,
                       double horizon, double body_horizon,
                       double fire_horizon) {
    memset(w, 0, sizeof(*w));
    w->mu = SDL_CreateMutex();
    w->cv = SDL_CreateCond();
    w->horizon = horizon;
    w->body_horizon = body_horizon;
    w->fire_horizon = fire_horizon;

    w->snap_bodies = (Body *)malloc(sizeof(Body) * (size_t)sys->count);
    memcpy(w->snap_bodies, sys->bodies, sizeof(Body) * (size_t)sys->count);
    w->snap_cap_bodies = sys->count;
    w->snap_ships = (ShipState *)malloc(sizeof(ShipState) * (size_t)sys->n_ships);
    w->snap_cap_ships = sys->n_ships;
    if (sys->n_ships > 0) {
        memcpy(w->snap_ships, sys->ships, sizeof(ShipState) * (size_t)sys->n_ships);
        /* Deep-copy the plan sets: the snapshot must own its dynamic node
         * arrays (it computes on them, and they are freed on stop). */
        for (int i = 0; i < sys->n_ships; i++) {
            memset(&w->snap_ships[i].plan_set, 0, sizeof(FlightPlans));
            plan_set_copy_into(&w->snap_ships[i].plan_set,
                               &sys->ships[i].plan_set);
        }
    }
    w->snap = *sys;
    w->snap.bodies = w->snap_bodies;
    w->snap.ships = w->snap_ships;
    w->snap.work = NULL;
    w->snap.anchor = NULL;

    /* Initial prediction, computed synchronously at startup. */
    prediction_compute(&w->snap, horizon, body_horizon, fire_horizon,
                       &w->pred[0], &w->cancel);
    w->game = 0;
    w->ready = -1;
    w->work = 1;
    w->resolved_dv = w->pred[0].dv;

    w->running = true;
    w->th = SDL_CreateThread(pred_worker_main, "pred", w);
}

void pred_worker_stop(PredWorker *w) {
    if (!w->mu) return;   /* already stopped: idempotent */
    if (w->th) {
        w->cancel = true;   /* abort any in-flight integrate so the join
                             * below returns promptly even mid-compute */
        SDL_LockMutex(w->mu);
        w->running = false;
        SDL_CondSignal(w->cv);
        SDL_UnlockMutex(w->mu);
        SDL_WaitThread(w->th, NULL);
        w->th = NULL;
    }
    prediction_free(&w->pred[0]);
    prediction_free(&w->pred[1]);
    prediction_free(&w->pred[2]);
    if (w->snap_ships) {
        for (int i = 0; i < w->snap_cap_ships; i++)
            plan_set_free(&w->snap_ships[i].plan_set);
    }
    free(w->snap_bodies);
    w->snap_bodies = NULL;
    free(w->snap_ships);
    w->snap_ships = NULL;
    if (w->mu) SDL_DestroyMutex(w->mu);
    if (w->cv) SDL_DestroyCond(w->cv);
    w->mu = NULL;
    w->cv = NULL;
}

void pred_worker_request(PredWorker *w, const System *sys,
                         double horizon, double body_horizon,
                         double fire_horizon) {
    SDL_LockMutex(w->mu);
    /* The horizons are adjustable from the panels; the worker reads them
     * under the lock when it wakes, so update them with this request. */
    w->horizon = horizon;
    w->body_horizon = body_horizon;
    w->fire_horizon = fire_horizon;
    if (sys->count > 0) {
        /* The live system can GROW (an in-session launch adds a vessel):
         * grow the deep-copy buffers to fit before copying, or the memcpy
         * below overflows them and corrupts the heap. */
        if (sys->count > w->snap_cap_bodies) {
            Body *nb = (Body *)realloc(w->snap_bodies,
                                       sizeof(Body) * (size_t)sys->count);
            if (!nb) return;   /* keep the stale snapshot; fail the request */
            w->snap_bodies = nb;
            w->snap_cap_bodies = sys->count;
        }
        if (sys->n_ships > w->snap_cap_ships) {
            int old_cap = w->snap_cap_ships;
            ShipState *ns = (ShipState *)realloc(
                w->snap_ships, sizeof(ShipState) * (size_t)sys->n_ships);
            if (!ns) return;
            w->snap_ships = ns;
            w->snap_cap_ships = sys->n_ships;
            /* Zero the freshly grown region so its plan_set is not garbage
             * when plan_set_free runs below. */
            for (int i = old_cap; i < w->snap_cap_ships; i++)
                memset(&w->snap_ships[i], 0, sizeof(ShipState));
        }
        /* Free the PREVIOUS snapshot's plan arrays (the snapshot owns them;
         * the live system's are separate), then re-deep-copy from the live
         * ships.  The memcpy below would otherwise leave the LIVE plan
         * pointers here. */
        for (int i = 0; i < w->snap_cap_ships; i++)
            plan_set_free(&w->snap_ships[i].plan_set);
        memcpy(w->snap_bodies, sys->bodies, sizeof(Body) * (size_t)sys->count);
        if (sys->n_ships > 0) {
            memcpy(w->snap_ships, sys->ships,
                   sizeof(ShipState) * (size_t)sys->n_ships);
            for (int i = 0; i < sys->n_ships; i++) {
                memset(&w->snap_ships[i].plan_set, 0, sizeof(FlightPlans));
                plan_set_copy_into(&w->snap_ships[i].plan_set,
                                   &sys->ships[i].plan_set);
            }
        }
        w->snap = *sys;
        w->snap.bodies = w->snap_bodies;
        w->snap.ships = w->snap_ships;
        w->snap.work = NULL;
        w->snap.anchor = NULL;
    }
    w->want = true;
    SDL_CondSignal(w->cv);
    SDL_UnlockMutex(w->mu);
}

void pred_worker_flush(PredWorker *w) {
    SDL_LockMutex(w->mu);
    while (w->running && (w->want || w->busy))
        SDL_CondWait(w->cv, w->mu);
    SDL_UnlockMutex(w->mu);
}

bool pred_worker_take(PredWorker *w, System *sys) {
    SDL_LockMutex(w->mu);
    bool taken = (w->ready >= 0);
    if (taken) {
        w->game = w->ready;
        w->ready = -1;
        /* Copy the resolved plan state (node impulses + axes + coast
         * analyses) from the snapshot into the live system, so FIRE /
         * warp-execution burns along the exact predicted direction.  The
         * snapshot's executed flags and node counts are NOT copied: the
         * live system owns those.  Only when the same vessel is still the
         * active one (the active ship may have been switched mid-compute). */
        if (w->snap.n_ships > 0 && sys->n_ships > 0 &&
            w->snap.active_ship >= 0 && w->snap.active_ship < w->snap.n_ships &&
            sys->active_ship >= 0 && sys->active_ship < sys->n_ships &&
            w->snap.active_ship == sys->active_ship) {
            const FlightPlans *snap_ps =
                &w->snap.ships[w->snap.active_ship].plan_set;
            FlightPlans *live_ps = &sys->ships[sys->active_ship].plan_set;
            if (snap_ps->n > 0 && live_ps->n > 0 &&
                snap_ps->selected >= 0 && live_ps->selected >= 0 &&
                snap_ps->selected < snap_ps->n &&
                live_ps->selected < live_ps->n) {
                const FlightPlan *sp = &snap_ps->p[snap_ps->selected];
                FlightPlan *lp = &live_ps->p[live_ps->selected];
                int mn = sp->n < lp->n ? sp->n : lp->n;
                plan_ensure_cap(lp, mn + 1);   /* coast arrays need mn+1 */
                for (int j = 0; j < mn; j++) {
                    lp->m[j].dv = sp->m[j].dv;
                    lp->m[j].anomalous = sp->m[j].anomalous;
                    for (int ax = 0; ax < 3; ax++)
                        lp->m[j].dv_axes[ax] = sp->m[j].dv_axes[ax];
                }
                for (int i = 0; i <= mn; i++) {
                    lp->coast_pe_r[i] = sp->coast_pe_r[i];
                    lp->coast_inc[i] = sp->coast_inc[i];
                }
            }
        }
    }
    SDL_UnlockMutex(w->mu);
    return taken;
}

Prediction *pred_worker_pred(PredWorker *w) {
    SDL_LockMutex(w->mu);
    Prediction *p = &w->pred[w->game];
    SDL_UnlockMutex(w->mu);
    return p;
}
