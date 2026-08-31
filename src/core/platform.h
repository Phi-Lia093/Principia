#ifndef PLATFORM_H
#define PLATFORM_H

#include <stdbool.h>
#include <stddef.h>

/* Portable platform layer - the ONLY place where OS-specific system calls
 * (POSIX on Linux, Win32 on Windows) live.  The rest of the codebase calls
 * these and stays #ifdef-free. */

/* File existence / readability (access()/_access()). */
bool plat_file_exists(const char *path);
bool plat_file_readable(const char *path);

/* mkdir (0 on success; EEXIST/ERROR_ALREADY_EXISTS treated as success). */
int plat_mkdir(const char *dir);

/* Process id (salt entropy). */
unsigned plat_getpid(void);

/* Restart the current executable into "--load <path>".  POSIX: execl
 * (process replaced, returns only on failure).  Windows: _spawnl + _exit
 * (the child is a fresh process; the parent exits immediately). */
void plat_restart(const char *argv0, const char *path);

/* Map a whole file into memory.  Returns NULL on failure; on success *len is
 * the file size and the caller owns the view until plat_unmap.  `writable`
 * requests copy-on-write access (SPK big-endian swap) - never the on-disk
 * file itself.  Linux: mmap (MAP_PRIVATE).  Windows: CreateFileMapping with
 * PAGE_WRITECOPY + FILE_MAP_COPY. */
void *plat_map_file(const char *path, size_t *len, bool writable);
void plat_unmap(void *p, size_t len);

/* Atomic replace: rename `from` over `to` (Windows MoveFileEx
 * MOVEFILE_REPLACE_EXISTING; POSIX rename).  False on failure. */
bool plat_rename_replace(const char *from, const char *to);

/* List regular file names in `dir` (up to cap), returns the count.  Used for
 * the saves/ scan.  Linux: opendir/readdir.  Windows: _findfirst/_findnext. */
int plat_list_dir(const char *dir, char out[][300], int cap);

/* Directory of the running executable, with a trailing separator, "" when
 * unknown.  Linux: /proc/self/exe.  Windows: GetModuleFileNameA. */
void plat_exe_dir(char *buf, size_t size);

/* Directory for RAM-backed cache files (packed-resource payload cache).
 * Linux: /dev/shm (tmpfs).  Windows: %TEMP%.  Trailing separator. */
void plat_cache_dir(char *buf, size_t size);

#endif /* PLATFORM_H */
