#include "frame.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lang.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* First-letter abbreviation used in the reference-style frame names ("ECI",
 * "ECEF", "MEO", "EML1") - the reference's body `Initial()`.  Fills `out`
 * with the single (uppercased) initial + NUL. */
static void body_abbrev(const System *sys, int body, char out[2]) {
    char c = (body >= 0 && body < sys->count) ? sys->bodies[body].def.name[0] : '?';
    if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
    out[0] = c;
    out[1] = '\0';
}

/* Sidereal rotation rate for the body-fixed (xCxF) frames, rad/s.  Planets
 * use their real sidereal periods (negative = retrograde); other bodies -
 * the moons, which are almost all tidally locked - default to a synchronous
 * spin (one rotation per orbit about the parent); the root body with no
 * parent (the Sun, whose period is in the table) would otherwise not rotate. */
static double body_spin_omega(const System *sys, int body) {
    if (body >= 0 && body < sys->count) {
        /* The cfg gravity model carries the real sidereal rate (deg/d in the
         * JSON -> rad/s here); prefer it over the hardcoded table. */
        const GravityModel *g = sys->bodies[body].def.grav;
        if (g && g->spin != 0.0) return g->spin;
    }
    static const struct { const char *name; double period_s; } SPIN[] = {
        {"Sun", 25.38 * 86400.0},
        {"Mercury", 58.6462 * 86400.0},
        {"Venus", -243.0226 * 86400.0},
        {"Earth", 86164.0905},
        {"Moon", 27.321661 * 86400.0},
        {"Mars", 88642.66},
        {"Jupiter", 35730.0},
        {"Saturn", 38364.0},
        {"Uranus", -62064.0},
        {"Neptune", 57996.0},
        {"Pluto", -551853.0},
    };
    if (body >= 0 && body < sys->count) {
        const char *name = sys->bodies[body].def.name;
        for (size_t i = 0; i < sizeof(SPIN) / sizeof(SPIN[0]); i++)
            if (strcmp(name, SPIN[i].name) == 0)
                return 2.0 * M_PI / SPIN[i].period_s;
        int parent = system_find_parent(sys, body);
        if (parent >= 0) {
            vec3 r = v3_sub(sys->bodies[body].pos, sys->bodies[parent].pos);
            vec3 v = v3_sub(sys->bodies[body].vel, sys->bodies[parent].vel);
            double r2 = v3_dot(r, r);
            if (r2 > 1e-12) return v3_len(v3_cross(r, v)) / r2;
        }
    }
    return 0.0;
}

/* Body-centred coords rotated into the (body-)fixed frame: the basis rows
 * express `rel` in the inertial body-centred frame whose +z is the spin
 * axis; rotating by -theta carries it into the frame rotating at omega. */
static vec3 fixed_apply(const FrameData *fd, vec3 rel, double th) {
    vec3 b = v3(v3_dot(fd->rx, rel), v3_dot(fd->ry, rel), v3_dot(fd->rz, rel));
    double c = cos(th), s = sin(th);
    return v3(c * b.x + s * b.y, -s * b.x + c * b.y, b.z);
}

/* The body a frame is measured against; see system_find_parent (the config
 * hierarchy wins; bodies without one fall back to the nearest 10x-mass rule). */
int frame_find_parent(const System *sys, int body) {
    return system_find_parent(sys, body);
}

/* Rotation rows (X=periapsis or along-track, Z=orbit normal, Y=Z x X) that
 * flatten focus's osculating orbit around parent into the XY plane. */
static void orbital_basis(const System *sys, int focus, int parent,
                          vec3 *rx, vec3 *ry, vec3 *rz) {
    vec3 r = v3_sub(sys->bodies[focus].pos, sys->bodies[parent].pos);
    vec3 v = v3_sub(sys->bodies[focus].vel, sys->bodies[parent].vel);
    double mu = system_body_mu(sys, focus) + system_body_mu(sys, parent);

    vec3 h = v3_cross(r, v);
    vec3 z = v3_len(h) > 1e-9 ? v3_norm(h) : v3(0, 0, 1);

    vec3 rhat = v3_len(r) > 1e-9 ? v3_norm(r) : v3(1, 0, 0);
    vec3 evec = v3_sub(v3_scale(v3_cross(v, h), mu > 0 ? 1.0 / mu : 0.0), rhat);
    vec3 x;
    if (v3_len(evec) > 1e-9)
        x = v3_norm(evec);          /* periapsis direction */
    else if (v3_len(v) > 1e-9)
        x = v3_norm(v);             /* circular orbit: use along-track */
    else
        x = rhat;

    *rx = x;
    *ry = v3_cross(z, x);
    *rz = z;
}

/* Body-fixed basis for the xCxF frame: the REAL rotation axis (cfg pole) when
 * the body carries a gravity model, so the frame matches the J2 field the
 * integrator applies; falls back to the orbit-normal basis otherwise. */
static void body_fixed_basis(const System *sys, int body, vec3 *rx, vec3 *ry,
                             vec3 *rz) {
    const GravityModel *g = sys->bodies[body].def.grav;
    if (g) {
        vec3 pole = v3(g->pole[0], g->pole[1], g->pole[2]);
        double pz = v3_dot(pole, v3(0, 0, 1));
        vec3 x;
        if (fabs(pz) > 0.9999)
            x = v3(1, 0, 0);
        else
            x = v3_norm(v3_cross(v3(0, 0, 1), pole));
        *rx = x;
        *ry = v3_norm(v3_cross(pole, x));
        *rz = pole;
        return;
    }
    int parent = frame_find_parent(sys, body);
    if (parent >= 0)
        orbital_basis(sys, body, parent, rx, ry, rz);
    else {
        /* No parent (the Sun): spin about the ecliptic pole. */
        *rx = v3(1, 0, 0);
        *ry = v3(0, 1, 0);
        *rz = v3(0, 0, 1);
    }
}

/* Restricted 3-body collinear equation: P1 at -mu, P2 at 1-mu, sep = 1. */
static double collinear_f(double x, double mu) {
    double a = x + mu, b = x - 1.0 + mu;
    double r1 = fabs(a), r2 = fabs(b);
    double f1 = r1 > 1e-15 ? a / (r1 * r1 * r1) : 0.0;
    double f2 = r2 > 1e-15 ? b / (r2 * r2 * r2) : 0.0;
    return x - (1.0 - mu) * f1 - mu * f2;
}

static double collinear_df(double x, double mu) {
    double r1 = fabs(x + mu), r2 = fabs(x - 1.0 + mu);
    double d1 = r1 > 1e-15 ? 1.0 / (r1 * r1 * r1) : 0.0;
    double d2 = r2 > 1e-15 ? 1.0 / (r2 * r2 * r2) : 0.0;
    return 1.0 + 2.0 * (1.0 - mu) * d1 + 2.0 * mu * d2;
}

/* Normalized collinear Lagrange position (P1 at -mu, P2 at 1-mu, sep=1). */
static double solve_collinear(int lp, double mu) {
    double x;
    double g = cbrt(mu / 3.0);
    if (lp == 1)
        x = 1.0 - mu - g;
    else if (lp == 2)
        x = 1.0 - mu + g;
    else
        x = -(1.0 + 5.0 * mu / 12.0);
    for (int it = 0; it < 32; it++) {
        double df = collinear_df(x, mu);
        if (df < 1e-30) break;
        double nx = x - collinear_f(x, mu) / df;
        if (lp == 1) {
            if (nx <= -mu) nx = -mu + 1e-9;
            if (nx >= 1.0 - mu) nx = 1.0 - mu - 1e-9;
        } else if (lp == 2) {
            if (nx <= 1.0 - mu) nx = 1.0 - mu + 1e-9;
        } else {
            if (nx >= -mu) nx = -mu - 1e-9;
        }
        if (fabs(nx - x) <= 1e-14 * (1.0 + fabs(x))) {
            x = nx;
            break;
        }
        x = nx;
    }
    return x;
}

/* L point + synodic basis from the primaries' state. rx points at the other
 * primary (X=r12hat), z is the primary system's orbit normal, y = z x x. */
static void lpoint_state(const FrameData *fd, vec3 r1, vec3 v1, vec3 r2, vec3 v2,
                         vec3 *L, vec3 *rx, vec3 *ry, vec3 *rz) {
    const Frame *f = &fd->frame;
    vec3 r12 = v3_sub(r2, r1);
    double d = v3_len(r12);
    vec3 rhat = d > 1e-12 ? v3_scale(r12, 1.0 / d) : v3(1, 0, 0);

    vec3 nrm = v3_cross(r12, v3_sub(v2, v1));
    vec3 z = v3_len(nrm) > 1e-12 ? v3_norm(nrm) : v3(0, 0, 1);
    vec3 y = v3_cross(z, rhat);

    vec3 l;
    if (f->lpoint <= 3) {
        /* collinear: L = r1 + (x_frac + mu) * d * rhat */
        l = v3_add(r1, v3_scale(rhat, (fd->x_frac + fd->mu) * d));
    } else {
        /* L4/L5: equilateral triangle, 60 deg from the primary line. */
        double s = f->lpoint == 4 ? 0.8660254037844386 : -0.8660254037844386;
        l = v3_add(v3_add(r1, v3_scale(rhat, 0.5 * d)), v3_scale(y, s * d));
    }
    *L = l;
    *rx = rhat;
    *ry = y;
    *rz = z;
}

/* Per-index L point + basis from the primary trails (velocity by finite diff). */
static void lpoint_state_from_trail(const FrameData *fd, const Trail *t1,
                                    const Trail *t2, int k,
                                    vec3 *L, vec3 *rx, vec3 *ry, vec3 *rz) {
    vec3 r1 = t1->p[k], r2 = t2->p[k];
    vec3 v12 = v3(0, 0, 0);
    if (k > 0 && k + 1 < t1->count) {
        vec3 rp = v3_sub(t2->p[k + 1], t1->p[k + 1]);
        vec3 rm = v3_sub(t2->p[k - 1], t1->p[k - 1]);
        double dt = t1->t[k + 1] - t1->t[k - 1];
        if (dt > 0) v12 = v3_scale(v3_sub(rp, rm), 1.0 / dt);
    } else if (k + 1 < t1->count) {
        vec3 rp = v3_sub(t2->p[k + 1], t1->p[k + 1]);
        vec3 rm = v3_sub(t2->p[k], t1->p[k]);
        double dt = t1->t[k + 1] - t1->t[k];
        if (dt > 0) v12 = v3_scale(v3_sub(rp, rm), 1.0 / dt);
    } else if (k > 0) {
        vec3 rp = v3_sub(t2->p[k], t1->p[k]);
        vec3 rm = v3_sub(t2->p[k - 1], t1->p[k - 1]);
        double dt = t1->t[k] - t1->t[k - 1];
        if (dt > 0) v12 = v3_scale(v3_sub(rp, rm), 1.0 / dt);
    }
    lpoint_state(fd, r1, v3(0, 0, 0), r2, v12, L, rx, ry, rz);
}

static bool build_lpoint_cache(FrameData *fd, const Trail *src) {
    const Frame *f = &fd->frame;
    const Trail *t1 = &src[f->primary1];
    const Trail *t2 = &src[f->primary2];
    int n = t1->count;
    if (n > t2->count) n = t2->count;
    if (n <= 0) return false;

    fd->lpos = (vec3 *)malloc(sizeof(vec3) * (size_t)n);
    fd->lx = (vec3 *)malloc(sizeof(vec3) * (size_t)n);
    fd->ly = (vec3 *)malloc(sizeof(vec3) * (size_t)n);
    fd->lz = (vec3 *)malloc(sizeof(vec3) * (size_t)n);
    fd->cache_src = src;
    fd->cache_n = n;

    for (int k = 0; k < n; k++)
        lpoint_state_from_trail(fd, t1, t2, k, &fd->lpos[k], &fd->lx[k],
                                &fd->ly[k], &fd->lz[k]);
    return true;
}

bool frame_data_init(FrameData *fd, const Frame *f, const System *sys,
                     const Trail *src_trails) {
    memset(fd, 0, sizeof(*fd));
    fd->frame = *f;
    fd->parent = -1;
    fd->valid = false;
    switch (f->kind) {
    case FRAME_HCI:
    case FRAME_BCI:
        if (f->kind == FRAME_BCI && f->center_body >= 0 &&
            f->center_body < sys->count)
            fd->center_cur = sys->bodies[f->center_body].pos;
        fd->valid = true;
        return true;
    case FRAME_ORBITAL: {
        fd->parent = frame_find_parent(sys, f->focus_body);
        if (fd->parent < 0) return false;
        fd->parent_cur = sys->bodies[fd->parent].pos;
        orbital_basis(sys, f->focus_body, fd->parent, &fd->rx, &fd->ry, &fd->rz);
        fd->valid = true;
        return true;
    }
    case FRAME_BODYFIXED: {
        if (f->center_body < 0 || f->center_body >= sys->count) return false;
        fd->parent = frame_find_parent(sys, f->center_body);
        fd->center_cur = sys->bodies[f->center_body].pos;
        body_fixed_basis(sys, f->center_body, &fd->rx, &fd->ry, &fd->rz);
        fd->spin_omega = body_spin_omega(sys, f->center_body);
        /* Prime-meridian phase at sim t=0 so xCxF matches the gravity field:
         * W0 + spin*(t - t_ref) = (W0 - spin*t_ref) + spin*t. */
        const GravityModel *gf = sys->bodies[f->center_body].def.grav;
        fd->th0 = gf ? gf->w0 - gf->spin * gf->ref_epoch_s : 0.0;
        fd->valid = true;
        return true;
    }
    case FRAME_LPOINT: {
        if (f->primary1 < 0 || f->primary2 < 0 || f->primary1 >= sys->count ||
            f->primary2 >= sys->count)
            return false;
        /* Order primaries so primary1 is the heavier one. */
        int p1 = f->primary1, p2 = f->primary2;
        double m1 = sys->bodies[p1].def.mass, m2 = sys->bodies[p2].def.mass;
        if (m2 > m1) {
            int t = p1;
            p1 = p2;
            p2 = t;
            double tm = m1;
            m1 = m2;
            m2 = tm;
        }
        fd->frame.primary1 = p1;
        fd->frame.primary2 = p2;
        fd->mu = m2 / (m1 + m2);
        if (f->lpoint >= 1 && f->lpoint <= 3)
            fd->x_frac = solve_collinear(f->lpoint, fd->mu);
        /* Current primary states: the fallback L point + basis used when the
         * primary trails are empty / not yet index-aligned. */
        lpoint_state(fd, sys->bodies[p1].pos, sys->bodies[p1].vel,
                     sys->bodies[p2].pos, sys->bodies[p2].vel,
                     &fd->lcur_L, &fd->lcur_rx, &fd->lcur_ry, &fd->lcur_rz);
        fd->have_lcur = true;
        if (src_trails && !build_lpoint_cache(fd, src_trails)) {
            /* No index-aligned primary trails yet (e.g. right after a save
             * load only the ship's history exists): the current-primary-state
             * fallback above keeps the frame usable. */
            if (!fd->have_lcur) return false;
        }
        fd->valid = true;
        return true;
    }
    }
    return false;
}

void frame_data_free(FrameData *fd) {
    free(fd->lpos);
    free(fd->lx);
    free(fd->ly);
    free(fd->lz);
    fd->lpos = fd->lx = fd->ly = fd->lz = NULL;
    fd->cache_src = NULL;
    fd->cache_n = 0;
}

vec3 frame_apply(const FrameData *fd, const System *sys, vec3 world) {
    if (!fd || !fd->valid) return world;
    switch (fd->frame.kind) {
    case FRAME_BCI:
        return v3_sub(world, sys->bodies[fd->frame.center_body].pos);
    case FRAME_BODYFIXED:
        return fixed_apply(fd, v3_sub(world, sys->bodies[fd->frame.center_body].pos),
                           fd->th0 + fd->spin_omega * sys->sim_time);
    case FRAME_ORBITAL: {
        vec3 rel = v3_sub(world, sys->bodies[fd->parent].pos);
        return v3(v3_dot(fd->rx, rel), v3_dot(fd->ry, rel), v3_dot(fd->rz, rel));
    }
    case FRAME_LPOINT: {
        const Frame *f = &fd->frame;
        vec3 L, rx, ry, rz;
        lpoint_state(fd, sys->bodies[f->primary1].pos, sys->bodies[f->primary1].vel,
                     sys->bodies[f->primary2].pos, sys->bodies[f->primary2].vel,
                     &L, &rx, &ry, &rz);
        vec3 rel = v3_sub(world, L);
        return v3(v3_dot(rx, rel), v3_dot(ry, rel), v3_dot(rz, rel));
    }
    default:
        return world;
    }
}

/* Interpolate a trail at time t (binary search; times are strictly
 * increasing). */
static vec3 trail_at(const Trail *tr, double t) {
    if (!tr || tr->count <= 0) return v3(0, 0, 0);
    if (tr->count == 1) return tr->p[0];
    if (t <= tr->t[0]) return tr->p[0];
    if (t >= tr->t[tr->count - 1]) return tr->p[tr->count - 1];
    int lo = 0, hi = tr->count - 1;
    while (lo + 1 < hi) {
        int mid = (lo + hi) >> 1;
        if (tr->t[mid] <= t) lo = mid;
        else hi = mid;
    }
    double denom = tr->t[hi] - tr->t[lo];
    double f = denom > 0 ? (t - tr->t[lo]) / denom : 0.0;
    return v3_add(v3_scale(tr->p[lo], 1.0 - f), v3_scale(tr->p[hi], f));
}

vec3 frame_apply_time(const FrameData *fd, const Trail *src_trails, vec3 world, double t) {
    if (!fd || !fd->valid) return world;
    switch (fd->frame.kind) {
    case FRAME_BCI: {
        const Trail *c = &src_trails[fd->frame.center_body];
        vec3 cp = c->count > 0 ? trail_at(c, t) : fd->center_cur;
        return v3_sub(world, cp);
    }
    case FRAME_BODYFIXED: {
        const Trail *c = &src_trails[fd->frame.center_body];
        vec3 cp = c->count > 0 ? trail_at(c, t) : fd->center_cur;
        vec3 rel = v3_sub(world, cp);
        return fixed_apply(fd, rel, fd->th0 + fd->spin_omega * t);
    }
    case FRAME_ORBITAL: {
        const Trail *p = &src_trails[fd->parent];
        vec3 pp = p->count > 0 ? trail_at(p, t) : fd->parent_cur;
        vec3 rel = v3_sub(world, pp);
        return v3(v3_dot(fd->rx, rel), v3_dot(fd->ry, rel), v3_dot(fd->rz, rel));
    }
    case FRAME_LPOINT: {
        const Frame *f = &fd->frame;
        const Trail *t1 = &src_trails[f->primary1];
        const Trail *t2 = &src_trails[f->primary2];
        if (t1->count <= 0 || t2->count <= 0) {
            if (fd->have_lcur) {
                vec3 rel = v3_sub(world, fd->lcur_L);
                return v3(v3_dot(fd->lcur_rx, rel), v3_dot(fd->lcur_ry, rel),
                          v3_dot(fd->lcur_rz, rel));
            }
            return world;
        }
        double step = t1->count > 1
                          ? (t1->t[t1->count - 1] - t1->t[0]) / (t1->count - 1)
                          : 60.0;
        double dt = step > 1e-9 ? step : 60.0;
        vec3 r1 = trail_at(t1, t), r2 = trail_at(t2, t);
        vec3 v1 = v3_scale(v3_sub(trail_at(t1, t + dt), trail_at(t1, t - dt)),
                           1.0 / (2.0 * dt));
        vec3 v2 = v3_scale(v3_sub(trail_at(t2, t + dt), trail_at(t2, t - dt)),
                           1.0 / (2.0 * dt));
        vec3 L, rx, ry, rz;
        lpoint_state(fd, r1, v1, r2, v2, &L, &rx, &ry, &rz);
        vec3 rel = v3_sub(world, L);
        return v3(v3_dot(rx, rel), v3_dot(ry, rel), v3_dot(rz, rel));
    }
    default:
        return world;
    }
}

void frame_name(const Frame *f, const System *sys, char *buf, size_t n) {
    if (!f) {
        snprintf(buf, n, "%s", T("fmt_frame_hci"));
        return;
    }
    switch (f->kind) {
    case FRAME_HCI:
        snprintf(buf, n, "%s", T("fmt_frame_hci"));
        return;
    case FRAME_BCI: {
        if (f->center_body >= 0 && f->center_body < sys->count) {
            char a[2];
            body_abbrev(sys, f->center_body, a);
            snprintf(buf, n, T("fmt_frame_bci"), a,
                     sys->bodies[f->center_body].def.name);
        } else {
            snprintf(buf, n, "%s", T("fmt_frame_hci"));
        }
        return;
    }
    case FRAME_BODYFIXED: {
        if (f->center_body >= 0 && f->center_body < sys->count) {
            char a[2];
            body_abbrev(sys, f->center_body, a);
            const char *name = sys->bodies[f->center_body].def.name;
            snprintf(buf, n, T("fmt_frame_fixed"), a, a, name, name);
        } else {
            snprintf(buf, n, "%s", T("fmt_frame_hci"));
        }
        return;
    }
    case FRAME_ORBITAL: {
        if (f->focus_body >= 0 && f->focus_body < sys->count) {
            int parent = frame_find_parent(sys, f->focus_body);
            if (parent >= 0) {
                char a[2], b[2];
                body_abbrev(sys, f->focus_body, a);
                body_abbrev(sys, parent, b);
                snprintf(buf, n, T("fmt_frame_orb"), a, b,
                         sys->bodies[f->focus_body].def.name,
                         sys->bodies[parent].def.name);
            } else {
                snprintf(buf, n, "%s", T("fmt_frame_orb_none"));
            }
            return;
        }
        snprintf(buf, n, "%s", T("fmt_frame_orb_none"));
        return;
    }
    case FRAME_LPOINT: {
        if (f->primary1 >= 0 && f->primary1 < sys->count && f->primary2 >= 0 &&
            f->primary2 < sys->count) {
            char a[2], b[2];
            body_abbrev(sys, f->primary1, a);
            body_abbrev(sys, f->primary2, b);
            snprintf(buf, n, T("fmt_frame_lpoint"), a, b, f->lpoint,
                     sys->bodies[f->primary1].def.name,
                     sys->bodies[f->primary2].def.name, f->lpoint);
        } else {
            snprintf(buf, n, T("fmt_frame_lpoint_none"), f->lpoint);
        }
        return;
    }
    }
    snprintf(buf, n, "%s", T("fmt_frame_hci"));
}

/* The single body a frame is naturally measured against: the Sun for HCI,
 * the pinned body for BCI and BODYFIXED, the parent for ORBITAL, and -1 for
 * the L-point frames (synodic; there is no one centre). */
int frame_center_body(const Frame *f, const System *sys) {
    if (!f) {
        for (int i = 0; i < sys->count; i++)
            if (sys->bodies[i].def.type == BODY_STAR) return i;
        return sys->count > 0 ? 0 : -1;
    }
    switch (f->kind) {
    case FRAME_HCI:
        for (int i = 0; i < sys->count; i++)
            if (sys->bodies[i].def.type == BODY_STAR) return i;
        return sys->count > 0 ? 0 : -1;
    case FRAME_BCI:
    case FRAME_BODYFIXED:
        return (f->center_body >= 0 && f->center_body < sys->count)
                   ? f->center_body : -1;
    case FRAME_ORBITAL:
        return frame_find_parent(sys, f->focus_body);
    default:
        return -1;
    }
}

/* Speeds of the ship in the centred-inertial (xCI) and body-fixed (xCxF)
 * frames of the current frame's centre body.  The body-fixed velocity is the
 * analytic time-derivative of the same rotating transform the renderer uses
 * (frame_apply / frame_apply_trail), so the numbers match what the frame shows:
 * v_fix = R(-omega*t)·(v_ship - v_centre) + d/dt[R(-omega*t)]·(r_ship - r_centre),
 * where the second term is the spin of the frame at the ship's location. */
bool frame_ship_speeds(const System *sys, const Frame *f, int ship,
                       double *ci_ms, double *fix_ms) {
    if (!sys || !f || !ci_ms || !fix_ms) return false;
    int c = frame_center_body(f, sys);
    if (c < 0 || ship < 0 || ship >= sys->count) return false;
    vec3 r = v3_sub(sys->bodies[ship].pos, sys->bodies[c].pos);
    vec3 v = v3_sub(sys->bodies[ship].vel, sys->bodies[c].vel);
    *ci_ms = v3_len(v);
    double omega = body_spin_omega(sys, c);
    if (omega == 0.0) {
        *fix_ms = *ci_ms;   /* no spin: the fixed frame is the inertial one */
        return true;
    }
    vec3 rx, ry, rz;
    body_fixed_basis(sys, c, &rx, &ry, &rz);
    const GravityModel *gf = sys->bodies[c].def.grav;
    double th0 = gf ? gf->w0 - gf->spin * gf->ref_epoch_s : 0.0;
    double th = th0 + omega * sys->sim_time;
    double cc = cos(th), ss = sin(th);
    double bx = v3_dot(rx, r), by = v3_dot(ry, r);
    double vx = v3_dot(rx, v), vy = v3_dot(ry, v), vz = v3_dot(rz, v);
    /* R(-theta) = [[c, s], [-s, c]]; d/dt[R(-theta)] = omega*[[-s, c], [-c, -s]]. */
    double fx = cc * vx + ss * vy + omega * (-ss * bx + cc * by);
    double fy = -ss * vx + cc * vy + omega * (-cc * bx - ss * by);
    double fz = vz;
    *fix_ms = sqrt(fx * fx + fy * fy + fz * fz);
    return true;
}


