#include "rwzfs/mount.h"

#include <exception>
#include <filesystem>
#include <memory>

#include "rwzfs/archive/dwarfs_backend.h"
#include "rwzfs/fs/archive_path.h"
#include "rwzfs/fs/mount_table.h"
#include "rwzfs/overlay.h"

namespace rwz {

namespace stdfs = std::filesystem;

MountError mount_archive(const stdfs::path& archive)
{
	return mount_archive(archive, rwz::fs::archive_root(), mount_options{});
}

MountError mount_archive(const stdfs::path& archive, const stdfs::path& mountpoint)
{
	return mount_archive(archive, mountpoint, mount_options{});
}

MountError mount_archive(const stdfs::path& archive, const stdfs::path& mountpoint,
                         const mount_options& options)
{
	if (!stdfs::is_regular_file(archive)) {
		return MountError::ArchiveNotFound;
	}
	if (!rwz::fs::mounts::is_valid_mountpoint(mountpoint)) {
		return MountError::MountPointInvalid;
	}
	const auto overlay_dir = rwz::overlay::overlay_directory(
	        archive, options.write_root, rwz::overlay::process_environment());
	if (!overlay_dir) {
		return overlay_dir.error() == rwz::overlay::overlay_error::write_root_relative
		             ? MountError::WriteRootInvalid
		             : MountError::WriteRootUnavailable;
	}
	std::error_code ec;
	stdfs::create_directories(*overlay_dir, ec);
	if (ec) {
		return MountError::WriteRootUnavailable;
	}
	try {
		auto backend = std::make_shared<rwz::archive::dwarfs_backend>(archive);
		if (!rwz::fs::mounts::add(mountpoint,
		                          std::move(backend),
		                          *overlay_dir,
		                          archive)) {
			return MountError::MountPointInvalid;
		}
	} catch (const std::exception&) {
		return MountError::OpenFailed;
	}
	return MountError::None;
}

bool unmount_archive(const stdfs::path& mountpoint)
{
	return rwz::fs::mounts::remove(mountpoint).has_value();
}

} // namespace rwz
