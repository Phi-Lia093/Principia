#include "spk.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform.h"

#define SPK_RECORD 1024   /* bytes per DAF file record */
#define SPK_MAXSEG 8192   /* segment cap (Ceres kernels carry 100+) */

static uint32_t rd_u32(const unsigned char *p, int le) {
    if (le)
        return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
               ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
           ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static double rd_f64(const unsigned char *p, int le) {
    uint64_t u;
    if (le)
        u = (uint64_t)p[0] | ((uint64_t)p[1] << 8) |
            ((uint64_t)p[2] << 16) | ((uint64_t)p[3] << 24) |
            ((uint64_t)p[4] << 32) | ((uint64_t)p[5] << 40) |
            ((uint64_t)p[6] << 48) | ((uint64_t)p[7] << 56);
    else
        u = (uint64_t)p[7] | ((uint64_t)p[6] << 8) |
            ((uint64_t)p[5] << 16) | ((uint64_t)p[4] << 24) |
            ((uint64_t)p[3] << 32) | ((uint64_t)p[2] << 40) |
            ((uint64_t)p[1] << 48) | ((uint64_t)p[0] << 56);
    double v;
    memcpy(&v, &u, 8);
    return v;
}

int spk_open(Spk *s, const char *path) {
    memset(s, 0, sizeof(*s));

    size_t map_len = 0;
    void *m = plat_map_file(path, &map_len, true);   /* writable: endian swap */
    if (!m) {
        fprintf(stderr, "spk: cannot open %s\n", path);
        return 0;
    }
    if (map_len < 1024) {
        fprintf(stderr, "spk: %s is too short\n", path);
        plat_unmap(m, map_len);
        return 0;
    }
    s->map = (unsigned char *)m;
    s->map_len = map_len;

    const unsigned char *fr = s->map;   /* file record = record 1 */
    if (memcmp(fr, "DAF/", 4) != 0) {
        fprintf(stderr, "spk: %s is not a DAF file\n", path);
        spk_close(s);
        return 0;
    }
    int le = 1;
    if (memcmp(fr + 88, "LTL-IEEE", 8) == 0) le = 1;
    else if (memcmp(fr + 88, "BIG-IEEE", 8) == 0) le = 0;
    else {
        fprintf(stderr, "spk: %s: unknown architecture marker\n", path);
        spk_close(s);
        return 0;
    }
    if (rd_u32(fr + 8, le) != 2 || rd_u32(fr + 12, le) != 6) {
        fprintf(stderr, "spk: %s: unsupported summary shape\n", path);
        spk_close(s);
        return 0;
    }
    uint32_t fward = rd_u32(fr + 76, le);
    if (fward == 0) {
        fprintf(stderr, "spk: %s: no summary records\n", path);
        spk_close(s);
        return 0;
    }

    const int summary_step = 40;   /* 2 doubles + 6 ints, 8-aligned */
    s->target = (int *)calloc(SPK_MAXSEG, sizeof(int));
    s->center = (int *)calloc(SPK_MAXSEG, sizeof(int));
    s->type   = (int *)calloc(SPK_MAXSEG, sizeof(int));
    s->start  = (double *)calloc(SPK_MAXSEG, sizeof(double));
    s->end    = (double *)calloc(SPK_MAXSEG, sizeof(double));
    s->init   = (double *)calloc(SPK_MAXSEG, sizeof(double));
    s->intlen = (double *)calloc(SPK_MAXSEG, sizeof(double));
    s->nrec   = (int *)calloc(SPK_MAXSEG, sizeof(int));
    s->rsize  = (int *)calloc(SPK_MAXSEG, sizeof(int));
    s->ncoef  = (int *)calloc(SPK_MAXSEG, sizeof(int));
    s->recs   = (double **)calloc(SPK_MAXSEG, sizeof(double *));
    if (!s->target || !s->center || !s->type || !s->start || !s->end ||
        !s->init || !s->intlen || !s->nrec || !s->rsize || !s->ncoef ||
        !s->recs) {
        fprintf(stderr, "spk: %s: out of memory\n", path);
        spk_close(s);
        return 0;
    }

    s->nseg = 0;
    uint32_t rec = fward;
    for (int guard = 0; rec != 0 && guard < 64 && s->nseg < SPK_MAXSEG;
         guard++) {
        size_t base = (size_t)(rec - 1) * SPK_RECORD;
        if (base + SPK_RECORD > s->map_len) break;
        const unsigned char *rr = s->map + base;
        double next_d = rd_f64(rr, le);
        int nsum = (int)rd_f64(rr + 16, le);
        if (nsum > 25) nsum = 25;   /* (1024 - 24) / 40 */
        for (int i = 0; i < nsum && s->nseg < SPK_MAXSEG; i++) {
            const unsigned char *ss = rr + 24 + (size_t)i * summary_step;
            double start = rd_f64(ss, le);
            double end   = rd_f64(ss + 8, le);
            int target = (int)rd_u32(ss + 16, le);
            int center = (int)rd_u32(ss + 20, le);
            int frame  = (int)rd_u32(ss + 24, le);
            int type   = (int)rd_u32(ss + 28, le);
            uint32_t sw = rd_u32(ss + 32, le);
            uint32_t ew = rd_u32(ss + 36, le);
            if (type != 2 && type != 3) continue;
            if (frame != 1) continue;   /* only the J2000 frame */
            if (sw < 1 || (size_t)ew * 8 > s->map_len || ew < sw + 4) continue;
            int k = s->nseg;
            const unsigned char *tail = s->map + (size_t)(ew - 1) * 8;
            double init = rd_f64(tail - 24, le);
            double intlen = rd_f64(tail - 16, le);
            double rsize_d = rd_f64(tail - 8, le);
            double nrec_d = rd_f64(tail, le);
            int rsize = (int)rsize_d;
            int nrec = (int)nrec_d;
            int comp = (type == 2) ? 3 : 6;
            int ncoef = (rsize - 2) / comp;
            if (ncoef < 1 || intlen <= 0.0 || nrec < 1) continue;
            s->target[k] = target;
            s->center[k] = center;
            s->type[k] = type;
            s->start[k] = start;
            s->end[k] = end;
            s->init[k] = init;
            s->intlen[k] = intlen;
            s->nrec[k] = nrec;
            s->rsize[k] = rsize;
            s->ncoef[k] = ncoef;
            s->recs[k] = (double *)(s->map + (size_t)(sw - 1) * 8);
            s->nseg++;
        }
        rec = (uint32_t)next_d;
    }
    if (s->nseg == 0) {
        fprintf(stderr, "spk: %s: no usable type 2/3 segments\n", path);
        spk_close(s);
        return 0;
    }

    /* Big-endian kernels (BIG-IEEE, e.g. the Ceres/Vesta small-body files)
     * store every double big-endian.  The header/summary/descriptor reads
     * above use rd_f64(le) so the metadata arrays are already correct, but
     * seg_state reads the record COEFFICIENTS as native doubles - which
     * would garble a big-endian kernel on a little-endian host.  Swap the
     * whole file image in place (MAP_PRIVATE copy-on-write: the on-disk file
     * is untouched) so every later read is native. */
    if (!le) {
        size_t nwords = s->map_len / 8;
        for (size_t w = 0; w < nwords; w++) {
            unsigned char *p = s->map + w * 8;
            unsigned char t;
            t = p[0]; p[0] = p[7]; p[7] = t;
            t = p[1]; p[1] = p[6]; p[6] = t;
            t = p[2]; p[2] = p[5]; p[5] = t;
            t = p[3]; p[3] = p[4]; p[4] = t;
        }
    }
    return 1;
}

void spk_close(Spk *s) {
    if (s->map) {
        plat_unmap(s->map, s->map_len);
        s->map = NULL;
        s->map_len = 0;
    }
    free(s->target); free(s->center); free(s->type);
    free(s->start); free(s->end); free(s->init); free(s->intlen);
    free(s->nrec); free(s->rsize); free(s->ncoef); free(s->recs);
    memset(s, 0, sizeof(*s));
}

int spk_has(const Spk *s, int naif_id) {
    for (int k = 0; k < s->nseg; k++)
        if (s->target[k] == naif_id) return 1;
    return 0;
}

/* Sum of c[0..n-1] * T_k(x), evaluated with Clenshaw. */
static double cheb_sum(double x, const double *c, int n) {
    double d1 = 0.0, d2 = 0.0;
    for (int i = n - 1; i > 0; i--) {
        double d0 = 2.0 * x * d1 - d2 + c[i];
        d2 = d1;
        d1 = d0;
    }
    return x * d1 - d2 + c[0];
}

/* d/dx of the same sum: sum_{k=1}^{n-1} k c[k] U_{k-1}(x). */
static double cheb_deriv(double x, const double *c, int n) {
    double d1 = 0.0, d2 = 0.0;
    for (int i = n - 1; i > 0; i--) {
        double d0 = 2.0 * x * d1 - d2 + (double)i * c[i];
        d2 = d1;
        d1 = d0;
    }
    return d1;
}

static bool seg_state(const Spk *s, int k, double tdb_s, vec3 *pos, vec3 *vel) {
    if (tdb_s < s->start[k] || tdb_s > s->end[k]) return false;
    double dt = tdb_s - s->init[k];
    long rec = (long)(dt / s->intlen[k]);
    if (rec < 0) rec = 0;
    if (rec >= s->nrec[k]) rec = s->nrec[k] - 1;
    double off = dt - (double)rec * s->intlen[k];
    if (off < 0.0) off = 0.0;
    if (off > s->intlen[k]) off = s->intlen[k];
    double x = 2.0 * off / s->intlen[k] - 1.0;
    const double *r = s->recs[k] + (size_t)rec * s->rsize[k];
    const int nc = s->ncoef[k];
    double px[3], vx[3];
    for (int c = 0; c < 3; c++) {
        const double *co = r + 2 + (size_t)c * nc;
        px[c] = cheb_sum(x, co, nc);
        if (s->type[k] == 2)
            vx[c] = cheb_deriv(x, co, nc) * (2.0 / s->intlen[k]);  /* km/s */
        else
            vx[c] = cheb_sum(x, co + (size_t)3 * nc, nc);          /* km/s */
    }
    pos->x = px[0] * 1000.0; pos->y = px[1] * 1000.0; pos->z = px[2] * 1000.0;
    vel->x = vx[0] * 1000.0; vel->y = vx[1] * 1000.0; vel->z = vx[2] * 1000.0;
    return true;
}

/* Resolve the center chain of a segment state in ONE kernel.  When `hint` is
 * non-NULL it carries the last-used segment for `naif`, so the time-ordered
 * queries of an integration hit O(1).  Returns false when no segment of the
 * target covers `tdb_s`. */
static bool state_of(const Spk *s, int naif, double tdb_s, vec3 *pos, vec3 *vel,
                     int depth, SpkHint *hint) {
    if (naif == 0) { *pos = v3(0, 0, 0); *vel = v3(0, 0, 0); return true; }
    if (depth > 8) return false;

    /* Fast path: the hinted segment (same kernel). */
    if (hint && hint->seg >= 0 && hint->seg < s->nseg &&
        s->target[hint->seg] == naif) {
        vec3 p, v;
        if (seg_state(s, hint->seg, tdb_s, &p, &v)) {
            if (s->center[hint->seg] == 0) {
                *pos = p; *vel = v;
                return true;
            }
            SpkHint ch = {hint->kern, -1};
            vec3 pc, vc;
            if (state_of(s, s->center[hint->seg], tdb_s, &pc, &vc, depth + 1,
                         &ch)) {
                *pos = v3_add(p, pc);
                *vel = v3_add(v, vc);
                return true;
            }
        }
    }

    /* Scan every segment of this target: the kernel may hold several eras,
     * and the first (oldest) one may not cover the query time. */
    for (int k = 0; k < s->nseg; k++) {
        if (s->target[k] != naif) continue;
        vec3 p, v;
        if (!seg_state(s, k, tdb_s, &p, &v)) continue;
        if (s->center[k] == 0) {
            *pos = p; *vel = v;
            if (hint) hint->seg = k;
            return true;
        }
        SpkHint ch = {hint ? hint->kern : -1, -1};
        vec3 pc, vc;
        if (!state_of(s, s->center[k], tdb_s, &pc, &vc, depth + 1, &ch))
            continue;
        *pos = v3_add(p, pc);
        *vel = v3_add(v, vc);
        if (hint) hint->seg = k;
        return true;
    }
    return false;
}

bool spk_state(const Spk *s, int naif_id, double tdb_s, vec3 *pos, vec3 *vel) {
    return state_of(s, naif_id, tdb_s, pos, vel, 0, NULL);
}

bool spk_pos(const Spk *s, int naif_id, double tdb_s, vec3 *pos) {
    vec3 vel;
    return spk_state(s, naif_id, tdb_s, pos, &vel);
}

/* ---- Multi-kernel sets ------------------------------------------------ */

int spkset_open(SpkSet *set, const char *const *paths, int n) {
    memset(set, 0, sizeof(*set));
    if (n <= 0) return 0;
    set->k = (Spk *)calloc((size_t)n, sizeof(Spk));
    if (!set->k) return 0;
    set->n = 0;
    for (int i = 0; i < n; i++) {
        if (!spk_open(&set->k[i], paths[i])) {
            fprintf(stderr, "spk: skipping kernel %d (%s): cannot open - the "
                            "bodies it carries fall back to the integrator\n",
                    i, paths[i]);
            continue;
        }
        set->n++;
    }
    return set->n;
}

void spkset_close(SpkSet *set) {
    for (int i = 0; i < set->n; i++) spk_close(&set->k[i]);
    free(set->k);
    memset(set, 0, sizeof(*set));
}

int spkset_has(const SpkSet *set, int naif_id) {
    for (int i = 0; i < set->n; i++)
        if (spk_has(&set->k[i], naif_id)) return 1;
    return 0;
}

static bool spkset_state_depth(const SpkSet *set, int naif, double tdb_s,
                               vec3 *pos, vec3 *vel, int depth,
                               SpkHint *hint);

bool spkset_state(const SpkSet *set, int naif_id, double tdb_s, vec3 *pos,
                  vec3 *vel, SpkHint *hint) {
    return spkset_state_depth(set, naif_id, tdb_s, pos, vel, 0, hint);
}

static bool spkset_state_depth(const SpkSet *set, int naif, double tdb_s,
                               vec3 *pos, vec3 *vel, int depth,
                               SpkHint *hint) {
    if (naif == 0) { *pos = v3(0, 0, 0); *vel = v3(0, 0, 0); return true; }
    if (depth > 8) return false;

    /* Fast path: the hinted (kernel, segment) of the TOP-LEVEL target - the
     * time-ordered queries of an integration hit O(1). */
    int kern = -1, seg = -1;
    if (hint && hint->kern >= 0 && hint->kern < set->n && hint->seg >= 0) {
        const Spk *s = &set->k[hint->kern];
        if (hint->seg < s->nseg && s->target[hint->seg] == naif &&
            seg_state(s, hint->seg, tdb_s, pos, vel)) {
            kern = hint->kern;
            seg = hint->seg;
        }
    }
    /* Scan every kernel/segment of this target: the kernel set may hold
     * several eras, and the first (oldest) one may not cover the query time.
     * The first covering segment wins. */
    if (kern < 0) {
        for (int i = 0; i < set->n && kern < 0; i++) {
            const Spk *s = &set->k[i];
            for (int k = 0; k < s->nseg; k++) {
                if (s->target[k] != naif) continue;
                if (!seg_state(s, k, tdb_s, pos, vel)) continue;
                kern = i;
                seg = k;
                if (hint) { hint->kern = i; hint->seg = k; }
                break;
            }
        }
        if (kern < 0) return false;
    }
    /* Resolve the center chain ACROSS the whole set: the moon kernels are
     * centered on their planet (e.g. Ceres on the Sun), which lives in a
     * different kernel (de440s). */
    int c = set->k[kern].center[seg];
    if (c == 0) return true;
    SpkHint ch = {-1, -1};
    vec3 pc, vc;
    if (!spkset_state_depth(set, c, tdb_s, &pc, &vc, depth + 1, &ch))
        return false;
    *pos = v3_add(*pos, pc);
    *vel = v3_add(*vel, vc);
    return true;
}

bool spkset_state_u(const SpkSet *set, int naif_id, double tdb_s, vec3 *pos,
                    vec3 *vel) {
    return spkset_state(set, naif_id, tdb_s, pos, vel, NULL);
}

bool spkset_coverage(const SpkSet *set, int naif_id, double *t0, double *t1) {
    bool any = false;
    for (int i = 0; i < set->n; i++) {
        const Spk *s = &set->k[i];
        for (int k = 0; k < s->nseg; k++) {
            if (s->target[k] != naif_id) continue;
            if (!any) { *t0 = s->start[k]; *t1 = s->end[k]; any = true; }
            else {
                if (s->start[k] < *t0) *t0 = s->start[k];
                if (s->end[k] > *t1) *t1 = s->end[k];
            }
        }
    }
    return any;
}
