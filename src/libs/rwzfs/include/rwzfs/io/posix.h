#pragma once

#if !defined(_WIN32)

#include <dirent.h>
#include <fcntl.h>
#include <glob.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#include <cstddef>

namespace rwz::posix {

// POSIX-01 (168x) `close` on a file descriptor. `fclose` is not in the call list.
int close(int fd);
// POSIX-02 (82x)
ssize_t read(int fd, void* buf, std::size_t count);
// POSIX-03 (71x)
ssize_t write(int fd, const void* buf, std::size_t count);
// POSIX-04 (34x)
int open(const char* path, int flags, mode_t mode);
// C's open is variadic: callers pass the mode only when creating. Without a
// mode, 0666 is used for creation (the usual default).
int open(const char* path, int flags);
// POSIX-05 (30x)
int stat(const char* path, struct stat* buf);
// POSIX-06 (23x)
int ioctl(int fd, unsigned long request, void* arg);
// C's ioctl is variadic. These cover the forms callers use: no argument, an
// integer argument, and a pointer argument (the void* overload above).
int ioctl(int fd, unsigned long request);
int ioctl(int fd, unsigned long request, int arg);
// POSIX-07 (22x) `seek`, mapped to lseek. Confirm against the call site.
off_t lseek(int fd, off_t offset, int whence);
// POSIX-08 (2x)
int unlink(const char* path);
// POSIX-09 (9x)
void* mmap(void* addr, std::size_t length, int prot, int flags, int fd, off_t offset);
// POSIX-10 (12x)
char* realpath(const char* path, char* resolved);
// POSIX-11 (3x)
DIR* opendir(const char* path);
// POSIX-12 (4x)
struct dirent* readdir(DIR* dir);
// POSIX-13 (3x)
int closedir(DIR* dir);
// POSIX-14 (2x)
int mkdir(const char* path, mode_t mode);
// POSIX-15 (1x)
int rmdir(const char* path);
// POSIX-16 (2x)
int truncate(const char* path, off_t length);
// POSIX-17 (1x)
int access(const char* path, int mode);
// POSIX-18 (1x)
int fsync(int fd);
// POSIX-19 (2x) / CWD-04: returns the archive cwd when one is set.
// With a null buffer and an archive working directory, returns malloc'd storage
// (free it).
char* getcwd(char* buf, std::size_t size);

// C's fcntl is variadic: these cover the call forms (no argument, an integer, a
// pointer). Archive descriptors: F_GETFL reports O_RDONLY, F_GETFD/F_SETFD/F_SETFL
// succeed as no-ops, and locks or duplication fail with ENOTSUP.
int fcntl(int fd, int cmd);
int fcntl(int fd, int cmd, int arg);
int fcntl(int fd, int cmd, void* arg);
// CWD-03 (new, not in the call list)
int chdir(const char* path);

// METADATA (new). Archive files with an overlay are copied up before the change.
// Directories cannot change permissions or times through these calls (EPERM).
int chmod(const char* path, mode_t mode);

// dup of a descriptor, for host, overlay and archive descriptors alike.
[[nodiscard]] int dup(int fd);
// True for a descriptor this library issued (overlay or archive), as opposed to
// an OS descriptor.
[[nodiscard]] bool is_virtual_fd(int fd);

// METADATA-2 (new). Descriptors: an overlay or host descriptor is an OS
// descriptor and passes through. An archive descriptor is read-only: fstat
// reports the entry; ftruncate fails with EINVAL (not open for writing);
// futimens fails with EPERM (times are not changed through an archive); the
// extended attribute calls fail with ENOTSUP (an archive has none). getxattr on
// an archive path also fails with ENOTSUP.
int fstat(int fd, struct stat* buf);
int ftruncate(int fd, off_t length);
int futimens(int fd, const struct timespec times[2]);
// Extended attributes take each platform's own signature (macOS: position and
// options; Linux: flags), so the call sites keep their #ifdef blocks and only
// the name changes. Archives have none: these fail with ENOTSUP on them.
#if defined(__APPLE__)
int fsetxattr(int fd, const char* name, const void* value, size_t size,
              uint32_t position, int options);
ssize_t getxattr(const char* path, const char* name, void* value, size_t size,
                 uint32_t position, int options);
int setxattr(const char* path, const char* name, const void* value, size_t size,
             uint32_t position, int options);
#elif defined(__linux__)
int fsetxattr(int fd, const char* name, const void* value, size_t size, int flags);
ssize_t getxattr(const char* path, const char* name, void* value, size_t size);
int setxattr(const char* path, const char* name, const void* value, size_t size,
             int flags);
#endif
int utimensat(int dirfd, const char* path, const struct timespec times[2], int flags);
// POSIX-20 (1x)
int glob(const char* pattern, int flags, int (*errfunc)(const char*, int),
         glob_t* out);
// Releases a glob_t filled by glob(), for host and archive paths alike. Safe
// after a failed glob() too.
void globfree(glob_t* out);

} // namespace rwz::posix

#endif // !defined(_WIN32)
