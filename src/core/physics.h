#ifndef PHYSICS_H
#define PHYSICS_H

#include <stdbool.h>

#include "spk.h"
#include "trail.h"
#include "vec3.h"

/* Julian-date <-> civil-calendar conversion (Gregorian, TT).
 * jd_from_calendar(y, m, d) returns the JD at 12:00 TT of that date
 * (J2000 = 2451545.0 = 2000-01-01 12:00); calendar_from_jd fills the
 * civil date + time-of-day (0..23 h).  Used by the mission-start date editor
 * and the HUD calendar clock. */
double jd_from_calendar(int y, int m, int d);
void calendar_from_jd(double jd, int *y, int *m, int *d,
                      int *hh, int *mm, int *ss);

enum { BODY_PLANET = 0, BODY_STAR = 1, BODY_SHIP = 2 };

/* Standard gravity (m/s^2).  The single-stage rocket model keeps an Isp but
 * firing is UNLIMITED (propellant is never consumed, so the rocket equation
 * is not used at runtime; Isp/wet/dry are reserved for the ship data model
 * and the engine readouts). */
#define G0 9.80665

/* Atmospheric heating model constants (see BodyDef.max_skin_temp /
 * ShipState.skin_temp).  Convective flux q = 0.5 * rho * v_rel^3 drives the
 * skin temperature toward an equilibrium
 *   T_eq = T_start + HEAT_EQ_MAX_DELTA * q / (q + HEAT_FLUX_REF)
 * with the exponential time constant HEAT_TAU; in vacuum q = 0, so the skin
 * relaxes back to T_start (it cools).  The equilibrium RANGE is larger than
 * any max_skin_temp so a hot enough re-entry always reaches the lethal limit
 * (HEAT_EQ_MAX_DELTA must exceed the largest plausible max_skin_temp). */
#define SHIP_SKIN_TEMP_START        293.15   /* K, ambient/initial */
#define SHIP_SKIN_TEMP_MAX_DEFAULT  200000000.0   /* K, when max_skin_temp == 0 */
#define HEAT_EQ_MAX_DELTA           4000.0   /* K, T_eq ceiling above ambient */
#define HEAT_FLUX_REF               1.0e7    /* W/m^2 at half the T range */
#define HEAT_TAU                    30.0     /* s, thermal response time */
#define ATMO_SCALE_H_DEFAULT        8500.0   /* m, when atmo_scale_h == 0 */
#define DRAG_CD_DEFAULT             0.4      /* when drag_cd == 0 */

/* Attitude (SAS) targets - the A.S.S. buttons set which direction the ship's
 * nose (att_fwd) is steered toward by the reaction wheel.  The directions are
 * resolved relative to the burn-plot frame (prograde = tangential velocity in
 * that frame, radial = along the centre-to-ship radius, normal = out of the
 * orbit plane). */
enum {
    BURN_DIR_PROGRADE = 0,
    BURN_DIR_RETROGRADE,
    BURN_DIR_NORMAL,
    BURN_DIR_ANTINORMAL,
    BURN_DIR_RADIAL_IN,
    BURN_DIR_RADIAL_OUT,
    BURN_DIR_NODE,   /* follow the armed maneuver's resolved direction */
    BURN_DIR_COUNT
};

/* Spherical-harmonic gravity model (a single body's oblateness field).  The
 * fully-normalized C̄nm/S̄nm coefficients are stored flat in triangular order
 * for n >= 2 (index n(n+1)/2 + m - 3).  Bodies without a model are pure point
 * masses.  `ref_radius` is the reference radius the harmonics are normalized
 * to; `pole` is the unit rotation axis (ecliptic frame) and `spin` the
 * sidereal rate (rad/s, negative = retrograde), so the field rides the real
 * body-fixed frame (xCxF). */
#define GRAV_HARM_MAX_COEF 600   /* degree 34 triangular capacity */
typedef struct {
    double ref_radius;   /* m */
    double pole[3];      /* unit rotation axis (ecliptic frame) */
    double w0;           /* prime-meridian angle at reference instant, rad */
    double spin;         /* rad/s */
    double ref_epoch_s;  /* reference instant, seconds from J2000 */
    int    nmax;         /* max degree (>=2); 0 = none */
    double C[GRAV_HARM_MAX_COEF];
    double S[GRAV_HARM_MAX_COEF];
} GravityModel;

typedef struct {
    char name[64];
    /* Optional body name of the body this one orbits (the frame-panel / SOI
     * hierarchy).  Empty for the root body (the Sun) and for free bodies
     * whose parent is decided dynamically (the ship). */
    char parent[64];
    double mass;   /* kg, initial total mass (dry + fuel) */
    double radius; /* m, physical radius (used for rendering) */
    int type;      /* BODY_PLANET / BODY_STAR / BODY_SHIP */
    vec3 color;    /* 0..1 */
    /* Gravitational parameter override (m^3/s^2).  0 = use G * mass; the
     * cfg's precise GM then wins over the rounded mass-derived value. */
    double gm;
    /* Spherical-harmonic gravity model (NULL = point mass only).  The model
     * is owned by config.c (program lifetime); BodyDef copies share it. */
    const GravityModel *grav;
    /* Ephemeris bodies are read from the SPK kernel instead of being
     * integrated: their positions/velocities are queried at each time the
     * integrator needs them, and they act as gravity sources for the
     * integrated bodies (the ship).  When ephemeris is false the body is a
     * normal integrated body (full N-body). */
    bool ephemeris;
    int naif_id;   /* NAIF id in the SPK kernel (e.g. 399 = Earth) */
    /* True when the config carried a full initial pos/vel for this body.  A
     * kernel-driven (ephemeris) body with a stored state can FALL BACK to the
     * n-body integrator when its kernel is missing on disk or a warp leaves
     * the kernel's time coverage (the game then warns once and clears
     * `ephemeris`, integrating the body from its last known state - slower,
     * but the sim stays correct). */
    bool has_state;
    /* Engine (single-stage rocket model).  thrust == 0 -> no engine -> the
     * legacy instantaneous impulse maneuvers.  fuel_kg is the propellant
     * capacity; the dry mass is def.mass - fuel_kg and the wet mass is
     * def.mass.  Firing is UNLIMITED: propellant is never consumed, so the
     * mass stays at the wet mass and the ship accelerates at
     * a = thrust / wet_mass while burning.  The delta-v actually used is
     * accumulated in ShipState.dv_used. */
    double thrust;   /* N */
    double isp;      /* s (reserved model parameter, displayed only) */
    double fuel_kg;  /* kg (reserved capacity; never consumed) */
    bool   solid;    /* solid motor flag (reserved; always false now) */
    /* Atmosphere: surface density rho0 (kg/m^3) and exponential scale
     * height (m).  rho(h) = rho0 * exp(-h / H); a body with atmo_density
     * <= 0 is airless (the Moon, Mars' thin air, ...).  Bodies are perfect
     * spheres (no terrain).  The atmosphere rides the body (no wind) and
     * exerts drag on ships inside it; it also heats them (see the heating
     * model constants above). */
    double atmo_density;
    double atmo_scale_h;
    /* Drag coefficient of the ship (0 = the DRAG_CD_DEFAULT); the
     * cross-section is pi * radius^2.  F_drag = -0.5 * rho * Cd * A *
     * |v_rel| * v_rel. */
    double drag_cd;
    /* Skin-temperature limit (K) that destroys the vessel when reached
     * (overheat death); 0 = SHIP_SKIN_TEMP_MAX_DEFAULT. */
    double max_skin_temp;
    /* Reaction-wheel torque (N m) of the ship's command part. */
    double torque;
    /* RCS translation thrust (N) of the ship's fine-tune thrusters.  0 = no
     * RCS.  In RCS mode the 6 WASD+Shift/Ctrl axes each push at this thrust
     * along the LOCAL ORBITAL frame (prograde/retrograde, normal/anti-normal,
     * radial out/in) of the body the ship currently orbits; several axes can
     * fire at once and opposite keys cancel the NET command. */
    double rcs_thrust;
} BodyDef;

typedef struct {
    BodyDef def;
    vec3 pos; /* m */
    vec3 vel; /* m/s */
    /* Current total mass (kg): dry mass + remaining propellant.  For bodies
     * without an engine it is constant (== def.mass); the ship loses mass at
     * m_dot = thrust / (isp * G0) while burning. */
    double mass;
} Body;

typedef struct {
    double rtol;
    double atol_pos; /* m */
    double atol_vel; /* m/s */
    double h_initial;
    double h_max;    /* hard cap on the RK45 step (s); 0 = unlimited */
    int max_steps;
    /* Trail recording grid.  Points are recorded every trail_dt_min seconds
     * near the integration start; for long horizons the spacing grows as
     * trail_dt_min * (dt/86400)^trail_dt_pow, so the trail stays dense where
     * the camera is (near t0) while a fixed point budget still covers years. */
    double trail_dt_min;
    double trail_dt_pow;
    /* Trail point budgets (0 = built-in defaults).  prediction_cap_total is
     * the whole prediction trail's point budget shared across bodies
     * (default 65536*7 = 458752); the per-body cap is total/count, never
     * below prediction_cap_min (default 8192).  These come from the app
     * settings (config/settings.json "trails" section). */
    int trail_cap_total;
    int trail_cap_min;
    /* Prediction-only: when true, the step cap is re-derived every accepted
     * step from the ship's CURRENT local orbital period (see
     * system_local_h_max), so an escaping / interplanetary prediction takes
     * progressively larger steps.  The live sim keeps the fixed h_max. */
    bool h_max_local;
    /* Live-sim counterpart: also re-derive the step cap for the LIVE
     * integrator.  With every moon/planet on a kernel the live sim only
     * integrates the ship, so a heliocentric cruise may take ~1-day steps
     * instead of the LEO-scale h_max.  LEO keeps ~h_max (0.02 * orbital
     * period is 108 s there), so burn/LEO behaviour is unchanged. */
    bool h_max_local_live;
} IntegratorConfig;

/* ---- Flight plans (multi-manoeuvre nodes, Principia-style) ---------- */

/* Node lists are UNLIMITED (dynamic arrays); only the number of plans per
 * vessel is fixed. */
#define PLAN_MAX_PLANS 4

/* One scheduled maneuver (a burn node).  The user edits the T/N/B components
 * (`dv_tnb`) and the node time; the prediction resolves the actual HCI
 * impulse (`dv`) from the Frenet trihedron of the trajectory at the burn
 * start, relative to the body-centred inertial frame of `firing_center`
 * (-1 = HCI).  `executed` marks nodes the live sim has already burned (kept
 * as history, reference-style); `anomalous` marks nodes the plan trajectory
 * cannot reach (e.g. after an escape). */
typedef struct {
    double burn_time;      /* sim time of the node (centered-burn midpoint) */
    vec3  dv_tnb;          /* user Δv in the burn-plot Frenet frame, m/s */
    int   firing_center;   /* burn-plot frame centre body (-1 = HCI) */
    bool  executed;        /* already burned in the live sim */
    bool  anomalous;       /* plan trajectory cannot reach this node */
    vec3  dv;              /* resolved HCI impulse, m/s */
    vec3  dv_axes[3];      /* T, N, B basis at the burn start (HCI coords) */
} Manoeuvre;

/* One flight plan: an ordered list of nodes whose times are strictly
 * increasing.  Executed nodes always form a time-ordered prefix.  The
 * manoeuvre list and the per-coast caches are DYNAMIC arrays - a plan can
 * grow without bound (there is no fixed node cap: executed nodes stay in
 * the list as history, and the list only ends when the user deletes). */
typedef struct {
    Manoeuvre *m;            /* dynamic node array (cap = `cap` entries) */
    int n;                   /* manoeuvre count */
    int cap;                 /* capacity of m */
    int focus;               /* node the firing panel edits, or -1 */
    double final_time;       /* desired plan end (sim time), s */
    /* Per-coast orbit-analysis caches (coast i follows node i-1; coast 0 is
     * before the first node), filled by plan_analyze_coasts from the plan
     * trail.  Used by the optimizer and the coast readouts in the panel.
     * Dynamic arrays with n+1 live entries. */
    double *coast_pe_r;
    double *coast_inc;
    int    coast_cap;
    /* Optimizer state (runs on the prediction worker). */
    int    opt_node;       /* node being optimised, or -1 */
    int    opt_kind;       /* 0 = periapsis altitude, 1 = inclination */
    double opt_target;     /* target altitude (m) or inclination (rad) */
    bool   opt_running;
    double opt_progress;   /* 0..1 */
} FlightPlan;

/* Plan dynamic-array management (see physics.c): plan_setup inits an empty
 * plan with a small capacity; plan_ensure_cap grows the node list AND the
 * coast caches; plan_free releases them; plan_copy_into deep-copies src into
 * an existing/empty dst.  (plan_set_free / plan_set_copy_into are declared
 * after FlightPlans below.) */
void plan_setup(FlightPlan *pl);
void plan_free(FlightPlan *pl);
void plan_ensure_cap(FlightPlan *pl, int need);
void plan_copy_into(FlightPlan *dst, const FlightPlan *src);

/* The ship's flight-plan set (reference: repeated FlightPlan per vessel). */
typedef struct {
    FlightPlan p[PLAN_MAX_PLANS];
    int n;                 /* number of plans */
    int selected;          /* the active plan index, or -1 */
} FlightPlans;

void plan_set_free(FlightPlans *ps);
void plan_set_copy_into(FlightPlans *dst, const FlightPlans *src);

/* Per-ship state.  A sandbox world holds exactly one ship; System.active_ship
 * is always 0. */
typedef struct {
    int body;                  /* index into System.bodies (BODY_SHIP) */

    FlightPlans plan_set;      /* this ship's plans (selected plan = armed) */
    int  firing_center;        /* burn-plot frame centre body (-1 = HCI) */

    /* Engine state (a ship with thrust > 0).  While `burning` the ship
     * accelerates along `burn_dir` at a constant a = thrust / wet_mass (the
     * propellant is unlimited, so the mass never drops).  A scheduled burn
     * has a fixed direction and a planned duration; a manual burn re-points
     * `burn_dir` each accepted step from the live Frenet trihedron (see
     * BURN_DIR_*). */
    bool burning;
    int  burn_kind;            /* 0 = none, 1 = scheduled, 2 = manual */
    double burn_start;         /* sim time the burn started */
    double burn_start_mass;    /* ship wet mass at burn start, kg (constant) */
    double burn_duration;      /* planned duration (scheduled burns), s */
    double burn_target_dv;     /* planned |dv| (scheduled burns), m/s */
    vec3   burn_dir;           /* unit thrust direction, HCI */
    int    burn_result;        /* 0 none/in-progress, 1 completed */
    /* Cumulative delta-v actually delivered by the engine, m/s: integrated
     * as |a| * dt over every burning step (manual burns and scheduled node
     * burns alike), so it records how much impulse the pilot has spent. */
    double dv_used;
    /* Atmospheric heating: skin temperature (K), starts at the ambient
     * SHIP_SKIN_TEMP_START and relaxes toward the flux-driven equilibrium
     * (see the heating model constants).  Reaching the body's max_skin_temp
     * overheats (destroys) the vessel. */
    double skin_temp;
    /* Impact flag: set by the integrator the moment the vessel touched a
     * body's surface (crash).  The integration halts exactly there. */
    bool   crashed;
    /* Manual throttle (KSP style): the engine burns whenever throttle > 0,
     * unless a scheduled burn preempts it.  The SAS target direction
     * (burn_direction) is what the reaction wheel steers the ship's nose
     * (att_fwd) toward, at a finite rate; the manual-burn thrust follows the
     * nose.  The directions are resolved relative to the BURN-PLOT frame
     * centre (`firing_center`, -1 = HCI) - the same frame the maneuver Δv is
     * expressed in. */
    double throttle;           /* 0..1 */
    int    burn_direction;     /* BURN_DIR_*: the SAS target */

    /* Fine-tune RCS.  When rcs_mode is on the main engine is off and the 6
     * WASD + Shift/Ctrl keys are translation thrusters in the LOCAL ORBITAL
     * frame of the body the ship currently orbits: W/S = prograde/retrograde,
     * A/D = anti-normal/normal, Shift/Ctrl = radial out/in.  rcs_cmd is the
     * NET commanded direction in that frame, each component in {-1,0,1}
     * (opposite keys cancel to 0 but both rcs_key flags stay set, so the HUD
     * flashes both lights).  rcs_key[0..5] = +pro, -pro, -normal, +normal,
     * +radial, -radial. */
    bool   rcs_mode;
    vec3   rcs_cmd;
    bool   rcs_key[6];

    /* Physical attitude (reaction wheel).
     * att_fwd is the ship's thrust axis / nose direction (the manual-burn
     * thrust vector); att_up the ship's top; angvel the angular velocity
     * (rad/s, world space).  moi = moment of inertia (kg m^2), torque_max =
     * the reaction wheel's torque limit (N m, 0 = no control authority). */
    vec3   att_fwd;
    vec3   att_up;
    vec3   att_right;
    vec3   angvel;
    double moi;
    double torque_max;
} ShipState;

typedef struct {
    double G;
    Body *bodies;
    int count;
    /* Real-world date of sim time t=0 (TDB Julian date).  Maps sim seconds
     * to the SPK kernel's TDB seconds past J2000 via sim_to_tdb(). */
    double epoch_jd;
    /* Opened kernel SET (owned by the caller, read-only after open; shared
     * across the prediction worker threads).  NULL for the plain integrated
     * mode. */
    const SpkSet *ephem;
    /* Kernel file list: `ephemeris_file` is the first/primary kernel (kept
     * for backward-compatible saves); `ephemeris_files[]` holds the full
     * multi-kernel set in query order (config "kernels" list). */
    char ephemeris_file[256];
    char ephemeris_files[12][256];
    int n_ephemeris_files;
    IntegratorConfig icfg;
    double sim_time; /* s since t=0 */

    /* Vessels: one ShipState per BODY_SHIP in `bodies` (in scan order).
     * active_ship is the controlled vessel (plans / manual burn / HUD /
     * camera-follow default); -1 when there are no ships. */
    ShipState *ships;
    int n_ships;
    int active_ship;

    /* Immutable copy of the initial state, used to rewind time. */
    Body *anchor;
    double anchor_time;

    /* Scratch buffers for the integrator (one per System; not thread-safe). */
    double *work;
    int work_n;
} System;

void system_init(System *s);
void system_free(System *s);

/* (Re)build s->ships from the current bodies: one ShipState per BODY_SHIP,
 * with fresh plan set / firing frame / burn defaults.  Call after bodies are
 * filled (config load, save load, tests that hand-build a System).  Returns
 * the ship count. */
int system_setup_ships(System *s);

/* Active vessel (the one the player controls), or NULL.  A sandbox world
 * holds exactly one ship, so active_ship is always 0 when one exists. */
ShipState *system_active_ship(System *s);
const ShipState *system_active_ship_c(const System *s);
int system_ship_count(const System *s);

/* Body index of the ACTIVE ship, or -1 when there is none. */
int system_ship_index(const System *s);

/* The body `body` orbits: its configured "parent" from the config when set,
 * otherwise the nearest body at least 10x as massive (the dynamic rule used
 * for the ship and any body without a configured parent).  Returns -1 for the
 * root body (the Sun). */
int system_find_parent(const System *s, int body);

/* sim seconds (since the epoch) to TDB seconds past J2000 for the kernel. */
double sim_to_tdb(const System *s, double t);

/* Re-query every ephemeris body's position/velocity from the kernel set at
 * the current sim time (used after loading a config or rewinding). */
void system_refresh_ephemeris(System *s);

/* Open the configured kernel set (s->ephemeris_files[]) into `out` and attach
 * it to s (s->ephem = out).  The caller owns `out` and must call
 * system_ephemeris_close before dropping it.  Returns false (leaving the set
 * closed and s->ephem untouched) when any kernel fails to open. */
bool system_ephemeris_open(System *s, SpkSet *out);

/* Detach and close a set previously returned by system_ephemeris_open. */
void system_ephemeris_close(System *s, SpkSet *out);

/* Instantly set sim time. Forward: integrate the live state. Backward: restore
 * the anchor state then integrate forward. An armed maneuver is applied (and
 * consumed) when the integration crosses burn_time.  If `trails` is non-NULL
 * (one Trail per body), the per-body path t0 -> target is recorded into it;
 * any recorded points at/after the new start time are dropped first, so a
 * rewind or a divergent post-maneuver path never leaves stale tail points. */
void system_warp(System *s, double target_time, Trail *trails);

/* Like system_warp, but integrates in several chunks and calls yield_fn(arg)
 * between chunks, so a very long warp (e.g. a year) stays responsive to the
 * window system instead of blocking in one giant integration. */
void system_warp_chunked(System *s, double target_time, Trail *trails,
                         void (*yield_fn)(void *), void *yield_arg);

/* Integrate the live state from t_from to t_to. If apply_maneuver and a
 * maneuver is armed within the interval, the impulse is applied exactly at
 * burn_time and the maneuver is consumed. Trails (one per body, or NULL) get
 * the state at every accepted step. Sets s->sim_time = t_to. */
void system_integrate(System *s, double t_from, double t_to, bool apply_maneuver, Trail *trails,
                      const volatile bool *cancel);

/* Execute the armed maneuver now (warp to burn_time and apply the impulse).
 * `trails`, if non-NULL, records the path up to the burn (see system_warp). */
void system_execute_maneuver(System *s, Trail *trails);

/* ---- Spacecraft / burns ---- */

/* Engine accessors.  `dry` = wet mass - fuel capacity (the single-stage
 * rocket model); the propellant is never consumed, so the live mass stays at
 * the wet mass.  Returns false when the ship has no engine (thrust <= 0).
 * The `_sh` variants take an explicit ship; the plain names operate on the
 * ACTIVE ship. */
bool system_ship_engine(const System *s, double *thrust, double *isp,
                        double *dry, double *fuel_now, bool *solid);
bool system_ship_engine_sh(const System *s, const ShipState *sh,
                           double *thrust, double *isp, double *dry,
                           double *fuel_now, bool *solid);

/* Duration of a burn delivering |dv| with the engine at full thrust.  The
 * mass is constant (unlimited propellant), so a = thrust / wet_mass and
 * t = dv * wet_mass / thrust; a *centered* burn (KSP-style node execution,
 * thrust midpoint on the node) takes the same time (the split is symmetric).
 * Returns 0 without an engine. */
double system_burn_duration(const System *s, double dv);
double system_burn_duration_sh(const System *s, const ShipState *sh, double dv);
double system_burn_duration_centered(const System *s, double dv);
double system_burn_duration_centered_sh(const System *s, const ShipState *sh,
                                        double dv);

/* ---- Atmosphere / heat / death ---- */

/* Local atmosphere density (kg/m^3) at the world-space point p: the nearest
 * massive body's exponential profile.  The live HUD calls this after an
 * integration (s->bodies holds the current state). */
double system_atmo_density_at(const System *s, vec3 p);

/* Radar altitude (m) of a ship above the nearest massive body's surface:
 * dist(ship, body) - body.radius, along the local vertical.  -1 when there
 * is no body (should not happen in a real world). */
double system_ship_radar_alt(const System *s, const ShipState *sh);

/* Effective skin-temperature limit (K) of a ship: its BodyDef.max_skin_temp
 * when set, else SHIP_SKIN_TEMP_MAX_DEFAULT. */
double system_ship_max_skin_temp(const System *s, const ShipState *sh);

/* True when `sh` has died: it crashed into a body's surface, or its skin
 * temperature reached the limit (overheat).  The integrator halts exactly at
 * the death event, so the live state is parked there. */
bool system_ship_dead(const System *s, const ShipState *sh);

/* True when ANY vessel has died (crash / overheat).  Used by system_integrate
 * to stop early and by the game loop to bring up the death menu. */
bool system_any_ship_dead(const System *s);

/* ---- Flight-plan helpers ---- */

/* The selected plan of the ACTIVE ship, or NULL when none is selected. */
FlightPlan *plan_selected(System *s);
const FlightPlan *plan_selected_c(const System *s);
/* Explicit-vessel variants (the integrator iterates every ship). */
FlightPlan *plan_selected_sh(System *s, ShipState *sh);
const FlightPlan *plan_selected_sh_c(const System *s, const ShipState *sh);

/* Index of the first unexecuted manoeuvre (executed nodes always form a
 * time-ordered prefix), or -1 when the plan is empty/all executed. */
int plan_first_unexecuted(const FlightPlan *pl);

/* Number of unexecuted (future) manoeuvres in the plan. */
int plan_count_unexecuted(const FlightPlan *pl);

/* ---- Flight-plan editing helpers (UI / save-load) ---- */

/* Insert a manoeuvre at `index` (0..pl->n): shifts the tail right and drops
 * the last node when the plan is full.  The node is created unexecuted with
 * the given time / TNB components / burn-plot frame centre.  Returns the
 * index actually inserted at, or -1 when the plan is full / index invalid. */
int plan_insert_manoeuvre(FlightPlan *pl, int index, double burn_time,
                          vec3 dv_tnb, int firing_center);

/* Remove the manoeuvre at `index` (executed or not); the focus is moved to
 * a sensible neighbour. */
void plan_remove_manoeuvre(FlightPlan *pl, int index);

/* Drop every manoeuvre from the plan (a fresh start; reference REBASE). */
void plan_clear(FlightPlan *pl);

/* Resolve every unexecuted manoeuvre's HCI impulse from the trajectory in
 * `trails` (the plan trail array, one Trail per body, index-aligned) at the
 * manoeuvre's burn start, relative to its own burn-plot frame centre.  Used
 * by the prediction to turn the user's T/N/B components into executable HCI
 * impulses. */
void plan_resolve_all(const System *s, FlightPlan *pl, const Trail *trails);

/* Resolve ONE manoeuvre's HCI impulse from the LIVE state (no prediction
 * trail available).  An unset (-1) or HCI-root burn-plot frame means the
 * body the ship currently orbits, so a prograde node raises Ap instead of
 * firing along Earth's heliocentric velocity. */
void resolve_manoeuvre_live(const System *s, Manoeuvre *mn, double t);

/* Analyse each coast of the plan trail (coast i follows node i-1): cache the
 * periapsis radius and inclination of each coast into pl->coast_pe_r/inc[].
 * The trails must be the plan trail array (index-aligned, covering the whole
 * plan).  `center` selects the reference body (-1 = the ship's parent, the
 * default).  Used by the optimizer and the flight-plan panel. */
void plan_analyze_coasts(const System *s, FlightPlan *pl, const Trail *trails,
                         int center);

/* Integrate the selected plan's unexecuted manoeuvres from the live state,
 * resolving each node's HCI impulse from the trajectory at its burn start
 * (the reference's Frenet<Frame> resolution).  `trails` (one per body)
 * receives the index-aligned plan trajectory over
 * [sim_time, max(sim_time+horizon, last_node+fire_horizon)].  The resolved
 * impulses and per-coast analyses are written back into s->plan_set.  Returns
 * the number of manoeuvres applied (0 = no plan / no nodes / no ship). */
int system_integrate_plan(System *s, double horizon, double fire_horizon,
                          Trail *trails, const volatile bool *cancel);

/* Start a manual burn at the current state (call after setting throttle /
 * burn_direction).  No-op if there is nothing to burn with. */
void system_start_manual_burn(System *s);

/* Stop a manual burn (throttle cut).  Scheduled burns are managed by the
 * integrator. */
void system_stop_manual_burn(System *s);

/* ---- Attitude ---------------------------------- */

/* Local gravity magnitude (m/s^2) at p, ignoring ships (HUD / weight). */
double system_local_gravity(const System *s, vec3 p);

/* Attitude.  system_attitude_resolve() computes the SAS target direction for
 * the ship's burn_direction and returns it (unit) - the reaction-wheel
 * controller aims att_fwd at it.  The six orbital directions are resolved in
 * the ship's LOCAL orbital frame around its parent body (prograde = the
 * velocity tangent that raises Ap, etc.), independent of firing_center (the
 * burn-plot frame centre, which only affects how maneuver-node delta-v is
 * expressed).  Returns false when no target applies (no ship / no node).
 *
 * system_update_attitude() advances the ACTIVE ship's attitude by `dt`
 * seconds: a PD controller (reaction wheel, capped at torque_max and a max
 * angular rate) drives att_fwd toward the resolved target and damps residual
 * spin.  Call once per game frame BEFORE integrating. */
bool system_attitude_resolve(const System *s, const ShipState *sh, vec3 *out);
void system_update_attitude(System *s, double dt);

/* Give a fresh ship a sane attitude (nose along `fwd`, default roll). */
void system_set_attitude(System *s, int ship_idx, vec3 fwd, vec3 up);

/* Effective prediction step cap.  The live sim keeps the global h_max
 * (LEO-stability cap), but a *prediction* of the ship's future can take much
 * larger steps once the ship is in a wide / escape orbit: the cap is scaled
 * with the ship's local orbital period, so LEO stays ~today's cap while an
 * interplanetary leg integrates in minutes instead of 315k steps per year.
 * Prediction copies (prediction.c) override icfg.h_max with this. */
double system_prediction_h_max(const System *s);

/* Same cap evaluated at the arbitrary point q (nearest massive body): used by
 * predictions to re-derive the step cap along the ship's path. */
double system_local_h_max(const System *s, vec3 q);

/* Gravitational acceleration (m/s^2) at the world-space point p, ignoring
 * ships (the ship accelerates the world but is not accelerated by itself).
 * Used for the HUD TWR readout and the live burn-direction steering. */
vec3 system_gravity_at(const System *s, vec3 p);

/* Gravitational parameter (m^3/s^2) of `body`: the configured gm override when
 * set (the cfg's precise value), else G * mass.  All gravity calculations use
 * this so the cfg's GM always wins. */
double system_body_mu(const System *s, int body);

/* Spherical-harmonic acceleration of `body`'s gravity field at world point p,
 * evaluated at sim time t (the field rides the body's rotating frame).  Zero
 * when the body has no model. */
vec3 system_harmonic_at(const System *s, int body, vec3 p, double t);

/* Same, with the source body's position at time t given explicitly (SPK
 * ephemeris query): use this from integrators, where bodies[j].pos is only
 * refreshed at the end of the integration and is therefore wrong as the
 * field centre during a long warp. */
vec3 system_harmonic_at_center(const System *s, int body, vec3 centre, vec3 p,
                               double t);

#endif
