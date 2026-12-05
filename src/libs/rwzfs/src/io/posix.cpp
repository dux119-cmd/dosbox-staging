#include "rwzfs/io/posix.h"
#include "rwzfs/trace.h"

#if !defined(_WIN32)

#include <cassert>

#include <dirent.h>
#include <fcntl.h>
#include <glob.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>
#if defined(__linux__) || defined(__APPLE__)
#include <sys/xattr.h>
#endif

#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <optional>
#include <string>
#include <system_error>

#include "rwzfs/fs/cwd.h"
#include "rwzfs/fs/mount_table.h"
#include "rwzfs/fs/resolve.h"
#include "rwzfs/io/archive_glob.h"
#include "rwzfs/io/archive_io.h"
#include "rwzfs/io/overlay_posix.h"

namespace rwz::posix {

namespace fs  = rwz::fs;
namespace aio = rwz::detail::archive_io;
namespace ov  = rwz::detail::overlay_posix;

namespace {

// Resolves a caller path (CWD-05). On failure sets errno (for example ELOOP)
// and returns nullopt.
std::optional<fs::path> resolved(const char* text, bool follow_final = true)
{
	std::error_code ec;
	const auto p = follow_final ? rwz::fs::resolve(fs::path(text), ec)
	                            : fs::resolve_no_follow(fs::path(text), ec);
	if (ec) {
		errno = ec.value();
		return std::nullopt;
	}
	return p;
}

} // namespace

// Every path wrapper resolves its argument (CWD-05) first. Archive paths go to
// archive_io, everything else passes through to the host call.

static int close_untraced(int fd)
{
	if (ov::owns(fd)) {
		return ov::close(fd);
	}
	return aio::is_fd(fd) ? aio::close(fd) : ::close(fd);
}

int close(int fd)
{
	const int rc = RWZ_TRACE_CALL(close_untraced(fd), "fd=%s", RWZ_TRACE_FD(fd));
	if (rc == 0) {
		RWZ_TRACE_FORGET_FD(fd);
	}
	return rc;
}

static ssize_t read_untraced(int fd, void* buf, std::size_t count)
{
	if (ov::owns(fd)) {
		return ov::read(fd, buf, count);
	}
	return aio::is_fd(fd) ? aio::read(fd, buf, count) : ::read(fd, buf, count);
}

ssize_t read(int fd, void* buf, std::size_t count)
{
	return RWZ_TRACE_CALL(read_untraced(fd, buf, count),
	                      "fd=%s count=%zu",
	                      RWZ_TRACE_FD(fd),
	                      count);
}

static ssize_t write_untraced(int fd, const void* buf, std::size_t count)
{
	if (ov::owns(fd)) {
		return ov::write(fd, buf, count);
	}
	if (aio::is_fd(fd)) {
		errno = EBADF; // archive descriptors are read-only
		return -1;
	}
	return ::write(fd, buf, count);
}

ssize_t write(int fd, const void* buf, std::size_t count)
{
	return RWZ_TRACE_CALL(write_untraced(fd, buf, count),
	                      "fd=%s count=%zu",
	                      RWZ_TRACE_FD(fd),
	                      count);
}

static int open_untraced(const char* path, int flags, mode_t mode)
{
	const auto p = resolved(path);
	if (!p) {
		return -1;
	}
	if (const auto r = rwz::fs::mounts::find(*p)) {
		return r->overlay.empty() ? aio::open(*r, flags)
		                          : ov::open(*r, flags, mode);
	}
	return ::open(p->c_str(), flags, mode);
}

int open(const char* path, int flags, mode_t mode)
{
	const int fd = RWZ_TRACE_CALL(open_untraced(path, flags, mode),
	                              "%s flags=0x%x mode=%o",
	                              path ? path : "(null)",
	                              flags,
	                              static_cast<unsigned>(mode));
	if (fd >= 0) {
		RWZ_TRACE_BIND_FD(fd, path); // the label that later calls on fd
		                             // are shown with
	}
	return fd;
}

int open(const char* path, int flags)
{
	return open(path, flags, 0666);
}

static int stat_untraced(const char* path, struct stat* buf)
{
	const auto p = resolved(path);
	if (!p) {
		return -1;
	}
	if (const auto r = rwz::fs::mounts::find(*p)) {
		return r->overlay.empty() ? aio::stat(*r, buf) : ov::stat(*r, buf);
	}
	return ::stat(p->c_str(), buf);
}

int stat(const char* path, struct stat* buf)
{
	return RWZ_TRACE_CALL(stat_untraced(path, buf), "%s", path ? path : "(null)");
}

int ioctl(int fd, unsigned long request)
{
	if (ov::owns(fd) || aio::is_fd(fd)) {
		errno = ENOTTY;
		return -1;
	}
	return ::ioctl(fd, request);
}

// Archive descriptors are read-only and have no per-descriptor flags or locks.
// Overlay and host descriptors are real OS descriptors and pass through.
namespace {
int archive_fcntl(int cmd)
{
	switch (cmd) {
	case F_GETFL: return O_RDONLY;
	case F_GETFD: return 0;
	case F_SETFD:
		return 0; // close-on-exec has no effect on an in-memory descriptor
	case F_SETFL:
		return 0; // O_NONBLOCK and others do not change an in-memory read
	default:
		errno = ENOTSUP; // locks and descriptor duplication are not
		                 // supported
		return -1;
	}
}
} // namespace

int fcntl(int fd, int cmd)
{
	if (aio::is_fd(fd)) {
		return archive_fcntl(cmd);
	}
	return ::fcntl(fd, cmd);
}

int fcntl(int fd, int cmd, int arg)
{
	if (aio::is_fd(fd)) {
		return archive_fcntl(cmd);
	}
	return ::fcntl(fd, cmd, arg);
}

int fcntl(int fd, int cmd, void* arg)
{
	if (aio::is_fd(fd)) {
		return archive_fcntl(cmd);
	}
	return ::fcntl(fd, cmd, arg);
}

int ioctl(int fd, unsigned long request, int arg)
{
	if (ov::owns(fd) || aio::is_fd(fd)) {
		errno = ENOTTY;
		return -1;
	}
	return ::ioctl(fd, request, arg);
}

int ioctl(int fd, unsigned long request, void* arg)
{
	if (ov::owns(fd) || aio::is_fd(fd)) {
		errno = ENOTTY;
		return -1;
	}
	return ::ioctl(fd, request, arg);
}

static off_t lseek_untraced(int fd, off_t offset, int whence)
{
	if (ov::owns(fd)) {
		return ov::seek(fd, offset, whence);
	}
	return aio::is_fd(fd) ? aio::seek(fd, offset, whence)
	                      : ::lseek(fd, offset, whence);
}

off_t lseek(int fd, off_t offset, int whence)
{
	return RWZ_TRACE_CALL(lseek_untraced(fd, offset, whence),
	                      "fd=%s offset=%lld whence=%d",
	                      RWZ_TRACE_FD(fd),
	                      static_cast<long long>(offset),
	                      whence);
}

static int unlink_untraced(const char* path)
{
	const auto p = resolved(path, false);
	if (!p) {
		return -1;
	}
	if (const auto r = rwz::fs::mounts::find(*p)) {
		return r->overlay.empty() ? aio::reject_write(*r) : ov::unlink(*r);
	}
	return ::unlink(p->c_str());
}

int unlink(const char* path)
{
	return RWZ_TRACE_CALL(unlink_untraced(path), "%s", path ? path : "(null)");
}

void* mmap(void* addr, std::size_t length, int prot, int flags, int fd, off_t offset)
{
	if (ov::owns(fd) || aio::is_fd(fd)) {
		errno = ENODEV;
		return MAP_FAILED;
	}
	return ::mmap(addr, length, prot, flags, fd, offset);
}

static char* realpath_untraced(const char* path, char* out)
{
	const auto p = resolved(path);
	if (!p) {
		return nullptr;
	}
	if (const auto r = rwz::fs::mounts::find(*p)) {
		return r->overlay.empty() ? aio::realpath(*r, out)
		                          : ov::realpath(*r, out);
	}
	return ::realpath(p->c_str(), out);
}

char* realpath(const char* path, char* out)
{
	return RWZ_TRACE_CALL(realpath_untraced(path, out), "%s", path ? path : "(null)");
}

static DIR* opendir_untraced(const char* path)
{
	const auto p = resolved(path);
	if (!p) {
		return nullptr;
	}
	if (const auto r = rwz::fs::mounts::find(*p)) {
		return r->overlay.empty() ? aio::opendir(*r) : ov::opendir(*r);
	}
	return ::opendir(p->c_str());
}

DIR* opendir(const char* path)
{
	DIR* dir = RWZ_TRACE_CALL(opendir_untraced(path), "%s", path ? path : "(null)");
	if (dir != nullptr) {
		RWZ_TRACE_BIND_DIR(dir, path);
	}
	return dir;
}

static struct dirent* readdir_untraced(DIR* dir)
{
	return aio::is_dir(dir) ? aio::readdir(dir) : ::readdir(dir);
}

struct dirent* readdir(DIR* dir)
{
	return RWZ_TRACE_CALL(readdir_untraced(dir), "dir=%s", RWZ_TRACE_DIR(dir));
}

static int closedir_untraced(DIR* dir)
{
	return aio::is_dir(dir) ? aio::closedir(dir) : ::closedir(dir);
}

int closedir(DIR* dir)
{
	const int rc = RWZ_TRACE_CALL(closedir_untraced(dir),
	                              "dir=%s",
	                              RWZ_TRACE_DIR(dir));
	if (rc == 0) {
		RWZ_TRACE_FORGET_DIR(dir);
	}
	return rc;
}

static int mkdir_untraced(const char* path, mode_t mode)
{
	const auto p = resolved(path, false);
	if (!p) {
		return -1;
	}
	if (const auto r = rwz::fs::mounts::find(*p)) {
		return r->overlay.empty() ? aio::reject_write(*r)
		                          : ov::mkdir(*r, mode);
	}
	return ::mkdir(p->c_str(), mode);
}

int mkdir(const char* path, mode_t mode)
{
	return RWZ_TRACE_CALL(mkdir_untraced(path, mode),
	                      "%s mode=%o",
	                      path ? path : "(null)",
	                      static_cast<unsigned>(mode));
}

static int rmdir_untraced(const char* path)
{
	const auto p = resolved(path, false);
	if (!p) {
		return -1;
	}
	if (const auto r = rwz::fs::mounts::find(*p)) {
		return r->overlay.empty() ? aio::reject_write(*r) : ov::rmdir(*r);
	}
	return ::rmdir(p->c_str());
}

int rmdir(const char* path)
{
	return RWZ_TRACE_CALL(rmdir_untraced(path), "%s", path ? path : "(null)");
}

static int truncate_untraced(const char* path, off_t length)
{
	const auto p = resolved(path);
	if (!p) {
		return -1;
	}
	if (const auto r = rwz::fs::mounts::find(*p)) {
		return r->overlay.empty() ? aio::reject_write(*r)
		                          : ov::truncate(*r, length);
	}
	return ::truncate(p->c_str(), length);
}

int truncate(const char* path, off_t length)
{
	return RWZ_TRACE_CALL(truncate_untraced(path, length),
	                      "%s length=%lld",
	                      path ? path : "(null)",
	                      static_cast<long long>(length));
}

static int access_untraced(const char* path, int mode)
{
	const auto p = resolved(path);
	if (!p) {
		return -1;
	}
	if (const auto r = rwz::fs::mounts::find(*p)) {
		return r->overlay.empty() ? aio::access(*r, mode)
		                          : ov::access(*r, mode);
	}
	return ::access(p->c_str(), mode);
}

int access(const char* path, int mode)
{
	return RWZ_TRACE_CALL(access_untraced(path, mode),
	                      "%s mode=%d",
	                      path ? path : "(null)",
	                      mode);
}

static int dup_untraced(int fd)
{
	if (ov::owns(fd)) {
		return ov::dup(fd);
	}
	if (aio::is_fd(fd)) {
		return aio::dup(fd);
	}
	return ::dup(fd);
}

int dup(int fd)
{
	return RWZ_TRACE_CALL(dup_untraced(fd), "fd=%s", RWZ_TRACE_FD(fd));
}

bool is_virtual_fd(int fd)
{
	return ov::owns(fd) || aio::is_fd(fd);
}

static int fsync_untraced(int fd)
{
	if (ov::owns(fd)) {
		return ov::fsync(fd);
	}
	return aio::is_fd(fd) ? aio::fsync(fd) : ::fsync(fd);
}

int fsync(int fd)
{
	return RWZ_TRACE_CALL(fsync_untraced(fd), "fd=%s", RWZ_TRACE_FD(fd));
}

// METADATA-2: see posix.h for the rules on archive descriptors.
static int fstat_untraced(int fd, struct stat* buf)
{
	if (ov::owns(fd)) {
		return ov::fstat(fd, buf); // reads the state; a deferred file
		                           // is not copied up for it
	}
	if (aio::is_fd(fd)) {
		return aio::fstat(fd, buf);
	}
	return ::fstat(fd, buf);
}

int fstat(int fd, struct stat* buf)
{
	return RWZ_TRACE_CALL(fstat_untraced(fd, buf), "fd=%s", RWZ_TRACE_FD(fd));
}

static int ftruncate_untraced(int fd, off_t length)
{
	if (ov::owns(fd)) {
		return ov::ftruncate(fd, length); // a deferred write descriptor:
		                                  // copy up, then truncate
	}
	if (aio::is_fd(fd)) {
		errno = EINVAL; // archive descriptors are not open for writing
		return -1;
	}
	return ::ftruncate(fd, length);
}

int ftruncate(int fd, off_t length)
{
	return RWZ_TRACE_CALL(ftruncate_untraced(fd, length),
	                      "fd=%s length=%lld",
	                      RWZ_TRACE_FD(fd),
	                      static_cast<long long>(length));
}

static int futimens_untraced(int fd, const struct timespec times[2])
{
	if (ov::owns(fd)) {
		const int host = ov::host_fd(fd);
		return host < 0 ? -1 : ::futimens(host, times);
	}
	if (aio::is_fd(fd)) {
		errno = EPERM; // times are not changed through an archive
		               // descriptor
		return -1;
	}
	return ::futimens(fd, times);
}

int futimens(int fd, const struct timespec times[2])
{
	return RWZ_TRACE_CALL(futimens_untraced(fd, times), "fd=%s", RWZ_TRACE_FD(fd));
}

#if defined(__APPLE__)
static int fsetxattr_untraced(int fd, const char* name, const void* value,
                              size_t size, uint32_t position, int options)
{
	if (ov::owns(fd)) {
		fd = ov::host_fd(fd); // a deferred write descriptor: copy up,
		                      // then set on the overlay file
		if (fd < 0) {
			return -1;
		}
	}
	if (!ov::owns(fd) && aio::is_fd(fd)) {
		errno = ENOTSUP; // an archive has no extended attributes
		return -1;
	}
	return ::fsetxattr(fd, name, value, size, position, options);
}

int fsetxattr(int fd, const char* name, const void* value, size_t size,
              uint32_t position, int options)
{
	return RWZ_TRACE_CALL(fsetxattr_untraced(fd, name, value, size, position, options),
	                      "fd=%s name=%s size=%zu options=%d",
	                      RWZ_TRACE_FD(fd),
	                      name ? name : "(null)",
	                      size,
	                      options);
}

static ssize_t getxattr_untraced(const char* path, const char* name, void* value,
                                 size_t size, uint32_t position, int options)
{
	const auto p = resolved(path);
	if (!p) {
		return -1;
	}
	if (rwz::fs::mounts::find(*p)) {
		errno = ENOTSUP; // an archive path has no extended attributes
		return -1;
	}
	return ::getxattr(p->c_str(), name, value, size, position, options);
}

ssize_t getxattr(const char* path, const char* name, void* value, size_t size,
                 uint32_t position, int options)
{
	return RWZ_TRACE_CALL(getxattr_untraced(path, name, value, size, position, options),
	                      "%s name=%s size=%zu",
	                      path ? path : "(null)",
	                      name ? name : "(null)",
	                      size);
}

static int setxattr_untraced(const char* path, const char* name, const void* value,
                             size_t size, uint32_t position, int options)
{
	const auto p = resolved(path);
	if (!p) {
		return -1;
	}
	if (rwz::fs::mounts::find(*p)) {
		errno = ENOTSUP;
		return -1;
	}
	return ::setxattr(p->c_str(), name, value, size, position, options);
}

int setxattr(const char* path, const char* name, const void* value, size_t size,
             uint32_t position, int options)
{
	return RWZ_TRACE_CALL(setxattr_untraced(path, name, value, size, position, options),
	                      "%s name=%s size=%zu options=%d",
	                      path ? path : "(null)",
	                      name ? name : "(null)",
	                      size,
	                      options);
}
#elif defined(__linux__)
static int fsetxattr_untraced(int fd, const char* name, const void* value,
                              size_t size, int flags)
{
	if (ov::owns(fd)) {
		fd = ov::host_fd(fd); // a deferred write descriptor: copy up,
		                      // then set on the overlay file
		if (fd < 0) {
			return -1;
		}
	}
	if (!ov::owns(fd) && aio::is_fd(fd)) {
		errno = ENOTSUP; // an archive has no extended attributes
		return -1;
	}
	return ::fsetxattr(fd, name, value, size, flags);
}

int fsetxattr(int fd, const char* name, const void* value, size_t size, int flags)
{
	return RWZ_TRACE_CALL(fsetxattr_untraced(fd, name, value, size, flags),
	                      "fd=%s name=%s size=%zu flags=%d",
	                      RWZ_TRACE_FD(fd),
	                      name ? name : "(null)",
	                      size,
	                      flags);
}

static ssize_t getxattr_untraced(const char* path, const char* name,
                                 void* value, size_t size)
{
	const auto p = resolved(path);
	if (!p) {
		return -1;
	}
	if (rwz::fs::mounts::find(*p)) {
		errno = ENOTSUP; // an archive path has no extended attributes
		return -1;
	}
	return ::getxattr(p->c_str(), name, value, size);
}

ssize_t getxattr(const char* path, const char* name, void* value, size_t size)
{
	return RWZ_TRACE_CALL(getxattr_untraced(path, name, value, size),
	                      "%s name=%s size=%zu",
	                      path ? path : "(null)",
	                      name ? name : "(null)",
	                      size);
}

static int setxattr_untraced(const char* path, const char* name,
                             const void* value, size_t size, int flags)
{
	const auto p = resolved(path);
	if (!p) {
		return -1;
	}
	if (rwz::fs::mounts::find(*p)) {
		errno = ENOTSUP;
		return -1;
	}
	return ::setxattr(p->c_str(), name, value, size, flags);
}

int setxattr(const char* path, const char* name, const void* value, size_t size,
             int flags)
{
	return RWZ_TRACE_CALL(setxattr_untraced(path, name, value, size, flags),
	                      "%s name=%s size=%zu flags=%d",
	                      path ? path : "(null)",
	                      name ? name : "(null)",
	                      size,
	                      flags);
}
#endif

// POSIX-19 / CWD-04
static char* getcwd_untraced(char* buf, std::size_t size)
{
	const auto archive = rwz::fs::cwd::archive_cwd();
	if (!archive) {
		return ::getcwd(buf, size);
	}
	const auto text        = archive->string();
	const std::size_t need = text.size() + 1;
	if (buf == nullptr) {
		// As glibc: a null buffer gets malloc'd storage, which the
		// caller frees. size 0 means "as needed".
		if (size == 0) {
			size = need;
		}
		if (size < need) {
			errno = ERANGE;
			return nullptr;
		}
		auto* out = static_cast<char*>(std::malloc(size));
		if (out == nullptr) {
			errno = ENOMEM;
			return nullptr;
		}
		std::memcpy(out, text.c_str(), need);
		return out;
	}
	if (need > size) {
		errno = ERANGE;
		return nullptr;
	}
	std::memcpy(buf, text.c_str(), need);
	return buf;
}

char* getcwd(char* buf, std::size_t size)
{
	return RWZ_TRACE_CALL(getcwd_untraced(buf, size), "size=%zu", size);
}

// CWD-03
static int chdir_untraced(const char* path)
{
	std::error_code ec;
	fs::change_directory(fs::path(path), ec);
	if (ec) {
		errno = ec.value();
		return -1;
	}
	return 0;
}

int chdir(const char* path)
{
	return RWZ_TRACE_CALL(chdir_untraced(path), "%s", path ? path : "(null)");
}

// Archive globbing is not implemented, so archive patterns abort with ENOTSUP.
int glob(const char* pattern, int flags, int (*errfunc)(const char*, int), glob_t* out)
{
	assert(pattern != nullptr && out != nullptr);
	out->gl_pathc = 0; // valid even when the call fails, so globfree is
	                   // always safe
	out->gl_pathv = nullptr;
	out->gl_offs  = 0;
	const auto p  = resolved(pattern);
	if (!p) {
		return GLOB_ABORTED;
	}
	if (rwz::fs::mounts::is_archive_path(*p)) {
		return rwz::detail::archive_glob::glob(*p, flags, out);
	}
	return ::glob(p->c_str(), flags, errfunc, out);
}

} // namespace rwz::posix

namespace rwz::posix {

void globfree(glob_t* out)
{
	// Host results are the system's allocations; archive results are malloc'd
	// the same way (archive_glob), so the system's globfree releases both.
	if (out == nullptr) {
		return;
	}
	::globfree(out);
	out->gl_pathc = 0;
	out->gl_pathv = nullptr;
}

static int chmod_untraced(const char* path, mode_t mode)
{
	const auto p = resolved(path);
	if (!p) {
		return -1;
	}
	if (const auto r = rwz::fs::mounts::find(*p)) {
		return r->overlay.empty() ? aio::reject_write(*r)
		                          : ov::chmod(*r, mode);
	}
	return ::chmod(p->c_str(), mode);
}

int chmod(const char* path, mode_t mode)
{
	return RWZ_TRACE_CALL(chmod_untraced(path, mode),
	                      "%s mode=%o",
	                      path ? path : "(null)",
	                      static_cast<unsigned>(mode));
}

static int utimensat_untraced(int dirfd, const char* path,
                              const struct timespec times[2], int flags)
{
	const auto p = resolved(path, (flags & AT_SYMLINK_NOFOLLOW) == 0);
	if (!p) {
		return -1;
	}
	if (const auto r = rwz::fs::mounts::find(*p)) {
		if (dirfd != AT_FDCWD && !fs::path(path).is_absolute()) {
			errno = ENOTSUP; // relative to a directory descriptor
			                 // is not supported for archive paths
			return -1;
		}
		if (r->overlay.empty()) {
			return aio::reject_write(*r);
		}
		const std::int64_t seconds =
		        times == nullptr
		                ? static_cast<std::int64_t>(std::time(nullptr))
				: static_cast<std::int64_t>(times[1].tv_sec);
		return ov::set_mtime(*r, seconds);
	}
	return ::utimensat(dirfd, p->c_str(), times, flags);
}

int utimensat(int dirfd, const char* path, const struct timespec times[2], int flags)
{
	return RWZ_TRACE_CALL(utimensat_untraced(dirfd, path, times, flags),
	                      "dirfd=%d %s flags=%d",
	                      dirfd,
	                      path ? path : "(null)",
	                      flags);
}

} // namespace rwz::posix

#endif // !defined(_WIN32)
