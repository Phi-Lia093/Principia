#include "histenc.h"

#include <stdlib.h>
#include <string.h>

#define HIST_VERSION 1
#define HIST_HEADER  8   /* u32 version + u32 n */

static uint32_t hist_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
static void hist_wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static uint64_t hist_rd64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}
static void hist_wr64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}
static void hist_wrf64(uint8_t *p, double d) {
    uint64_t u;
    memcpy(&u, &d, 8);
    hist_wr64(p, u);
}
static double hist_rdf64(const uint8_t *p) {
    uint64_t u = hist_rd64(p);
    double d;
    memcpy(&d, &u, 8);
    return d;
}

bool hist_encode(const Trail *tr, uint8_t **out, size_t *out_len) {
    if (!tr || !out || !out_len) return false;
    *out = NULL;
    *out_len = 0;
    int n = tr->count > 0 ? tr->count : 0;
    if (n < 0) return false;

    size_t need = HIST_HEADER + (n > 0 ? (size_t)n * 32 : 0);
    uint8_t *buf = (uint8_t *)malloc(need ? need : 1);
    if (!buf) return false;

    hist_wr32(buf, HIST_VERSION);
    hist_wr32(buf + 4, (uint32_t)n);
    if (n > 0) {
        /* Anchor: point 0 absolute. */
        hist_wrf64(buf + HIST_HEADER, tr->t[0]);
        hist_wrf64(buf + HIST_HEADER + 8, tr->p[0].x);
        hist_wrf64(buf + HIST_HEADER + 16, tr->p[0].y);
        hist_wrf64(buf + HIST_HEADER + 24, tr->p[0].z);
        /* Column-wise first-order deltas.  Each column holds n-1 doubles. */
        size_t base = HIST_HEADER + 32;
        const size_t col = (size_t)(n - 1) * 8;
        for (int i = 1; i < n; i++)
            hist_wrf64(buf + base + (size_t)(i - 1) * 8,
                       tr->t[i] - tr->t[i - 1]);
        for (int i = 1; i < n; i++)
            hist_wrf64(buf + base + col + (size_t)(i - 1) * 8,
                       tr->p[i].x - tr->p[i - 1].x);
        for (int i = 1; i < n; i++)
            hist_wrf64(buf + base + 2 * col + (size_t)(i - 1) * 8,
                       tr->p[i].y - tr->p[i - 1].y);
        for (int i = 1; i < n; i++)
            hist_wrf64(buf + base + 3 * col + (size_t)(i - 1) * 8,
                       tr->p[i].z - tr->p[i - 1].z);
    }

    *out = buf;
    *out_len = need;
    return true;
}

bool hist_decode(const uint8_t *data, size_t len, Trail *tr) {
    if (!data || !tr) return false;
    if (len < HIST_HEADER) return false;
    if (hist_rd32(data) != HIST_VERSION) return false;
    uint32_t n = hist_rd32(data + 4);
    if (n > (uint32_t)(1 << 28)) return false;   /* 268M points: sane cap */
    if (len < HIST_HEADER + (n > 0 ? (size_t)n * 32 : 0)) return false;

    /* Safe: free any prior allocation (the caller's struct may be reused). */
    trail_free(tr);
    trail_init(tr, (int)n > 0 ? (int)n : 1);
    tr->count = 0;
    tr->unbounded = true;
    if (n == 0) return true;

    tr->t[0] = hist_rdf64(data + HIST_HEADER);
    tr->p[0].x = hist_rdf64(data + HIST_HEADER + 8);
    tr->p[0].y = hist_rdf64(data + HIST_HEADER + 16);
    tr->p[0].z = hist_rdf64(data + HIST_HEADER + 24);

    size_t base = HIST_HEADER + 32;
    const size_t col = (size_t)(n - 1) * 8;
    double t_prev = tr->t[0];
    vec3 p_prev = tr->p[0];
    for (uint32_t i = 1; i < n; i++) {
        double dt = hist_rdf64(data + base + (size_t)(i - 1) * 8);
        double dx = hist_rdf64(data + base + col + (size_t)(i - 1) * 8);
        double dy = hist_rdf64(data + base + 2 * col + (size_t)(i - 1) * 8);
        double dz = hist_rdf64(data + base + 3 * col + (size_t)(i - 1) * 8);
        t_prev += dt;
        p_prev.x += dx;
        p_prev.y += dy;
        p_prev.z += dz;
        tr->t[i] = t_prev;
        tr->p[i] = p_prev;
    }
    tr->count = (int)n;
    return true;
}
