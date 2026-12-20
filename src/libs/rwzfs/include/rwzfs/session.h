#pragma once

// The high-level interface: mount an archive for a scope, read its changes,
// revise it, and create archives from directories. Each call is one line for
// the common cases; the lower-level functions in mount.h, revise.h and
// archive/create.h remain for code that needs them.

#include "rwzfs/expected.h"
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>

#include "rwzfs/archive/create.h"
#include "rwzfs/mount.h"
#include "rwzfs/overlay.h"
#include "rwzfs/revise.h"

namespace rwz {

struct session_options {
	// Where the overlay (the changes) is kept. Empty: the library's default
	// location.
	std::optional<std::filesystem::path> overlay_root = {};

	// The exact overlay directory for this archive. Empty: the directory is
	// <overlay_root>/<stem>-writes. When set, overlay_root is not used.
	std::optional<std::filesystem::path> overlay_dir = {};
};

// What the overlay holds, as counted from its layout (data/, whiteouts/, opaque/).
struct overlay_changes {
	std::size_t written  = 0; // files added or changed
	std::size_t deleted  = 0; // archive files hidden by whiteouts
	std::size_t new_dirs = 0; // directories recreated over deleted ones

	[[nodiscard]] bool empty() const noexcept
	{
		return written + deleted + new_dirs == 0;
	}
};

// An archive mounted at the archive root for as long as the object lives. The
// destructor unmounts it.
//
//   auto game = rwz::session::open("Game (USA).dwarfs");
//   if (!game) { ... }
//   std::FILE* rom = rwz::stdio::fopen((game->root() /
//   "Game.nes").string().c_str(), "rb");
class session {
public:
	[[nodiscard]] static rwz::expected<session, MountError> open(
	        const std::filesystem::path& archive,
	        const session_options& options = {});

	session(session&& other) noexcept;
	session& operator=(session&& other) noexcept;
	session(const session&)            = delete;
	session& operator=(const session&) = delete;
	~session();

	// The merged view's root: the archive root ("/rwz" on POSIX, "C:/RWZ"
	// on Windows).
	[[nodiscard]] const std::filesystem::path& root() const noexcept
	{
		return root_;
	}

	// The overlay's changes so far.
	[[nodiscard]] overlay_changes changes() const;

	// Writes a revised archive (<stem>-revN.dwarfs beside the original)
	// from the merged view. The original is not changed, and the session
	// stays mounted; the overlay is cleared when the revision is written.
	[[nodiscard]] rwz::expected<std::filesystem::path, revise_error> revise(
	        const create_options& options = {});

	// Unmounts now rather than at the end of the scope. Safe to call twice.
	void close() noexcept;

private:
	session(std::filesystem::path root, std::filesystem::path archive);

	std::filesystem::path root_                        = {};
	std::filesystem::path archive_                     = {};
	std::optional<std::filesystem::path> overlay_root_ = {}; // where this
	                                                         // session's
	                                                         // overlay
	                                                         // lives (default
	                                                         // if unset)
	std::optional<std::filesystem::path> overlay_dir_ = {}; // exact overlay
	                                                        // directory, if
	                                                        // any
	bool mounted_ = false;
};

enum class clear_error {
	io, // the overlay directory could not be resolved or cleared
};

// Human-readable text for a clear_error.

// Removes the changes of an archive: its overlay's data, whiteouts and opaque
// directories. The archive file is not read, and it need not be mounted. Do not
// clear an archive that is mounted in another instance. An archive with no
// overlay is a success (nothing to clear).
[[nodiscard]] rwz::expected<void, clear_error> clear_changes(
        const std::filesystem::path& archive, const session_options& options = {});

struct extract_stats {
	std::size_t files       = 0; // regular files copied
	std::size_t directories = 0; // directories created
	std::size_t symlinks    = 0; // symbolic links recreated
	std::uintmax_t bytes    = 0; // file contents copied
};

enum class extract_error {
	source_missing,   // the archive does not exist or cannot be read
	dest_unavailable, // the destination exists but is not a directory, or
	                  // cannot be created
	dest_not_empty, // the destination is an existing, non-empty directory:
	                // nothing is written
	io, // a file could not be read or written; the destination holds a
	    // partial copy
};

// Human-readable text for an extract_error.

// Copies the merged view of an archive (the archive with its overlay changes
// applied) into `dest`. The destination must not exist, or must be an empty
// directory. Files, directories and symbolic links are copied; symbolic links
// are recreated as links to the same targets, so a link whose target is an
// absolute archive path does not resolve on the host. Other file types are
// skipped. The archive is mounted for the copy and unmounted afterwards.
// on_progress, when given, is called about every two seconds while copying, and
// once more when the copy ends.
[[nodiscard]] rwz::expected<extract_stats, extract_error> extract_archive(
        const std::filesystem::path& archive, const std::filesystem::path& dest,
        const session_options& options                               = {},
        const std::function<void(const extract_stats&)>& on_progress = {});

struct check_stats {
	std::size_t files    = 0; // regular files read in full
	std::uintmax_t bytes = 0;
};

enum class check_error {
	source_missing, // the archive does not exist
	damaged, // the archive could not be read in full, or a file's contents
	         // do not match its size
	io, // the check could not run (for example, the mounted tree could not
	    // be walked)
};

// Human-readable text for a check_error.

// Checks an archive's integrity: mounts it with every block verified as it is
// read, reads every file in full, and checks each file's size against its
// entry. Nothing is written; the overlay is removed when the check ends.
[[nodiscard]] rwz::expected<check_stats, check_error> check_archive(
        const std::filesystem::path& archive, const session_options& options = {});

// Creates <name>.dwarfs from a game directory. `name` may be a bare name ("Game
// (USA)"), a file name with the extension, or a path. A bare name is written to
// the current directory. An existing file is never overwritten
// (create_error::already_exists).
[[nodiscard]] rwz::expected<std::filesystem::path, create_error> archive_directory(
        const std::filesystem::path& name, const std::filesystem::path& source,
        const create_options& options = {});

} // namespace rwz
