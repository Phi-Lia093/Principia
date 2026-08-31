#if !defined(_WIN32)
/* readlink/ssize_t need a POSIX feature test (glibc defaults hide them). */
#define _POSIX_C_SOURCE 200809L
#endif

#include "platform.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#include <direct.h>
#include <io.h>
#include <process.h>
#include <sys/stat.h>
#include <errno.h>
#else
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <errno.h>
#include <sys/mman.h>
#include <sys/stat.h>
#endif

bool plat_file_exists(const char *path) {
#if defined(_WIN32)
    return _access(path, 0) == 0;
#else
    return access(path, F_OK) == 0;
#endif
}

bool plat_file_readable(const char *path) {
#if defined(_WIN32)
    return _access(path, 4) == 0;
#else
    return access(path, R_OK) == 0;
#endif
}

int plat_mkdir(const char *dir) {
#if defined(_WIN32)
    if (_mkdir(dir) == 0) return 0;
    return (errno == EEXIST) ? 0 : -1;
#else
    if (mkdir(dir, 0755) == 0) return 0;
    return (errno == EEXIST) ? 0 : -1;
#endif
}

unsigned plat_getpid(void) {
#if defined(_WIN32)
    return (unsigned)_getpid();
#else
    return (unsigned)getpid();
#endif
}

void plat_restart(const char *argv0, const char *path) {
#if defined(_WIN32)
    /* Resolve the real executable path (argv[0] may be a bare name or a
     * relative path; _spawnl needs a path that works from the current dir). */
    char exe[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, exe, sizeof(exe));
    if (n == 0 || n >= sizeof(exe)) {
        if (argv0) snprintf(exe, sizeof(exe), "%s", argv0);
        else return;
    }
    /* _spawnl is asynchronous; the parent exits immediately after starting
     * the child, which re-runs the game with --load <path> from a clean
     * slate (same net effect as execl on POSIX). */
    _spawnl(_P_NOWAIT, exe, exe, "--load", path, NULL);
    _exit(0);
#else
    execl(argv0, argv0, "--load", path, NULL);
    perror("exec");
#endif
}

void *plat_map_file(const char *path, size_t *len, bool writable) {
#if defined(_WIN32)
    HANDLE h = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    LARGE_INTEGER sz;
    if (!GetFileSizeEx(h, &sz) || sz.QuadPart <= 0) {
        CloseHandle(h);
        return NULL;
    }
    HANDLE m = CreateFileMappingA(h, NULL,
                                  writable ? PAGE_WRITECOPY : PAGE_READONLY,
                                  0, 0, NULL);
    CloseHandle(h);   /* the mapping keeps the file alive */
    if (!m) return NULL;
    void *p = MapViewOfFile(m, writable ? FILE_MAP_COPY : FILE_MAP_READ,
                            0, 0, 0);
    CloseHandle(m);   /* the view keeps the mapping alive */
    if (!p) return NULL;
    *len = (size_t)sz.QuadPart;
    return p;
#else
    int fd = open(path, writable ? O_RDWR : O_RDONLY);
    if (fd < 0) return NULL;
    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size <= 0) {
        close(fd);
        return NULL;
    }
    void *m = mmap(NULL, (size_t)st.st_size,
                   writable ? (PROT_READ | PROT_WRITE) : PROT_READ,
                   MAP_PRIVATE, fd, 0);
    close(fd);
    if (m == MAP_FAILED) return NULL;
    *len = (size_t)st.st_size;
    return m;
#endif
}

void plat_unmap(void *p, size_t len) {
    if (!p) return;
#if defined(_WIN32)
    (void)len;
    UnmapViewOfFile(p);
#else
    munmap(p, len);
#endif
}

bool plat_rename_replace(const char *from, const char *to) {
#if defined(_WIN32)
    return MoveFileExA(from, to, MOVEFILE_REPLACE_EXISTING) != 0;
#else
    return rename(from, to) == 0;
#endif
}

int plat_list_dir(const char *dir, char out[][300], int cap) {
    if (!dir || !out || cap <= 0) return 0;
    int n = 0;
#if defined(_WIN32)
    char pat[320];
    snprintf(pat, sizeof(pat), "%s/*", dir);
    struct _finddata_t fd;
    intptr_t h = _findfirst(pat, &fd);
    if (h == -1) return 0;
    do {
        if (strcmp(fd.name, ".") == 0 || strcmp(fd.name, "..") == 0) continue;
        if (fd.attrib & _A_SUBDIR) continue;
        if (n >= cap) break;
        snprintf(out[n], 300, "%s", fd.name);
        n++;
    } while (_findnext(h, &fd) == 0);
    _findclose(h);
#else
    DIR *d = opendir(dir);
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL && n < cap) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0)
            continue;
        snprintf(out[n], 300, "%s", e->d_name);
        n++;
    }
    closedir(d);
#endif
    return n;
}

void plat_exe_dir(char *buf, size_t size) {
    buf[0] = 0;
    if (!size) return;
#if defined(_WIN32)
    char p[MAX_PATH];
    DWORD n = GetModuleFileNameA(NULL, p, sizeof(p));
    if (n == 0 || n >= sizeof(p)) return;
    char *slash = strrchr(p, '\\');
    if (!slash) slash = strrchr(p, '/');
    if (!slash) return;
    size_t dlen = (size_t)(slash - p) + 1;
    if (dlen >= size) return;
    memcpy(buf, p, dlen);
    buf[dlen] = 0;
#else
    char link[64], p[4096];
    snprintf(link, sizeof(link), "/proc/self/exe");
    ssize_t n = readlink(link, p, sizeof(p) - 1);
    if (n <= 0 || n >= (ssize_t)sizeof(p)) return;
    p[n] = 0;
    char *slash = strrchr(p, '/');
    if (!slash) return;
    size_t dlen = (size_t)(slash - p) + 1;
    if (dlen >= size) return;
    memcpy(buf, p, dlen);
    buf[dlen] = 0;
#endif
}

void plat_cache_dir(char *buf, size_t size) {
#if defined(_WIN32)
    DWORD n = GetTempPathA((DWORD)size, buf);
    if (n == 0 || n >= size) buf[0] = 0;
    /* GetTempPath guarantees a trailing backslash. */
#else
    (void)size;
    snprintf(buf, size, "/dev/shm/");
#endif
}
