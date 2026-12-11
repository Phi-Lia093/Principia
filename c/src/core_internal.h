#ifndef PC_CORE_INTERNAL_H
#define PC_CORE_INTERNAL_H

#include "principia_core.h"

#include <math.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ---- constants (ported from the v1 header; gameplay physics) ---------- */
#define PC_SHIP_SKIN_TEMP_START 293.15
#define PC_SHIP_SKIN_TEMP_MAX_DEFAULT 200000000.0
#define PC_HEAT_EQ_MAX_DELTA 4000.0
#define PC_HEAT_FLUX_REF 1.0e7
#define PC_HEAT_TAU 30.0
#define PC_ATMO_SCALE_H_DEFAULT 8500.0
#define PC_DRAG_CD_DEFAULT 0.4

typedef struct {
    double x, y, z;
} pc_vec3;

static inline pc_vec3 pcv3(double x, double y, double z) {
    pc_vec3 r = {x, y, z};
    return r;
}
static inline pc_vec3 pcv_add(pc_vec3 a, pc_vec3 b) { return pcv3(a.x + b.x, a.y + b.y, a.z + b.z); }
static inline pc_vec3 pcv_sub(pc_vec3 a, pc_vec3 b) { return pcv3(a.x - b.x, a.y - b.y, a.z - b.z); }
static inline pc_vec3 pcv_scale(pc_vec3 a, double s) { return pcv3(a.x * s, a.y * s, a.z * s); }
static inline double pcv_dot(pc_vec3 a, pc_vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
static inline pc_vec3 pcv_cross(pc_vec3 a, pc_vec3 b) {
    return pcv3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x);
}
static inline double pcv_len(pc_vec3 a) { return sqrt(pcv_dot(a, a)); }
static inline pc_vec3 pcv_norm(pc_vec3 a) {
    double l = pcv_len(a);
    return l > 1e-300 ? pcv_scale(a, 1.0 / l) : pcv3(1.0, 0.0, 0.0);
}
static inline double pcv_dist(pc_vec3 a, pc_vec3 b) { return pcv_len(pcv_sub(a, b)); }

struct pc_world {
    pc_body_desc *bodies;
    int32_t n_bodies;
    int32_t ship_body;
    pc_grav_desc *gravs;
    int32_t n_gravs;
    pc_ephem_seg *segs;
    int32_t n_segs;
    pc_naif_map *naifs;
    int32_t n_naifs;
    double G;
    double epoch_jd;
    pc_integrator_cfg icfg;
};

struct pc_sim {
    const pc_world *w;
    pc_ship_state st;

    /* Thrust command (constant direction, constant acceleration). */
    double thrust_dir[3];
    double thrust_accel;
    double thrust_dv_target; /* 0 = no target */
    double thrust_dv;        /* delivered since set_thrust */

    int32_t prediction_mode; /* use the prediction step cap */
    int32_t dead;            /* an event stopped the simulation */

    /* Per-body ephemeris state cache, refreshed at every accepted step (the
     * derivative stages reuse it unless the body is flagged "fresh"). */
    pc_vec3 *body_pos;
    pc_vec3 *body_vel;
    int32_t *hints; /* last-used segment per body, -1 = none */

    /* Per-stage source state scratch (reused every derivative call). */
    pc_vec3 *stage_pos;
    pc_vec3 *stage_vel;
    unsigned char *stage_fresh;
};

/* ---- ephemeris evaluation (ephem_eval.c) ------------------------------ */
double pc_sim_to_tdb(const pc_world *w, double sim_t);
int pc_ephem_state(const pc_world *w, int32_t naif, double tdb, int32_t *hint,
                   pc_vec3 *pos, pc_vec3 *vel);

/* ---- gravity (gravity.c) ---------------------------------------------- */
double pc_body_mu(const pc_world *w, int32_t body);
pc_vec3 pc_harmonic_accel(const pc_world *w, int32_t body, pc_vec3 centre,
                          pc_vec3 p, double sim_t);

/* ---- atmosphere (atmo.c) ---------------------------------------------- */
double pc_atmo_rho(const pc_body_desc *b, double alt);
/* Drag acceleration for the ship at (pos, vel); p/v are the body states at the
 * current stage.  Returns zero when no atmosphere applies. */
pc_vec3 pc_drag_accel(const pc_world *w, pc_vec3 pos, pc_vec3 vel,
                      const pc_vec3 *p, const pc_vec3 *v);

/* ---- integrator helpers (integrator.c) -------------------------------- */
double pc_local_h_max(const pc_sim *s, pc_vec3 q);
int pc_refresh_body_cache(pc_sim *s, double t, pc_error *err);

/* Fill `err` and return `code` (api.c). */
pc_status pc_fail(pc_error *err, pc_status code, const char *fmt, ...);

#endif /* PC_CORE_INTERNAL_H */
