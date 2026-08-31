#ifndef FRAME_H
#define FRAME_H

#include <stdbool.h>
#include <stddef.h>
#include <math.h>

#include "physics.h"
#include "trail.h"
#include "vec3.h"

/* Render-time reference frames, Principia-style. All physics and prediction
 * data stays in heliocentric inertial (HCI) world coordinates; a frame is a
 * pure coordinate transform applied when projecting to the camera.
 *
 * Every body offers the reference's frame set: its centred inertial frame
 * (xCI), its orbit frame (xCO), its body-fixed frame (xCxF, e.g. ECEF) and
 * the L1..L5 Lagrange frames of the (parent, body) pair (e.g. EML1). */
typedef enum {
    FRAME_HCI = 0,   /* heliocentric inertial - world space, unchanged */
    FRAME_BCI,       /* body-centered inertial - one body pinned at origin */
    FRAME_BODYFIXED, /* body-centred, rotating with the body's sidereal spin */
    FRAME_ORBITAL,   /* parent-centered, aligned to focus_body's osculating orbit */
    FRAME_LPOINT,    /* synodic frame centered on a Lagrange point of (primary1, primary2) */
} FrameKind;

typedef struct {
    FrameKind kind;
    int center_body;   /* BCI: body pinned at the origin */
    int focus_body;    /* ORBITAL: whose orbit is flattened */
    int primary1;      /* LPOINT: heavier primary (auto-ordered at build) */
    int primary2;      /* LPOINT: lighter primary */
    int lpoint;        /* LPOINT: 1..5 */
} Frame;

/* Precomputed per-frame transform data. Built per trail array by
 * frame_data_init; the hot trail transform reads this directly. */
typedef struct {
    Frame frame;
    bool valid;

    double mu;             /* LPOINT: m2 / (m1 + m2) */
    double x_frac;         /* LPOINT: normalized collinear position (L1..L3) */

    int parent;            /* ORBITAL/BODYFIXED: parent body index (or -1) */
    vec3 rx, ry, rz;       /* ORBITAL/BODYFIXED: rotation rows, world -> frame */
    double spin_omega;     /* BODYFIXED: sidereal rotation rate, rad/s */
    double th0;            /* BODYFIXED: prime-meridian phase at sim t=0 (rad) */

    /* Current-position fallbacks captured at frame_data_init.  The trail
     * transforms below subtract the frame centre's position at each trail
     * point; when the centre's trail does not cover a point (empty / partial
     * recording - e.g. a loaded save only carries the ship's history) they
     * pin to the CURRENT centre state instead of returning the raw
     * heliocentric world point, which would draw the trail a billion km away
     * from the camera focus. */
    vec3 center_cur;        /* BCI / BODYFIXED: pinned body, current pos */
    vec3 parent_cur;        /* ORBITAL: parent body, current pos */
    vec3 lcur_L, lcur_rx;   /* LPOINT: L point + basis from the current
                             * primary states (used when the primary trails
                             * are empty); only when have_lcur is set */
    vec3 lcur_ry, lcur_rz;
    bool have_lcur;

    const Trail *cache_src; /* LPOINT: trail array the cache belongs to */
    int cache_n;            /* LPOINT: cached indices [0, cache_n) */
    vec3 *lpos, *lx, *ly, *lz; /* LPOINT: per-index L point and basis rows */
} FrameData;

/* Human-readable frame name for the HUD. */
void frame_name(const Frame *f, const System *sys, char *buf, size_t n);

/* The body `body` orbits: the configured "parent" from the config when set,
 * otherwise the nearest body at least 10x as massive (the dynamic rule used
 * for the ship).  -1 for the root body. */
int frame_find_parent(const System *sys, int body);

/* The single body a frame is measured against (Sun for HCI, the pinned body
 * for BCI, the parent for ORBITAL), or -1 for L-point frames. */
int frame_center_body(const Frame *f, const System *sys);

/* Speeds of the ship (body index `ship`) relative to the current frame's
 * centre body: xCI = |v_ship - v_centre| (inertial), xCxF = the same velocity
 * seen in the centre body's rotating frame (minus the spin of the surface at
 * the ship's location), computed with the SAME spin axis and rate the
 * body-fixed frame renders with.  Returns false when there is no sensible
 * centre (L-point frames). */
bool frame_ship_speeds(const System *sys, const Frame *f, int ship,
                       double *ci_ms, double *fix_ms);

/* Build per-frame transform data. src_trails is the prediction trail array the
 * trail transforms will be applied to (index-aligned); may be NULL when only
 * live transforms (frame_apply) are needed. Returns false if the frame cannot
 * be built (e.g. ORBITAL with no parent); callers then fall back to HCI. */
bool frame_data_init(FrameData *fd, const Frame *f, const System *sys,
                     const Trail *src_trails);
void frame_data_free(FrameData *fd);

/* World -> frame at the CURRENT time (live bodies, camera focus, labels). */
vec3 frame_apply(const FrameData *fd, const System *sys, vec3 world);

/* World -> frame at trail index k of body `body` in src_trails. Inline: called
 * per point in the hot trail-projection loop. */
static inline vec3 frame_apply_trail(const FrameData *fd, const Trail *src_trails,
                                     int body, int k) {
    if (!fd || !fd->valid) return src_trails[body].p[k];
    switch (fd->frame.kind) {
    case FRAME_BCI: {
        const Trail *c = &src_trails[fd->frame.center_body];
        const Trail *b = &src_trails[body];
        if (k >= b->count) return b->count > 0 ? b->p[b->count - 1]
                                               : v3(0, 0, 0);
        vec3 cp = k < c->count ? c->p[k]
                 : (c->count > 0 ? c->p[c->count - 1] : fd->center_cur);
        return v3_sub(b->p[k], cp);
    }
    case FRAME_BODYFIXED: {
        const Trail *c = &src_trails[fd->frame.center_body];
        const Trail *b = &src_trails[body];
        if (k >= b->count) return b->count > 0 ? b->p[b->count - 1]
                                               : v3(0, 0, 0);
        vec3 cp = k < c->count ? c->p[k]
                 : (c->count > 0 ? c->p[c->count - 1] : fd->center_cur);
        vec3 rel = v3_sub(b->p[k], cp);
        /* The rotating frame lags the inertial one by the accumulated
         * sidereal angle at this trail point's own time. */
        double th = fd->th0 + fd->spin_omega * b->t[k];
        double cth = cos(th), sth = sin(th);
        vec3 bb = v3(v3_dot(fd->rx, rel), v3_dot(fd->ry, rel),
                     v3_dot(fd->rz, rel));
        return v3(cth * bb.x + sth * bb.y, -sth * bb.x + cth * bb.y, bb.z);
    }
    case FRAME_ORBITAL: {
        const Trail *p = &src_trails[fd->parent];
        const Trail *b = &src_trails[body];
        if (k >= b->count) return b->count > 0 ? b->p[b->count - 1]
                                               : v3(0, 0, 0);
        vec3 pp = k < p->count ? p->p[k]
                  : (p->count > 0 ? p->p[p->count - 1] : fd->parent_cur);
        vec3 rel = v3_sub(b->p[k], pp);
        return v3(v3_dot(fd->rx, rel), v3_dot(fd->ry, rel),
                  v3_dot(fd->rz, rel));
    }
    case FRAME_LPOINT: {
        const Trail *b = &src_trails[body];
        if (k >= b->count) return b->count > 0 ? b->p[b->count - 1]
                                               : v3(0, 0, 0);
        if (fd->lpos && fd->cache_n > 0) {
            int j = k < fd->cache_n ? k : fd->cache_n - 1;
            vec3 rel = v3_sub(b->p[k], fd->lpos[j]);
            return v3(v3_dot(fd->lx[j], rel), v3_dot(fd->ly[j], rel),
                      v3_dot(fd->lz[j], rel));
        }
        if (fd->have_lcur) {
            vec3 rel = v3_sub(b->p[k], fd->lcur_L);
            return v3(v3_dot(fd->lcur_rx, rel), v3_dot(fd->lcur_ry, rel),
                      v3_dot(fd->lcur_rz, rel));
        }
        return b->p[k];
    }
    default:
        return src_trails[body].p[k];
    }
}

/* World -> frame at an arbitrary time t (maneuver marker at burn_time). */
vec3 frame_apply_time(const FrameData *fd, const Trail *src_trails, vec3 world, double t);

#endif
