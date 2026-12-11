#include "core_internal.h"

double pc_atmo_rho(const pc_body_desc *b, double alt) {
    if (!b || b->atmo_density <= 0.0) return 0.0;
    double H = b->atmo_scale_h > 0.0 ? b->atmo_scale_h : PC_ATMO_SCALE_H_DEFAULT;
    if (alt < 0.0) alt = 0.0;
    return b->atmo_density * exp(-alt / H);
}

pc_vec3 pc_drag_accel(const pc_world *w, pc_vec3 pos, pc_vec3 vel,
                      const pc_vec3 *p, const pc_vec3 *v) {
    pc_vec3 zero = pcv3(0, 0, 0);
    if (!w || !p || !v) return zero;
    int32_t ship = w->ship_body;
    const pc_body_desc *sd = &w->bodies[ship];
    if (!(sd->mass > 0.0)) return zero;

    int nb = -1;
    double nd = 1e300;
    for (int32_t j = 0; j < w->n_bodies; j++) {
        if (j == ship || w->bodies[j].type == PC_BODY_SHIP) continue;
        double d = pcv_dist(pos, p[j]);
        if (d < nd) {
            nd = d;
            nb = (int)j;
        }
    }
    if (nb < 0) return zero;
    const pc_body_desc *cb = &w->bodies[nb];
    if (cb->atmo_density <= 0.0) return zero;
    double alt = nd - cb->radius;
    if (alt < 0.0) alt = 0.0;
    double rho = pc_atmo_rho(cb, alt);
    if (rho <= 0.0) return zero;

    pc_vec3 vrel = pcv_sub(vel, v[nb]);
    double vmag = pcv_len(vrel);
    if (vmag < 1e-9) return zero;
    double cd = sd->drag_cd > 0.0 ? sd->drag_cd : PC_DRAG_CD_DEFAULT;
    double A = M_PI * sd->radius * sd->radius;
    double F = 0.5 * rho * cd * A * vmag * vmag / sd->mass; /* acceleration */
    return pcv_scale(vrel, -F / vmag);
}
