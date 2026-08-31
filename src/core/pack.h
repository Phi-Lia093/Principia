#ifndef PACK_H
#define PACK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* PRAAR v1 - Principia ARchive.
 *
 * A self-describing single-file container used for world saves (one archive
 * per world, holding every savepoint's state + history) and reusable for
 * resource packs (.pak).  Not tar:
 *
 *   - length-prefixed entry names (no path traversal on read);
 *   - exact sizes + per-entry CRC32 + TOC/payload CRC32 (damage detection);
 *   - the payload is LZMA-compressed (whole stream: best ratio, catches
 *     redundancy across savepoints) and then XOR-encrypted with our own
 *     xoshiro256** keystream seeded by (build key ^ archive salt);
 *   - the header + TOC stay plaintext so world/savepoint listing and probing
 *     work without decoding the bulk.
 *
 * The XOR layer is anti-cheat / anti-casual-tamper OBFUSCATION, not real
 * cryptography (a determined attacker with the binary can recover the key).
 *
 * Layout (all little-endian):
 *
 *   header (96 B, plaintext):
 *     0  8   magic "PRAAR\x01\x00\x00"
 *     8  4   u32 version (1)
 *     12 4   u32 flags (bit0 = payload XOR'd, bit1 = payload LZMA'd)
 *     16 4   u32 n_entries
 *     20 4   u32 reserved
 *     24 8   u64 payload_orig_len      (uncompressed payload bytes)
 *     32 8   u64 payload_stored_len    (bytes on disk, after LZMA+XOR)
 *     40 4   u32 toc_len
 *     44 4   u32 salt                  (archive nonce for the keystream)
 *     48 4   u32 crc32_toc
 *     52 4   u32 crc32_payload         (of the stored bytes, after LZMA+XOR)
 *     56 4   u32 header_crc            (crc32 of bytes [0, 56))
 *     60 36  reserved (zero)
 *
 *   TOC: n_entries records, each:
 *     u8 name_len (0..63) | name | u8 type | u8 flags | u16 reserved
 *     | u32 ref_entry (UINT32_MAX = none) | u64 offset (uncompressed)
 *     | u64 len | u32 crc32 (of the uncompressed bytes)
 *
 *   payload: concatenated entry bytes (uncompressed offsets in the TOC),
 *     LZMA'd as one stream, then XOR'd with the keystream. */

#define PACK_MAGIC       "PRAAR\x01\x00\x00"
#define PACK_VERSION     1
#define PACK_NAME_MAX    63
#define PACK_ENTRIES_MAX 512

/* Entry types. */
enum {
    PACK_T_STATE    = 1,  /* savepoint state (JSON) */
    PACK_T_HISTORY  = 2,  /* savepoint ship history (delta-coded bin) */
    PACK_T_MANIFEST = 3,
    PACK_T_RESOURCE = 4,
};

#define PACK_F_XOR  1u    /* payload is XOR'd with the keystream (always on) */
#define PACK_F_LZMA 2u    /* payload is one LZMA stream */

typedef struct {
    char     name[PACK_NAME_MAX + 1];
    uint32_t type;
    uint32_t ref;         /* entry index this entry extends, or UINT32_MAX */
    uint64_t offset;      /* uncompressed offset in the payload */
    uint64_t len;         /* uncompressed length */
    uint32_t crc32;       /* crc32 of the uncompressed bytes */
} PackEntry;

typedef struct {
    uint32_t version;
    uint32_t flags;
    uint32_t salt;
    int      n_entries;
    PackEntry entries[PACK_ENTRIES_MAX];
    uint8_t *payload;     /* uncompressed payload (owned: heap, or mmap'd) */
    uint64_t payload_len;
    /* Shared-memory cache (pack_open_cached): when non-NULL the payload is a
     * view into an mmap'd /dev/shm cache file and pack_close() munmaps it. */
    void    *mmap_base;
    size_t   mmap_len;
} PackArchive;

/* A blob to pack (pack_write / pack_update).  data == NULL means REMOVE every
 * entry with that name (used by pack_update to drop a stale history). */
typedef struct {
    const char *name;
    uint32_t    type;
    const void *data;
    size_t      len;
} PackBlob;

/* CRC-32 (IEEE 802.3, polynomial 0xEDB88320). */
uint32_t pck_crc32(const void *data, size_t len);

/* Write a fresh archive (atomic: temp file + rename).  The payload is always
 * XOR'd; LZMA is applied when `compress` is true.  Use pack_update to modify
 * an existing archive. */
bool pack_write(const char *path, const PackBlob *blobs, int n,
                uint32_t salt, bool compress);

/* Open + fully decode an archive into memory.  Validates the magic, header
 * CRCs, TOC CRC and payload CRC, and decompresses/de-XORs the payload.
 * Returns false for missing, unreadable or corrupt files. */
bool pack_open(const char *path, PackArchive *a);
/* Like pack_open, but for the big resource archives (res00/res01.dat): the
 * decoded payload is cached in /dev/shm (RAM) after the first decode, so a
 * process restart (world load / reentry) maps it directly instead of
 * re-reading + re-decrypting the archive.  On a cache hit the payload is
 * mmap'd (pack_close munmaps it); the per-entry CRC pass is skipped on hits
 * because the cache is written only after a full validated decode.  Falls
 * back to plain pack_open on any cache failure.  Only effective for
 * archives larger than ~4 MB (saves are never cached). */
bool pack_open_cached(const char *path, PackArchive *a);
void pack_close(PackArchive *a);

/* Entry lookup.  pack_find returns the index or -1; pack_get returns the
 * uncompressed bytes or NULL (missing / out of range). */
int  pack_find(const PackArchive *a, const char *name);
const void *pack_get(const PackArchive *a, const char *name, size_t *len);
bool pack_get_idx(const PackArchive *a, int idx, const void **data,
                  size_t *len);

/* Insert/replace/remove entries in an existing archive: every blob with
 * data != NULL replaces (or appends) an entry of the same name; blobs with
 * data == NULL remove their names.  Other entries are carried over
 * byte-identical.  The whole archive is rewritten atomically.  Returns false
 * if the archive does not exist, is corrupt, or the write fails (the old
 * file is left untouched). */
bool pack_update(const char *path, const PackBlob *blobs, int n,
                 uint32_t salt, bool compress);

/* A per-write random archive salt (time ^ counter ^ pid mixed). */
uint32_t pck_fresh_salt(void);

#endif /* PACK_H */
