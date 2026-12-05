// The C interface (include/rwzfs/rwz_c.h): each function forwards to the
// wrapper of the same name. C++ only; the header it implements is plain C.
#include "rwzfs/rwz_c.h"

#include "rwzfs/rwz.h"

#include <cstdarg>
#include <fcntl.h>

extern "C" {

FILE* rwz_stdio_fopen(const char* path, const char* mode)
{
	return rwz::stdio::fopen(path, mode);
}
int rwz_stdio_fclose(FILE* stream)
{
	return rwz::stdio::fclose(stream);
}
size_t rwz_stdio_fread(void* buf, size_t size, size_t count, FILE* stream)
{
	return rwz::stdio::fread(buf, size, count, stream);
}
size_t rwz_stdio_fwrite(const void* buf, size_t size, size_t count, FILE* stream)
{
	return rwz::stdio::fwrite(buf, size, count, stream);
}
int rwz_stdio_fseek(FILE* stream, long offset, int whence)
{
	return rwz::stdio::fseek(stream, offset, whence);
}
int rwz_stdio_fseeko(FILE* stream, int64_t offset, int whence)
{
	return rwz::stdio::fseeko(stream, offset, whence);
}
int64_t rwz_stdio_ftello(FILE* stream)
{
	return rwz::stdio::ftello(stream);
}
long rwz_stdio_ftell(FILE* stream)
{
	return rwz::stdio::ftell(stream);
}
int rwz_stdio_fflush(FILE* stream)
{
	return rwz::stdio::fflush(stream);
}
int rwz_stdio_remove(const char* path)
{
	return rwz::stdio::remove(path);
}
int rwz_stdio_rename(const char* from, const char* to)
{
	return rwz::stdio::rename(from, to);
}
int rwz_stdio_fileno(FILE* stream)
{
	return rwz::stdio::fileno(stream);
}
FILE* rwz_stdio_fdopen(int fd, const char* mode)
{
	return rwz::stdio::fdopen(fd, mode);
}
int rwz_stdio_dup(int fd)
{
	return rwz::stdio::dup(fd);
}
int rwz_stdio_fopen_s(FILE** file, const char* path, const char* mode)
{
	return rwz::stdio::fopen_s(file, path, mode);
}
#if defined(_WIN32)
FILE* rwz_stdio_wfopen(const wchar_t* path, const wchar_t* mode)
{
	return rwz::stdio::wfopen(path, mode);
}
int rwz_stdio_wfopen_s(FILE** file, const wchar_t* path, const wchar_t* mode)
{
	return rwz::stdio::wfopen_s(file, path, mode);
}
#endif

#if !defined(_WIN32)
int rwz_posix_open(const char* path, int flags, ...)
{
	mode_t mode = 0;
	if ((flags & O_CREAT) != 0) { // the mode is passed only when a file may
	                              // be created, as open(2) does
		va_list args;
		va_start(args, flags);
		mode = static_cast<mode_t>(va_arg(args, int));
		va_end(args);
	}
	return rwz::posix::open(path, flags, mode);
}
int rwz_posix_close(int fd)
{
	return rwz::posix::close(fd);
}
ssize_t rwz_posix_read(int fd, void* buf, size_t count)
{
	return rwz::posix::read(fd, buf, count);
}
ssize_t rwz_posix_write(int fd, const void* buf, size_t count)
{
	return rwz::posix::write(fd, buf, count);
}
off_t rwz_posix_lseek(int fd, off_t offset, int whence)
{
	return rwz::posix::lseek(fd, offset, whence);
}
int rwz_posix_stat(const char* path, struct stat* buf)
{
	return rwz::posix::stat(path, buf);
}
int rwz_posix_fstat(int fd, struct stat* buf)
{
	return rwz::posix::fstat(fd, buf);
}
int rwz_posix_ftruncate(int fd, off_t length)
{
	return rwz::posix::ftruncate(fd, length);
}
int rwz_posix_truncate(const char* path, off_t length)
{
	return rwz::posix::truncate(path, length);
}
int rwz_posix_fsync(int fd)
{
	return rwz::posix::fsync(fd);
}
int rwz_posix_futimens(int fd, const struct timespec times[2])
{
	return rwz::posix::futimens(fd, times);
}
int rwz_posix_utimensat(int dirfd, const char* path,
                        const struct timespec times[2], int flags)
{
	return rwz::posix::utimensat(dirfd, path, times, flags);
}
int rwz_posix_unlink(const char* path)
{
	return rwz::posix::unlink(path);
}
int rwz_posix_mkdir(const char* path, mode_t mode)
{
	return rwz::posix::mkdir(path, mode);
}
int rwz_posix_rmdir(const char* path)
{
	return rwz::posix::rmdir(path);
}
int rwz_posix_access(const char* path, int mode)
{
	return rwz::posix::access(path, mode);
}
int rwz_posix_chmod(const char* path, mode_t mode)
{
	return rwz::posix::chmod(path, mode);
}
int rwz_posix_chdir(const char* path)
{
	return rwz::posix::chdir(path);
}
char* rwz_posix_getcwd(char* buf, size_t size)
{
	return rwz::posix::getcwd(buf, size);
}
char* rwz_posix_realpath(const char* path, char* resolved)
{
	return rwz::posix::realpath(path, resolved);
}
DIR* rwz_posix_opendir(const char* path)
{
	return rwz::posix::opendir(path);
}
struct dirent* rwz_posix_readdir(DIR* dir)
{
	return rwz::posix::readdir(dir);
}
int rwz_posix_closedir(DIR* dir)
{
	return rwz::posix::closedir(dir);
}
#endif

} // extern "C"
