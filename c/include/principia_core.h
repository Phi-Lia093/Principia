/* principia_core.h - v2 C11 kernel ABI (M1).
 *
 * Pure numerics: no I/O, no strings on the hot path, no callbacks.  The Rust
 * side (crates/ephem + crates/core) parses SPK files, maps them and fills the
 * descriptor tables below; the kernel only evaluates.
 *
 * Single ship: `pc_world_desc.ship_body` names the one BODY_SHIP entry; the
 * integrator state is that body only.  Every other body is ephemeris-driven
 * (D006: no numerical fallback).
 *
 * Conventions: SI units, HCI/ICRF positions in metres, sim seconds since
 * `epoch_jd`.  SPK queries use TDB seconds past J2000.
 */
#ifndef PRINCIPIA_CORE_H
#define PRINCIPIA_CORE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PC_ABI_VERSION 1
#define PC_GRAV_COEF_MAX 600
#define PC_MAX_EVENTS 8

typedef enum {
    PC_OK = 0,
    PC_ERR_ARGUMENT = 1,
    PC_ERR_EPHEMERIS = 2,
    PC_ERR_STATE = 3,
    PC_ERR_NOMEM = 4,
    PC_ERR_INTERNAL = 5,
    PC_ERR_MAX_STEPS = 6
} pc_status;

typedef struct {
    int32_t code;       /* pc_status */
    char message[256];
} pc_error;

typedef enum {
    PC_BODY_PLANET = 0,
    PC_BODY_STAR = 1,
    PC_BODY_SHIP = 2
} pc_body_type;

typedef struct {
    int32_t naif;          /* SPK target id, >= 0 for ephemeris bodies */
    int32_t type;          /* pc_body_type */
    double mass;           /* kg (ship wet mass) */
    double gm;             /* m^3/s^2; 0 = use G * mass */
    double radius;         /* m (sphere) */
    double atmo_density;   /* kg/m^3 at the surface; <= 0 = airless */
    double atmo_scale_h;   /* m; <= 0 = default 8500 */
    double drag_cd;        /* ship drag coefficient; <= 0 = default 0.4 */
    double max_skin_temp;  /* ship lethal skin temperature, K; <= 0 = default */
    int32_t grav;          /* index into pc_world_desc.gravs, -1 = point mass */
} pc_body_desc;

typedef struct {
    int32_t nmax;          /* max degree (>= 2) */
    double ref_radius;     /* m */
    double pole[3];        /* unit rotation axis, ICRF/equatorial */
    double w0;             /* prime-meridian angle at ref_epoch_s, rad */
    double spin;           /* rad/s (negative = retrograde) */
    double ref_epoch_s;    /* s from J2000 */
    double C[PC_GRAV_COEF_MAX];
    double S[PC_GRAV_COEF_MAX];
} pc_grav_desc;

typedef struct {
    int32_t naif;          /* segment target */
    int32_t center;        /* segment center (0 = solar-system barycenter) */
    int32_t type;          /* SPK type: 2 (position) or 3 (position+velocity) */
    int32_t le;            /* 1 = LTL-IEEE coefficients, 0 = BIG-IEEE */
    double t0;             /* segment coverage start, TDB s past J2000 */
    double t1;             /* segment coverage end */
    double init;           /* first record epoch */
    double intlen;         /* record length, s */
    int32_t nrec;          /* record count */
    int32_t rsize;         /* doubles per record */
    int32_t ncoef;         /* Chebyshev coefficients per component */
    const uint8_t *base;   /* first coefficient record (file offset (start-1)*8) */
} pc_ephem_seg;

typedef struct {
    int32_t naif;
    int32_t first_seg;     /* index into pc_world_desc.segs */
    int32_t seg_count;
} pc_naif_map;

typedef struct {
    double rtol, atol_pos, atol_vel, h_initial, h_max;
    int32_t max_steps;
    int32_t h_max_local;       /* predictions: derive cap from the local orbit */
    int32_t h_max_local_live;  /* live sim: same, when enabled */
} pc_integrator_cfg;

typedef struct {
    const pc_body_desc *bodies;
    int32_t n_bodies;
    int32_t ship_body;         /* index of the single BODY_SHIP */
    const pc_grav_desc *gravs;
    int32_t n_gravs;
    const pc_ephem_seg *segs;
    int32_t n_segs;
    const pc_naif_map *naifs;  /* sorted by naif */
    int32_t n_naifs;
    double G;
    double epoch_jd;           /* sim t=0 */
    pc_integrator_cfg icfg;
} pc_world_desc;

typedef struct {
    double t;                  /* sim seconds */
    double pos[3];             /* m, HCI */
    double vel[3];             /* m/s, HCI */
    double skin_temp;          /* K */
    double dv_used;            /* m/s delivered by the engine */
} pc_ship_state;

typedef enum {
    PC_EVENT_IMPACT = 1,
    PC_EVENT_OVERHEAT = 2,
    PC_EVENT_DV_REACHED = 3   /* thrust target delivered */
} pc_event_type;

typedef struct {
    int32_t type;              /* pc_event_type */
    double t;                  /* event sim time */
    int32_t body;              /* impact body index, or -1 */
    double pos[3];             /* ship position at the event */
} pc_event;

typedef struct pc_world pc_world;
typedef struct pc_sim pc_sim;

/* ---- introspection ----------------------------------------------------- */
const char *pc_version(void);
int32_t pc_abi_version(void);

/* ---- world ------------------------------------------------------------- */
/* Copies the descriptor tables (strings are not involved); the ephemeris
 * `base` pointers must stay valid until pc_world_destroy. */
pc_world *pc_world_create(const pc_world_desc *desc, pc_error *err);
void pc_world_destroy(pc_world *w);
int32_t pc_world_body_count(const pc_world *w);
int32_t pc_world_ship_body(const pc_world *w);
double pc_world_body_mu(const pc_world *w, int32_t body);
/* HCI state of an ephemeris body at sim time t (test / frame helpers). */
pc_status pc_world_body_state(const pc_world *w, int32_t body, double t,
                              double pos[3], double vel[3], pc_error *err);

/* ---- simulation -------------------------------------------------------- */
pc_sim *pc_sim_create(const pc_world *w, pc_error *err);
pc_sim *pc_sim_clone(const pc_sim *s);
void pc_sim_destroy(pc_sim *s);

void pc_sim_set_state(pc_sim *s, const pc_ship_state *st);
void pc_sim_get_state(const pc_sim *s, pc_ship_state *out);
double pc_sim_time(const pc_sim *s);

/* Constant thrust for the NEXT steps: |a| along a unit `dir` (world frame).
 * `accel` in m/s^2; 0 disables thrust.  `dv_target` > 0 stops the burn
 * (PC_EVENT_DV_REACHED) once the delivered dv reaches it; 0 = no target. */
void pc_sim_set_thrust(pc_sim *s, const double dir[3], double accel,
                       double dv_target);
void pc_sim_set_thrust_off(pc_sim *s);

/* Use the prediction step cap (h_max_local) instead of the live rule. */
void pc_sim_set_prediction_mode(pc_sim *s, int32_t on);

/* Integrate from the current time to t_to.  On death the state is parked at
 * the event and the event is reported; `*n_events` may be > 1 only if the
 * caller passes several event slots.  Returns PC_ERR_MAX_STEPS if the step
 * budget is exhausted (state = last accepted step). */
pc_status pc_sim_step(pc_sim *s, double t_to, pc_event *events,
                      int32_t max_events, int32_t *n_events, pc_error *err);

#ifdef __cplusplus
}
#endif

#endif /* PRINCIPIA_CORE_H */
