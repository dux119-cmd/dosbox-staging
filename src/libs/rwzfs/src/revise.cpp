#include "rwzfs/revise.h"
#include "rwzfs/expected.h"

#include <cassert>
#include <charconv>
#include <cstring>
#include <ctime>
#include <limits>
#include <system_error>

#include "rwzfs/archive/create_view.h"
#include "rwzfs/fs/mount_table.h"
#include "rwzfs/mount.h"
#include "rwzfs/overlay/cow.h"
#include "rwzfs/overlay/flatten.h"

#include <filesystem>

namespace rwz {

namespace stdfs = std::filesystem;

namespace {

constexpr const char* kRevPrefix = "-rev";

// Splits "stem" + ext where ext starts at the first dot (skipping a leading dot).
void split_name(const std::string& name, std::string& stem, std::string& ext)
{
	const auto dot = name.find('.', 1);
	stem           = dot == std::string::npos ? name : name.substr(0, dot);
	ext = dot == std::string::npos ? std::string{} : name.substr(dot);
}

// If `stem` ends in "-rev<digits>", returns the number and strips the suffix
// from `base`. A number too large for `number` is not a revision.
bool try_take_revision(const std::string& stem, std::string& base, unsigned long& number)
{
	const auto pos = stem.rfind(kRevPrefix);
	if (pos == std::string::npos || pos == 0) {
		return false;
	}
	const std::string_view digits = std::string_view(stem).substr(
	        pos + std::strlen(kRevPrefix));
	unsigned long parsed    = 0;
	const auto [end, ec]    = std::from_chars(digits.data(),
	                                          digits.data() + digits.size(),
	                                          parsed);
	const bool whole_digits = ec == std::errc{} &&
	                          end == digits.data() + digits.size();
	const bool can_increment = parsed <
	                           std::numeric_limits<unsigned long>::max();
	if (!whole_digits || !can_increment) {
		return false;
	}
	base   = stem.substr(0, pos);
	number = parsed;
	return true;
}

bool has_overlay_changes(const stdfs::path& overlay)
{
	std::error_code ec;
	for (const char* area : {"data", "whiteouts", "opaque"}) {
		const auto dir = overlay / area;
		if (stdfs::is_directory(dir, ec) && !stdfs::is_empty(dir, ec)) {
			return true;
		}
	}
	return false;
}

void clear_overlay(const stdfs::path& overlay)
{
	assert(!overlay.empty()); // revise_archive returns no_changes for an
	                          // archive without an overlay
	std::error_code ec;
	for (const char* area : {"data", "whiteouts", "opaque"}) {
		stdfs::remove_all(overlay / area, ec);
	}
}

} // namespace

std::string next_revision_name(const stdfs::path& archive_file)
{
	std::string stem;
	std::string ext;
	split_name(archive_file.filename().string(), stem, ext);
	std::string base     = stem;
	unsigned long number = 0;
	if (try_take_revision(stem, base, number)) {
		return base + kRevPrefix + std::to_string(number + 1) + ext;
	}
	return stem + kRevPrefix + "1" + ext;
}

rwz::expected<stdfs::path, revise_error> revise_archive(const stdfs::path& mountpoint,
                                                        const create_options& options)
{
	const auto archive = rwz::fs::mounts::archive_of(mountpoint);
	const auto route   = rwz::fs::mounts::find(mountpoint);
	if (!archive || !route || !route->backend || !route->rel.empty()) {
		return rwz::unexpected(revise_error::mount_not_found);
	}
	if (route->overlay.empty() || !has_overlay_changes(route->overlay)) {
		return rwz::unexpected(revise_error::no_changes);
	}

	// The merged view (overlay wins, whiteouts applied) is flattened into a
	// scratch tree beside the archive, and mkdwarfs writes the revision
	// from that tree. The scratch tree is removed whatever the outcome.
	const auto out = archive->parent_path() / next_revision_name(*archive);
	const auto scratch = std::filesystem::path(out.string() + ".scratch");
	struct scratch_tree {
		std::filesystem::path path;
		~scratch_tree()
		{
			std::error_code ec;
			std::filesystem::remove_all(path, ec);
		}
	} guard{scratch};

	std::error_code ec;
	std::filesystem::create_directories(scratch, ec);
	if (ec) {
		return rwz::unexpected(revise_error::flatten_failed);
	}
	if (const auto flat = rwz::overlay::flatten(rwz::overlay::cow::layer_of(*route),
	                                            scratch);
	    flat) {
		return rwz::unexpected(revise_error::flatten_failed);
	}
	if (!create_archive(scratch, out, profile_for(scratch, options))) {
		return rwz::unexpected(revise_error::create_failed);
	}

	// The new revision contains the overlay's changes, so the old mount and
	// its overlay are retired.
	const auto overlay = route->overlay;
	unmount_archive(mountpoint);
	clear_overlay(overlay);
	return out;
}

} // namespace rwz
