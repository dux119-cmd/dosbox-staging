#pragma once

#include "rwzfs/expected.h"

#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace rwz::archive {

// One entry of an archive. Paths are relative to the archive root, '/'
// separated, with no leading or trailing '/'.
struct list_entry {
	std::string path{};
	bool is_directory = false;
	std::string mode{}; // as ls shows it: "drwxr-xr-x", "-rw-r--r--"
	std::uint32_t uid = 0;
	std::uint32_t gid = 0;
	int64_t size      = 0; // bytes; 0 for directories
	std::string sha256{};  // lowercase hex; regular files, when asked for
};

enum class list_error {
	source_missing, // not an existing file
	damaged,        // the archive could not be read
};

// The entries of an archive, depth-first in directory order. Nothing is
// mounted or written. With with_sha256, every regular file is read in full.
[[nodiscard]] rwz::expected<std::vector<list_entry>, list_error> list_archive(
        const std::filesystem::path& archive, bool with_sha256);

} // namespace rwz::archive
