#include "vfs.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pack.h"

static PackArchive g_arch;
static bool        g_open = false;

bool vfs_init(const char *dat_path) {
    if (!dat_path || !dat_path[0]) return g_open;
    if (g_open) return true;   /* already mounted */
    if (pack_open_cached(dat_path, &g_arch)) {
        g_open = true;
        return true;
    }
    return false;
}

void vfs_shutdown(void) {
    if (g_open) {
        pack_close(&g_arch);
        g_open = false;
    }
}

int vfs_entry_count(void) {
    return g_open ? g_arch.n_entries : 0;
}

bool vfs_read(const char *path, unsigned char **out, size_t *len) {
    if (!path || !out) return false;
    *out = NULL;
    if (len) *len = 0;

    /* Packed first. */
    if (g_open) {
        size_t alen = 0;
        const void *data = pack_get(&g_arch, path, &alen);
        if (data) {
            unsigned char *buf = (unsigned char *)malloc(alen + 1);
            if (!buf) return false;
            memcpy(buf, data, alen);
            buf[alen] = 0;   /* text-friendly NUL */
            *out = buf;
            if (len) *len = alen;
            return true;
        }
    }

    /* Disk fallback. */
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return false;
    }
    long sz = ftell(f);
    if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return false;
    }
    unsigned char *buf = (unsigned char *)malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        return false;
    }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return false;
    }
    fclose(f);
    buf[sz] = 0;
    *out = buf;
    if (len) *len = (size_t)sz;
    return true;
}

bool vfs_file_exists(const char *path) {
    if (!path) return false;
    if (g_open && pack_find(&g_arch, path) >= 0) return true;
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    fclose(f);
    return true;
}
