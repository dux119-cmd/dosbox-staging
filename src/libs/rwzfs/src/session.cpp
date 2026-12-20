#include "rwzfs/session.h"
#include "rwzfs/expected.h"
#include "rwzfs/trace.h"

#include <cassert>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <system_error>
#include <utility>
#include <vector>

#include "rwzfs/fs/archive_path.h"
#include "rwzfs/fs/directory.h"
#include "rwzfs/fs/filesystem.h"
#include "rwzfs/fs/mount_table.h"
#include "rwzfs/io/stdio.h"

namespace rwz {

namespace {

// The overlay layout is documented in docs/overlay_design.md: data/ holds
// copied-up and new files, whiteouts/ marks deleted archive entries, opaque/
// marks directories recreated over deleted ones.
overlay_changes count(const std::filesystem::path& overlay)
{
	overlay_changes c  = {};
	std::error_code ec = {};
	for (const auto& e :
	     std::filesystem::recursive_directory_iterator(overlay / "data", ec)) {
		if (e.is_regular_file(ec)) {
			++c.written;
		}
	}
	ec.clear();
	for (const auto& e :
	     std::filesystem::recursive_directory_iterator(overlay / "whiteouts", ec)) {
		if (e.is_regular_file(ec)) {
			++c.deleted;
		}
	}
	ec.clear();
	for (const auto& e :
	     std::filesystem::recursive_directory_iterator(overlay / "opaque", ec)) {
		if (e.is_directory(ec)) {
			++c.new_dirs;
		}
	}
	return c;
}

} // namespace

namespace {

// True when the overlay has no saved writes: its data, whiteouts and opaque
// areas are absent or empty.
bool has_no_overlay_writes(const std::filesystem::path& overlay_dir)
{
	for (const char* area : {"data", "whiteouts", "opaque"}) {
		std::error_code ec = {};
		const auto dir     = overlay_dir / area;
		if (!std::filesystem::exists(dir, ec)) {
			continue;
		}
		if (!std::filesystem::is_empty(dir, ec) || ec) {
			return false;
		}
	}
	return true;
}

// Removes an archive's whole overlay directory when it holds no writes. Nothing
// is locked: an overlay that another instance is writing is not empty, so it is
// kept.
void remove_overlay_if_unused(const std::filesystem::path& archive,
                              const session_options& options)
{
	const auto overlay_dir = overlay::overlay_location(archive,
	                                                   options.overlay_root,
	                                                   options.overlay_dir,
	                                                   overlay::process_environment());
	if (!overlay_dir) {
		return;
	}
	std::error_code ec = {};
	if (!std::filesystem::exists(*overlay_dir, ec)) {
		return;
	}
	if (has_no_overlay_writes(*overlay_dir)) {
		// Only the overlay's own areas are removed: the directory may
		// be one the user chose, holding other files, which are left
		// alone.
		for (const char* area : {"data", "whiteouts", "opaque"}) {
			std::filesystem::remove_all(*overlay_dir / area, ec);
		}
		std::filesystem::remove(*overlay_dir, ec); // only if now empty
	}
}

} // namespace

rwz::expected<session, MountError> session::open(const std::filesystem::path& archive,
                                                 const session_options& options)
{
	mount_options mount = {};
	if (options.overlay_root) {
		mount.write_root = *options.overlay_root;
	}
	mount.overlay_dir = options.overlay_dir;
	// The archive mounts at its own path without the extension: c.dwarfs
	// mounts at c (beside c.dwarfs). Host paths under that name are then
	// the archive's, and the rest of the host is unchanged. An archive with
	// no extension would mount over itself, so it is refused.
	const auto absolute_archive = std::filesystem::absolute(archive).lexically_normal();
	if (!absolute_archive.has_extension()) {
		return rwz::unexpected(MountError::MountPointInvalid);
	}
	const auto root = absolute_archive.parent_path() / absolute_archive.stem();
	assert(root.is_absolute() && root.has_filename()); // the mountpoint
	                                                   // routes everything
	                                                   // under it
	const MountError err = mount_archive(archive, root, mount);
	RWZ_TRACE_EVENT("mount",
	                "%s at %s -> %d",
	                absolute_archive.string().c_str(),
	                root.string().c_str(),
	                static_cast<int>(err));
	if (err != MountError::None) {
		return rwz::unexpected(err);
	}
	session s(root, archive);
	s.overlay_root_ = options.overlay_root;
	s.overlay_dir_  = options.overlay_dir;
	s.mounted_      = true;
	return s;
}

session::session(std::filesystem::path root, std::filesystem::path archive)
        : root_(std::move(root)),
          archive_(std::move(archive))
{}

session::session(session&& other) noexcept
        : root_(std::move(other.root_)),
          archive_(std::move(other.archive_)),
          overlay_root_(std::move(other.overlay_root_)),
          overlay_dir_(std::move(other.overlay_dir_)),
          mounted_(other.mounted_)
{
	other.mounted_ = false;
}

session& session::operator=(session&& other) noexcept
{
	if (this != &other) {
		close();
		root_          = std::move(other.root_);
		archive_       = std::move(other.archive_);
		overlay_root_  = std::move(other.overlay_root_);
		overlay_dir_   = std::move(other.overlay_dir_);
		mounted_       = other.mounted_;
		other.mounted_ = false;
	}
	return *this;
}

session::~session()
{
	close();
}

void session::close() noexcept
{
	if (!mounted_) {
		return;
	}
	assert(!root_.empty()); // a mounted session always has its root
	RWZ_TRACE_EVENT("unmount", "%s", root_.string().c_str());
	unmount_archive(root_);
	mounted_ = false;
	// An archive that was mounted but never written to leaves no overlay:
	// its directory is removed, rather than accumulating an empty one per
	// game.
	try {
		session_options options = {};
		options.overlay_root    = overlay_root_;
		options.overlay_dir     = overlay_dir_;
		remove_overlay_if_unused(archive_, options);
	} catch (...) {
		// cleanup is best effort: a leftover empty overlay is harmless
	}
}

overlay_changes session::changes() const
{
	if (!mounted_) {
		return {};
	}
	const auto route = fs::mounts::find(root_);
	return route ? count(route->overlay) : overlay_changes{};
}

rwz::expected<std::filesystem::path, revise_error> session::revise(const create_options& options)
{
	if (!mounted_) {
		return rwz::unexpected(revise_error::mount_not_found);
	}
	return revise_archive(root_, options);
}

rwz::expected<void, clear_error> clear_changes(const std::filesystem::path& archive,
                                               const session_options& options)
{
	const auto overlay_dir = overlay::overlay_location(archive,
	                                                   options.overlay_root,
	                                                   options.overlay_dir,
	                                                   overlay::process_environment());
	if (!overlay_dir) {
		return rwz::unexpected(clear_error::io);
	}
	std::error_code ec = {};
	if (!std::filesystem::exists(*overlay_dir, ec)) {
		return {}; // no changes were ever made
	}

	bool ok = true;
	for (const char* area : {"data", "whiteouts", "opaque"}) {
		std::error_code rm_ec = {};
		std::filesystem::remove_all(*overlay_dir / area, rm_ec);
		ok = ok && !rm_ec;
	}
	// Nothing is left of the changes: the overlay directory goes with them,
	// if it is now empty (it may hold other files).
	std::error_code rm_ec = {};
	std::filesystem::remove(*overlay_dir, rm_ec);
	if (!ok) {
		return rwz::unexpected(clear_error::io);
	}
	return {};
}

namespace {

// The copy's state: the counts, and the progress callback with its timer.
struct copy_state {
	extract_stats stats                                          = {};
	const std::function<void(const extract_stats&)>* on_progress = nullptr;
	std::chrono::steady_clock::time_point last_report =
	        std::chrono::steady_clock::now();
};

void report_if_due(copy_state& state)
{
	if (state.on_progress == nullptr || !*state.on_progress) {
		return;
	}
	const auto now = std::chrono::steady_clock::now();
	if (now - state.last_report < std::chrono::seconds(2)) {
		return;
	}
	state.last_report = now;
	(*state.on_progress)(state.stats);
}

// Copies one view directory into `dest` (created by the caller). Throws
// std::filesystem::filesystem_error from the view's iteration; the caller
// reports it as io.
bool try_copy_view_tree(const std::filesystem::path& view_dir,
                        const std::filesystem::path& dest, copy_state& state)
{
	extract_stats& stats = state.stats;
	for (const auto& entry : rwz::fs::directory_iterator(view_dir)) {
		const auto target  = dest / entry.path().filename();
		std::error_code ec = {};
		if (entry.is_symlink(ec)) {
			const auto link = rwz::fs::read_symlink(entry.path(), ec);
			if (ec) {
				return false;
			}
			std::filesystem::create_symlink(link, target, ec);
			if (ec) {
				return false;
			}
			++stats.symlinks;
		} else if (entry.is_directory(ec)) {
			std::filesystem::create_directory(target, ec);
			if (ec) {
				return false;
			}
			++stats.directories;
			if (!try_copy_view_tree(entry.path(), target, state)) {
				return false;
			}
		} else if (entry.is_regular_file(ec)) {
			std::FILE* in = rwz::stdio::fopen(entry.path().string().c_str(),
			                                  "rb");
			if (in == nullptr) {
				return false;
			}
			std::ofstream out(target, std::ios::binary);
			std::vector<char> buffer(64 * 1024);
			bool ok = out.is_open();
			while (ok) {
				const std::size_t got = rwz::stdio::fread(
				        buffer.data(), 1, buffer.size(), in);
				if (got == 0) {
					break;
				}
				out.write(buffer.data(),
				          static_cast<std::streamsize>(got));
				ok = static_cast<bool>(out);
				stats.bytes += got;
			}
			rwz::stdio::fclose(in);
			if (!ok) {
				return false;
			}
			++stats.files;
			report_if_due(state);
		}
		// other file types (sockets, devices) are not part of an
		// archive's contents: skipped
	}
	return true;
}

} // namespace

rwz::expected<extract_stats, extract_error> extract_archive(
        const std::filesystem::path& archive, const std::filesystem::path& dest,
        const session_options& options,
        const std::function<void(const extract_stats&)>& on_progress)
{
	auto opened = session::open(archive, options);
	if (!opened) {
		switch (opened.error()) {
		case MountError::None:
		case MountError::ArchiveNotFound:
		case MountError::MountPointInvalid:
		case MountError::OpenFailed:
		case MountError::WriteRootInvalid:
		case MountError::WriteRootUnavailable:
			return rwz::unexpected(extract_error::source_missing);
		}
	}

	std::error_code ec = {};
	if (std::filesystem::exists(dest, ec)) {
		if (!std::filesystem::is_directory(dest, ec)) {
			return rwz::unexpected(extract_error::dest_unavailable);
		}
		if (!std::filesystem::is_empty(dest, ec)) {
			return rwz::unexpected(extract_error::dest_not_empty);
		}
	} else if (!std::filesystem::create_directories(dest, ec)) {
		return rwz::unexpected(extract_error::dest_unavailable);
	}

	copy_state state  = {};
	state.on_progress = &on_progress;
	try {
		if (!try_copy_view_tree(opened->root(), dest, state)) {
			return rwz::unexpected(extract_error::io);
		}
	} catch (const std::filesystem::filesystem_error&) {
		return rwz::unexpected(extract_error::io);
	}
	if (on_progress) {
		on_progress(state.stats);
	}
	return state.stats;
}

namespace {

// Reads every file under a mounted directory in full, counting it. A file that
// cannot be opened, or whose contents are not the size its entry records, means
// a block failed to read or verify: the archive is damaged.
std::optional<check_error> read_view_tree(const std::filesystem::path& dir,
                                          check_stats& stats)
{
	for (const auto& entry : rwz::fs::directory_iterator(dir)) {
		std::error_code ec = {};
		if (entry.is_directory(ec)) {
			if (const auto err = read_view_tree(entry.path(), stats)) {
				return err;
			}
		} else if (entry.is_regular_file(ec)) {
			const auto recorded = entry.file_size();
			std::FILE* in = rwz::stdio::fopen(entry.path().string().c_str(),
			                                  "rb");
			if (in == nullptr) {
				return check_error::damaged;
			}
			std::vector<char> buffer(64 * 1024);
			std::uintmax_t total_bytes = 0;
			for (;;) {
				const std::size_t got = rwz::stdio::fread(
				        buffer.data(), 1, buffer.size(), in);
				if (got == 0) {
					break;
				}
				total_bytes += got;
			}
			rwz::stdio::fclose(in);
			if (total_bytes != recorded) {
				return check_error::damaged;
			}
			++stats.files;
			stats.bytes += total_bytes;
		}
	}
	return std::nullopt;
}

} // namespace

rwz::expected<check_stats, check_error> check_archive(const std::filesystem::path& archive,
                                                      const session_options& options)
{
	auto opened = session::open(archive, options); // verification is always on
	if (!opened) {
		switch (opened.error()) {
		case MountError::ArchiveNotFound:
			return rwz::unexpected(check_error::source_missing);
		case MountError::OpenFailed:
			return rwz::unexpected(check_error::damaged);
		case MountError::None:
		case MountError::MountPointInvalid:
		case MountError::WriteRootInvalid:
		case MountError::WriteRootUnavailable:
			return rwz::unexpected(check_error::io);
		}
		return rwz::unexpected(check_error::io);
	}
	check_stats stats = {};
	try {
		if (const auto err = read_view_tree(opened->root(), stats)) {
			return rwz::unexpected(*err);
		}
	} catch (const std::exception&) {
		return rwz::unexpected(check_error::io);
	}
	return stats;
}

namespace {

// Adds the size of the regular files under dir (a host path or a mounted view)
// to total_bytes. Returns false, and stops counting, once total_bytes is over
// max_bytes.
bool try_add_tree_size(const std::filesystem::path& dir,
                       std::uintmax_t max_bytes, std::uintmax_t& total_bytes)
{
	for (const auto& entry : rwz::fs::directory_iterator(dir)) {
		std::error_code ec = {};
		if (entry.is_directory(ec)) {
			if (!try_add_tree_size(entry.path(), max_bytes, total_bytes)) {
				return false;
			}
		} else if (entry.is_regular_file(ec)) {
			total_bytes += entry.file_size();
			if (total_bytes > max_bytes) {
				return false;
			}
		}
	}
	return true;
}

} // namespace

// The options for a directory or a mounted view: the size tier's compression
// and block size, unless the caller set its own (then that setting is kept).
// Shared by new archives and revisions.
create_options profile_for(const std::filesystem::path& source,
                           const create_options& options)
{
	// Only the tiers with a bound need the walk: past the largest bounded
	// tier, the tree is in the last tier anyway.
	// The last tier is unbounded, so the bound is the one before it.
	const std::uintmax_t max_bounded_bytes =
	        kSizeTiers[std::size(kSizeTiers) - 2].max_bytes;
	std::uintmax_t total_bytes = 0;
	try_add_tree_size(source, max_bounded_bytes, total_bytes);
	const size_tier* tier = &kSizeTiers[std::size(kSizeTiers) - 1];
	for (const auto& candidate : kSizeTiers) {
		if (total_bytes <= candidate.max_bytes) {
			tier = &candidate;
			break;
		}
	}
	create_options chosen = options;
	if (options.compression == kDefaultCompression) {
		chosen.compression = tier->compression;
	}
	if (options.block_size_bits == kDefaultBlockSizeBits) {
		chosen.block_size_bits = tier->block_size_bits;
	}
	if (options.max_lookback_blocks == 0) {
		chosen.max_lookback_blocks = tier->max_lookback_blocks;
	}
	if (options.window_size == kDefaultWindowSize) {
		chosen.window_size = tier->window_size;
	}
	if (options.window_step == kDefaultWindowStep) {
		chosen.window_step = tier->window_step;
	}
	return chosen;
}

namespace {} // namespace

rwz::expected<std::filesystem::path, create_error> archive_directory(
        const std::filesystem::path& name, const std::filesystem::path& source,
        const create_options& options)
{
	std::error_code ec = {};
	if (!std::filesystem::is_directory(source, ec)) {
		return rwz::unexpected(create_error::source_missing);
	}

	std::filesystem::path out = name;
	if (out.extension() != ".dwarfs") {
		out += ".dwarfs";
	}
	if (!out.has_parent_path()) {
		out = std::filesystem::current_path(ec) / out;
	}
	if (!options.force && std::filesystem::exists(out, ec)) {
		return rwz::unexpected(create_error::already_exists);
	}

	if (auto made = create_archive(source, out, profile_for(source, options));
	    !made) {
		return rwz::unexpected(made.error());
	}
	return out;
}

} // namespace rwz
