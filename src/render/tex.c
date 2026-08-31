#include "tex.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gl_load.h"
#include "pack.h"

#ifndef max
#define max(a, b) ((a) > (b) ? (a) : (b))
#endif

#define TEX_CACHE_MAX 48

typedef struct {
    char   entry[80];   /* "textures/<Name>.dds" */
    GLuint id;          /* GL texture name, 0 = not loaded */
    int    w, h;
    int    mips;
} TexCacheEnt;

static PackArchive g_tex_arch;
static bool        g_tex_open = false;
static TexCacheEnt g_cache[TEX_CACHE_MAX];
static int         g_cache_n = 0;
static int         g_s3tc_known = 0;   /* 0 = unknown, 1 = yes, -1 = no */

static bool s3tc_available(void) {
    if (g_s3tc_known) return g_s3tc_known == 1;
    /* Core-profile contexts return NULL from glGetString(GL_EXTENSIONS); use
     * glGetStringi(GL_EXTENSIONS, i) (core since 3.0). */
    int n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    g_s3tc_known = -1;
    for (int i = 0; i < n && i < 512; i++) {
        const char *e = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (e && strstr(e, "texture_compression_s3tc") != NULL) {
            g_s3tc_known = 1;
            break;
        }
    }
    return g_s3tc_known == 1;
}

/* Best-effort check for the anisotropic-filtering extension (absent on some
 * Mesa/ANGLE stacks; plain trilinear is the fallback). */
static bool gl_ext_aniso(void) {
    static int known = 0;   /* 0 = unknown, 1 = yes, -1 = no */
    if (known) return known == 1;
    int n = 0;
    glGetIntegerv(GL_NUM_EXTENSIONS, &n);
    known = -1;
    for (int i = 0; i < n && i < 512; i++) {
        const char *e = (const char *)glGetStringi(GL_EXTENSIONS, (GLuint)i);
        if (e && strstr(e, "texture_filter_anisotropic") != NULL) {
            known = 1;
            break;
        }
    }
    return known == 1;
}

bool tex_init(const char *path) {
    if (g_tex_open) return true;
    if (path && path[0]) g_tex_open = pack_open_cached(path, &g_tex_arch);
    return g_tex_open;
}

bool tex_s3tc_supported(void) {
    return s3tc_available();
}

static const uint8_t *dds_header_parse(const uint8_t *d, size_t len,
                                       uint32_t *w, uint32_t *h,
                                       uint32_t *mips, int *fmt) {
    /* DDS header: magic "DDS " + 124-byte header, data at 128. */
    if (len < 128 || memcmp(d, "DDS ", 4) != 0) return NULL;
    uint32_t height = *(const uint32_t *)(d + 12);
    uint32_t width  = *(const uint32_t *)(d + 16);
    uint32_t mipc   = *(const uint32_t *)(d + 28);
    char fourcc[5];
    memcpy(fourcc, d + 84, 4);
    fourcc[4] = 0;
    if (width == 0 || height == 0) return NULL;
    int f = 0;
    if (strcmp(fourcc, "DXT1") == 0)      f = 1;   /* 8 B/block */
    else if (strcmp(fourcc, "DXT5") == 0) f = 5;   /* 16 B/block */
    else if (strcmp(fourcc, "DX10") == 0) return NULL;  /* unsupported */
    else return NULL;
    if (mipc == 0) mipc = 1;
    *w = width; *h = height; *mips = mipc; *fmt = f;
    return d + 128;
}

GLuint tex_load(const char *entry) {
    if (!entry || !entry[0]) return 0;
    if (!s3tc_available()) return 0;
    /* Cache lookup. */
    for (int i = 0; i < g_cache_n; i++)
        if (strcmp(g_cache[i].entry, entry) == 0) return g_cache[i].id;

    size_t len = 0;
    const void *data = NULL;
    if (g_tex_open) {
        data = pack_get(&g_tex_arch, entry, &len);
    } else {
        /* Dev fallback: loose file on disk (textures/<name>.dds). */
        static char disk[512];
        snprintf(disk, sizeof(disk), "%s", entry);
        FILE *f = fopen(disk, "rb");
        if (f) {
            fseek(f, 0, SEEK_END);
            long sz = ftell(f);
            fseek(f, 0, SEEK_SET);
            if (sz > 0) {
                unsigned char *b = (unsigned char *)malloc((size_t)sz);
                if (b && fread(b, 1, (size_t)sz, f) == (size_t)sz) {
                    static unsigned char *hold = NULL;
                    free(hold);
                    hold = b;
                    data = hold;
                    len = (size_t)sz;
                } else if (b) { free(b); }
            }
            fclose(f);
        }
    }
    if (!data) return 0;

    uint32_t w, h, mips;
    int fmt;
    const uint8_t *px = dds_header_parse((const uint8_t *)data, len,
                                         &w, &h, &mips, &fmt);
    if (!px) return 0;
    size_t remain = (size_t)(len - (px - (const uint8_t *)data));

    /* Verify the stored mip chain length fits (best-effort guard). */
    {
        uint32_t bw = w, bh = h;
        size_t total = 0;
        for (uint32_t i = 0; i < mips; i++) {
            size_t bs = (fmt == 1) ? 8 : 16;
            total += (size_t)max(1u, (bw + 3) / 4) *
                     (size_t)max(1u, (bh + 3) / 4) * bs;
            bw = max(1u, bw / 2); bh = max(1u, bh / 2);
        }
        if (total > remain) return 0;
    }

    GLuint id = 0;
    glGenTextures(1, &id);
    if (!id) return 0;
    glBindTexture(GL_TEXTURE_2D, id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    if (mips > 1) {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER,
                        GL_LINEAR_MIPMAP_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    } else {
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    }

    GLenum internal = (fmt == 1) ? GL_COMPRESSED_RGBA_S3TC_DXT1_EXT
                                 : GL_COMPRESSED_RGBA_S3TC_DXT5_EXT;
    uint32_t bw = w, bh = h;
    const uint8_t *p = px;
    for (uint32_t i = 0; i < mips; i++) {
        size_t bs = (fmt == 1) ? 8 : 16;
        size_t sz = (size_t)max(1u, (bw + 3) / 4) *
                    (size_t)max(1u, (bh + 3) / 4) * bs;
        glCompressedTexImage2D(GL_TEXTURE_2D, (GLint)i, internal,
                               (GLsizei)bw, (GLsizei)bh, 0, (GLsizei)sz, p);
        p += sz;
        bw = max(1u, bw / 2); bh = max(1u, bh / 2);
    }
    /* Anisotropic filtering: the planet shader feeds textureGrad with the true
     * minification gradients, so anisotropy sharpens oblique minification
     * (limbs) without shimmer.  Best-effort: absent extension = plain
     * trilinear. */
    {
        const float MAX_ANISO = 8.0f;
        if (gl_ext_aniso()) {
            float maxa = 1.0f;
            glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY, &maxa);
            float want = maxa < MAX_ANISO ? maxa : MAX_ANISO;
            glTexParameterf(GL_TEXTURE_2D, GL_TEXTURE_MAX_ANISOTROPY, want);
        }
    }
    glBindTexture(GL_TEXTURE_2D, 0);

    if (g_cache_n < TEX_CACHE_MAX) {
        snprintf(g_cache[g_cache_n].entry, sizeof(g_cache[0].entry), "%s",
                 entry);
        g_cache[g_cache_n].id = id;
        g_cache[g_cache_n].w = (int)w;
        g_cache[g_cache_n].h = (int)h;
        g_cache[g_cache_n].mips = (int)mips;
        g_cache_n++;
    }
    return id;
}

const char *tex_entry_for_body(const char *body_name) {
    if (!body_name || !body_name[0]) return "";
    if (strcmp(body_name, "Sun") == 0) return "";    /* no texture needed */
    static char buf[80];
    if (strcmp(body_name, "Moon") == 0) {
        snprintf(buf, sizeof(buf), "textures/MoonColor.dds");
    } else if (strcmp(body_name, "Earth") == 0) {
        snprintf(buf, sizeof(buf), "textures/EarthColor.dds");
    } else {
        snprintf(buf, sizeof(buf), "textures/%sColor.dds", body_name);
    }
    return buf;
}

void tex_destroy(void) {
    if (g_tex_open) {
        pack_close(&g_tex_arch);
        g_tex_open = false;
    }
    memset(g_cache, 0, sizeof(g_cache));
    g_cache_n = 0;
    g_s3tc_known = 0;
}
