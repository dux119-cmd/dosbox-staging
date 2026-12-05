#pragma once

#if !defined(_WIN32)

#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#include <cstddef>
#include <cstdint>

#include "rwzfs/fs/mount_table.h"

// POSIX operations on archive paths that have an overlay. Reads see the merged
// view; writes go to the overlay. Each function returns what its POSIX
// counterpart returns and sets errno.
namespace rwz::detail::overlay_posix {

using route = rwz::fs::mounts::route;

[[nodiscard]] int open(const route& r, int flags, mode_t mode);
[[nodiscard]] int stat(const route& r, struct stat* buf);
[[nodiscard]] int access(const route& r, int mode);
[[nodiscard]] int unlink(const route& r);
[[nodiscard]] int mkdir(const route& r, mode_t mode);
[[nodiscard]] int rmdir(const route& r);
[[nodiscard]] int truncate(const route& r, off_t length);
[[nodiscard]] DIR* opendir(const route& r);
[[nodiscard]] char* realpath(const route& r, char* resolved);
[[nodiscard]] int chmod(const route& r, mode_t mode);
[[nodiscard]] int set_mtime(const route& r, std::int64_t seconds);

// Deferred-write descriptors. A write-open of an archive-only file does not
// copy it up; the copy happens on the first write. Until then reads come from
// the archive.
[[nodiscard]] bool owns(int fd);
// A second descriptor for the same overlay file (dup). A file not yet copied up
// stays deferred in the copy.
[[nodiscard]] int dup(int fd);
[[nodiscard]] ssize_t read(int fd, void* buf, std::size_t count);
[[nodiscard]] ssize_t write(int fd, const void* buf, std::size_t count);
[[nodiscard]] off_t seek(int fd, off_t offset, int whence);
[[nodiscard]] int close(int fd);
[[nodiscard]] int fsync(int fd);
// A real host descriptor for a deferred write descriptor. The file is copied up
// on the first call that needs one.
[[nodiscard]] int host_fd(int fd);
// ftruncate on a deferred write descriptor: the file is copied up, then
// truncated. EINVAL if not open for writing.
[[nodiscard]] int ftruncate(int fd, off_t length);
// fstat on a deferred write descriptor: reads the file's state without copying
// it up. Read-only, so no copy is needed.
[[nodiscard]] int fstat(int fd, struct stat* buf);

} // namespace rwz::detail::overlay_posix

#endif // !defined(_WIN32)
