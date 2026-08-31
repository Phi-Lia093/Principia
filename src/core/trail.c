#include "trail.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

void trail_init(Trail *tr, int cap) {
    memset(tr, 0, sizeof(*tr));
    tr->cap = cap > 0 ? cap : 0;
    tr->unbounded = false;
    if (tr->cap > 0) {
        tr->p = (vec3 *)malloc(sizeof(vec3) * tr->cap);
        tr->t = (double *)malloc(sizeof(double) * tr->cap);
    }
}

void trail_ensure(Trail *tr, int need) {
    if (!tr || need <= tr->cap) return;
    int ncap = tr->cap > 0 ? tr->cap : 64;
    while (ncap < need) ncap *= 2;
    vec3 *np = (vec3 *)realloc(tr->p, sizeof(vec3) * (size_t)ncap);
    if (!np) return;
    tr->p = np;
    double *nt = (double *)realloc(tr->t, sizeof(double) * (size_t)ncap);
    if (!nt) return;
    tr->t = nt;
    tr->cap = ncap;
}

void trail_clear(Trail *tr) { tr->count = 0; }

void trail_free(Trail *tr) {
    free(tr->p);
    free(tr->t);
    tr->p = NULL;
    tr->t = NULL;
    tr->count = tr->cap = 0;
}

/* Drop every other point (memory safety net for single-trail callers). */
static void trail_thin(Trail *tr) {
    int n = 0;
    for (int i = 0; i < tr->count; i += 2) {
        tr->p[n] = tr->p[i];
        tr->t[n] = tr->t[i];
        n++;
    }
    tr->count = n;
}

void trail_push(Trail *tr, vec3 p, double t) {
    if (tr->count >= tr->cap) {
        if (tr->unbounded) trail_ensure(tr, tr->cap > 0 ? tr->cap * 2 : 64);
        else trail_thin(tr);
    }
    if (tr->count >= tr->cap && !tr->unbounded) return;
    tr->p[tr->count] = p;
    tr->t[tr->count] = t;
    tr->count++;
}

void trail_append(Trail *tr, vec3 p, double t) {
    if (tr->count >= tr->cap) {
        /* Caller thins first for bounded trails; an unbounded trail just grows. */
        if (!tr->unbounded) return;
        trail_ensure(tr, tr->cap > 0 ? tr->cap * 2 : 64);
    }
    tr->p[tr->count] = p;
    tr->t[tr->count] = t;
    tr->count++;
}

int trail_lower_bound(const Trail *tr, double t) {
    int lo = 0, hi = tr->count;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (tr->t[mid] < t) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

int trail_upper_bound(const Trail *tr, double t) {
    int lo = 0, hi = tr->count;
    while (lo < hi) {
        int mid = lo + (hi - lo) / 2;
        if (tr->t[mid] <= t) lo = mid + 1;
        else hi = mid;
    }
    return lo;
}

bool trail_position_at(const Trail *tr, double t, vec3 *out) {
    if (!tr || tr->count <= 0) return false;
    if (tr->count == 1 || t <= tr->t[0]) { *out = tr->p[0]; return true; }
    int hi = trail_upper_bound(tr, t);
    if (hi >= tr->count) { *out = tr->p[tr->count - 1]; return true; }
    int lo = hi > 0 ? hi - 1 : 0;
    double denom = tr->t[hi] - tr->t[lo];
    double f = denom > 0 ? (t - tr->t[lo]) / denom : 0.0;
    *out = v3_add(v3_scale(tr->p[lo], 1.0 - f), v3_scale(tr->p[hi], f));
    return true;
}

void trail_trim_older_than(Trail *tr, double t_min) {
    if (!tr || tr->count <= 0) return;
    int i = trail_lower_bound(tr, t_min);
    if (i <= 0) return;
    if (i >= tr->count) {
        tr->count = 0;
        return;
    }
    int n = tr->count - i;
    memmove(tr->p, tr->p + i, sizeof(vec3) * (size_t)n);
    memmove(tr->t, tr->t + i, sizeof(double) * (size_t)n);
    tr->count = n;
}

/* ------------------------------------------------------------------ */
/* Curvature-aware, alignment-preserving thinning.                    */
/*                                                                    */
/* Long prediction horizons outgrow a fixed per-body point budget,    */
/* and dropping every other point made a fast orbit look like a sharp */
/* polygon.  Instead each body's polyline is simplified with the      */
/* Douglas-Peucker algorithm at a per-body tolerance tau[b] (world    */
/* metres): a kept point is never more than tau[b] from the true      */
/* trajectory, so curved parts keep every sample they need while      */
/* nearly-straight cruise is decimated.                               */
/*                                                                    */
/* The trails are built in lockstep and share one time grid, so the   */
/* keep-mask is the UNION of every body's simplification plus the     */
/* newest and first samples (the regions the camera zooms into), and  */
/* it is applied to every trail identically: index k stays the same   */
/* sim time in all trails (frames and apsides depend on that).        */
/* ------------------------------------------------------------------ */

#define TRAIL_THIN_TAIL 4096   /* always keep the newest N samples */

/* Douglas-Peucker: marks the kept indices of one polyline. keep[] is
 * expected zeroed; the endpoints are always kept. */
static void dp_simplify(const Trail *tr, int n, double tau, unsigned char *keep) {
    if (n <= 0) return;
    keep[0] = 1;
    if (n == 1) return;
    keep[n - 1] = 1;
    if (n == 2) return;

    /* Iterative stack of (start, end) open segments so a long trail can
     * never overflow the C stack. */
    int *stack = (int *)malloc(sizeof(int) * 2u * (size_t)n);
    if (!stack) {
        for (int i = 0; i < n; i++) keep[i] = 1;   /* OOM: keep everything */
        return;
    }
    int sp = 0;
    stack[sp++] = 0;
    stack[sp++] = n - 1;
    while (sp > 0) {
        int j = stack[--sp], i = stack[--sp];
        if (j - i < 2) continue;
        vec3 a = tr->p[i], ab = v3_sub(tr->p[j], a);
        double lab = v3_len(ab);
        double maxd = -1.0;
        int arg = -1;
        for (int k = i + 1; k < j; k++) {
            double d = lab > 1e-12
                           ? v3_len(v3_cross(v3_sub(tr->p[k], a),
                                             v3_scale(ab, 1.0 / lab)))
                           : v3_dist(tr->p[k], a);
            if (d > maxd) { maxd = d; arg = k; }
        }
        if (arg >= 0 && maxd > tau) {
            keep[arg] = 1;
            stack[sp++] = i; stack[sp++] = arg;
            stack[sp++] = arg; stack[sp++] = j;
        }
    }
    free(stack);
}

void trail_thin_adaptive(Trail *trails, int n_trails, const double *tau) {
    if (!trails || n_trails <= 0) return;
    const int n = trails[0].count;
    const int cap = trails[0].cap;
    if (n <= 2 || cap <= 0) return;

    unsigned char *keep = (unsigned char *)malloc((size_t)n);
    unsigned char *any  = (unsigned char *)malloc((size_t)n);
    if (!keep || !any) { free(keep); free(any); return; }

    /* Soft target: keep headroom so the thin runs every ~cap/4 accepted
     * steps instead of on every push (amortized cost). */
    const int target = cap - cap / 4;

    int tail = TRAIL_THIN_TAIL;
    if (tail > cap / 4) tail = cap / 4;
    if (tail > n / 4)   tail = n / 4;
    if (tail < 1)       tail = 1;

    double tau_scale = 1.0;
    int kept = 0;
    for (int iter = 0; iter < 8; iter++) {
        memset(any, 0, (size_t)n);
        /* Always keep the newest samples (camera zooms into the recent
         * trail) and the first samples (the prediction's near-present). */
        for (int i = 0; i < tail; i++) any[i] = 1;
        for (int i = n - tail; i < n; i++) any[i] = 1;
        for (int b = 0; b < n_trails; b++) {
            memset(keep, 0, (size_t)n);
            dp_simplify(&trails[b], n, tau[b] * tau_scale, keep);
            for (int i = 0; i < n; i++) any[i] |= keep[i];
        }
        kept = 0;
        for (int i = 0; i < n; i++) kept += any[i] ? 1 : 0;
        if (kept <= target) break;
        tau_scale *= 4.0;
    }

    /* If curvature alone cannot stay under the cap, fall back to a uniform
     * half, then to the bare endpoints - the count is always bounded. */
    if (kept >= n || kept > cap) {
        memset(any, 0, (size_t)n);
        for (int i = 0; i < n; i += 2) any[i] = 1;
        for (int i = 0; i < tail; i++) any[i] = 1;
        for (int i = n - tail; i < n; i++) any[i] = 1;
        kept = 0;
        for (int i = 0; i < n; i++) kept += any[i] ? 1 : 0;
        if (kept >= n || kept > cap) {
            memset(any, 0, (size_t)n);
            for (int i = 0; i < n; i += 2) any[i] = 1;
            kept = 0;
            for (int i = 0; i < n; i++) kept += any[i] ? 1 : 0;
            if (kept >= n || kept > cap) {
                memset(any, 0, (size_t)n);
                any[0] = 1;
                any[n - 1] = 1;
                kept = 2;
                if (kept > cap) { any[n - 1] = 0; kept = 1; }
            }
        }
    }

    /* Compaction: the same kept indices for every trail. */
    if (kept < n) {
        int w = 0;
        for (int i = 0; i < n; i++) {
            if (!any[i]) continue;
            if (w != i) {
                for (int b = 0; b < n_trails; b++) {
                    trails[b].p[w] = trails[b].p[i];
                    trails[b].t[w] = trails[b].t[i];
                }
            }
            w++;
        }
        for (int b = 0; b < n_trails; b++) trails[b].count = w;
    }

    free(keep);
    free(any);
}
