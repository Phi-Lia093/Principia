#ifndef TEX_H
#define TEX_H

#include <stdbool.h>
#include <GL/gl.h>

/* Planet/moon surface textures (DDS, DXT1/DXT5-compressed, with mip chains),
 * packed XOR-only (no LZMA - the DDS are already compressed) into res01.dat
 * as entries "textures/<Name>.dds" (see tools/mktex.sh).  The loader opens
 * that archive lazily at boot and uploads each texture to GL on FIRST USE
 * (game thread, GL context current), caching the GL object by entry name.
 *
 * Missing/corrupt res01.dat, or no S3TC support, is NOT fatal: the game
 * simply renders the flat config colours it uses today. */

/* Open res01.dat (packed textures).  Returns false when the archive is
 * missing/corrupt - callers fall back to flat colours.  Call once at boot,
 * before any tex_load.  `path` may be NULL to skip (then tex_load reads
 * "textures/<name>.dds" off disk for development). */
bool tex_init(const char *path);

/* True when the GL driver supports S3TC (DXT) compressed textures. */
bool tex_s3tc_supported(void);

/* Upload + cache the DDS at packed entry `entry` (e.g.
 * "textures/EarthColor.dds").  Returns the GL texture name, or 0 when the
 * entry is missing/corrupt, S3TC is unavailable, or the archive is absent.
 * Safe to call every frame (cache hit after the first call).  The RAM copy
 * is freed after the upload. */
GLuint tex_load(const char *entry);

/* The packed texture entry for a body name ("", = no texture - the Sun has no
 * map; the Moon now has MoonColor.dds).  Earth -> EarthColor.dds, everything
 * else -> <name>Color.dds. */
const char *tex_entry_for_body(const char *body_name);

/* Free the archive RAM (call at exit; GL objects are released by glr_destroy
 * while the context is current). */
void tex_destroy(void);

#endif /* TEX_H */
