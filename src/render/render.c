#include "render.h"

#include "apsides.h"
#include "lang.h"
#include "orbit.h"
#include "tex.h"
#include "ui.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* Trail colours: the ship's history (live past) is green, the unperturbed
 * prediction is pink, and the post-maneuver ("fire") prediction is white.
 * Other bodies keep their own colours (faint, for context). */
static const vec3 COL_TRAIL_HISTORY = {0.35, 0.90, 0.35};
static const vec3 COL_TRAIL_PREDICT = {0.95, 0.45, 0.75};
static const vec3 COL_TRAIL_FIRE    = {0.95, 0.95, 0.95};

/* Body-name labels: a body's label is drawn only when it is the root body
 * (the Sun) or it is at least this many pixels on screen from its parent's
 * projected position.  This culls the labels that would overlap (a moon
 * sitting a few pixels from its planet at system scale) and yields the zoom
 * bands: whole-system view = Sun only, system-level view = Sun + planets,
 * close-up = every label. */
#define LABEL_MIN_SEP_PX 48.0

/* ------------------------------------------------------------------ */
/* GPU-3D trail rendering.                                            */
/*                                                                   */
/* Trails are transformed to camera space on the CPU (the basis is    */
/* computed once per frame), decimated to ~1px screen spacing and     */
/* uploaded as GL line strips.  Depth, sorting and planet occlusion   */
/* are all done by the GPU depth buffer (logarithmic depth mapping).  */
/* ------------------------------------------------------------------ */

#define MAX_PROJ 917504   /* total trail vertices kept per frame */

/* World/frame -> camera space (right=x, up=y, forward=z from the eye). */
static void world_to_camera(const GLrCam *g, vec3 w,
                            double *cx, double *cy, double *cz) {
    double dx = w.x - g->ex, dy = w.y - g->ey, dz = w.z - g->ez;
    *cx = dx * g->rx + dy * g->ry + dz * g->rz;
    *cy = dx * g->ux + dy * g->uy + dz * g->uz;
    *cz = dx * g->fx + dy * g->fy + dz * g->fz;
}

/* Saturn's ring geometry: inner/outer radii as multiples of the planet radius
 * (C ring inner edge to A ring outer edge, ~1.24R .. 2.29R). */
#define RING_INNER 1.24f
#define RING_OUTER 2.29f

/* Body-fixed frame (world space) at sim time: z = rotation axis (pole, from
 * the gravity model, or ecliptic north by default), x/y span the equatorial
 * plane.  The texture's meridian is a free choice here (only relative spin
 * and the pole matter visually); with a gravity model the prime meridian is
 * w0 + spin*(t - ref_epoch_s) so the map rotates with the body. */
static void body_basis_world(const System *sys, int i,
                             double x[3], double y[3], double z[3]) {
    const GravityModel *gm = sys->bodies[i].def.grav;
    double k[3] = {0, 0, 1};   /* ecliptic north */
    if (gm && gm->nmax >= 2) {
        double klen = sqrt(gm->pole[0] * gm->pole[0] +
                           gm->pole[1] * gm->pole[1] +
                           gm->pole[2] * gm->pole[2]);
        if (klen > 1e-12) {
            k[0] = gm->pole[0] / klen;
            k[1] = gm->pole[1] / klen;
            k[2] = gm->pole[2] / klen;
        }
    }
    double t0[3] = {0, 0, 1};
    if (fabs(k[2]) > 0.9) { t0[0] = 1; t0[1] = 0; t0[2] = 0; }
    double n0[3] = {t0[1] * k[2] - t0[2] * k[1],
                    t0[2] * k[0] - t0[0] * k[2],
                    t0[0] * k[1] - t0[1] * k[0]};
    double nl = sqrt(n0[0] * n0[0] + n0[1] * n0[1] + n0[2] * n0[2]);
    if (nl < 1e-12) { n0[0] = 1; n0[1] = 0; n0[2] = 0; nl = 1; }
    n0[0] /= nl; n0[1] /= nl; n0[2] /= nl;
    double theta = 0.0;
    if (gm && gm->nmax >= 2)
        theta = gm->w0 + gm->spin * (sys->sim_time - gm->ref_epoch_s);
    double c = cos(theta), s = sin(theta);
    double kxn[3] = {k[1] * n0[2] - k[2] * n0[1],
                     k[2] * n0[0] - k[0] * n0[2],
                     k[0] * n0[1] - k[1] * n0[0]};
    x[0] = n0[0] * c + kxn[0] * s;   /* k x n0 is in-plane (n0 perpendicular k) */
    x[1] = n0[1] * c + kxn[1] * s;
    x[2] = n0[2] * c + kxn[2] * s;
    y[0] = k[1] * x[2] - k[2] * x[1];
    y[1] = k[2] * x[0] - k[0] * x[2];
    y[2] = k[0] * x[1] - k[1] * x[0];
    z[0] = k[0]; z[1] = k[1]; z[2] = k[2];
}

/* Camera-space normal -> body-fixed: M[i][j] = dot(bodyAxis_i, camAxis_j),
 * uploaded column-major (glUniformMatrix3fv, transpose = GL_FALSE). */
static void build_texmat(const GLrCam *g, const double x[3], const double y[3],
                         const double z[3], float m[9]) {
    m[0] = (float)(x[0] * g->rx + x[1] * g->ry + x[2] * g->rz);
    m[1] = (float)(y[0] * g->rx + y[1] * g->ry + y[2] * g->rz);
    m[2] = (float)(z[0] * g->rx + z[1] * g->ry + z[2] * g->rz);
    m[3] = (float)(x[0] * g->ux + x[1] * g->uy + x[2] * g->uz);
    m[4] = (float)(y[0] * g->ux + y[1] * g->uy + y[2] * g->uz);
    m[5] = (float)(z[0] * g->ux + z[1] * g->uy + z[2] * g->uz);
    m[6] = (float)(x[0] * g->fx + x[1] * g->fy + x[2] * g->fz);
    m[7] = (float)(y[0] * g->fx + y[1] * g->fy + y[2] * g->fz);
    m[8] = (float)(z[0] * g->fx + z[1] * g->fy + z[2] * g->fz);
}

/* World-space direction -> camera space (no eye offset). */
static void dir_to_camera(const GLrCam *g, const double d[3], float out[3]) {
    out[0] = (float)(d[0] * g->rx + d[1] * g->ry + d[2] * g->rz);
    out[1] = (float)(d[0] * g->ux + d[1] * g->uy + d[2] * g->uz);
    out[2] = (float)(d[0] * g->fx + d[1] * g->fy + d[2] * g->fz);
}

/* Project one body's trail into camera-space line strips.  Only the time
 * window [t_min, t_max] (sim time) is projected - a long-horizon cache can
 * be far longer than the display window, and iterating all of it every frame
 * was the main warp-time fps cost.  Pass t_min/t_max <= 0 for no bound. */
/* Catmull-Rom interpolation of a polyline segment (p0,p1,p2,p3) at u in [0,1]. */
static vec3 catmull_rom(vec3 p0, vec3 p1, vec3 p2, vec3 p3, double u) {
    double u2 = u * u, u3 = u2 * u;
    vec3 o;
    o.x = 0.5 * ((2.0 * p1.x) + (-p0.x + p2.x) * u +
                 (2.0 * p0.x - 5.0 * p1.x + 4.0 * p2.x - p3.x) * u2 +
                 (-p0.x + 3.0 * p1.x - 3.0 * p2.x + p3.x) * u3);
    o.y = 0.5 * ((2.0 * p1.y) + (-p0.y + p2.y) * u +
                 (2.0 * p0.y - 5.0 * p1.y + 4.0 * p2.y - p3.y) * u2 +
                 (-p0.y + 3.0 * p1.y - 3.0 * p2.y + p3.y) * u3);
    o.z = 0.5 * ((2.0 * p1.z) + (-p0.z + p2.z) * u +
                 (2.0 * p0.z - 5.0 * p1.z + 4.0 * p2.z - p3.z) * u2 +
                 (-p0.z + 3.0 * p1.z - 3.0 * p2.z + p3.z) * u3);
    return o;
}

/* Trails are recorded on a coarse adaptive grid (near samples ~100 s apart -
 * hundreds of km at LEO), so a zoomed-in prediction line renders as jagged
 * straight chords with a gap where the first sample is clipped by the display
 * window.  This emitter fixes both:
 *   - the strip starts at an INTERPOLATED position at t_min (the live sim
 *     time), so the line connects to the ship instead of starting at the
 *     first sample >= t_min;
 *   - every segment longer than ~8 px on screen is subdivided with a
 *     Catmull-Rom curve through its neighbours, so the orbit renders as a
 *     smooth arc at any zoom (frame-agnostic: it only uses the samples). */
static void emit_trail(GLRenderer *glr, const GLrCam *g, const FrameData *fd,
                       const Trail *src_trails, int body, vec3 col, int alpha,
                       double t_min, double t_max) {
    const Trail *tr = &src_trails[body];
    if (!tr || tr->count < 2) return;
    int stride = 1;
    while (tr->count / stride > 60000) stride *= 2;

    int i0 = t_min > 0.0 ? trail_lower_bound(tr, t_min) : 0;
    int i1 = t_max > 0.0 ? trail_upper_bound(tr, t_max) : tr->count;
    if (i1 < i0) i1 = i0;
    if (i1 - i0 < 2) return;

    float cr = (float)col.x, cg = (float)col.y, cb = (float)col.z;
    float ca = (float)alpha / 255.0f;
    double focal = g->focal, hw = g->winw / 2.0, hh = g->winh / 2.0;

    /* Pass 1: collect the kept points.  For each we remember the FRAME-space
     * position (kp, needed for Catmull-Rom curve fitting), its CAMERA-space
     * coordinates (kc, what the GL vertex buffer stores) and its screen
     * position (ks, for the 1-px culling and the segment-length threshold). */
    int kcap = (i1 - i0) / stride + 2;
    vec3 *kp = (vec3 *)malloc((size_t)kcap * sizeof(vec3));
    double *kc = (double *)malloc((size_t)kcap * 3 * sizeof(double));
    double *ks = (double *)malloc((size_t)kcap * 2 * sizeof(double));
    if (!kp || !kc || !ks) {
        free(kp);
        free(kc);
        free(ks);
        return;
    }
    double *kcz = kc, *kcx = kc + kcap, *kcy = kc + 2 * kcap;
    double *ksx = ks, *ksy = ks + kcap;
    int nk = 0;
    double lx = 1e30, ly = 1e30;

    #define PROJ_AT(fp, pcz, pcx, pcy, psx, psy)\
        do {\
            double dx = (fp).x - g->ex, dy = (fp).y - g->ey, dz = (fp).z - g->ez;\
            (pcz) = dx * g->fx + dy * g->fy + dz * g->fz;\
            (pcx) = dx * g->rx + dy * g->ry + dz * g->rz;\
            (pcy) = dx * g->ux + dy * g->uy + dz * g->uz;\
            if ((pcz) > 1e-6) {\
                (psx) = hw + ((pcx) / (pcz)) * focal;\
                (psy) = hh - ((pcy) / (pcz)) * focal;\
            }\
        } while (0)
#define KEEP(fp, cz, cx, cy, sx, sy)\
        do {\
            kp[nk] = (fp); kcz[nk] = (cz); kcx[nk] = (cx); kcy[nk] = (cy);\
            ksx[nk] = (sx); ksy[nk] = (sy); nk++;\
        } while (0)
    /* The strip starts at an interpolated position at t_min (the live sim
     * time), so it meets the ship. */
    if (t_min > 0.0) {
        vec3 sp;
        if (trail_position_at(tr, t_min, &sp)) {
            vec3 fp = frame_apply_time(fd, src_trails, sp, t_min);
            double cz = 0.0, cx = 0.0, cy = 0.0, sx = 0.0, sy = 0.0;
            PROJ_AT(fp, cz, cx, cy, sx, sy);
            if (cz > 1e-6 && nk < kcap) {
                KEEP(fp, cz, cx, cy, sx, sy);
                lx = sx; ly = sy;
            }
        }
    }
    for (int i = i0; i < i1; i += stride) {
        if (nk >= kcap) break;
        vec3 fp = frame_apply_trail(fd, src_trails, body, i);
        double cz = 0.0, cx = 0.0, cy = 0.0, sx = 0.0, sy = 0.0;
        PROJ_AT(fp, cz, cx, cy, sx, sy);
        if (cz <= 1e-6) {
            /* Behind the camera: remember it so the strip breaks. */
            KEEP(fp, -1.0, 0.0, 0.0, 0.0, 0.0);
            lx = 1e30; ly = 1e30;
            continue;
        }
        if (nk > 0 && kcz[nk - 1] > 1e-6 && fabs(sx - lx) < 1.0 &&
            fabs(sy - ly) < 1.0)
            continue;
        KEEP(fp, cz, cx, cy, sx, sy);
        lx = sx; ly = sy;
    }

    /* Pass 2: emit in camera space with Catmull-Rom subdivision of long
     * segments (the GL pipeline expects camera-space vertices; proj3 has no
     * camera translation). */
    int first = -1;
    #define EMIT_CAM(cz2, cx2, cy2)\
        do {\
            if (glr->n3 >= GLR_MAX_VERTS) break;\
            GLrVtx3 *v = &glr->cpu3[glr->n3];\
            v->x = (float)(cx2); v->y = (float)(cy2); v->z = (float)(cz2);\
            v->r = cr; v->g = cg; v->b = cb; v->a = ca;\
            if (first < 0) first = glr->n3;\
            glr->n3++;\
        } while (0)
    for (int j = 0; j < nk; j++) {
        if (kcz[j] <= 1e-6) {   /* behind the camera: break the strip */
            if (first >= 0 && glr->n3 - first >= 2)
                glr_line3_range(glr, first, glr->n3 - first);
            first = -1;
            continue;
        }
        if (j == 0) {
            EMIT_CAM(kcz[0], kcx[0], kcy[0]);
            continue;
        }
        double len = hypot(ksx[j] - ksx[j - 1], ksy[j] - ksy[j - 1]);
        if (len > 8.0 && j + 1 < nk && kcz[j + 1] > 1e-6) {
            vec3 p0 = (j >= 2 && kcz[j - 2] > 1e-6) ? kp[j - 2] : kp[j - 1];
            int nsub = (int)(len / 6.0);
            if (nsub > 24) nsub = 24;
            for (int s = 1; s <= nsub; s++) {
                vec3 q = catmull_rom(p0, kp[j - 1], kp[j], kp[j + 1],
                                     (double)s / (double)nsub);
                double qz = 0.0, qx = 0.0, qy = 0.0, qsx = 0.0, qsy = 0.0;
                PROJ_AT(q, qz, qx, qy, qsx, qsy);
                (void)qsx; (void)qsy;
                if (qz > 1e-6) EMIT_CAM(qz, qx, qy);
            }
        } else {
            EMIT_CAM(kcz[j], kcx[j], kcy[j]);
        }
    }
    if (first >= 0 && glr->n3 - first >= 2)
        glr_line3_range(glr, first, glr->n3 - first);
    #undef PROJ_AT
    #undef KEEP
    #undef EMIT_CAM
    free(kp);
    free(kc);
    free(ks);
}


/* ------------------------------------------------------------------ */
/* Occlusion: CPU-side analytic test, kept ONLY for the screen-space   */
/* overlay (labels, apsis markers, maneuver marker) so they disappear  */
/* behind planet disks.  The 3D scene itself is occluded by the GPU    */
/* depth buffer instead.                                               */
/* ------------------------------------------------------------------ */

#define MAX_OCCLUDERS 32

typedef struct {
    double sx, sy;      /* screen centre */
    double r_px;        /* projected disk radius (px) */
    double depth;       /* view depth of the centre (world units) */
    double world_r;     /* body radius (world units) */
} Occluder;

/* Collect bodies whose disk is visible on screen (>= 3 px) in the same
 * frame space the trails are drawn in. */
static void build_occluders(const Camera *cam, const FrameData *fd,
                            const System *sys, Occluder *out, int *n) {
    *n = 0;
    for (int i = 0; i < sys->count && *n < MAX_OCCLUDERS; i++) {
        vec3 fp = frame_apply(fd, sys, sys->bodies[i].pos);
        double depth;
        vec2 s = cam_project(cam, fp, &depth);
        if (depth <= 1e-6) continue;
        double r_px = cam_project_radius(cam, fp, sys->bodies[i].def.radius);
        if (r_px < 3.0) continue;
        out[*n].sx = s.x;
        out[*n].sy = s.y;
        out[*n].r_px = r_px;
        out[*n].depth = depth;
        out[*n].world_r = sys->bodies[i].def.radius;
        (*n)++;
    }
}

/* True when the projected point (s, depth) is hidden behind one of the
 * occluders.  The sphere's front surface at normalized disk offset rho is
 * z_front = depth - R*sqrt(1-rho^2) (R in the same world units as depth). */
static bool occluded(const Occluder *occ, int n_occ, vec2 s, double depth) {
    for (int j = 0; j < n_occ; j++) {
        double dx = s.x - occ[j].sx, dy = s.y - occ[j].sy;
        double r = occ[j].r_px;
        if (dx > r || dx < -r || dy > r || dy < -r) continue;   /* bbox reject */
        double rho2 = (dx * dx + dy * dy) / (r * r);
        if (rho2 > 1.0) continue;
        if (depth > occ[j].depth -
                        occ[j].world_r * sqrt(fmax(0.0, 1.0 - rho2)))
            return true;
    }
    return false;
}

/* Draw the maneuver marker at burn_pos with a small coloured 3-axis
 * indicator: the Frenet trihedron (T prograde / N / B) of the burn, drawn as
 * screen-space overlay segments in the Δv panel colours.  burn_pos lives in
 * HCI world space; in a non-HCI frame it is transformed using the frame
 * body's position at burn_time. */
/* Numbered map markers for every unexecuted plan node; the first (next) node
 * also carries the TNB burn-plot axes.  Anomalous nodes (the plan cannot
 * reach them) get a dim red ring. */
static void draw_maneuver(GLRenderer *glr, TTF_Font *font, const Camera *cam,
                          const Prediction *pred, const FrameData *fd,
                          const Occluder *occ, int n_occ) {
    if (!pred || pred->plan_n <= 0) return;
    int nm = pred->plan_n;
    for (int m = 0; m < nm; m++) {
        double depth;
        vec3 bp = frame_apply_time(fd, pred->unperturbed, pred->plan_pos[m],
                                   pred->plan_t[m]);
        vec2 s = cam_project(cam, bp, &depth);
        if (depth <= 1e-6) continue;
        if (n_occ > 0 && occluded(occ, n_occ, s, depth)) continue;  /* behind a planet */
        bool focus = (m == 0);
        if (pred->plan_anomalous[m])
            glr_ring2(glr, (float)s.x, (float)s.y, 8.0f, 0.7f, 0.4f, 0.4f, 1.0f);
        else if (focus)
            glr_ring2(glr, (float)s.x, (float)s.y, 8.0f, 0.3f, 1.0f, 0.6f, 1.0f);
        else
            glr_ring2(glr, (float)s.x, (float)s.y, 6.0f, 0.4f, 0.7f, 1.0f, 1.0f);
        if (font) {
            char num[16];
            snprintf(num, sizeof(num), "%d", m + 1);
            glr_text(glr, font, (int)s.x - 4, (int)s.y - 11,
                     (SDL_Color){240, 240, 240, 230}, "%s", num);
        }
        if (!focus) continue;

        /* TNB colours (neon yellow, aqua blue, purple pink) on the next node. */
        static const vec3 axis_col[3] = {
            {0.81f, 1.00f, 0.02f}, {0.01f, 0.85f, 0.91f}, {0.88f, 0.25f, 0.85f},
        };
        const double k = fmax(cam->dist * 0.2, 1.0e6);  /* probe length (world) */
        for (int i = 0; i < 3; i++) {
            if (v3_len(pred->dv_axes[i]) < 1e-6) continue;
            vec3 q = v3_add(pred->plan_pos[m], v3_scale(pred->dv_axes[i], k));
            vec3 fq = frame_apply_time(fd, pred->unperturbed, q, pred->plan_t[m]);
            double dq;
            vec2 sq = cam_project(cam, fq, &dq);
            if (n_occ > 0 && occluded(occ, n_occ, sq, dq)) continue;   /* axis in a planet */
            double dx = sq.x - s.x, dy = sq.y - s.y;
            double mm = sqrt(dx * dx + dy * dy);
            if (mm < 1e-3) continue;
            const double L = 16.0;                    /* fixed screen length */
            double ex = s.x + dx / mm * L, ey = s.y + dy / mm * L;
            float ar = (float)axis_col[i].x, ag = (float)axis_col[i].y, ab = (float)axis_col[i].z;
            glr_line2(glr, (float)s.x, (float)s.y, (float)ex, (float)ey, ar, ag, ab, 1.0f);
            /* Tiny arrowhead so the sign of each axis reads. */
            double px = -dy / mm, py = dx / mm;
            glr_line2(glr, (float)ex, (float)ey,
                      (float)(ex - dx / mm * 4 + px * 3),
                      (float)(ey - dy / mm * 4 + py * 3), ar, ag, ab, 1.0f);
            glr_line2(glr, (float)ex, (float)ey,
                      (float)(ex - dx / mm * 4 - px * 3),
                      (float)(ey - dy / mm * 4 - py * 3), ar, ag, ab, 1.0f);
        }
    }
}

void format_time(double t, char *buf, size_t n) {
    if (t < 0) t = 0;
    int days = (int)(t / 86400.0);
    double rem = t - days * 86400.0;
    int h = (int)(rem / 3600.0);
    rem -= h * 3600.0;
    int m = (int)(rem / 60.0);
    rem -= m * 60.0;
    int s = (int)(rem + 0.5);
    if (s == 60) { s = 0; m++; }
    if (m == 60) { m = 0; h++; }
    if (h == 24) { h = 0; days++; }
    snprintf(buf, n, T("fmt_clock"), days, h, m, s);
}

/* Minimal HUD: the sim-time clock in the top-left corner, with the animated
 * time-warp rate ("×100000") underneath, the ACTIVE ship's engine block
 * (thrust / mass / TWR / cumulative Δv used), and (for engine ships) a
 * flashing BURN indicator.  The rate is always shown (×0 = frozen, gold while
 * time is flowing) so the warp controls always give visual feedback. */

/* Ship status block: the current frame's centred speeds (xCI inertial, xCxF
 * rotating-surface), engine readouts + the cumulative delta-v actually used
 * (the propellant is unlimited, so this is the fuel gauge's replacement) +
 * the radar altitude + the atmospheric skin temperature.  Returns the next
 * free y. */
static const char *fmt_hud_dist(double m);
static void format_speed(double v, char *buf, size_t n);
/* HUD readout blocks.
 *
 * Top-left corner:  T+ clock, below it the calendar date (yyyy-mm-dd hh:mm:ss,
 * converted from epoch_jd + sim_time) and the warp rate.
 *
 * Bottom-left, above the 3-axis RCS gizmo: the osculating Ap / Pe / inclination
 * and the two centred speeds (xCI inertial, xCxF rotating surface).
 *
 * Bottom-right corner: a VERTICAL throttle column bar + percentage, with the
 * cumulative delta-v used, engine thrust (kN) and skin temperature above it.
 */
static const char *fmt_hud_dist(double m);
static void format_speed(double v, char *buf, size_t n);

/* The bottom-right engine block: cumulative delta-v used, engine thrust,
 * skin temperature and a vertical throttle column with its percentage. */
static void draw_hud_engine_block(GLRenderer *glr, const Renderer *r,
                                  const System *sys, const ShipState *sh) {
    double thrust, isp, dry, fuel;
    if (!system_ship_engine(sys, &thrust, &isp, &dry, &fuel, NULL)) return;
    int x = r->winw - 200, y = r->winh - 130;   /* column top */
    /* dv used */
    glr_text(glr, r->font, x, y - 58, (SDL_Color){0x9A, 0xD4, 0xF2, 255},
             T("hud_dv_used"), sh->dv_used);
    /* engine thrust (kN) */
    glr_text(glr, r->font, x, y - 40, (SDL_Color){170, 210, 170, 255},
             T("hud_engine_kn"), thrust / 1e3);
    /* skin temperature with heat colour */
    double tmax = system_ship_max_skin_temp(sys, sh);
    if (tmax > 0.0) {
        double ratio = sh->skin_temp / tmax;
        SDL_Color tc = ratio < 0.5
                           ? (SDL_Color){0x9A, 0xD4, 0xF2, 255}
                           : ratio < 0.8
                                 ? (SDL_Color){0xF5, 0xC2, 0x42, 255}
                                 : (SDL_Color){0xFF, 0x5A, 0x5A, 255};
        glr_text(glr, r->font, x, y - 22, tc, T("hud_temp"), sh->skin_temp);
        if (ratio >= 0.8 && (SDL_GetTicks() / 250) % 2 == 0)
            glr_text(glr, r->font, x, y - 6,
                     (SDL_Color){0xFF, 0x3B, 0x3B, 255}, T("hud_overheat"));
    }
    /* Vertical throttle column + number (Z full / X cut / Shift+Ctrl +-5%). */
    const float bh = 84.0f, bw = 14.0f;
    float thr = (float)(sh->throttle > 0.0 ? sh->throttle : 0.0);
    if (thr > 1.0f) thr = 1.0f;
    glr_rect2(glr, (float)x, (float)y, bw, bh, 0.10f, 0.12f, 0.15f, 1.0f);
    if (thr > 0.0f)
        glr_rect2(glr, (float)x, (float)(y + bh * (1.0f - thr)), bw,
                  bh * thr, 0.96f, 0.62f, 0.25f, 1.0f);
    char tb[24];
    snprintf(tb, sizeof(tb), "%d%%", (int)lround(sh->throttle * 100.0));
    glr_text(glr, r->font, x + (int)bw + 6, y + (int)(bh / 2) - 8,
             (SDL_Color){0xFF, 0xD4, 0x7E, 255}, "%s", tb);
    /* MAIN / RCS mode indicator pills directly under the column:
     * FIRE mode = main engine armed, RCS mode = fine-tune thrusters.
     * The active pill is highlighted; it brightens further while the
     * respective thrust is actually being applied. */
    const char *fire_lbl = T("hud_mode_fire");
    const char *rcs_lbl = T("hud_mode_rcs");
    int fw = 0, rw = 0, fh = 0, rh = 0;
    if (r->font) {
        if (fire_lbl) TTF_SizeUTF8(r->font, fire_lbl, &fw, &fh);
        if (rcs_lbl) TTF_SizeUTF8(r->font, rcs_lbl, &rw, &rh);
    }
    if (fw < 4) fw = 78;   /* fallback if the font is missing */
    if (rw < 4) rw = 72;
    const int ph = 22, py = y + (int)bh + 10;
    bool fire_on = !sh->rcs_mode;
    bool rcs_on = sh->rcs_mode;
    bool fire_burn = fire_on && sh->throttle > 0.0;
    bool any_rcs = false;
    for (int i = 0; i < 6; i++)
        if (sh->rcs_key[i]) any_rcs = true;
    bool rcs_burn = rcs_on && any_rcs;
    /* FIRE pill */
    {
        int px = x, pw = fw + 16;
        float br = fire_on ? 0.22f : 0.12f;
        float bg = fire_on ? 0.48f : 0.14f;
        float bb = fire_on ? 0.26f : 0.17f;
        if (fire_burn) { br = 0.30f; bg = 0.62f; bb = 0.32f; }
        glr_rect2(glr, (float)px, (float)py, (float)pw, (float)ph,
                  br, bg, bb, 1.0f);
        SDL_Color c = fire_on ? (SDL_Color){0xC8, 0xFF, 0xD4, 255}
                              : (SDL_Color){0x78, 0x84, 0x7C, 255};
        glr_text(glr, r->font, px + 8, py + (ph - (fh ? fh : 14)) / 2,
                 c, "%s", fire_lbl ? fire_lbl : "");
    }
    /* RCS pill */
    {
        int px = x + fw + 16 + 6, pw = rw + 16;
        float br = rcs_on ? 0.45f : 0.12f;
        float bg = rcs_on ? 0.34f : 0.14f;
        float bb = rcs_on ? 0.14f : 0.17f;
        if (rcs_burn) { br = 0.62f; bg = 0.48f; bb = 0.18f; }
        glr_rect2(glr, (float)px, (float)py, (float)pw, (float)ph,
                  br, bg, bb, 1.0f);
        SDL_Color c = rcs_on ? (SDL_Color){0xFF, 0xE0, 0xB0, 255}
                             : (SDL_Color){0x84, 0x7C, 0x74, 255};
        glr_text(glr, r->font, px + 8, py + (ph - (rh ? rh : 14)) / 2,
                 c, "%s", rcs_lbl ? rcs_lbl : "");
    }
}

/* Bottom-left block, just above the 3-axis RCS gizmo: Ap / Pe / inclination
 * and the centred xCI / xCxF speeds. */
static void draw_hud_orbit_block(GLRenderer *glr, const Renderer *r,
                                 const System *sys, const ShipState *sh,
                                 const Frame *frame) {
    int x = 12;
    int y = r->winh - 72 - 26 - 5 * 18;   /* above the gizmo (L=26) */
    int si = sh->body;
    /* Osculating Ap / Pe / inclination vs the ship's parent. */
    int parent = frame_find_parent(sys, si);
    if (parent >= 0) {
        vec3 rel = v3_sub(sys->bodies[si].pos, sys->bodies[parent].pos);
        vec3 v = v3_sub(sys->bodies[si].vel, sys->bodies[parent].vel);
        double mu = system_body_mu(sys, parent) + system_body_mu(sys, si);
        OrbitElements el;
        orbit_elements(rel, v, mu, &el);
        if (el.valid) {
            double ap_alt = el.r_a > 0.0 ? el.r_a - sys->bodies[parent].def.radius
                                         : -1.0;
            double pe_alt = el.r_p - sys->bodies[parent].def.radius;
            if (ap_alt > 0.0)
                glr_text(glr, r->font, x, y, (SDL_Color){0xCF, 0xFF, 0x04, 255},
                         T("hud_ap"), fmt_hud_dist(ap_alt));
            glr_text(glr, r->font, x, y + 18, (SDL_Color){0x02, 0xD8, 0xE9, 255},
                     T("hud_pe"), fmt_hud_dist(pe_alt));
            glr_text(glr, r->font, x, y + 36,
                     (SDL_Color){0xE0, 0xB0, 0xFF, 255}, T("hud_inc"),
                     el.inc * 180.0 / 3.14159265358979323846);
        }
    }
    /* xCI / xCxF speeds (relative to the frame centre body). */
    double ci_ms = -1.0, fix_ms = -1.0;
    if (frame && frame_ship_speeds(sys, frame, si, &ci_ms, &fix_ms)) {
        int c = frame_center_body(frame, sys);
        const char *cname = (c >= 0 && c < sys->count)
                                ? sys->bodies[c].def.name : "?";
        char sb[32];
        format_speed(ci_ms, sb, sizeof(sb));
        glr_text(glr, r->font, x, y + 54, (SDL_Color){0x9A, 0xD4, 0xF2, 255},
                 T("hud_vel_ci"), cname, sb);
        format_speed(fix_ms, sb, sizeof(sb));
        glr_text(glr, r->font, x, y + 72, (SDL_Color){0x8A, 0xE6, 0x9A, 255},
                 T("hud_vel_fix"), cname, sb);
    }
}

/* Top-left: the T+ clock, the calendar date underneath, then the warp rate. */
static void draw_rcs_gizmo(GLRenderer *glr, const Renderer *r,
                           const System *sys, const Camera *cam,
                           const ShipState *sh);
static void draw_clock(GLRenderer *glr, const Renderer *r, const System *sys,
                       double warp_rate, const Frame *frame,
                       const Camera *cam) {
    char buf[64];
    format_time(sys->sim_time, buf, sizeof(buf));
    glr_text(glr, r->font, 12, 12, (SDL_Color){210, 220, 230, 255}, "%s", buf);
    /* Calendar date: epoch_jd + sim_time -> civil (yyyy-mm-dd hh:mm:ss). */
    {
        double jd = sys->epoch_jd + sys->sim_time / 86400.0;
        int y = 0, mo = 0, d = 0, hh = 0, mi = 0, ss = 0;
        calendar_from_jd(jd, &y, &mo, &d, &hh, &mi, &ss);
        char db[40];
        snprintf(db, sizeof(db), "%04d-%02d-%02d %02d:%02d:%02d",
                 y, mo, d, hh, mi, ss);
        glr_text(glr, r->font, 12, 32, (SDL_Color){150, 160, 170, 255}, "%s", db);
    }
    char rb[64];
    SDL_Color rc = warp_rate > 0.0 ? (SDL_Color){0xF5, 0xC2, 0x42, 255}
                                   : (SDL_Color){150, 160, 170, 255};
    snprintf(rb, sizeof(rb), warp_rate > 0.0 ? "\xC3\x97%.0f" : "\xC3\x97 0",
             warp_rate);
    glr_text(glr, r->font, 12, 54, rc, "%s", rb);
    /* ACTIVE ship blocks: orbit readouts + speeds above the gizmo, engine
     * block + throttle column bottom-right. */
    int si = system_ship_index(sys);
    const ShipState *sh = system_active_ship_c(sys);
    if (si >= 0 && sh) {
        draw_hud_orbit_block(glr, r, sys, sh, frame);
        draw_hud_engine_block(glr, r, sys, sh);
        /* 3-axis RCS model at the bottom-left corner. */
        if (cam) draw_rcs_gizmo(glr, r, sys, cam, sh);
    }
}

/* Fine-tune RCS indicator: a small 3-axis model of the ship's LOCAL ORBITAL
 * frame (prograde / normal / radial-out, projected to the screen with the
 * camera basis) with a light at each of the six direction tips.  A light
 * flashes RED at 1 Hz while that RCS thruster direction is firing; opposite
 * keys (W+S, A+D, Shift+Ctrl) cancel the NET thrust to zero but keep BOTH
 * lights flashing.  Drawn at the bottom-left corner of the window. */
static void draw_rcs_gizmo(GLRenderer *glr, const Renderer *r,
                           const System *sys, const Camera *cam,
                           const ShipState *sh) {
    const int cx = 70, cy = r->winh - 72;
    const float L = 26.0f;      /* axis length, px */
    vec3 right, up, fwd;
    cam_basis(cam, &right, &up, &fwd);

    /* Local orbital basis of the body the ship currently orbits (the same
     * frame the RCS thrusters push in): prograde = velocity tangent, radial =
     * outward from the parent, normal = r × v. */
    vec3 vhat = v3(0, 0, 1), rhat = v3(1, 0, 0), hhat = v3(0, 1, 0);
    int par = system_find_parent(sys, sh->body);
    if (par >= 0 && par < sys->count && par != sh->body) {
        vec3 rr = v3_sub(sys->bodies[sh->body].pos, sys->bodies[par].pos);
        vec3 vv = v3_sub(sys->bodies[sh->body].vel, sys->bodies[par].vel);
        if (v3_len(rr) > 1e-9) rhat = v3_norm(rr);
        if (v3_len(vv) > 1e-9) vhat = v3_norm(vv);
        vec3 h = v3_cross(rr, vv);
        if (v3_len(h) > 1e-9) hhat = v3_norm(h);
    }

    /* The six tips: +pro/-pro (W/S), -normal/+normal (A/D), +radial/-radial
     * (Shift/Ctrl).  rcs_key indexes: 0=+pro, 1=-pro, 2=-normal, 3=+normal,
     * 4=+radial, 5=-radial. */
    static const struct { int key; const char *lbl; float lx, ly; } tip[6] = {
        { 0, "P",  5, -6 }, { 1, "R", -5, -6 },
        { 2, "n", -5, -6 }, { 3, "N",  5, -6 },
        { 4, "U",  5, -6 }, { 5, "D", -5, -6 },
    };
    vec3 orb[6] = { vhat, v3_neg(vhat), v3_neg(hhat), hhat, rhat, v3_neg(rhat) };
    /* Axis base colors (positive / negative). */
    const float col[3][2][3] = {
        { {0.45f, 0.65f, 1.00f}, {0.19f, 0.27f, 0.42f} },   /* prograde */
        { {1.00f, 0.40f, 0.40f}, {0.42f, 0.17f, 0.17f} },   /* normal */
        { {0.40f, 1.00f, 0.50f}, {0.17f, 0.42f, 0.21f} },   /* radial */
    };
    const int axis_of[6] = { 0, 0, 1, 1, 2, 2 };

    /* The 1 Hz flash phase (0.5 s on / 0.5 s off). */
    bool flash_on = (SDL_GetTicks() / 500) % 2 == 0;

    for (int i = 0; i < 6; i++) {
        /* Orthographic projection of the orbital-axis direction. */
        float dx = (float)v3_dot(orb[i], right) * L;
        float dy = -(float)v3_dot(orb[i], up) * L;
        float tx = (float)cx + dx, ty = (float)cy + dy;
        const float *c = col[axis_of[i]][i == 0 || i == 3 || i == 4 ? 0 : 1];
        glr_line2(glr, (float)cx, (float)cy, tx, ty, c[0], c[1], c[2], 1.0f);
        /* The tip light: dim grey idle, red flashing while that direction's
         * RCS thruster is firing. */
        bool firing = sh->rcs_mode && sh->rcs_key[tip[i].key];
        if (firing && flash_on) {
            glr_rect2(glr, tx - 4, ty - 4, 9, 9, 1.0f, 0.15f, 0.15f, 1.0f);
            glr_ring2(glr, tx, ty, 6.5f, 1.0f, 0.25f, 0.25f, 1.0f);
        } else if (firing) {
            glr_rect2(glr, tx - 4, ty - 4, 9, 9, 0.45f, 0.10f, 0.10f, 1.0f);
        } else {
            glr_ring2(glr, tx, ty, 4.5f, 0.32f, 0.32f, 0.32f, 1.0f);
        }
        glr_text(glr, r->font, (int)tx + (int)tip[i].lx, (int)ty + (int)tip[i].ly,
                 (SDL_Color){190, 200, 210, 220}, "%s", tip[i].lbl);
    }
}

/* Compact distance for the HUD readout (m -> km / Mm / Gm). */
static const char *fmt_hud_dist(double m) {
    static char buf[32];
    if (m >= 1e9)       snprintf(buf, sizeof(buf), T("unit_hud_gm"), m / 1e9);
    else if (m >= 1e6)  snprintf(buf, sizeof(buf), T("unit_hud_mm"), m / 1e6);
    else                snprintf(buf, sizeof(buf), T("unit_hud_km"), m / 1e3);
    return buf;
}


/* ------------------------------------------------------------------ */
/* Ap/Pe markers: local extrema of the ship's distance to the frame's  */
/* center body, with a hover tooltip (altitude, time, relative speed). */
/* ------------------------------------------------------------------ */

/* Text with a dark backing so it stays readable over the scene. */
static void draw_label(GLRenderer *glr, TTF_Font *font, int x, int y,
                       SDL_Color tc, const char *fmt, ...) {
    if (!font) return;
    char buf[256];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof(buf), fmt, ap);
    va_end(ap);
    int w = 0, h = 0;
    if (TTF_SizeUTF8(font, buf, &w, &h) != 0) return;
    glr_rect2(glr, (float)(x - 3), (float)(y - 1), (float)(w + 6), (float)(h + 2),
              8.0f / 255.0f, 12.0f / 255.0f, 16.0f / 255.0f, 190.0f / 255.0f);
    glr_text(glr, font, x, y, tc, "%s", buf);
}

static void format_distance(double d, char *buf, size_t n) {
    if (d >= 1e9) snprintf(buf, n, T("unit_gm"), d / 1e9);
    else if (d >= 1e6) snprintf(buf, n, T("unit_mm"), d / 1e6);
    else if (d >= 1e3) snprintf(buf, n, T("unit_km"), d / 1e3);
    else snprintf(buf, n, T("unit_m"), d);
}

static void format_speed(double v, char *buf, size_t n) {
    if (v >= 1e3) snprintf(buf, n, T("unit_kms"), v / 1e3);
    else snprintf(buf, n, T("unit_ms_speed"), v);
}

/* Delta from now, e.g. "+1d 02:13:04" (a relative time, not the T+ clock). */
static void format_rel_time(double dt, char *buf, size_t n) {
    bool neg = dt < 0.0;
    if (neg) dt = -dt;
    int days = (int)(dt / 86400.0);
    double rem = dt - days * 86400.0;
    int h = (int)(rem / 3600.0);
    rem -= h * 3600.0;
    int m = (int)(rem / 60.0);
    rem -= m * 60.0;
    int s = (int)(rem + 0.5);
    if (s == 60) { s = 0; m++; }
    if (m == 60) { m = 0; h++; }
    if (h == 24) { h = 0; days++; }
    snprintf(buf, n, T("fmt_rel_time"), neg ? "-" : "+", days, h, m, s);
}

/* Marker kinds shared by the apsis + node drawers below. */
enum { MARK_AP = 0, MARK_PE = 1, MARK_AN = 2, MARK_DN = 3 };

/* The right-clicked ("pinned") marker whose detail tooltip stays on screen
 * without hovering (see render_pin_marker / draw_apsides). */
static bool g_pin_active = false;
static int g_pin_kind = MARK_AP, g_pin_idx = 0;

void render_pin_marker(int kind, int idx) {
    if (g_pin_active && g_pin_kind == kind && g_pin_idx == idx) {
        g_pin_active = false;  /* right-clicking it again unpins */
    } else {
        g_pin_active = true;
        g_pin_kind = kind;
        g_pin_idx = idx;
    }
}

static void draw_marker(GLRenderer *glr, TTF_Font *font, vec2 s, int kind,
                        bool hot) {
    int x = (int)(s.x + 0.5), y = (int)(s.y + 0.5);
    SDL_Color c;
    if (kind == MARK_AN)
        c = hot ? (SDL_Color){255, 255, 255, 255}
                : (SDL_Color){0x9F, 0xF0, 0x7F, 255};  /* ascending: green */
    else if (kind == MARK_DN)
        c = hot ? (SDL_Color){255, 255, 255, 255}
                : (SDL_Color){0xF0, 0x8A, 0x6A, 255};  /* descending: red */
    else
        c = hot ? (SDL_Color){255, 255, 255, 255}
                : (SDL_Color){205, 215, 225, 255};
    float r = c.r / 255.0f, g = c.g / 255.0f, b = c.b / 255.0f;
    if (kind == MARK_AP || kind == MARK_PE) {
        /* small diamond at the apsis point */
        glr_line2(glr, (float)x, (float)(y - 5), (float)(x + 4), (float)y, r, g, b, 1.0f);
        glr_line2(glr, (float)(x + 4), (float)y, (float)x, (float)(y + 5), r, g, b, 1.0f);
        glr_line2(glr, (float)x, (float)(y + 5), (float)(x - 4), (float)y, r, g, b, 1.0f);
        glr_line2(glr, (float)(x - 4), (float)y, (float)x, (float)(y - 5), r, g, b, 1.0f);
    } else if (kind == MARK_AN) {
        /* upward triangle: the orbit climbs through the ecliptic */
        glr_line2(glr, (float)x, (float)(y - 5), (float)(x + 4), (float)(y + 3), r, g, b, 1.0f);
        glr_line2(glr, (float)(x + 4), (float)(y + 3), (float)(x - 4), (float)(y + 3), r, g, b, 1.0f);
        glr_line2(glr, (float)(x - 4), (float)(y + 3), (float)x, (float)(y - 5), r, g, b, 1.0f);
    } else {
        /* downward triangle: the orbit dives through the ecliptic */
        glr_line2(glr, (float)x, (float)(y + 5), (float)(x + 4), (float)(y - 3), r, g, b, 1.0f);
        glr_line2(glr, (float)(x + 4), (float)(y - 3), (float)(x - 4), (float)(y - 3), r, g, b, 1.0f);
        glr_line2(glr, (float)(x - 4), (float)(y - 3), (float)x, (float)(y + 5), r, g, b, 1.0f);
    }
    if (hot)                               /* hover highlight ring */
        glr_ring2(glr, (float)x, (float)y, 9.0f, 1.0f, 1.0f, 1.0f, 90.0f / 255.0f);
    const char *lbl = kind == MARK_AP ? T("lbl_ap")
                     : kind == MARK_PE ? T("lbl_pe")
                     : kind == MARK_AN ? T("lbl_an") : T("lbl_dn");
    draw_label(glr, font, x + 12, y - 9, c, "%s", lbl);
}

/* Predicted-impact X marker.  Drawn ONLY in a body-fixed (xCxF) frame: on the
 * rotating ground the impact point is stationary, so a marker on the surface
 * makes sense there (in inertial frames the ground slides under the line).
 * The point is transformed with the trail array's own frame data at the impact
 * trail index, so the rotating-frame position is exact (not the current-time
 * position). */
static void draw_impact_marker(GLRenderer *glr, TTF_Font *font,
                               const Camera *cam, const System *sys,
                               const Trail *tr, const FrameData *fd,
                               const TrailGroundHit *hit,
                               const Occluder *occ, int n_occ) {
    if (!hit || !hit->hit || hit->body < 0 || hit->body >= sys->count) return;
    int ship_i = system_ship_index(sys);
    if (ship_i < 0 || !tr || tr[ship_i].count < 2) return;
    int k = tr[ship_i].count - 1;                 /* the impact sample */
    if (k >= tr[hit->body].count) return;         /* index-aligned, safety */
    vec3 fp = frame_apply_trail(fd, tr, ship_i, k);
    double depth;
    vec2 s = cam_project(cam, fp, &depth);
    if (depth <= 1e-6) return;
    if (n_occ > 0 && occluded(occ, n_occ, s, depth)) return;   /* far side */
    int x = (int)(s.x + 0.5), y = (int)(s.y + 0.5);
    const float r = 1.0f, g = 0.25f, b = 0.25f;
    glr_line2(glr, (float)(x - 5), (float)(y - 5), (float)(x + 5), (float)(y + 5),
              r, g, b, 1.0f);
    glr_line2(glr, (float)(x + 5), (float)(y - 5), (float)(x - 5), (float)(y + 5),
              r, g, b, 1.0f);
    draw_label(glr, font, x + 9, y - 9, (SDL_Color){255, 90, 90, 255},
               "%s", T("lbl_impact"));
}

/* Shared marker tooltip box: title + lines, placed near the cursor and kept
 * inside the window. */
static void draw_tooltip_box(GLRenderer *glr, TTF_Font *font,
                             const char *const *lines, int n, int mx, int my,
                             int winw, int winh) {
    int w = 0, h = 4;
    int tw = 0, th = 0;
    for (int i = 0; i < n; i++) {
        if (TTF_SizeUTF8(font, lines[i], &tw, &th) != 0) tw = 0;
        if (tw > w) w = tw;
        h += (int)TTF_FontHeight(font);
    }
    w += 12;

    int x = mx + 18, y = my + 14;
    if (x + w > winw - 4) x = mx - w - 18;
    if (y + h > winh - 4) y = my - h - 14;
    if (x < 4) x = 4;
    if (y < 4) y = 4;

    glr_rect2(glr, (float)x, (float)y, (float)w, (float)h,
              12.0f / 255.0f, 16.0f / 255.0f, 22.0f / 255.0f, 235.0f / 255.0f);
    /* border */
    glr_line2(glr, (float)x, (float)y, (float)(x + w), (float)y,
              70.0f / 255.0f, 80.0f / 255.0f, 92.0f / 255.0f, 1.0f);
    glr_line2(glr, (float)(x + w), (float)y, (float)(x + w), (float)(y + h),
              70.0f / 255.0f, 80.0f / 255.0f, 92.0f / 255.0f, 1.0f);
    glr_line2(glr, (float)(x + w), (float)(y + h), (float)x, (float)(y + h),
              70.0f / 255.0f, 80.0f / 255.0f, 92.0f / 255.0f, 1.0f);
    glr_line2(glr, (float)x, (float)(y + h), (float)x, (float)y,
              70.0f / 255.0f, 80.0f / 255.0f, 92.0f / 255.0f, 1.0f);

    int ty = y + 4;
    for (int i = 0; i < n; i++) {
        SDL_Color c = i == 0 ? (SDL_Color){235, 240, 245, 255}
                             : (SDL_Color){180, 192, 204, 255};
        glr_text(glr, font, x + 6, ty, c, "%s", lines[i]);
        ty += (int)TTF_FontHeight(font);
    }
}

static void draw_apsis_tooltip(GLRenderer *glr, TTF_Font *font,
                               const System *sys, const Apsides *ap,
                               bool is_apo, int idx, int mx, int my,
                               int winw, int winh) {
    const Body *cb = &sys->bodies[ap->center_body];
    double r = is_apo ? ap->apo_r[idx] : ap->peri_r[idx];
    double t = is_apo ? ap->apo_t[idx] : ap->peri_t[idx];
    double sp = is_apo ? ap->apo_speed[idx] : ap->peri_speed[idx];
    double alt = r - cb->def.radius;
    if (alt < 0) alt = 0;

    char alt_s[64], t_s[64], v_s[64];
    format_distance(alt, alt_s, sizeof(alt_s));
    format_rel_time(t - ap->t_start, t_s, sizeof(t_s));
    format_speed(sp, v_s, sizeof(v_s));

    char title[96], l1[96], l2[96], l3[96];
    snprintf(title, sizeof(title), "%s \xc2\xb7 %s", T(is_apo ? "lbl_ap" : "lbl_pe"),
             cb->def.name);
    snprintf(l1, sizeof(l1), T("lbl_alt"), alt_s);
    snprintf(l2, sizeof(l2), T("lbl_rel_time"), t_s);
    snprintf(l3, sizeof(l3), T("lbl_speed"), v_s);
    const char *lines[4] = {title, l1, l2, l3};
    draw_tooltip_box(glr, font, lines, 4, mx, my, winw, winh);
}

static void draw_node_tooltip(GLRenderer *glr, TTF_Font *font, const System *sys,
                              const OrbitNodes *nd, bool is_an, int idx,
                              int mx, int my, int winw, int winh) {
    double t = is_an ? nd->an_t[idx] : nd->dn_t[idx];
    double ang = (is_an ? nd->an_angle[idx] : nd->dn_angle[idx]) * 180.0 / M_PI;
    double vn = is_an ? nd->an_vn[idx] : nd->dn_vn[idx];
    double t0 = (nd->arr[0].count > 0) ? nd->arr[0].t[0] : 0.0;
    char a_s[64], v_s[64], t_s[64], c_s[64];
    snprintf(a_s, sizeof(a_s), "%.1f\xc2\xb0", ang);
    snprintf(v_s, sizeof(v_s), T(fabs(vn) >= 1e3 ? "unit_kms" : "unit_ms_speed"),
             fabs(vn) >= 1e3 ? vn / 1e3 : vn);
    format_rel_time(t - t0, t_s, sizeof(t_s));
    format_time(t, c_s, sizeof(c_s));

    const char *ref = (nd->ref_body >= 0 && nd->ref_body < sys->count)
                          ? sys->bodies[nd->ref_body].def.name : "";
    char title[96], l1[96], l2[96], l3[96], l4[96];
    snprintf(title, sizeof(title), "%s \xc2\xb7 %s", T(is_an ? "lbl_an" : "lbl_dn"),
             ref);
    snprintf(l1, sizeof(l1), T("lbl_node_angle"), a_s);
    snprintf(l2, sizeof(l2), T("lbl_node_vn"), v_s);
    snprintf(l3, sizeof(l3), T("lbl_rel_time"), t_s);
    snprintf(l4, sizeof(l4), T("lbl_sim_clock"), c_s);
    const char *lines[5] = {title, l1, l2, l3, l4};
    draw_tooltip_box(glr, font, lines, 5, mx, my, winw, winh);
}


static void draw_apsides(GLRenderer *glr, const Renderer *r, const Camera *cam,
                         const System *sys, const Prediction *pred,
                         const FrameData *fd, const Occluder *occ, int n_occ,
                         const HudState *hud, RenderOut *out) {
    if (out) {
        out->n_markers = 0;
        out->tooltip_visible = false;
    }
    if (!r->font || !pred) return;
    int ship = system_ship_index(sys);
    int center = frame_center_body(hud->frame, sys);
    const Apsides *ap = apsides_get(sys, pred, ship, center);
    if (!ap || (ap->n_apo == 0 && ap->n_peri == 0)) return;
    const OrbitNodes *nd = nodes_get(sys, pred, ship, center);

    /* Project the markers to the screen (cheap; the scans are cached).  The
     * plan-path markers (src 1) are projected against the plan trail; they
     * are skipped when they land on top of a same-kind current-orbit marker
     * (small Δv: the two orbits nearly coincide). */
    typedef struct {
        vec2 s;
        int  kind;   /* MARK_AP / MARK_PE / MARK_AN / MARK_DN */
        int  idx;
        int  src;    /* 0 = current orbit, 1 = plan path */
    } Marker;
    Marker m[2 * (APSIDES_MAX + NODES_MAX)];
    int nm = 0;
    const Trail *arr = ap->arr;
#define PUSH_MARKER(screen, knd, i, src)                                        \
    do {                                                                        \
        bool dup = false;                                                       \
        if ((src) == 1) {                                                       \
            for (int q = 0; q < nm && !dup; q++)                                \
                if (m[q].kind == (knd) &&                                       \
                    fabs(m[q].s.x - (screen).x) < 12.0 &&                        \
                    fabs(m[q].s.y - (screen).y) < 12.0)                         \
                    dup = true;                                                 \
        }                                                                       \
        if (!dup) m[nm++] = (Marker){(screen), (knd), (i), (src)};              \
    } while (0)
    for (int i = 0; i < ap->n_apo && nm < 2 * (APSIDES_MAX + NODES_MAX); i++) {
        const Trail *marr = (ap->apo_src[i] == 1 && pred->perturbed)
                                ? pred->perturbed : arr;
        vec3 fp = frame_apply_time(fd, marr, ap->apo_pos[i], ap->apo_t[i]);
        double depth;
        vec2 s = cam_project(cam, fp, &depth);
        if (depth > 1e-6 && !(n_occ > 0 && occluded(occ, n_occ, s, depth)))
            PUSH_MARKER(s, MARK_AP, i, ap->apo_src[i]);
    }
    for (int i = 0; i < ap->n_peri && nm < 2 * (APSIDES_MAX + NODES_MAX); i++) {
        const Trail *marr = (ap->peri_src[i] == 1 && pred->perturbed)
                                ? pred->perturbed : arr;
        vec3 fp = frame_apply_time(fd, marr, ap->peri_pos[i], ap->peri_t[i]);
        double depth;
        vec2 s = cam_project(cam, fp, &depth);
        if (depth > 1e-6 && !(n_occ > 0 && occluded(occ, n_occ, s, depth)))
            PUSH_MARKER(s, MARK_PE, i, ap->peri_src[i]);
    }
    if (nd) {
        for (int i = 0; i < nd->n_an && nm < 2 * (APSIDES_MAX + NODES_MAX); i++) {
            const Trail *marr = (nd->an_src[i] == 1 && pred->perturbed)
                                    ? pred->perturbed : arr;
            vec3 fp = frame_apply_time(fd, marr, nd->an_pos[i], nd->an_t[i]);
            double depth;
            vec2 s = cam_project(cam, fp, &depth);
            if (depth > 1e-6 && !(n_occ > 0 && occluded(occ, n_occ, s, depth)))
                PUSH_MARKER(s, MARK_AN, i, nd->an_src[i]);
        }
        for (int i = 0; i < nd->n_dn && nm < 2 * (APSIDES_MAX + NODES_MAX); i++) {
            const Trail *marr = (nd->dn_src[i] == 1 && pred->perturbed)
                                    ? pred->perturbed : arr;
            vec3 fp = frame_apply_time(fd, marr, nd->dn_pos[i], nd->dn_t[i]);
            double depth;
            vec2 s = cam_project(cam, fp, &depth);
            if (depth > 1e-6 && !(n_occ > 0 && occluded(occ, n_occ, s, depth)))
                PUSH_MARKER(s, MARK_DN, i, nd->dn_src[i]);
        }
    }
#undef PUSH_MARKER
    if (nm == 0) return;

    /* Safety net: if the fallback's Ap/Pe still coincide on screen (e.g. a
     * trail too short to span half an orbit), nudge that single pair apart
     * so both labels stay readable. */
    if (nm == 2 && m[0].kind != m[1].kind &&
        (m[0].kind == MARK_AP || m[0].kind == MARK_PE) &&
        (m[1].kind == MARK_AP || m[1].kind == MARK_PE)) {
        double dx = m[0].s.x - m[1].s.x, dy = m[0].s.y - m[1].s.y;
        if (dx * dx + dy * dy < 14.0 * 14.0) {
            if (m[0].kind == MARK_AP) {
                m[0].s.y -= 14.0;
                m[1].s.y += 14.0;
            } else {
                m[1].s.y -= 14.0;
                m[0].s.y += 14.0;
            }
        }
    }

    int hovered = -1;
    if (hud->mouse_x >= 0) {
        /* Wide rectangular hitbox around the marker icon + its label (the
         * label sits at +12,-9, so hovering the text must also trigger). */
        for (int i = 0; i < nm && hovered < 0; i++) {
            double mx = hud->mouse_x - m[i].s.x;
            double my = hud->mouse_y - m[i].s.y;
            if (mx >= -18.0 && mx <= 52.0 && my >= -16.0 && my <= 16.0)
                hovered = i;
        }
    }

    for (int i = 0; i < nm; i++) {
        /* skip markers far off screen (keep a margin for the label) */
        if (m[i].s.x < -60 || m[i].s.x > r->winw + 60 || m[i].s.y < -60 ||
            m[i].s.y > r->winh + 60)
            continue;
        draw_marker(glr, r->font, m[i].s, m[i].kind, i == hovered);
        if (out && out->n_markers < 256) {
            int cx = (int)(m[i].s.x + 0.5), cy = (int)(m[i].s.y + 0.5);
            out->marker_rects[out->n_markers] =
                (SDL_Rect){cx - 18, cy - 16, 70, 32};
            out->marker_kinds[out->n_markers] = m[i].kind;
            out->marker_idxs[out->n_markers] = m[i].idx;
            out->n_markers++;
        }
    }

    if (hovered >= 0) {
        if (m[hovered].kind == MARK_AN || m[hovered].kind == MARK_DN)
            draw_node_tooltip(glr, r->font, sys, nd, m[hovered].kind == MARK_AN,
                              m[hovered].idx, hud->mouse_x, hud->mouse_y,
                              r->winw, r->winh);
        else
            draw_apsis_tooltip(glr, r->font, sys, ap, m[hovered].kind == MARK_AP,
                               m[hovered].idx, hud->mouse_x, hud->mouse_y,
                               r->winw, r->winh);
        if (out) out->tooltip_visible = true;
    }

    /* A right-clicked ("pinned") marker keeps its detail visible without
     * hovering; its tooltip follows the marker as the camera moves.  When
     * the cursor is over the pinned marker itself the hover tooltip already
     * shows the same detail, so skip the pinned copy (no duplicate). */
    if (g_pin_active) {
        int p = -1;
        for (int i = 0; i < nm && p < 0; i++)
            if (m[i].kind == g_pin_kind && m[i].idx == g_pin_idx) p = i;
        if (p >= 0 && p != hovered) {
            int px = (int)(m[p].s.x + 12.0), py = (int)(m[p].s.y - 8.0);
            if (m[p].kind == MARK_AN || m[p].kind == MARK_DN)
                draw_node_tooltip(glr, r->font, sys, nd, m[p].kind == MARK_AN,
                                  m[p].idx, px, py, r->winw, r->winh);
            else
                draw_apsis_tooltip(glr, r->font, sys, ap, m[p].kind == MARK_AP,
                                   m[p].idx, px, py, r->winw, r->winh);
            if (out) out->tooltip_visible = true;
        }
    }

    if (hud->debug)
        for (int i = 0; i < nm; i++)
            fprintf(stderr, "marker[%d] kind=%d r=%.0f km t=%.0f s v=%.1f m/s screen=(%.0f,%.0f)\n",
                    i, m[i].kind,
                    (m[i].kind == MARK_AP ? ap->apo_r[m[i].idx]
                     : m[i].kind == MARK_PE ? ap->peri_r[m[i].idx] : -1.0) / 1e3,
                    (m[i].kind == MARK_AP ? ap->apo_t[m[i].idx]
                     : m[i].kind == MARK_PE ? ap->peri_t[m[i].idx]
                     : m[i].kind == MARK_AN ? nd->an_t[m[i].idx]
                     : nd->dn_t[m[i].idx]),
                    (m[i].kind == MARK_AP ? ap->apo_speed[m[i].idx]
                     : m[i].kind == MARK_PE ? ap->peri_speed[m[i].idx] : -1.0),
                    m[i].s.x, m[i].s.y);
    if (hud->debug)
        fprintf(stderr, "mouse=(%d,%d) hovered=%d tooltip=%d\n", hud->mouse_x,
                hud->mouse_y, hovered, out ? (int)out->tooltip_visible : 0);
}

/* Billboard half-size needed to cover a sphere of radius R centred at the
 * camera-space position (cx, cy, cz) - in the same units as the camera
 * coordinates.  A naively radius-sized quad (cz*tan(asin(R/d))) is only
 * correct ON the optical axis: off-axis, the sphere's silhouette extends
 * farther from the axis than the quad's far edge, so the sphere gets cut by a
 * straight "inner window" edge well before it reaches the real window border.
 *
 * The sphere's tangent cone projected onto the billboard plane (z = cz) is an
 * ELLIPSE centred at (cx, cy).  Its axis-aligned extent is computed exactly
 * from the implicit quadratic (the two "vertical tangent" quadratics for the
 * x and y extremes), and the quad is sized to cover that ellipse, capped at
 * the window (anything beyond the screen-corner angle is clipped anyway).
 * This covers the full silhouette in EVERY azimuth - a huge on-screen body
 * whose centre sits far off-axis has a strongly elongated ellipse, and any
 * smaller cap cuts the near limb.  Returns at least R (tiny-body floor). */
static double billboard_size(double cx, double cy, double cz, double R,
                             const GLrCam *g) {
    double d = sqrt(cx * cx + cy * cy + cz * cz);
    double aspect = g->winh > 0 ? (double)g->winw / (double)g->winh : 1.0;
    double corner = atan((g->winh / (2.0 * g->focal)) *
                         sqrt(1.0 + aspect * aspect));
    double reach = cz * tan(corner);              /* window edge from the axis */
    double win_cover = fmax(fabs(cx), fabs(cy)) + reach;
    if (d <= R) return win_cover;   /* camera inside the body: fills the window */

    /* Implicit ellipse:  A u^2 + B v^2 + C u v + D u + E v + F <= 0, with
     * u = x - cx, v = y - cy (from |C x Q|^2 <= R^2 |Q|^2 at z = cz). */
    double A = cz * cz + cy * cy - R * R;
    double B = cz * cz + cx * cx - R * R;
    double C = -2.0 * cx * cy;
    double D = -2.0 * R * R * cx;
    double E = -2.0 * R * R * cy;
    double F = -R * R * (cx * cx + cy * cy + cz * cz);
    double ext = 0.0;
    /* x-extremes: vertical tangents (dF/dv = 0) collapse the ellipse to a
     * quadratic in u:  (A - C^2/4B) u^2 + (D - CE/2B) u + (F - E^2/4B) = 0. */
    if (fabs(B) > 1e-30) {
        double a = A - (C * C) / (4.0 * B);
        double b = D - (C * E) / (2.0 * B);
        double c = F - (E * E) / (4.0 * B);
        double disc = b * b - 4.0 * a * c;
        if (fabs(a) > 1e-30 && disc >= 0.0) {
            double sq = sqrt(disc);
            ext = fmax(ext, fabs((-b + sq) / (2.0 * a)));
            ext = fmax(ext, fabs((-b - sq) / (2.0 * a)));
        }
    }
    /* y-extremes: horizontal tangents (dF/du = 0). */
    if (fabs(A) > 1e-30) {
        double a = B - (C * C) / (4.0 * A);
        double b = E - (C * D) / (2.0 * A);
        double c = F - (D * D) / (4.0 * A);
        double disc = b * b - 4.0 * a * c;
        if (fabs(a) > 1e-30 && disc >= 0.0) {
            double sq = sqrt(disc);
            ext = fmax(ext, fabs((-b + sq) / (2.0 * a)));
            ext = fmax(ext, fabs((-b - sq) / (2.0 * a)));
        }
    }
    if (!(ext > 0.0) || !isfinite(ext))
        return win_cover;   /* degenerate huge body: just cover the window */
    double qsize = fmin(ext, win_cover) * 1.05;
    return fmax(qsize, R);
}

void render_frame(GLRenderer *glr, const Renderer *r, const System *sys,
                  const Prediction *pred, const Camera *cam, const HudState *hud,
                  RenderOut *out) {
    const Frame *frame = hud ? hud->frame : NULL;
    if (out) {
        out->n_markers = 0;
        out->tooltip_visible = false;
    }

    GLrCam g;
    glr_cam_build(&g, cam);
    glr_begin_3d(glr, &g);

    /* Frame transform data for the unperturbed trail array. */
    FrameData fd;
    const FrameData *fdp = NULL;
    bool fd_ok = frame && frame_data_init(&fd, frame, sys,
                                          pred && pred->unperturbed ? pred->unperturbed : NULL);

    /* Occluders: bodies with a visible disk (same frame space as the trails),
     * used only to hide the screen-space overlay behind planet disks. */
    Occluder occ[MAX_OCCLUDERS];
    int n_occ = 0;
    build_occluders(cam, fd_ok ? &fd : NULL, sys, occ, &n_occ);

    /* ---- 3D pass: trails (occlusion + sorting by the GPU depth buffer). */
    if (pred && pred->unperturbed) {
        const bool bf = frame && frame->kind == FRAME_BODYFIXED;
        for (int i = 0; i < pred->n && i < sys->count; i++) {
            bool ship = sys->bodies[i].def.type == BODY_SHIP;
            vec3 col = ship ? COL_TRAIL_PREDICT : sys->bodies[i].def.color;
            emit_trail(glr, &g, fd_ok ? &fd : NULL, pred->unperturbed, i, col,
                       ship ? 200 : 70, pred->win_start, pred->win_end);
        }
        /* Predicted-impact X on the ground, body-fixed frames only. */
        if (bf)
            draw_impact_marker(glr, r->font, cam, sys, pred->unperturbed,
                               fd_ok ? &fd : NULL, &pred->impact, occ, n_occ);
        if (pred->perturbed) {
            /* The perturbed array has its own frame data (index-aligned with
             * itself; the L-point cache must match it). */
            FrameData fdp2;
            if (frame && frame_data_init(&fdp2, frame, sys, pred->perturbed))
                fdp = &fdp2;
            for (int i = 0; i < pred->n && i < sys->count; i++) {
                bool ship = sys->bodies[i].def.type == BODY_SHIP;
                vec3 col = ship ? COL_TRAIL_FIRE : sys->bodies[i].def.color;
                /* The fire trail has its own (separately adjustable) horizon
                 * and must NOT be clipped to the display window - it shows
                 * the whole plan to the fire horizon. */
                emit_trail(glr, &g, fdp, pred->perturbed, i, col,
                           ship ? 240 : 160, pred->win_start, 0.0);
            }
            if (bf)
                draw_impact_marker(glr, r->font, cam, sys, pred->perturbed,
                                   fdp, &pred->plan_impact, occ, n_occ);
            frame_data_free(&fdp2);
            fdp = NULL;
        }
    }


    /* The live ship history trail: past positions actually simulated, windowed
     * to the last `history_window` seconds, drawn green. */
    if (hud && hud->history && hud->history_window > 0.0) {
        FrameData fdh;
        if (frame && frame_data_init(&fdh, frame, sys, hud->history)) {
            for (int i = 0; i < sys->count; i++)
                if (sys->bodies[i].def.type == BODY_SHIP)
                    emit_trail(glr, &g, &fdh, hud->history, i, COL_TRAIL_HISTORY,
                               190, sys->sim_time - hud->history_window, 0.0);
            frame_data_free(&fdh);
        }
    }

    /* ---- 3D pass: bodies as lit sphere impostors (+ additive star glow). */
    int root = -1;
    for (int i = 0; i < sys->count; i++)
        if (frame_find_parent(sys, i) < 0) { root = i; break; }
    vec3 root_pos = v3(0, 0, 0);
    if (root >= 0)
        root_pos = frame_apply(fd_ok ? &fd : NULL, sys, sys->bodies[root].pos);

    for (int i = 0; i < sys->count; i++) {
        vec3 fp = frame_apply(fd_ok ? &fd : NULL, sys, sys->bodies[i].pos);
        double cx, cy, cz;
        world_to_camera(&g, fp, &cx, &cy, &cz);
        if (cz <= 1e-6) continue;
        double R = sys->bodies[i].def.radius;
        /* Keep tiny distant bodies visible as small lit dots (the old software
         * renderer enforced the same ~2.5 px floor).  Such dots render FLAT
         * (no day/night shading): at system scale the inner planets all sit
         * within a pixel of the Sun, and their night-side dots would cover it
         * with dark blobs. */
        double r_px = R * g.focal / cz;
        bool tiny = r_px < 2.5;
        if (tiny) {
            double floor_r = 2.5 * cz / g.focal;
            if (floor_r > R) R = floor_r;
        }
        bool star = sys->bodies[i].def.type == BODY_STAR;
        /* Billboard half-size: billboard_size() covers the sphere's FULL
         * screen silhouette, including the far-limb stretch when the body is
         * off-axis (a radius-sized quad would cut the sphere with flat edges
         * well inside the window). */
        double qsize = billboard_size(cx, cy, cz, R, &g);
        /* light: from the system root (the Sun), in camera space */
        float light[3] = {0, 0, 1};
        if (root >= 0 && i != root) {
            double lx, ly, lz;
            world_to_camera(&g, root_pos, &lx, &ly, &lz);
            lx -= cx; ly -= cy; lz -= cz;
            double m = sqrt(lx * lx + ly * ly + lz * lz);
            if (m > 1e-9) {
                light[0] = (float)(lx / m);
                light[1] = (float)(ly / m);
                light[2] = (float)(lz / m);
            }
        }
        const vec3 col = sys->bodies[i].def.color;
        float color4[4] = {(float)col.x, (float)col.y, (float)col.z, 1.0f};
        /* Surface texture: skip the Sun and sub-pixel dots (they keep the flat
         * colour).  tex_load caches per body; a textured body tints white so
         * the map shows unaltered (the config colour remains the fallback). */
        GLuint tid = 0;
        float texmat[9] = {0};
        const char *tex_entry = NULL;
        if (!star && !tiny) {
            tex_entry = tex_entry_for_body(sys->bodies[i].def.name);
            if (tex_entry[0]) {
                tid = tex_load(tex_entry);
                if (tid) {
                    double bx[3], by[3], bk[3];
                    body_basis_world(sys, i, bx, by, bk);
                    build_texmat(&g, bx, by, bk, texmat);
                    color4[0] = 1.0f; color4[1] = 1.0f; color4[2] = 1.0f;
                }
            }
        }
        /* Tiny dots use the flat (emissive-style) shading; the Sun is a star. */
        glr_sphere(glr, (float)cx, (float)cy, (float)cz, (float)R,
                   (float)qsize, color4, light, star || tiny, tid, texmat);
        /* Atmosphere ring: a light opaque ring around bodies with an
         * atmosphere.  The ring's VISUAL height is ~100 km above the surface
         * (slightly more on the gas giants so it stays renderable) - the
         * PHYSICS atmosphere (drag/heating) is untouched and still uses the
         * configured scale height. */
        if (sys->bodies[i].def.atmo_density > 0.0) {
            double ring_h = fmax(1.0e5, 0.004 * sys->bodies[i].def.radius);
            double shell_scale = 1.0 + ring_h / sys->bodies[i].def.radius;
            double rs = R * shell_scale;
            float ac[4] = {0.72f, 0.84f, 0.98f, 1.0f};
            glr_atmo(glr, (float)cx, (float)cy, (float)cz, (float)R, (float)rs,
                     (float)billboard_size(cx, cy, cz, rs, &g), ac, light);
        }
        /* Saturn's ring: a textured annulus in the equatorial plane (the
         * DXT ring strip "textures/SaturnRing.dds", alpha = the gaps). */
        if (!tiny && !star &&
            strcmp(sys->bodies[i].def.name, "Saturn") == 0) {
            GLuint ring_tex = tex_load("textures/SaturnRing.dds");
            if (ring_tex) {
                double bx[3], by[3], bk[3];
                body_basis_world(sys, i, bx, by, bk);
                float pole_cam[3];
                dir_to_camera(&g, bk, pole_cam);
                float rc[4] = {0.92f, 0.88f, 0.78f, 1.0f};
                glr_ring(glr, (float)cx, (float)cy, (float)cz, (float)R,
                         (float)billboard_size(cx, cy, cz, R * RING_OUTER, &g),
                         pole_cam, RING_INNER, RING_OUTER, ring_tex, rc, light);
            }
        }
        if (star) {
            float glow[4] = {1.0f, 0.8f, 0.3f, 0.55f};
            glr_glow(glr, (float)cx, (float)cy, (float)cz, (float)(R * 2.5),
                     fmaxf((float)qsize, (float)(R * 2.5)), glow);
        }
    }

    glr_flush_3d(glr);


    /* ---- 2D overlay pass (screen space). */
    draw_maneuver(glr, r->font, cam, pred, fd_ok ? &fd : NULL, occ, n_occ);

    if (r->font) {
        for (int i = 0; i < sys->count; i++) {
            vec3 fp = frame_apply(fd_ok ? &fd : NULL, sys, sys->bodies[i].pos);
            double depth;
            vec2 s = cam_project(cam, fp, &depth);
            if (depth <= 1e-6) continue;
            if (s.x < -50 || s.x > r->winw + 50 || s.y < -50 || s.y > r->winh + 50) continue;
            if (n_occ > 0 && occluded(occ, n_occ, s, depth)) continue;   /* hidden behind a planet */
            /* Zoom-based culling: skip the label when it would overlap its
             * parent's (e.g. a moon next to its planet at system scale).
             * The root body (the Sun) has no parent and is always shown. */
            int parent = frame_find_parent(sys, i);
            if (parent >= 0) {
                vec3 pp = frame_apply(fd_ok ? &fd : NULL, sys,
                                      sys->bodies[parent].pos);
                double pdepth;
                vec2 ps = cam_project(cam, pp, &pdepth);
                if (pdepth > 1e-6 &&
                    hypot(ps.x - s.x, ps.y - s.y) < LABEL_MIN_SEP_PX)
                    continue;
            }
            glr_text(glr, r->font, (int)s.x + 6, (int)s.y - 6,
                     (SDL_Color){190, 200, 210, 220}, "%s",
                     sys->bodies[i].def.name);
        }
        if (hud && hud->show_orbit_labels)
            draw_apsides(glr, r, cam, sys, pred, fd_ok ? &fd : NULL, occ, n_occ,
                         hud, out);
        draw_clock(glr, r, sys, hud ? hud->warp_rate : 0.0,
                   hud ? hud->frame : NULL, cam);
    }

    if (fd_ok) frame_data_free(&fd);

    glr_flush_2d(glr);
}

