#ifndef VFS_H
#define VFS_H

#include <stdbool.h>
#include <stddef.h>
/* Virtual file system: static game data (config JSONs, language tables) is
 * read from the packed + obfuscated resource archive `res00.dat` (PRAAR,
 * see pack.h) when present, and falls back to loose files on disk otherwise
 * (development / test mode).  Only READ-ONLY static data goes through the
 * VFS: saves, progress and the external settings.json are always written and
 * read from disk directly. */

/* Open `dat_path` as the resource archive (lazy).  Returns false when the
 * file is missing/corrupt - the VFS then serves disk-only reads (never
 * fails startup).  Call once, before any read. */
bool vfs_init(const char *dat_path);

/* Close the archive (call at exit; safe when never initialized). */
void vfs_shutdown(void);

/* Number of entries in the mounted archive (0 when none). */
int vfs_entry_count(void);

/* Read a file: the packed archive is consulted first (entry name == `path`,
 * e.g. "config/solar_system.json"), then the filesystem.  On success `*out`
 * is a malloc'd buffer NUL-terminated after the file bytes (`*len` = byte
 * length, NUL not counted); the caller frees it.  Returns false (with *out
 * NULL) when the file is missing in both places. */
bool vfs_read(const char *path, unsigned char **out, size_t *len);

/* True when `path` exists in the archive or on disk. */
bool vfs_file_exists(const char *path);

#endif /* VFS_H */
