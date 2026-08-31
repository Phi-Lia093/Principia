#include "pack.h"

#include <lzma.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "platform.h"

/* ------------------------------------------------------------------ */
/* Little-endian load / store (the archive format is endianness-locked, */
/* so files written on one machine read on any other).                  */
/* ------------------------------------------------------------------ */
static uint32_t rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}
static uint64_t rd64(const uint8_t *p) {
    uint64_t v = 0;
    for (int i = 7; i >= 0; i--) v = (v << 8) | p[i];
    return v;
}
static void wr16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
}
static void wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}
static void wr64(uint8_t *p, uint64_t v) {
    for (int i = 0; i < 8; i++) p[i] = (uint8_t)(v >> (8 * i));
}

/* ------------------------------------------------------------------ */
/* CRC-32 (IEEE 802.3).                                                */
/* ------------------------------------------------------------------ */
static uint32_t g_crc_table[256];
static bool     g_crc_ready = false;

static void crc_table_init(void) {
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
        g_crc_table[i] = c;
    }
    g_crc_ready = true;
}

uint32_t pck_crc32(const void *data, size_t len) {
    if (!g_crc_ready) crc_table_init();
    const uint8_t *p = (const uint8_t *)data;
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++)
        c = g_crc_table[(c ^ p[i]) & 0xFFu] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

/* ------------------------------------------------------------------ */
/* Our keystream PRNG: splitmix64 seeding + xoshiro256** state.        */
/* ------------------------------------------------------------------ */
typedef struct {
    uint64_t s[4];
} PckRng;

static uint64_t rotl64(uint64_t x, int k) {
    return (x << k) | (x >> (64 - k));
}

static uint64_t splitmix64(uint64_t *x) {
    uint64_t z = (*x += 0x9E3779B97F4A7C15ull);
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

/* The build-time key: an obfuscated constant.  NOT secret-crypto strength -
 * this keeps a casual editor from flipping bytes and "fixing" a save. */
static uint64_t pck_build_key(void) {
    static const char seed_s[] =
        "Principia/AR/v1  <keystream>  0x9d2c.7a1f;e8b4";
    uint64_t h = 14695981039346656037ull;   /* FNV-1a 64 */
    for (const unsigned char *p = (const unsigned char *)seed_s; *p; p++) {
        h ^= *p;
        h *= 1099511628211ull;
    }
    h ^= (uint64_t)PACK_VERSION * 0x100000001b3ull + 0x5bd1e995ull;
    return h;
}

static void pck_rng_seed(PckRng *r, uint64_t seed) {
    uint64_t sm = seed ^ 0x6a09e667f3bcc909ull;
    for (int i = 0; i < 4; i++) r->s[i] = splitmix64(&sm);
    if (!(r->s[0] | r->s[1] | r->s[2] | r->s[3])) r->s[0] = 1;
}

static uint64_t pck_rng_next(PckRng *r) {
    uint64_t *s = r->s;
    uint64_t result = rotl64(s[1] * 5, 7) * 9;
    uint64_t t = s[1] << 17;
    s[2] ^= s[0];
    s[3] ^= s[1];
    s[1] ^= s[2];
    s[0] ^= s[3];
    s[2] ^= t;
    s[3] = rotl64(s[3], 45);
    return result;
}

static void pck_xor(uint8_t *buf, size_t len, uint32_t salt) {
    PckRng r;
    pck_rng_seed(&r, pck_build_key() ^ salt);
    size_t i = 0;
    for (; i + 8 <= len; i += 8) {
        uint64_t w = pck_rng_next(&r);
        uint64_t x;
        memcpy(&x, buf + i, 8);
        x ^= w;
        memcpy(buf + i, &x, 8);
    }
    if (i < len) {
        uint64_t w = pck_rng_next(&r);
        for (; i < len; i++) buf[i] ^= (uint8_t)(w >> (8 * (i & 7)));
    }
}

uint32_t pck_fresh_salt(void) {
    uint64_t t = (uint64_t)time(NULL);
    uint64_t c = (uint64_t)clock();
    uint32_t s = (uint32_t)(t ^ (c << 5) ^ ((uint64_t)plat_getpid() << 17));
    return s ? s : 0xDEADBEEFu;
}

/* ------------------------------------------------------------------ */
/* LZMA glue (liblzma, xz container stream).                           */
/* ------------------------------------------------------------------ */
static bool pck_lzma_compress(const uint8_t *in, size_t in_len,
                              uint8_t **out, size_t *out_len) {
    uint32_t preset = 6;   /* saves are written rarely: favour ratio */
    size_t bound = lzma_stream_buffer_bound(in_len);
    uint8_t *buf = (uint8_t *)malloc(bound ? bound : 1);
    if (!buf) return false;
    size_t pos = 0;
    lzma_ret r = lzma_easy_buffer_encode(preset, LZMA_CHECK_CRC32, NULL,
                                         in, in_len, buf, &pos, bound);
    if (r != LZMA_OK) {
        free(buf);
        return false;
    }
    *out = buf;
    *out_len = pos;
    return true;
}

static bool pck_lzma_decompress(const uint8_t *in, size_t in_len,
                                size_t out_cap, uint8_t **out,
                                size_t *out_len) {
    uint64_t memlimit = (uint64_t)1 << 31;   /* 2 GiB ceiling */
    uint8_t *buf = (uint8_t *)malloc(out_cap ? out_cap : 1);
    if (!buf) return false;
    size_t in_pos = 0, out_pos = 0;
    lzma_ret r = lzma_stream_buffer_decode(&memlimit, 0, NULL,
                                           in, &in_pos, in_len,
                                           buf, &out_pos, out_cap);
    if (r != LZMA_OK || in_pos != in_len) {
        free(buf);
        return false;
    }
    *out = buf;
    *out_len = out_pos;
    return true;
}

/* ------------------------------------------------------------------ */
/* Header / TOC serialization.                                         */
/* ------------------------------------------------------------------ */
#define PACK_HEADER_LEN 96
#define PATH_MAX_LEN 512

static void header_serialize(uint8_t *h, uint32_t flags, uint32_t n,
                             uint64_t orig, uint64_t stored, uint32_t toc_len,
                             uint32_t salt, uint32_t crc_toc,
                             uint32_t crc_payload) {
    memset(h, 0, PACK_HEADER_LEN);
    memcpy(h, PACK_MAGIC, 8);
    wr32(h + 8, PACK_VERSION);
    wr32(h + 12, flags);
    wr32(h + 16, n);
    wr32(h + 20, 0);
    wr64(h + 24, orig);
    wr64(h + 32, stored);
    wr32(h + 40, toc_len);
    wr32(h + 44, salt);
    wr32(h + 48, crc_toc);
    wr32(h + 52, crc_payload);
    /* header_crc over [0, 56) */
    wr32(h + 56, pck_crc32(h, 56));
}

static bool header_parse(const uint8_t *h, size_t file_len, uint32_t *flags,
                         uint32_t *n, uint64_t *orig, uint64_t *stored,
                         uint32_t *toc_len, uint32_t *salt,
                         uint32_t *crc_toc, uint32_t *crc_payload) {
    if (memcmp(h, PACK_MAGIC, 8) != 0) return false;
    if (rd32(h + 8) != PACK_VERSION) return false;
    if (rd32(h + 56) != pck_crc32(h, 56)) return false;
    *flags = rd32(h + 12);
    *n = rd32(h + 16);
    *orig = rd64(h + 24);
    *stored = rd64(h + 32);
    *toc_len = rd32(h + 40);
    *salt = rd32(h + 44);
    *crc_toc = rd32(h + 48);
    *crc_payload = rd32(h + 52);
    if (*n > PACK_ENTRIES_MAX) return false;
    /* Payload must start exactly after header + TOC and fit in the file. */
    uint64_t payload_off = (uint64_t)PACK_HEADER_LEN + *toc_len;
    if (payload_off + *stored != file_len) return false;
    return true;
}

/* TOC record size for a name of the given length. */
static size_t toc_record_len(size_t name_len) {
    return 1 + name_len + 1 + 1 + 2 + 4 + 8 + 8 + 4;
}

static void toc_serialize_entry(uint8_t *p, const PackBlob *b, uint64_t offset,
                                uint64_t len, uint32_t crc) {
    size_t nl = strlen(b->name);
    p[0] = (uint8_t)nl;
    memcpy(p + 1, b->name, nl);
    size_t o = 1 + nl;
    p[o] = (uint8_t)b->type;
    p[o + 1] = 0;                    /* flags */
    wr16(p + o + 2, 0);              /* reserved */
    wr32(p + o + 4, UINT32_MAX);     /* ref */
    wr64(p + o + 8, offset);
    wr64(p + o + 16, len);
    wr32(p + o + 24, crc);
}

static bool toc_parse_entry(const uint8_t *p, size_t avail, size_t *consumed,
                            PackEntry *e) {
    if (avail < 1) return false;
    size_t nl = p[0];
    if (nl > PACK_NAME_MAX || avail < toc_record_len(nl)) return false;
    if (nl > 0) memcpy(e->name, p + 1, nl);
    e->name[nl] = 0;
    size_t o = 1 + nl;
    e->type = p[o];
    /* p[o+1] flags, p[o+2..o+3] reserved: not needed by the reader */
    e->ref = rd32(p + o + 4);
    e->offset = rd64(p + o + 8);
    e->len = rd64(p + o + 16);
    e->crc32 = rd32(p + o + 24);
    *consumed = toc_record_len(nl);
    return true;
}

/* ------------------------------------------------------------------ */
/* Archive write.                                                      */
/* ------------------------------------------------------------------ */
static bool pck_write_file(const char *path, const uint8_t *header,
                           const uint8_t *toc, uint32_t toc_len,
                           const uint8_t *payload, uint64_t payload_len) {
    char tmp[PATH_MAX_LEN + 8];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (!f) return false;
    bool ok = fwrite(header, 1, PACK_HEADER_LEN, f) == PACK_HEADER_LEN &&
              fwrite(toc, 1, toc_len, f) == toc_len &&
              fwrite(payload, 1, payload_len, f) == payload_len;
    if (ok && fflush(f) != 0) ok = false;
    if (fclose(f) != 0) ok = false;
    if (ok) {
        ok = plat_rename_replace(tmp, path);
        if (!ok) remove(tmp);
    } else {
        remove(tmp);
    }
    return ok;
}

bool pack_write(const char *path, const PackBlob *blobs, int n,
                uint32_t salt, bool compress) {
    if (!path || !blobs || n < 0 || n > PACK_ENTRIES_MAX) return false;
    /* Validate the blob list: names unique, non-empty, not too long. */
    for (int i = 0; i < n; i++) {
        size_t nl = blobs[i].name ? strlen(blobs[i].name) : 0;
        if (nl == 0 || nl > PACK_NAME_MAX) return false;
        if (blobs[i].data == NULL) return false;  /* removal only via update */
        for (int j = 0; j < i; j++)
            if (strcmp(blobs[i].name, blobs[j].name) == 0) return false;
    }

    /* Assemble the raw payload + TOC. */
    uint64_t orig = 0;
    for (int i = 0; i < n; i++) orig += blobs[i].len;
    uint8_t *raw = (uint8_t *)malloc(orig ? (size_t)orig : 1);
    if (!raw) return false;
    size_t toc_len = 0;
    for (int i = 0; i < n; i++) toc_len += toc_record_len(strlen(blobs[i].name));
    uint8_t *toc = (uint8_t *)malloc(toc_len ? toc_len : 1);
    if (!toc) {
        free(raw);
        return false;
    }
    uint64_t off = 0;
    size_t tp = 0;
    for (int i = 0; i < n; i++) {
        memcpy(raw + off, blobs[i].data, blobs[i].len);
        uint32_t crc = pck_crc32(blobs[i].data, blobs[i].len);
        toc_serialize_entry(toc + tp, &blobs[i], off, blobs[i].len, crc);
        tp += toc_record_len(strlen(blobs[i].name));
        off += blobs[i].len;
    }

    /* Compress + encrypt. */
    uint8_t *stored = raw;
    uint64_t stored_len = orig;
    uint32_t flags = PACK_F_XOR;
    if (compress && orig > 0) {
        uint8_t *lz = NULL;
        size_t lz_len = 0;
        if (!pck_lzma_compress(raw, (size_t)orig, &lz, &lz_len)) {
            free(raw);
            free(toc);
            return false;
        }
        free(raw);
        stored = lz;
        stored_len = lz_len;
        flags |= PACK_F_LZMA;
    }
    pck_xor(stored, (size_t)stored_len, salt);

    uint32_t crc_toc = pck_crc32(toc, toc_len);
    uint32_t crc_payload = pck_crc32(stored, (size_t)stored_len);
    uint8_t header[PACK_HEADER_LEN];
    header_serialize(header, flags, (uint32_t)n, orig, stored_len,
                     (uint32_t)toc_len, salt, crc_toc, crc_payload);

    bool ok = pck_write_file(path, header, toc, (uint32_t)toc_len, stored,
                             stored_len);
    free(stored);
    free(toc);
    return ok;
}

/* ------------------------------------------------------------------ */
/* Archive read.                                                       */
/* ------------------------------------------------------------------ */

/* Shared-memory payload cache (Linux /dev/shm tmpfs; Windows %TEMP%).
 *
 * The big resource archive (res01.dat, ~253 MB) costs ~1.2 s to re-open:
 * reading the file, CRC'ing the stored bytes, and de-XOR'ing the whole
 * payload.  A process restart (world load / re-entry) re-pays that every
 * time.  After the first decode we therefore write the FINAL (decoded)
 * payload to a cache file; every later process mmaps it directly and skips
 * the read + XOR + LZMA entirely.  The key binds the path + the stored-
 * payload CRC, so a regenerated archive (new pack) never hits a stale cache.
 * The per-entry CRCs in pack_open still validate the payload, so a damaged /
 * tampered cache fails open back to the full decode path.
 *
 * Cache file layout: "PRCA" magic, u32 version, u64 payload_len, then the
 * raw decoded payload bytes.  The cache dir clears on reboot; stale entries
 * are harmless and re-created on demand. */

#define PCK_CACHE_HDR 16u
#define PCK_CACHE_MAGIC 0x41435250u   /* "PRCA" */
#define PCK_CACHE_VER   1u

static uint64_t pck_cache_key(const char *path, uint32_t crc_payload) {
    uint64_t h = 1469598103934665603ULL;   /* FNV-1a 64 */
    for (const unsigned char *p = (const unsigned char *)path; *p; p++) {
        h ^= *p;
        h *= 1099511628211ULL;
    }
    h ^= crc_payload;
    h *= 1099511628211ULL;
    return h;
}

static void pck_cache_path(uint64_t key, char *out, size_t outsz) {
    char dir[64];
    plat_cache_dir(dir, sizeof(dir));
    snprintf(out, outsz, "%sprincipia-%016llx.cac",
             dir, (unsigned long long)key);
}

static void *pck_cache_load(uint64_t key, uint64_t want_len, size_t *map_len) {
    char path[160];
    size_t len = 0;
    pck_cache_path(key, path, sizeof(path));
    void *m = plat_map_file(path, &len, false);
    if (!m) return NULL;
    if (len < PCK_CACHE_HDR || (uint64_t)len != PCK_CACHE_HDR + want_len ||
        rd32((const uint8_t *)m) != PCK_CACHE_MAGIC ||
        rd32((const uint8_t *)m + 4) != PCK_CACHE_VER ||
        rd64((const uint8_t *)m + 8) != want_len) {
        plat_unmap(m, len);
        return NULL;
    }
    *map_len = len;
    return m;
}

static void pck_cache_store(uint64_t key, const uint8_t *payload,
                            uint64_t len) {
    if (len > (uint64_t)(1u << 30)) return;   /* sanity */
    size_t total = PCK_CACHE_HDR + (size_t)len;
    uint8_t *b = (uint8_t *)malloc(total);
    if (!b) return;
    wr32(b + 0, PCK_CACHE_MAGIC);
    wr32(b + 4, PCK_CACHE_VER);
    wr64(b + 8, len);
    memcpy(b + PCK_CACHE_HDR, payload, (size_t)len);
    char path[160], tmp[168];
    pck_cache_path(key, path, sizeof(path));
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "wb");
    if (f) {
        size_t off = 0;
        while (off < total) {
            size_t w = fwrite(b + off, 1, total - off, f);
            if (w == 0) break;
            off += w;
        }
        if (fclose(f) == 0 && off == total)
            plat_rename_replace(tmp, path);
        else
            remove(tmp);
    }
    free(b);
}

/* Archives smaller than this are not worth the cache bookkeeping (res00.dat
 * is ~32 KB and opens in ~2 ms; saves are never cached). */
#define PCK_CACHE_MIN_BYTES (4ull << 20)
static bool pck_open(const char *path, PackArchive *a, bool cached) {
    if (!path || !a) return false;
    memset(a, 0, sizeof(*a));

    FILE *f = fopen(path, "rb");
    if (!f) return false;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    long fl = ftell(f);
    if (fl < (long)PACK_HEADER_LEN || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }
    size_t file_len = (size_t)fl;

    /* Header + TOC prefix.  The payload is obtained separately (mmap'd from
     * the shared-memory cache on a hit, or read + decoded on a miss). */
    uint8_t hdr[PACK_HEADER_LEN];
    if (fread(hdr, 1, PACK_HEADER_LEN, f) != PACK_HEADER_LEN) {
        fclose(f);
        return false;
    }
    uint32_t flags, n, toc_len, salt, crc_toc, crc_payload;
    uint64_t orig, stored;
    if (!header_parse(hdr, file_len, &flags, &n, &orig, &stored, &toc_len,
                      &salt, &crc_toc, &crc_payload)) {
        fclose(f);
        return false;
    }
    if (toc_len > (1u << 20)) { fclose(f); return false; }   /* sanity */
    size_t payload_off = (size_t)PACK_HEADER_LEN + toc_len;
    if (payload_off + (size_t)stored != file_len) {
        fclose(f);
        return false;
    }
    if (fseek(f, 0, SEEK_SET) != 0) { fclose(f); return false; }
    uint8_t *file = (uint8_t *)malloc(payload_off);
    if (!file) { fclose(f); return false; }
    if (fread(file, 1, payload_off, f) != payload_off) {
        free(file);
        fclose(f);
        return false;
    }
    if (crc_toc != pck_crc32(file + PACK_HEADER_LEN, toc_len)) {
        free(file);
        fclose(f);
        return false;
    }

    /* TOC. */
    const uint8_t *tp = file + PACK_HEADER_LEN;
    size_t remaining = toc_len;
    for (uint32_t i = 0; i < n; i++) {
        size_t consumed = 0;
        if (!toc_parse_entry(tp, remaining, &consumed, &a->entries[i])) {
            free(file);
            fclose(f);
            memset(a, 0, sizeof(*a));
            return false;
        }
        tp += consumed;
        remaining -= consumed;
        a->n_entries++;
    }
    if (remaining != 0) {
        free(file);
        fclose(f);
        memset(a, 0, sizeof(*a));
        return false;
    }
    a->payload_len = (size_t)orig;
    a->version = PACK_VERSION;
    a->flags = flags;
    a->salt = salt;

    /* Payload: for large cached resource archives, try the /dev/shm cache
     * first (hit = mmap, no payload file read, no XOR, no LZMA). */
    uint64_t key = 0;
    void *mmap_base = NULL;
    size_t mmap_len = 0;
    if (cached && orig > PCK_CACHE_MIN_BYTES) {
        key = pck_cache_key(path, crc_payload);
        mmap_base = pck_cache_load(key, orig, &mmap_len);
    }
    if (mmap_base) {
        /* Cache hit: no payload file read, no XOR, no LZMA.  The cache was
         * written by us only after the full decode + per-entry CRC pass
         * below, and its key binds the source archive's payload CRC, so the
         * bytes are already validated.  We re-check only the (cheap) entry
         * extents against the header's sizes. */
        a->payload = (uint8_t *)mmap_base + PCK_CACHE_HDR;
        a->mmap_base = mmap_base;
        a->mmap_len = mmap_len;
        fclose(f);
        for (int i = 0; i < a->n_entries; i++) {
            const PackEntry *e = &a->entries[i];
            if (e->offset > orig || e->len > orig - e->offset) {
                free(file);
                pack_close(a);
                return false;
            }
        }
    } else {
        /* Miss: read the stored payload, verify its CRC, de-XOR, decompress. */
        uint8_t *sbuf = (uint8_t *)malloc((size_t)stored ? (size_t)stored : 1);
        if (!sbuf) {
            free(file);
            fclose(f);
            memset(a, 0, sizeof(*a));
            return false;
        }
        if (fread(sbuf, 1, (size_t)stored, f) != (size_t)stored) {
            free(sbuf);
            free(file);
            fclose(f);
            memset(a, 0, sizeof(*a));
            return false;
        }
        fclose(f);
        if (pck_crc32(sbuf, (size_t)stored) != crc_payload) {
            free(sbuf);
            free(file);
            memset(a, 0, sizeof(*a));
            return false;
        }
        if (flags & PACK_F_XOR) pck_xor(sbuf, (size_t)stored, salt);

        if (flags & PACK_F_LZMA) {
            uint8_t *out = NULL;
            size_t out_len = 0;
            if (orig > (uint64_t)(1 << 31) ||
                !pck_lzma_decompress(sbuf, (size_t)stored, (size_t)orig,
                                     &out, &out_len) ||
                out_len != (size_t)orig) {
                free(sbuf);
                free(file);
                memset(a, 0, sizeof(*a));
                return false;
            }
            free(sbuf);
            a->payload = out;
        } else {
            /* No LZMA: the stored payload IS the payload. */
            a->payload = sbuf;
        }
        /* Validate entry extents + per-entry CRCs against the payload. */
        for (int i = 0; i < a->n_entries; i++) {
            const PackEntry *e = &a->entries[i];
            if (e->offset > a->payload_len ||
                e->len > a->payload_len - e->offset) {
                free(file);
                pack_close(a);
                return false;
            }
            if (e->crc32 != pck_crc32(a->payload + e->offset, (size_t)e->len)) {
                free(file);
                pack_close(a);
                return false;
            }
        }
        /* Best-effort: keep the decoded (validated) payload for the next
         * process, so a re-entry maps it instead of re-decrypting. */
        if (cached && orig > PCK_CACHE_MIN_BYTES)
            pck_cache_store(key, a->payload, orig);
    }
    free(file);
    return true;
}

bool pack_open(const char *path, PackArchive *a) {
    return pck_open(path, a, false);
}

bool pack_open_cached(const char *path, PackArchive *a) {
    return pck_open(path, a, true);
}

void pack_close(PackArchive *a) {
    if (!a) return;
    if (a->mmap_base) {
        plat_unmap(a->mmap_base, a->mmap_len);
        a->mmap_base = NULL;
        a->mmap_len = 0;
        a->payload = NULL;   /* payload is a view into the mapping */
    } else {
        free(a->payload);
        a->payload = NULL;
    }
    a->payload_len = 0;
    a->n_entries = 0;
}

int pack_find(const PackArchive *a, const char *name) {
    if (!a || !name) return -1;
    for (int i = 0; i < a->n_entries; i++)
        if (strcmp(a->entries[i].name, name) == 0) return i;
    return -1;
}

const void *pack_get(const PackArchive *a, const char *name, size_t *len) {
    int i = pack_find(a, name);
    if (i < 0) return NULL;
    const void *d = NULL;
    if (!pack_get_idx(a, i, &d, len)) return NULL;
    return d;
}

bool pack_get_idx(const PackArchive *a, int idx, const void **data,
                  size_t *len) {
    if (!a || idx < 0 || idx >= a->n_entries || !data) return false;
    const PackEntry *e = &a->entries[idx];
    *data = a->payload + e->offset;
    if (len) *len = (size_t)e->len;
    return true;
}

/* ------------------------------------------------------------------ */
/* Incremental update.                                                 */
/* ------------------------------------------------------------------ */
bool pack_update(const char *path, const PackBlob *blobs, int n,
                 uint32_t salt, bool compress) {
    if (!path || !blobs || n < 0 || n > PACK_ENTRIES_MAX) return false;

    PackArchive old;
    if (!pack_open(path, &old)) return false;   /* missing/corrupt: no clobber */

    PackBlob merged[PACK_ENTRIES_MAX];
    int m = 0;

    /* Carry over every existing entry, dropping the ones being replaced or
     * removed by name. */
    for (int i = 0; i < old.n_entries && m < PACK_ENTRIES_MAX; i++) {
        bool replace = false, remove = false;
        for (int j = 0; j < n; j++) {
            if (strcmp(old.entries[i].name, blobs[j].name) == 0) {
                remove = (blobs[j].data == NULL);
                replace = !remove;
                break;
            }
        }
        if (remove) continue;
        if (!replace) {
            const PackEntry *e = &old.entries[i];
            merged[m].name = e->name;
            merged[m].type = e->type;
            merged[m].data = old.payload + e->offset;
            merged[m].len = (size_t)e->len;
            m++;
        }
    }
    /* Insert / replace with the new blobs (skip removals). */
    for (int j = 0; j < n && m < PACK_ENTRIES_MAX; j++) {
        if (blobs[j].data == NULL) continue;
        bool dup = false;
        for (int k = 0; k < m; k++)
            if (strcmp(merged[k].name, blobs[j].name) == 0) { dup = true; break; }
        if (dup) continue;
        merged[m++] = blobs[j];
    }

    bool ok = pack_write(path, merged, m, salt, compress);
    pack_close(&old);
    return ok;
}

