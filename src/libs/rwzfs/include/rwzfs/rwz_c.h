/* C interface to the rwz wrappers, for C sources. Plain C: no C++ types or
 * headers, so C code can include it.
 *
 * Each function is the wrapper of the same name in rwz::stdio or rwz::posix,
 * under the rwz_<namespace>_ prefix. The vendoring tool rewrites the calls in
 * .c files to these names. Implemented in src/c_api.cpp (in the library).
 */
#ifndef RWZFS_RWZ_C_H
#define RWZFS_RWZ_C_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <sys/types.h>
#include <wchar.h>

#if !defined(_WIN32)
#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* stdio, on every platform */
FILE* rwz_stdio_fopen(const char* path, const char* mode);
int rwz_stdio_fclose(FILE* stream);
size_t rwz_stdio_fread(void* buf, size_t size, size_t count, FILE* stream);
size_t rwz_stdio_fwrite(const void* buf, size_t size, size_t count, FILE* stream);
int rwz_stdio_fseek(FILE* stream, long offset, int whence);
int rwz_stdio_fseeko(FILE* stream, int64_t offset, int whence);
int64_t rwz_stdio_ftello(FILE* stream);
long rwz_stdio_ftell(FILE* stream);
int rwz_stdio_fflush(FILE* stream);
int rwz_stdio_remove(const char* path);
int rwz_stdio_rename(const char* from, const char* to);
int rwz_stdio_fileno(FILE* stream);
FILE* rwz_stdio_fdopen(int fd, const char* mode);
int rwz_stdio_dup(int fd);

/* MSVC-style and wide-character opens, on every platform: 0 on success,
 * otherwise an error number (the *_s forms). */
int rwz_stdio_fopen_s(FILE** file, const char* path, const char* mode);
#if defined(_WIN32)
FILE* rwz_stdio_wfopen(const wchar_t* path, const wchar_t* mode);
int rwz_stdio_wfopen_s(FILE** file, const wchar_t* path, const wchar_t* mode);
#endif

#if !defined(_WIN32)
/* POSIX descriptors and paths. rwz_posix_open takes the mode as a variadic
 * argument, as open(2) does. */
int rwz_posix_open(const char* path, int flags, ...);
int rwz_posix_close(int fd);
ssize_t rwz_posix_read(int fd, void* buf, size_t count);
ssize_t rwz_posix_write(int fd, const void* buf, size_t count);
off_t rwz_posix_lseek(int fd, off_t offset, int whence);
int rwz_posix_stat(const char* path, struct stat* buf);
int rwz_posix_fstat(int fd, struct stat* buf);
int rwz_posix_ftruncate(int fd, off_t length);
int rwz_posix_truncate(const char* path, off_t length);
int rwz_posix_fsync(int fd);
int rwz_posix_futimens(int fd, const struct timespec times[2]);
int rwz_posix_utimensat(int dirfd, const char* path,
                        const struct timespec times[2], int flags);
int rwz_posix_unlink(const char* path);
int rwz_posix_mkdir(const char* path, mode_t mode);
int rwz_posix_rmdir(const char* path);
int rwz_posix_access(const char* path, int mode);
int rwz_posix_chmod(const char* path, mode_t mode);
int rwz_posix_chdir(const char* path);
char* rwz_posix_getcwd(char* buf, size_t size);
char* rwz_posix_realpath(const char* path, char* resolved);
DIR* rwz_posix_opendir(const char* path);
struct dirent* rwz_posix_readdir(DIR* dir);
int rwz_posix_closedir(DIR* dir);
#endif

#ifdef __cplusplus
}
#endif

#endif /* RWZFS_RWZ_C_H */
