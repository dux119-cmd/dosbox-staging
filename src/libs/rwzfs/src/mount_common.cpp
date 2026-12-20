// Shared by both mount implementations (with and without dwarfs).

#include <filesystem>

#include "rwzfs/fs/mount_table.h"
#include "rwzfs/mount.h"

namespace rwz {

bool unmount_archive(const std::filesystem::path& mountpoint)
{
	return rwz::fs::mounts::remove(mountpoint).has_value();
}

} // namespace rwz
