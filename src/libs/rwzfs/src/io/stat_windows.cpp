#include "rwzfs/io/stat.h"

#if defined(_WIN32)

#include <cerrno>
#include <chrono>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <string>
#include <system_error>

#include "rwzfs/fs/directory.h"
#include "rwzfs/fs/filesystem.h"

namespace rwz::posix {

namespace {

// The size of a file: from the directory listing that holds it, so an archive
// file reports its entry's size.
std::uintmax_t size_of(const std::filesystem::path& file)
{
	for (const auto& entry : rwz::fs::directory_iterator(file.parent_path())) {
		if (entry.path().filename() == file.filename()) {
			return entry.file_size();
		}
	}
	return 0;
}

} // namespace

int stat(const char* path, struct stat* buf)
{
	if (path == nullptr || buf == nullptr) {
		errno = EFAULT;
		return -1;
	}
	const std::filesystem::path target(path);
	std::error_code ec;
	const auto status = rwz::fs::status(target, ec);
	if (ec || status.type() == std::filesystem::file_type::not_found) {
		errno = ENOENT;
		return -1;
	}
	*buf = {};
	const bool directory = status.type() == std::filesystem::file_type::directory;
	const bool writable = (status.permissions() &
	                       std::filesystem::perms::owner_write) !=
	                      std::filesystem::perms::none;
	buf->st_mode        = static_cast<decltype(buf->st_mode)>(
	        (directory ? S_IFDIR | 0777 : S_IFREG | (writable ? 0666 : 0444)));
	if (!directory) {
		try {
			buf->st_size = static_cast<decltype(buf->st_size)>(
			        size_of(target));
		} catch (const std::exception&) {
			errno = ENOENT;
			return -1;
		}
	}
	const auto written = rwz::fs::last_write_time(target, ec);
	if (!ec) {
		const auto system_time =
		        std::chrono::clock_cast<std::chrono::system_clock>(written);
		buf->st_mtime = static_cast<std::time_t>(
		        std::chrono::system_clock::to_time_t(system_time));
	}
	return 0;
}

} // namespace rwz::posix

#endif // defined(_WIN32)
