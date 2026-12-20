#pragma once

#include "rwzfs/expected.h"
#include <filesystem>
#include <string>

namespace rwz::archive {

// What an archive's superblock stores, read without mounting the archive.
// Empty strings where the archive stores none.
struct archive_info {
	std::string label{};            // the label
	std::string uuid{};             // canonical form
	std::string digest_algorithm{}; // empty when the archive stores no digests
	std::string attr_digest{};      // hex
	std::string tree_digest{};      // hex
};

enum class info_error {
	source_missing, // not an existing file
	damaged,        // the superblock or metadata could not be read
};

// Reads the superblock of an archive file. Nothing is mounted or written.
[[nodiscard]] rwz::expected<archive_info, info_error> read_archive_info(
        const std::filesystem::path& archive);

} // namespace rwz::archive
