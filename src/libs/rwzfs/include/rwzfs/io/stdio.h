#pragma once

#include <sys/types.h>

#include <cstdio>
#include <filesystem>
#include <istream>
#include <memory>
#include <ostream>
#include <streambuf>
#include <string>

namespace rwz::stdio {

// dup, fileno and fdopen: the descriptor conversions that code outside the
// library uses. An archive file has a descriptor too (see rwz::posix::open):
// fileno of a read-only archive stream returns a new one, at the stream's
// position (close it with rwz::posix::close). A stream that is not read-only,
// or not an archive file, has none (EBADF).
[[nodiscard]] int dup(int fd);
[[nodiscard]] int fileno(std::FILE* stream);
[[nodiscard]] std::FILE* fdopen(int fd, const char* mode);

// STDIO-01 (295x)
std::size_t fread(void* buf, std::size_t size, std::size_t count, std::FILE* stream);
// STDIO-02 (68x). Archive files open read-only. Write modes fail with EROFS.
// An archive stream owns a private in-memory copy of the file. Close it with
// fclose below.
std::FILE* fopen(const char* path, const char* mode);

// MSVC's fopen_s: 0 on success, otherwise an error number, and *file is set to
// nullptr on failure. Available on every platform.
int fopen_s(std::FILE** file, const char* path, const char* mode);

#if defined(_WIN32)
// The wide-character forms (_wfopen, _wfopen_s). The path is converted to the
// narrow (ANSI) form the stdio wrappers take: names outside the system code
// page cannot be represented, as with fopen itself.
std::FILE* wfopen(const wchar_t* path, const wchar_t* mode);
int wfopen_s(std::FILE** file, const wchar_t* path, const wchar_t* mode);
#endif
// STDIO-10 (new). Writes to a stream. Archive streams are read-only, so writes
// to them fail.
std::size_t fwrite(const void* buf, std::size_t size, std::size_t count,
                   std::FILE* stream);
// STDIO-11 (new). Repositions any stream (host or archive).
int fseek(std::FILE* stream, long offset, int whence);
// 64-bit seeks on every platform: fseeko and ftello where the C library has
// them, _fseeki64 and _ftelli64 on Windows.
int fseeko(std::FILE* stream, std::int64_t offset, int whence);
std::int64_t ftello(std::FILE* stream);
// STDIO-09 (new). Closes any stream. Required for archive streams, which own a
// buffer.
int fclose(std::FILE* stream);
// STDIO-03 (80x)
long ftell(std::FILE* stream);
// STDIO-04 (12x)
int fflush(std::FILE* stream);
// STDIO-05 (21x) C `remove`, distinct from `rwz::fs::remove`.
int remove(const char* path);
// STDIO-06 (1x) C `rename`, distinct from `rwz::fs::rename`.
int rename(const char* from, const char* to);
// C++ streams over the stdio wrappers above, so archive and overlay paths work
// as with fopen (no archive mounted: the stream is in the failed state).
// Movable, not copyable. C++ streams over the stdio wrappers above, so archive
// and overlay paths work as with fopen. The interface follows std::ifstream and
// std::ofstream: the same constructors, open(), close(), and the openmode flags
// (in, out, app, trunc, binary, ate). A default-constructed stream is closed.
// Movable, not copyable.
//
// Openmode to fopen, as the standard's table: in = "r"; out = "w" (truncates,
// also when given alone); out|app = "a"; in|out = "r+" (no truncation);
// in|out|trunc = "w+"; in|out|app = "a+"; binary adds "b". ate seeks to the end
// after opening. An input stream rejects trunc and app.
class file_istream : public std::istream {
public:
	file_istream();
	explicit file_istream(const std::filesystem::path& path,
	                      std::ios_base::openmode mode = std::ios_base::in);
	file_istream(const file_istream&)            = delete;
	file_istream& operator=(const file_istream&) = delete;
	file_istream(file_istream&& other) noexcept;
	file_istream& operator=(file_istream&&) = delete;
	~file_istream() override;

	void open(const std::filesystem::path& path,
	          std::ios_base::openmode mode = std::ios_base::in);
	void close();
	[[nodiscard]] bool is_open() const noexcept;

private:
	class buf;
	std::shared_ptr<buf> buf_ = {}; // shared_ptr: the buffer type is
	                                // private to stdio.cpp
};

class file_ostream : public std::ostream {
public:
	file_ostream();
	explicit file_ostream(const std::filesystem::path& path,
	                      std::ios_base::openmode mode = std::ios_base::out);
	file_ostream(const file_ostream&)            = delete;
	file_ostream& operator=(const file_ostream&) = delete;
	file_ostream(file_ostream&& other) noexcept;
	file_ostream& operator=(file_ostream&&) = delete;
	~file_ostream() override;

	void open(const std::filesystem::path& path,
	          std::ios_base::openmode mode = std::ios_base::out);
	void close();
	[[nodiscard]] bool is_open() const noexcept;

private:
	class buf;
	std::shared_ptr<buf> buf_ = {}; // shared_ptr: the buffer type is
	                                // private to stdio.cpp
};

// STDIO-07 (2x). Opens for reading ("rb").
file_istream input_file_stream(const std::string& path);
// STDIO-08 (2x). Opens for writing ("wb"), truncating: archive files copy up
// into the overlay first.
file_ostream output_file_stream(const std::string& path);

} // namespace rwz::stdio
