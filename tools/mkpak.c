/* mkpak - pack static game data into a PRAAR resource archive (res00.dat /
 * res01.dat).
 *
 * Usage:  mkpak <out.dat> <file> [<file> ...]
 *
 * Every <file> is stored under the EXACT path given ("config/solar_system.json",
 * "lang/en_us.lang", ...) as a PACK_T_RESOURCE entry - the game's VFS looks up
 * the same path string, so existing code reads the packed data unchanged.
 * The payload is LZMA'd and XOR-obfuscated (see pack.h); the archive is
 * written atomically.  Returns 0 on success (the archive is re-opened and
 * verified before reporting success). */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pack.h"

static unsigned char *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long sz = ftell(f);
    if (sz < 0 || fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    unsigned char *buf = (unsigned char *)malloc((size_t)sz + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, (size_t)sz, f) != (size_t)sz) {
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    *len = (size_t)sz;
    return buf;
}

int main(int argc, char **argv) {
    bool raw = false;
    const char *name_prefix = "";
    int fi = 1;
    while (fi < argc) {
        if (strcmp(argv[fi], "--raw") == 0) {
            raw = true;
            fi++;
        } else if (fi + 1 < argc && strcmp(argv[fi], "--name-prefix") == 0) {
            name_prefix = argv[fi + 1];
            fi += 2;
        } else {
            break;
        }
    }
    if (argc - fi < 2) {
        fprintf(stderr,
                "usage: %s [--raw] [--name-prefix <p>] <out.dat> <file>...\n"
                "  packs each <file> under its exact path (entry name), or\n"
                "  under <p> + basename when --name-prefix is given, e.g.\n"
                "  %s --raw --name-prefix textures/ res01.dat ~/4096/*.dds\n"
                "  --raw: XOR-obfuscate only, NO LZMA (for already-compressed\n"
                "         data such as DDS textures - LZMA would waste CPU for\n"
                "         no size gain).  Default is LZMA + obfuscation.\n",
                argv[0], argv[0]);
        return 2;
    }
    const char *out = argv[fi];
    int n = argc - fi - 1;
    if (n > PACK_ENTRIES_MAX) {
        fprintf(stderr, "mkpak: too many entries (%d > %d)\n", n,
                PACK_ENTRIES_MAX);
        return 1;
    }

    PackBlob *blobs = (PackBlob *)calloc((size_t)n, sizeof(PackBlob));
    unsigned char **data = (unsigned char **)calloc((size_t)n,
                                                    sizeof(unsigned char *));
    size_t *len = (size_t *)calloc((size_t)n, sizeof(size_t));
    char **names = (char **)calloc((size_t)n, sizeof(char *));
    if (!blobs || !data || !len || !names) {
        fprintf(stderr, "mkpak: out of memory\n");
        return 1;
    }

    for (int i = 0; i < n; i++) {
        data[i] = read_file(argv[i + fi + 1], &len[i]);
        if (!data[i]) {
            fprintf(stderr, "mkpak: cannot read %s\n", argv[i + fi + 1]);
            return 1;
        }
        if (name_prefix[0]) {
            const char *base = strrchr(argv[i + fi + 1], '/');
            base = base ? base + 1 : argv[i + fi + 1];
            size_t pl = strlen(name_prefix), bl = strlen(base);
            names[i] = (char *)malloc(pl + bl + 1);
            if (!names[i]) return 1;
            memcpy(names[i], name_prefix, pl);
            memcpy(names[i] + pl, base, bl + 1);
            blobs[i].name = names[i];
        } else {
            blobs[i].name = argv[i + fi + 1];
        }
        blobs[i].type = PACK_T_RESOURCE;
        blobs[i].data = data[i];
        blobs[i].len = len[i];
    }

    if (!pack_write(out, blobs, n, pck_fresh_salt(), !raw)) {
        fprintf(stderr, "mkpak: failed to write %s\n", out);
        return 1;
    }
    for (int i = 0; i < n; i++) {
        free(data[i]);
        free(names[i]);
    }
    free(names);
    free(data);
    free(len);
    free(blobs);

    /* Verify what we just wrote. */
    PackArchive a;
    if (!pack_open(out, &a)) {
        fprintf(stderr, "mkpak: verification of %s failed\n", out);
        return 1;
    }
    printf("mkpak: %s: %d entries, %zu payload bytes (%s%s)\n",
           out, a.n_entries, a.payload_len,
           (a.flags & PACK_F_LZMA) ? "LZMA" : "raw",
           (a.flags & PACK_F_XOR) ? " + obfuscated" : "");
    pack_close(&a);
    return 0;
}
