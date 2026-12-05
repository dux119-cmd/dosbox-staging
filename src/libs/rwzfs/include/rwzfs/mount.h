#pragma once

#include <filesystem>
#include <string>

#include "rwzfs/overlay.h"

namespace rwz {

enum class MountError {
	None,
	ArchiveNotFound,
	MountPointInvalid,
	OpenFailed,
	WriteRootInvalid,     // mount_options::write_root cannot be resolved
	                      // (relative roots are resolved first)
	WriteRootUnavailable, // the overlay directory could not be created
};

// Mounts an archive at the archive root ("/rwz") with default options.
[[nodiscard]] MountError mount_archive(const std::filesystem::path& archive);

// Mounts an archive at a virtual mountpoint under archive_root() (e.g.
// "/rwz/data").
[[nodiscard]] MountError mount_archive(const std::filesystem::path& archive,
                                       const std::filesystem::path& mountpoint);

// Full form. Creates the overlay directory `<write root>/<stem>-writes` if needed.
[[nodiscard]] MountError mount_archive(const std::filesystem::path& archive,
                                       const std::filesystem::path& mountpoint,
                                       const mount_options& options);

// Closes a mount: removes the mountpoint.
// Returns false if nothing is mounted there.
bool unmount_archive(const std::filesystem::path& mountpoint);

} // namespace rwz
