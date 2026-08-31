#ifndef SPK_H
#define SPK_H

#include <stdbool.h>
#include <stddef.h>

#include "vec3.h"

/* Minimal reader for NASA SPICE SPK ephemeris kernels (DAF binary files),
 * supporting segment types 2 (Chebyshev position) and 3 (position+velocity).
 * The file bytes are memory-mapped; each query is an O(1) Chebyshev
 * evaluation.  Returns SI units: positions in metres, velocities in m/s.
 * Time is TDB seconds past J2000 (JD 2451545.0).
 *
 * A single kernel may hold several segments for the same target (one per
 * epoch range - the JPL satellite kernels split their coverage into two or
 * more eras).  Lookups scan every segment of the target, and the optional
 * SpkHint caches the last used (kernel, segment) so the time-ordered queries
 * of an integration stay O(1). */

typedef struct {
    int nseg;
    int *target;     /* NAIF id of the target body  */
    int *center;     /* NAIF id of the center body  */
    int *type;       /* 2 or 3                      */
    double *start;   /* coverage: TDB s past J2000  */
    double *end;
    double *init;    /* epoch of the first Chebyshev record */
    double *intlen;  /* record length, seconds       */
    int *nrec;       /* number of records            */
    int *rsize;      /* record size in DP words (incl. MID/RADIUS) */
    int *ncoef;      /* Chebyshev coefficients per component */
    double **recs;   /* pointer to record 0 of each segment */
    unsigned char *map;   /* whole file, memory-mapped (owned) */
    size_t map_len;
} Spk;

/* A set of kernels queried in order: the first kernel containing the target
 * (and covering the requested time) wins.  Owned by spkset_open/spkset_close.
 * Every game kernel set is a SpkSet; a lone Spk is kept for tests. */
typedef struct {
    Spk *k;      /* n kernels, each opened        */
    int n;
} SpkSet;

/* Returns 1 on success; prints a diagnostic to stderr on failure. */
int  spk_open(Spk *s, const char *path);
void spk_close(Spk *s);
int  spk_has(const Spk *s, int naif_id);

/* Position/velocity of `naif_id` at TDB seconds past J2000, resolving the
 * center chain to the solar-system barycenter (the kernel's convention).
 * Returns false when the body is unknown or the time falls outside the
 * kernel's coverage. */
bool spk_state(const Spk *s, int naif_id, double tdb_s, vec3 *pos, vec3 *vel);
bool spk_pos(const Spk *s, int naif_id, double tdb_s, vec3 *pos);

/* ---- Multi-kernel sets ------------------------------------------------ */

/* Open `n` kernels (paths array).  Unopenable kernels are SKIPPED with a
 * warning (the caller's fallback handles their bodies); the return value is
 * the number of kernels opened (0 = none).  The caller must match with
 * spkset_close. */
int  spkset_open(SpkSet *set, const char *const *paths, int n);
void spkset_close(SpkSet *set);
int  spkset_has(const SpkSet *set, int naif_id);

/* Per-target lookup hint: caches the last (kernel, segment) that matched, so
 * time-ordered queries skip the scan.  Zero-initialise once per integration
 * (one per queried body) and reuse across calls.  Not shared across threads. */
typedef struct {
    int kern;   /* kernel index, or -1 */
    int seg;    /* segment index, or -1 */
} SpkHint;

bool spkset_state(const SpkSet *set, int naif_id, double tdb_s, vec3 *pos,
                  vec3 *vel, SpkHint *hint);
bool spkset_state_u(const SpkSet *set, int naif_id, double tdb_s, vec3 *pos,
                    vec3 *vel);

/* Combined TDB coverage of `naif_id` across every kernel (false when the
 * body is not in the set at all). */
bool spkset_coverage(const SpkSet *set, int naif_id, double *t0, double *t1);

#endif
