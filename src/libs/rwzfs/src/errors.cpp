#include "rwzfs/errors.h"

namespace rwz {

const char* error_to_cstring(MountError e) noexcept
{
	switch (e) {
	case MountError::None: return "none";
	case MountError::ArchiveNotFound: return "the archive does not exist";
	case MountError::MountPointInvalid:
		return "the mountpoint must not be the filesystem root";
	case MountError::OpenFailed: return "the archive could not be opened";
	case MountError::WriteRootInvalid:
		return "the overlay location cannot be resolved";
	case MountError::WriteRootUnavailable:
		return "the overlay directory could not be created";
	}
	return "unknown error";
}

const char* error_to_cstring(revise_error e) noexcept
{
	switch (e) {
	case revise_error::mount_not_found:
		return "nothing is mounted there, or the mount has no archive";
	case revise_error::no_changes:
		return "the archive has no changes to revise";
	case revise_error::flatten_failed:
		return "the revision could not be prepared";
	case revise_error::create_failed:
		return "the revised archive could not be created";
	case revise_error::io: return "a scratch folder could not be created";
	}
	return "unknown error";
}

const char* error_to_cstring(create_error e) noexcept
{
	switch (e) {
	case create_error::source_missing:
		return "the source is not an existing directory";
	case create_error::tool_failed: return "the archive writer failed";
	case create_error::io:
		return "the archive could not be written or renamed";
	case create_error::unsupported_platform:
		return "this build cannot create archives (no dwarfs writer)";
	case create_error::already_exists:
		return "the archive already exists; nothing was written";
	}
	return "unknown error";
}

const char* error_to_cstring(clear_error e) noexcept
{
	switch (e) {
	case clear_error::io:
		return "the archive's changes could not be cleared";
	}
	return "unknown error";
}

const char* error_to_cstring(extract_error e) noexcept
{
	switch (e) {
	case extract_error::source_missing:
		return "the archive does not exist or cannot be read";
	case extract_error::dest_unavailable:
		return "the destination is not a directory, or cannot be created";
	case extract_error::dest_not_empty:
		return "the destination directory is not empty";
	case extract_error::io:
		return "a file could not be copied (the destination holds a partial copy)";
	}
	return "unknown error";
}

const char* error_to_cstring(check_error e) noexcept
{
	switch (e) {
	case check_error::source_missing: return "the archive does not exist";
	case check_error::damaged:
		return "the archive is damaged: a file could not be read in full, or its size does not match";
	case check_error::io:
		return "the archive could not be checked (a folder could not be read)";
	}
	return "unknown error";
}

std::string error_to_string(MountError e)
{
	return error_to_cstring(e);
}
std::string error_to_string(revise_error e)
{
	return error_to_cstring(e);
}
std::string error_to_string(create_error e)
{
	return error_to_cstring(e);
}
std::string error_to_string(clear_error e)
{
	return error_to_cstring(e);
}
std::string error_to_string(extract_error e)
{
	return error_to_cstring(e);
}
std::string error_to_string(check_error e)
{
	return error_to_cstring(e);
}

} // namespace rwz
