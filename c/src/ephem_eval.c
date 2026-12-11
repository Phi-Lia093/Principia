#include "core_internal.h"

static double rd_f64(const uint8_t *p, int le) {
    uint64_t u;
    if (le) {
        u = (uint64_t)p[0] | ((uint64_t)p[1] << 8) | ((uint64_t)p[2] << 16) |
            ((uint64_t)p[3] << 24) | ((uint64_t)p[4] << 32) |
            ((uint64_t)p[5] << 40) | ((uint64_t)p[6] << 48) |
            ((uint64_t)p[7] << 56);
    } else {
        u = (uint64_t)p[7] | ((uint64_t)p[6] << 8) | ((uint64_t)p[5] << 16) |
            ((uint64_t)p[4] << 24) | ((uint64_t)p[3] << 32) |
            ((uint64_t)p[2] << 40) | ((uint64_t)p[1] << 48) |
            ((uint64_t)p[0] << 56);
    }
    double v;
    memcpy(&v, &u, sizeof(v));
    return v;
}

/* Coefficient read.  Little-endian files (all kernels except Ceres/Vesta) are
 * native doubles in the mapping: a plain aligned memcpy compiles to one load.
 * Only BIG-IEEE kernels pay for the byte assembly. */
static inline double coef_at(const uint8_t *rec, int le, int idx) {
    const uint8_t *p = rec + (size_t)idx * 8;
    double v;
    if (le) {
        memcpy(&v, p, sizeof(v));
        return v;
    }
    return rd_f64(p, 0);
}

/* Clenshaw sum of c[0..n-1] * T_k(x). */
static double cheb_sum(const uint8_t *rec, int le, int start, int n, double x) {
    double d1 = 0.0, d2 = 0.0;
    for (int i = n - 1; i > 0; i--) {
        double ci = coef_at(rec, le, start + i);
        double d0 = 2.0 * x * d1 - d2 + ci;
        d2 = d1;
        d1 = d0;
    }
    double c0 = coef_at(rec, le, start);
    return x * d1 - d2 + c0;
}

/* d/dx of the same sum. */
static double cheb_deriv(const uint8_t *rec, int le, int start, int n, double x) {
    double d1 = 0.0, d2 = 0.0;
    for (int i = n - 1; i > 0; i--) {
        double ci = coef_at(rec, le, start + i);
        double d0 = 2.0 * x * d1 - d2 + (double)i * ci;
        d2 = d1;
        d1 = d0;
    }
    return d1;
}

static int seg_state(const pc_ephem_seg *s, double tdb, pc_vec3 *pos, pc_vec3 *vel) {
    if (tdb < s->t0 || tdb > s->t1) return 0;
    double dt = tdb - s->init;
    long rec = (long)(dt / s->intlen);
    if (rec < 0) rec = 0;
    if (rec >= s->nrec) rec = s->nrec - 1;
    double off = dt - (double)rec * s->intlen;
    if (off < 0.0) off = 0.0;
    if (off > s->intlen) off = s->intlen;
    double x = 2.0 * off / s->intlen - 1.0;
    const uint8_t *r = s->base + (size_t)rec * (size_t)s->rsize * 8;
    const int nc = s->ncoef;
    double p[3], v[3];
    for (int c = 0; c < 3; c++) {
        int base = 2 + c * nc;
        p[c] = cheb_sum(r, s->le, base, nc, x);
        if (s->type == 2)
            v[c] = cheb_deriv(r, s->le, base, nc, x) * (2.0 / s->intlen); /* km/s */
        else
            v[c] = cheb_sum(r, s->le, base + 3 * nc, nc, x); /* km/s */
    }
    /* km -> m */
    pos->x = p[0] * 1000.0;
    pos->y = p[1] * 1000.0;
    pos->z = p[2] * 1000.0;
    vel->x = v[0] * 1000.0;
    vel->y = v[1] * 1000.0;
    vel->z = v[2] * 1000.0;
    return 1;
}

static const pc_naif_map *find_naif(const pc_world *w, int32_t naif) {
    int lo = 0, hi = w->n_naifs - 1;
    while (lo <= hi) {
        int mid = (lo + hi) / 2;
        if (w->naifs[mid].naif == naif) return &w->naifs[mid];
        if (w->naifs[mid].naif < naif) lo = mid + 1;
        else hi = mid - 1;
    }
    return NULL;
}

static int state_rec(const pc_world *w, int32_t naif, double tdb, int32_t *hint,
                     pc_vec3 *pos, pc_vec3 *vel, int depth) {
    if (naif == 0) {
        *pos = pcv3(0, 0, 0);
        *vel = pcv3(0, 0, 0);
        return 1;
    }
    if (depth > 8) return 0;

    int32_t seg = -1;
    if (hint && *hint >= 0 && *hint < w->n_segs && w->segs[*hint].naif == naif) {
        if (seg_state(&w->segs[*hint], tdb, pos, vel)) seg = *hint;
    }
    if (seg < 0) {
        const pc_naif_map *m = find_naif(w, naif);
        if (!m) return 0;
        for (int32_t k = m->first_seg; k < m->first_seg + m->seg_count; k++) {
            const pc_ephem_seg *s = &w->segs[k];
            if (s->naif != naif) continue;
            if (!seg_state(s, tdb, pos, vel)) continue;
            seg = k;
            if (hint) *hint = k;
            break;
        }
    }
    if (seg < 0) return 0;

    int32_t center = w->segs[seg].center;
    if (center == 0) return 1;
    pc_vec3 pc, vc;
    int32_t chint = -1;
    if (!state_rec(w, center, tdb, &chint, &pc, &vc, depth + 1)) return 0;
    *pos = pcv_add(*pos, pc);
    *vel = pcv_add(*vel, vc);
    return 1;
}

int pc_ephem_state(const pc_world *w, int32_t naif, double tdb, int32_t *hint,
                   pc_vec3 *pos, pc_vec3 *vel) {
    return state_rec(w, naif, tdb, hint, pos, vel, 0);
}
