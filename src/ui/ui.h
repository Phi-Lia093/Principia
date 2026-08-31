#ifndef UI_H
#define UI_H

#include <SDL2/SDL.h>

#include <stdbool.h>
#include <stdint.h>

#include "orbit.h"
#include "physics.h"

/* Default values for the adjustable prediction/history times.  The UI owns
 * the editable values (NumWidgets / predict-step buttons) and pushes changes
 * into UIState; the game matches these defaults until the first push.  The
 * predict-step is a power of two, 2^n seconds between 2^UI_PRED_EXP_MIN and
 * 2^UI_PRED_EXP_MAX. */
#define UI_HISTORY_DEFAULT_SECONDS        86400.0  /* ship history window */
#define UI_FIRE_PREDICT_DEFAULT_SECONDS   86400.0  /* "fire" prediction horizon */
#define UI_PRED_EXP_MIN                   0
#define UI_PRED_EXP_MAX                   31
/* Reference-frame tree rows and other per-body UI lists: sized for the full
 * RSS solar system with every body's reference frame set (34 bodies x 9 rows
 * = ~300 rows: header + xCI + xCO + xCxF + L1..L5 each, plus the HCI root). */
#define UI_MAX_FRAME_ROWS                 320

/* Threaded control dashboard.
 *
 * The UI thread owns its own SDL window + Dear ImGui context and NEVER
 * touches the sim.  The game thread never touches ImGui.  They communicate
 * only through this struct, guarded by `mutex`:
 *
 *   - UI -> game:  burn_offset, dv[], focus_node_request (one-shot),
 *                  node_insert / node_delete (one-shots),
 *                  warp_rate_delta (one-shot: +1/-1 from a warp-rate key),
 *                  frame_request (one-shot), pred_exp_delta (one-shot),
 *                  body_pred_exp_delta (one-shot)
 *   - game -> UI:  sim_time, ship_vel_mag, current_frame, frame_names[]
 *                  (readouts)
 *   - both:        version (bumped on any change; used for polling)
 *
 * Panel visibility lives in the UI thread (single-instance panels); the
 * game asks the UI to toggle a panel with ui_request_panel().
 *
 * The game polls with ui_poll(); it never installs callbacks.
 */
/* One row of the reference-frame tree shown in the Frame panel.  A fold
 * header (slot == -1, expand_key >= 0) hides the rows below it until the
 * next row at the same or shallower depth.  Selectable rows carry their
 * slot index. */
typedef struct UIFrameRow {
    char label[48];
    int  slot;        /* selectable frame-slot index, or -1 for a fold header */
    int  depth;       /* indentation level (0 = root) */
    int  expand_key;  /* fold-state key (body index), or -1 if not foldable */
} UIFrameRow;

/* One orbit-analysis snapshot (game -> UI).  `el` is the classical-element
 * result; the rest records what was analysed.  Computed once per REFRESH
 * (never automatically), from the live system state at that moment. */
typedef struct {
    bool ready;          /* the game has produced a snapshot */
    OrbitElements el;    /* element math; el.valid = false if degenerate */
    double center_radius;/* physical radius of the centre body, m (altitudes) */
    char   body[40];     /* name of the analysed body */
    char   center[40];   /* name of the centre body actually used */
    double at_time;      /* sim time the state was read at */
} UIOrbitResult;

/* Warp targets for the WARP panel's "warp to" (game + UI share the code). */
typedef enum {
    WARP_TO_NONE = -1,   /* also the request code for "cancel" */
    WARP_TO_PE = 0,      /* periapsis */
    WARP_TO_AP,          /* apoapsis */
    WARP_TO_AN,          /* ascending node (world ecliptic) */
    WARP_TO_DN,          /* descending node */
    WARP_TO_NODE,        /* the armed maneuver node */
} WarpTarget;
#define WARP_TO_NOREQ (-2)   /* warp_to_request: no request pending */

typedef struct UIState {
    SDL_mutex *mutex;
    uint64_t   version;         /* bumped under lock whenever anything changes */

    /* Controls (UI -> game). */
    double burn_offset;         /* focused node time as offset from now, s */
    double dv[3];               /* focused node's T/N/B delta-v, m/s */
    int    frame_request;       /* one-shot: >= 0 selects this frame slot */
    int    firing_frame_request;/* one-shot: index into firing_names */
    double history_seconds;     /* ship history-trail window, seconds */
    double fire_predict_seconds;/* "fire predict" (perturbed) horizon, seconds */
    bool   show_orbit_labels;   /* draw the Ap/Pe/AN/DN markers + labels */
    int    pred_exp_delta;      /* one-shot: change the ship predict step (2^n s) */
    int    body_pred_exp_delta; /* one-shot: change the BODY predict step (2^n s) */
    int    warp_rate_delta;     /* one-shot: +1/-1 from a warp-rate key pressed
                                 * while a panel window had the keyboard focus */
    /* Warp-rate keys (rebindable): keycodes the panel dispatch forwards to
     * the game as warp-rate deltas when a panel window holds the focus.  The
     * *2 entries are the secondary default keys (Right+>, Left+<) that stay
     * active only while the binding is still the default; set by
     * ui_set_warp_keys from the game's Settings. */
    int    warp_key_up, warp_key_up2;
    int    warp_key_down, warp_key_down2;
    int    warp_to_request;     /* one-shot: WARP_TO_* target, or -1 to cancel
                                 * the active warp-to */
    /* Auto-execute maneuver (firing panel AUTO BURN): warp to the node, aim
     * A.S.S. at it, switch to FIRE mode, run the node burn (x10 if it is
     * long), then shut down.  auto_burn_request is the one-shot; auto_burn_state
     * comes back to the panel (0 idle, 1 warping, 2 burning). */
    bool   auto_burn_request;
    int    auto_burn_state;
    /* Manual throttle (UI -> game): the engine burns whenever this is > 0
     * (the propellant is unlimited, so it never runs out).  `throttle` is
     * written both by the firing-panel slider and by the game thread's
     * Z/X/Shift/Ctrl keys.  burn_direction is BURN_DIR_* (see physics.h), set
     * by the A.S.S. panel's direction buttons: which of the manual-burn
     * directions the ship holds. */
    double throttle;
    int    burn_direction;

    /* Flight plan (game -> UI): the selected plan's unexecuted-node list and
     * the focus node's editor values.  The firing panel shows the node list,
     * and its Δv / burn-offset editors target the focus node.  The node
     * arrays are dynamic - a plan's node count is unlimited. */
    int    plan_len;                         /* unexecuted nodes in the plan */
    double *node_times;
    double *node_dv_mag;
    bool   *node_anomalous;
    int    node_cap;
    int    focus_node;                       /* index the editor targets, -1 */
    double focus_dv[3];                      /* focus node's TNB components */
    double focus_offset;                     /* focus burn time - sim_time, s */
    /* Optimizer readouts (game -> UI): the current periapsis ALTITUDE (m) and
     * inclination (rad) of the coast that follows the focus node, so the
     * panel can show what the optimizer will move.  -1 = not analysable. */
    double focus_pe_alt;
    double focus_inc;
    /* Flight plan (UI -> game): one-shot node-editing commands. */
    int    focus_node_request;               /* >= 0: focus this node */
    bool   node_insert;                      /* insert a node after the focus */
    bool   node_delete;                      /* delete the focus node */
    /* Optimizer (UI -> game): target + one-shot start/cancel; the readouts
     * (running / progress) come back from the game. */
    int    opt_kind;                         /* 0 = periapsis altitude, 1 = inclination */
    int    opt_target_body;                  /* reference body for the coast
                                              * (body index, -1 = ship's parent) */
    double opt_target;                       /* target altitude (m) / inclination (rad) */
    bool   opt_request;                      /* one-shot: start optimizing */
    bool   opt_cancel;                       /* one-shot: cancel the run */
    bool   opt_running;                      /* game -> UI */
    double opt_progress;                     /* game -> UI 0..1 */

    /* Telemetry (game -> UI). */
    double sim_time;
    double ship_vel_mag;
    int    current_frame;       /* active frame slot index */
    int    n_frame_rows;        /* frame tree row count */
    UIFrameRow frame_rows[UI_MAX_FRAME_ROWS];  /* flattened reference-frame tree */
    int    current_firing_frame;/* active burn-plot frame (xxCI) index */
    int    n_firing_frames;     /* burn-plot frame list length */
    char   firing_names[64][40];/* xxCI frame names (HCI + body-centred) */
    char   current_frame_name[40];/* the ACTIVE view frame's name (mismatch warn) */
    int    pred_exp;            /* predict-step exponent: ship horizon = 2^exp s */
    int    body_pred_exp;       /* predict-step exponent: BODY horizon = 2^exp s */
    /* Warp state (game -> UI): what the WARP panel shows. */
    double warp_rate;           /* effective warp rate (smart rate when active) */
    int    warp_to_active;      /* WARP_TO_* while a warp-to runs, else -1 */
    double warp_to_remaining;   /* sim seconds left to the warp target */
    bool   node_armed;          /* a maneuver is armed (Node target selectable) */
    /* Spacecraft engine readouts (game -> UI).  The propellant is unlimited,
     * so fuel_kg is the full tank capacity and the interesting number is
     * dv_used - the cumulative delta-v the engine has actually delivered. */
    double fuel_kg;             /* full propellant capacity */
    double dry_mass;            /* mass without propellant */
    double thrust, isp;         /* engine parameters */
    double burn_duration;       /* estimated duration of the armed |dv|, s */
    double dv_used;             /* cumulative delivered delta-v, m/s */
    double twr;                 /* thrust / (mass * local g) */
    int    burn_state;          /* 0 idle, 1 burning, 2 completed */
    bool   engine_solid;        /* reserved solid-motor flag (always false) */
    /* Atmospheric skin temperature (K) + the lethal limit (HUD / panel). */
    double skin_temp;
    double skin_temp_max;


    /* Feedback (game -> UI). */
    char   last_action[160];    /* what the game did in response */
    int    fires;               /* how many burns were executed */

    /* Panel commands (game -> UI): 0 = none, 1 = main, 2 = firing,
     * 3 = frame, 4 = orbit, 5 = A.S.S., 6 = warp.  The UI thread consumes
     * it (one-shot). */
    int    toggle_panel;

    /* UI -> game: the visibility each panel should have.  The UI thread sets
     * it (the panels are single-instance); the game thread applies it by
     * showing/hiding/raising the OS windows - SDL2's X11 driver is not safe
     * from two threads, so every SDL window op runs on the game thread. */
    bool   panel_want[6];

    /* Orbit analysis panel. */
    int    ship_index;        /* body index of the ship (UI default selection) */
    int    n_body_names;      /* body list for the selectors */
    char   body_names[64][40];
    bool   orbit_refresh;     /* one-shot: user clicked REFRESH */
    int    orbit_body;        /* analysed body (clamped by the game) */
    int    orbit_center;      /* centre body; -1 = current frame centre */
    UIOrbitResult orbit;      /* last snapshot (frozen until the next REFRESH) */

    bool   running;             /* UI thread alive flag */
    int    n_windows;           /* panel OS-window ids registered below */
    Uint32 window_ids[6];       /* one id per panel window (event routing) */
} UIState;

#ifdef __cplusplus
extern "C" {
#endif

/* Create the mutex and start the UI thread. */
void ui_start(UIState *st);

/* Ask the UI thread to stop and join it, then destroy the mutex. */
void ui_stop(UIState *st);
/* Set when ui_stop could not join the UI thread in time (it is stuck in a
 * video-driver call): the game must disable the UI and run panel-less. */
extern bool g_ui_hung;

/* Poll: if st->version != *last_seen, copy the state into *out, update
 * *last_seen, and return true.  Otherwise return false and leave *out alone. */
bool ui_poll(UIState *st, uint64_t *last_seen, UIState *out);

/* Game-side feedback helpers (lock internally, bump version). */
void ui_feedback(UIState *st, const char *fmt, ...);

/* Clear the warp + frame + node one-shot requests after the game applied them. */
void ui_clear_commands(UIState *st);

/* Ask the UI to toggle a panel (1 = main, 2 = firing, 3 = frame, 4 = orbit,
 * 5 = A.S.S., 6 = warp). */
void ui_request_panel(UIState *st, int panel);

/* Apply the panels' requested visibility to their OS windows (show/hide/raise
 * + re-assert topmost).  Game thread only; returns true if a window changed. */
bool ui_sync_panel_windows(UIState *st);

/* Wake the UI thread (its event condition) so it re-renders a panel promptly
 * after the game showed/hid its window.  Game thread only. */
void ui_wake(UIState *st);

/* Push the reference-frame tree to the UI (called once after ui_start). */
void ui_set_frames(UIState *st, const UIFrameRow *rows, int n);

/* Push the burn-plot (xxCI) frame list to the UI (once after ui_start). */
void ui_set_firing_frames(UIState *st, const char names[][40], int n);

/* Push the body-name list (for the orbit panel selectors) + the ship index.
 * Called once after ui_start. */
void ui_set_bodies(UIState *st, const char names[][40], int n, int ship_index);
void ui_set_warp_keys(UIState *st, int up, int up2, int down, int down2);

/* Push telemetry to the UI window (no version bump: read-only display). */
void ui_update_telemetry(UIState *st, double sim_time, double ship_vel_mag,
                         int current_frame, int current_firing_frame,
                         const char *current_frame_name, int pred_exp,
                         int body_pred_exp,
                         double fuel_kg, double dry_mass, double thrust,
                         double isp, double burn_duration, double dv_used,
                         double twr, int burn_state, bool engine_solid,
                         double skin_temp, double skin_temp_max);

/* Push the selected flight plan's node list + focus-node editor values to the
 * UI.  No version bump (read-only display). */
void ui_update_plan(UIState *st, int plan_len, const double *node_times,
                    const double *node_dv_mag, const bool *node_anomalous,
                    int focus_node, const double focus_dv[3],
                    double focus_offset, double focus_pe_alt,
                    double focus_inc);

/* Push the warp-panel readouts (rate, active warp-to, remaining, node armed).
 * No version bump (read-only display, re-rendered on the panel cadence). */
void ui_update_warp_state(UIState *st, double warp_rate, int warp_to_active,
                          double warp_to_remaining, bool node_armed,
                          int auto_burn_state);

/* Does `window_id` belong to one of the UI panel windows?  Used by the game
 * to route SDL events to the UI thread. */
bool ui_has_window(UIState *st, Uint32 window_id);

/* Forward an SDL event that belongs to the UI window.  The game thread owns
 * the SDL event queue, so the UI thread must never call SDL_PollEvent itself
 * (two threads draining the queue would steal each other's events). */
void ui_forward_event(const SDL_Event *e);

/* Ask the UI thread to stop (used when the user closes the UI window). */
void ui_request_stop(UIState *st);

#ifdef __cplusplus
}
#endif

#endif /* UI_H */
