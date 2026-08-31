#ifndef HISTENC_H
#define HISTENC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "trail.h"

/* History-bin codec: serializes a Trail (sim time + world position per point)
 * into a compact lossless binary form that LZMA loves.
 *
 * Layout (little-endian):
 *   u32 version (1)
 *   u32 n                     (number of points; 0 = empty)
 *   if n > 0:
 *     f64 t0, x0, y0, z0      (point 0, absolute)
 *     then, for points 1..n-1, COLUMN-WISE first-order deltas:
 *       f64 dt[i] (t[i]-t[i-1])   for all i
 *       f64 dx[i] (x[i]-x[i-1])
 *       f64 dy[i] (y[i]-y[i-1])
 *       f64 dz[i] (z[i]-z[i-1])
 *
 * Deltas are exact in IEEE-754, so decode is bit-identical to the input;
 * the columnar order makes the shared high bytes of every delta predictably
 * compressible by LZMA (the archive layer packs one whole world archive as a
 * single stream, so repeated savepoints also share bytes across entries). */

/* Serialize `tr` (may be empty) into a malloc'd buffer. */
bool hist_encode(const Trail *tr, uint8_t **out, size_t *out_len);

/* Decode into `tr` (trail_init'd here; the caller frees it).  Returns false
 * on malformed data (version/size mismatch). */
bool hist_decode(const uint8_t *data, size_t len, Trail *tr);

#endif /* HISTENC_H */
