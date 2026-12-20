#include "rwzfs/overlay/cow.h"
#include "rwzfs/expected.h"
#include "rwzfs/overlay/host_meta.h"

#include <algorithm>
#include <cassert>
#include <cerrno>
#include <cstdint>
#include <fstream>
#include <map>
#include <string_view>
#include <system_error>
#include <utility>
#include <vector>

namespace rwz::overlay::cow {

namespace stdfs = std::filesystem;

namespace {

constexpr std::uintmax_t kCopyChunk = 64 * 1024;

std::error_code ec_of(std::errc e)
{
	return std::make_error_code(e);
}

bool has_overlay(const layer& l)
{
	return !l.overlay.empty();
}

// <overlay>/<area>/<rel>. Empty when there is no overlay, so nothing is ever
// read from the cwd.
stdfs::path area_path(const layer& l, std::string_view area, std::string_view rel)
{
	// No overlay gives an empty path: read-only mounts ask for area paths too.
	assert(rel.empty() || rel.front() != '/'); // a layer path is relative
	                                           // to the archive root
	if (!has_overlay(l)) {
		return {};
	}
	auto p = l.overlay / std::string(area);
	if (!rel.empty()) {
		p /= stdfs::path(rel);
	}
	return p;
}

stdfs::path data_of(const layer& l, std::string_view rel)
{
	return area_path(l, "data", rel);
}
stdfs::path whiteout_of(const layer& l, std::string_view rel)
{
	return area_path(l, "whiteouts", rel);
}
stdfs::path opaque_of(const layer& l, std::string_view rel)
{
	return area_path(l, "opaque", rel);
}

// Markers are regular files. A directory under the is_marker tree only holds
// child markers.
bool is_marker(const stdfs::path& p)
{
	std::error_code ec;
	return stdfs::is_regular_file(p, ec);
}

std::string parent_of(std::string_view rel)
{
	const auto pos = rel.rfind('/');
	return pos == std::string_view::npos ? std::string{}
	                                     : std::string(rel.substr(0, pos));
}

// Strict ancestors of rel, outermost first: "a/b/c" -> {"a", "a/b"}.
std::vector<std::string> ancestors(std::string_view rel)
{
	std::vector<std::string> out;
	for (std::size_t pos = rel.find('/'); pos != std::string::npos;
	     pos             = rel.find('/', pos + 1)) {
		out.emplace_back(rel.substr(0, pos));
	}
	return out;
}

std::optional<rwz::archive::entry> info_of_host(const stdfs::path& p)
{
	return host_meta::entry_of(p);
}

// Archive entries under `rel` are visible unless a deletion or opaque is_marker
// hides them.
bool is_archive_visible(const layer& l)
{
	if (is_marker(whiteout_of(l, l.rel))) {
		return false;
	}
	for (const auto& a : ancestors(l.rel)) {
		if (is_marker(whiteout_of(l, a)) || is_marker(opaque_of(l, a))) {
			return false;
		}
	}
	return true;
}

bool has_archive_entry(const layer& l)
{
	return is_archive_visible(l) && l.backend &&
	       l.backend->lookup(l.rel).has_value();
}

std::error_code make_marker(const stdfs::path& p)
{
	std::error_code ec;
	stdfs::create_directories(p.parent_path(), ec);
	if (ec) {
		return ec;
	}
	std::ofstream out(p, std::ios::binary | std::ios::trunc);
	return out ? std::error_code{} : ec_of(std::errc::io_error);
}

void remove_marker(const stdfs::path& p)
{
	std::error_code ec;
	stdfs::remove(p, ec);
}

// Writes the archive file's bytes to the overlay path.
std::error_code copy_up(const layer& l, const rwz::archive::entry& e)
{
	// Without an overlay the mutation helpers report a read-only error (see
	// the mutation functions below).
	const auto dst = data_of(l, l.rel);
	std::error_code ec;
	stdfs::create_directories(dst.parent_path(), ec);
	if (ec) {
		return ec;
	}
	std::ofstream out(dst, std::ios::binary | std::ios::trunc);
	if (!out) {
		return ec_of(std::errc::io_error);
	}
	std::vector<char> buf(static_cast<std::size_t>(
	        std::min<std::uintmax_t>(kCopyChunk, e.size)));
	std::uint64_t offset = 0;
	while (offset < e.size) {
		const auto want = static_cast<std::size_t>(
		        std::min<std::uint64_t>(buf.size(), e.size - offset));
		const auto got = l.backend->read(e.inode, buf.data(), want, offset, ec);
		if (ec) {
			return ec;
		}
		if (got == 0) {
			return ec_of(std::errc::io_error);
		}
		out.write(buf.data(), static_cast<std::streamsize>(got));
		if (!out) {
			return ec_of(std::errc::io_error);
		}
		offset += got;
	}
	return {};
}

layer parent_layer(const layer& l)
{
	layer p = l;
	p.rel   = parent_of(l.rel);
	return p;
}

// Parent must exist and be a directory. Returns an error code otherwise.
std::error_code check_parent(const layer& l)
{
	const auto info = lookup(parent_layer(l));
	if (!info) {
		return ec_of(std::errc::no_such_file_or_directory);
	}
	if (info->info.type != rwz::archive::kind::directory) {
		return ec_of(std::errc::not_a_directory);
	}
	return {};
}

std::error_code make_parent_dirs(const layer& l)
{
	std::error_code ec;
	stdfs::create_directories(data_of(l, parent_of(l.rel)), ec);
	return ec;
}

} // namespace

layer layer_of(const rwz::fs::mounts::route& r)
{
	return layer{r.backend, r.rel, r.overlay};
}

std::optional<node> lookup(const layer& l)
{
	if (auto info = info_of_host(data_of(l, l.rel))) {
		return node{*info, data_of(l, l.rel), origin::overlay};
	}
	if (!is_archive_visible(l) || !l.backend) {
		return std::nullopt;
	}
	if (auto e = l.backend->lookup(l.rel)) {
		return node{*e, {}, origin::archive};
	}
	return std::nullopt;
}

std::optional<std::vector<rwz::archive::child>> list(const layer& l)
{
	const auto self = lookup(l);
	if (!self || self->info.type != rwz::archive::kind::directory) {
		return std::nullopt;
	}

	std::map<std::string, rwz::archive::child> merged;
	// Archive children, unless the directory was recreated over them
	// (opaque) or is hidden.
	if (l.backend && is_archive_visible(l) && !is_marker(opaque_of(l, l.rel))) {
		const auto e = l.backend->lookup(l.rel);
		if (e && e->type == rwz::archive::kind::directory) {
			if (auto kids = l.backend->list(l.rel)) {
				for (auto& c : *kids) {
					const auto child_rel = l.rel.empty()
					                             ? c.name
					                             : l.rel + "/" +
					                                       c.name;
					if (is_marker(whiteout_of(l, child_rel))) {
						continue;
					}
					std::string name = c.name;
					merged.emplace(std::move(name),
					               std::move(c));
				}
			}
		}
	}
	// Overlay children override archive children with the same name.
	const auto overlay_dir = data_of(l, l.rel);
	std::error_code ec;
	if (!overlay_dir.empty() && stdfs::is_directory(overlay_dir, ec)) {
		for (const auto& entry : stdfs::directory_iterator(overlay_dir, ec)) {
			const auto name = entry.path().filename().string();
			if (auto info = info_of_host(entry.path())) {
				merged[name] = rwz::archive::child{name, *info};
			}
		}
	}
	std::vector<rwz::archive::child> out;
	out.reserve(merged.size());
	for (auto& [name, c] : merged) {
		out.push_back(std::move(c));
	}
	return out;
}

std::error_code create_dir(const layer& l)
{
	if (!has_overlay(l)) {
		return ec_of(std::errc::read_only_file_system);
	}
	if (lookup(l)) {
		return ec_of(std::errc::file_exists);
	}
	if (auto err = check_parent(l)) {
		return err;
	}
	if (auto err = make_parent_dirs(l)) {
		return err;
	}

	const bool had_whiteout = is_marker(whiteout_of(l, l.rel));
	remove_marker(whiteout_of(l, l.rel));
	std::error_code ec;
	stdfs::create_directory(data_of(l, l.rel), ec);
	if (ec) {
		return ec;
	}
	// A directory recreated over a deleted archive directory must hide that
	// directory's children.
	if (had_whiteout) {
		return make_marker(opaque_of(l, l.rel));
	}
	return {};
}

std::error_code remove_file(const layer& l)
{
	if (!has_overlay(l)) {
		return ec_of(std::errc::read_only_file_system);
	}
	const auto found = lookup(l);
	if (!found) {
		return ec_of(std::errc::no_such_file_or_directory);
	}
	if (found->info.type == rwz::archive::kind::directory) {
		return ec_of(std::errc::is_a_directory);
	}

	std::error_code ec;
	if (found->where == origin::overlay) {
		stdfs::remove(data_of(l, l.rel), ec);
	}
	if (ec) {
		return ec;
	}
	if (has_archive_entry(l)) {
		return make_marker(whiteout_of(l, l.rel));
	}
	return {};
}

std::error_code remove_dir(const layer& l)
{
	if (!has_overlay(l)) {
		return ec_of(std::errc::read_only_file_system);
	}
	const auto found = lookup(l);
	if (!found) {
		return ec_of(std::errc::no_such_file_or_directory);
	}
	if (found->info.type != rwz::archive::kind::directory) {
		return ec_of(std::errc::not_a_directory);
	}
	if (auto kids = list(l); kids && !kids->empty()) {
		return ec_of(std::errc::directory_not_empty);
	}

	std::error_code ec;
	if (found->where == origin::overlay) {
		stdfs::remove(data_of(l, l.rel), ec);
	}
	if (ec) {
		return ec;
	}
	// Markers below a removed directory are no longer needed, and would
	// block its own is_marker.
	stdfs::remove_all(whiteout_of(l, l.rel), ec);
	stdfs::remove_all(opaque_of(l, l.rel), ec);
	if (has_archive_entry(l)) {
		return make_marker(whiteout_of(l, l.rel));
	}
	return {};
}

std::error_code truncate(const layer& l, std::uintmax_t length)
{
	if (!has_overlay(l)) {
		return ec_of(std::errc::read_only_file_system);
	}
	const auto found = lookup(l);
	if (!found) {
		return ec_of(std::errc::no_such_file_or_directory);
	}
	if (found->info.type == rwz::archive::kind::directory) {
		return ec_of(std::errc::is_a_directory);
	}
	if (found->where == origin::archive) {
		if (auto err = make_parent_dirs(l)) {
			return err;
		}
		if (auto err = copy_up(l, found->info)) {
			return err;
		}
	}
	std::error_code ec;
	stdfs::resize_file(data_of(l, l.rel), length, ec);
	return ec;
}

// Renames one non-directory entry (file). Symlinks are not renamed (not
// representable yet).
static std::error_code rename_entry(const layer& from, const layer& to, const node& nf)
{
	if (nf.info.type == rwz::archive::kind::symlink) {
		return ec_of(std::errc::not_supported);
	}
	if (auto err = make_parent_dirs(from)) {
		return err;
	}
	if (nf.where == origin::archive) {
		if (auto err = copy_up(from, nf.info)) {
			return err;
		}
	}
	std::error_code ec;
	stdfs::create_directories(data_of(to, parent_of(to.rel)), ec);
	if (ec) {
		return ec;
	}
	remove_marker(whiteout_of(to, to.rel));
	stdfs::rename(data_of(from, from.rel), data_of(to, to.rel), ec);
	if (ec) {
		return ec;
	}
	if (has_archive_entry(from)) {
		return make_marker(whiteout_of(from, from.rel));
	}
	return {};
}

// Moves a merged directory tree: create the target, move each child, then
// remove the source. Removing the source writes whiteouts for archive entries,
// so the archive stays untouched.
static std::error_code move_tree(const layer& from, const layer& to)
{
	if (auto err = create_dir(to)) {
		return err;
	}
	const auto kids = list(from);
	if (!kids) {
		return ec_of(std::errc::not_a_directory);
	}
	for (const auto& c : *kids) {
		layer f = from;
		layer t = to;
		f.rel   = from.rel.empty() ? c.name : from.rel + "/" + c.name;
		t.rel   = to.rel.empty() ? c.name : to.rel + "/" + c.name;
		if (c.info.type == rwz::archive::kind::directory) {
			if (auto err = move_tree(f, t)) {
				return err;
			}
		} else {
			const auto nf = lookup(f);
			if (!nf) {
				return ec_of(std::errc::no_such_file_or_directory);
			}
			if (auto err = rename_entry(f, t, *nf)) {
				return err;
			}
		}
	}
	return remove_dir(from);
}

std::error_code rename_file(const layer& from, const layer& to)
{
	if (!has_overlay(from) || !has_overlay(to)) {
		return ec_of(std::errc::read_only_file_system);
	}
	const auto nf = lookup(from);
	if (!nf) {
		return ec_of(std::errc::no_such_file_or_directory);
	}
	if (auto err = check_parent(to)) {
		return err;
	}
	// A directory cannot move into its own subtree.
	if (nf->info.type == rwz::archive::kind::directory &&
	    to.rel.size() > from.rel.size() &&
	    to.rel.compare(0, from.rel.size(), from.rel) == 0 &&
	    to.rel[from.rel.size()] == '/') {
		return ec_of(std::errc::invalid_argument);
	}
	const auto nt = lookup(to);
	if (nt) {
		// Like POSIX rename: a file replaces a file; a directory
		// replaces an empty directory.
		if (nt->info.type == rwz::archive::kind::directory &&
		    nf->info.type != rwz::archive::kind::directory) {
			return ec_of(std::errc::is_a_directory);
		}
		if (nt->info.type != rwz::archive::kind::directory &&
		    nf->info.type == rwz::archive::kind::directory) {
			return ec_of(std::errc::not_a_directory);
		}
		if (nt->info.type == rwz::archive::kind::directory) {
			if (auto kids = list(to); kids && !kids->empty()) {
				return ec_of(std::errc::directory_not_empty);
			}
			if (auto err = remove_dir(to)) {
				return err;
			}
		}
	}
	if (nf->info.type == rwz::archive::kind::directory) {
		return move_tree(from, to);
	}
	return rename_entry(from, to, *nf);
}

rwz::expected<stdfs::path, std::error_code> prepare_write(const layer& l,
                                                          bool create, bool exclusive,
                                                          bool truncate)
{
	if (!has_overlay(l)) {
		return rwz::unexpected(ec_of(std::errc::read_only_file_system));
	}
	const auto found = lookup(l);
	if (found && exclusive && create) {
		return rwz::unexpected(ec_of(std::errc::file_exists));
	}
	if (found && found->info.type == rwz::archive::kind::directory) {
		return rwz::unexpected(ec_of(std::errc::is_a_directory));
	}
	if (!found && !create) {
		return rwz::unexpected(ec_of(std::errc::no_such_file_or_directory));
	}
	if (!found) {
		if (auto err = check_parent(l)) {
			return rwz::unexpected(err);
		}
		if (auto err = make_parent_dirs(l)) {
			return rwz::unexpected(err);
		}
		remove_marker(whiteout_of(l, l.rel));
		if (auto err = make_marker(data_of(l, l.rel))) {
			return rwz::unexpected(err);
		}
		return data_of(l, l.rel);
	}
	if (found->where == origin::archive) {
		if (auto err = make_parent_dirs(l)) {
			return rwz::unexpected(err);
		}
		if (truncate) {
			if (auto err = make_marker(data_of(l, l.rel))) {
				return rwz::unexpected(err);
			}
		} else if (auto err = copy_up(l, found->info)) {
			return rwz::unexpected(err);
		}
	}
	return data_of(l, l.rel);
}

rwz::expected<stdfs::path, std::error_code> materialize(const layer& l)
{
	if (!has_overlay(l)) {
		return rwz::unexpected(ec_of(std::errc::read_only_file_system));
	}
	const auto found = lookup(l);
	if (!found) {
		return rwz::unexpected(ec_of(std::errc::no_such_file_or_directory));
	}
	if (found->info.type == rwz::archive::kind::directory) {
		return rwz::unexpected(ec_of(std::errc::is_a_directory));
	}
	if (found->where == origin::archive) {
		if (auto err = make_parent_dirs(l)) {
			return rwz::unexpected(err);
		}
		if (auto err = copy_up(l, found->info)) {
			return rwz::unexpected(err);
		}
	}
	return data_of(l, l.rel);
}

// Metadata changes apply to files only. Directories are never copied up as a tree.
static std::error_code change_file_metadata(
        const layer& l, std::error_code (*apply)(const stdfs::path&, std::uint64_t),
        std::uint64_t value)
{
	if (!has_overlay(l)) {
		return ec_of(std::errc::read_only_file_system);
	}
	const auto found = lookup(l);
	if (!found) {
		return ec_of(std::errc::no_such_file_or_directory);
	}
	if (found->info.type != rwz::archive::kind::file) {
		return ec_of(std::errc::operation_not_permitted);
	}
	const auto host = materialize(l);
	if (!host) {
		return host.error();
	}
	return apply(*host, value);
}

// Copies a directory tree into the overlay: the directory and every visible
// child, recursively. Symlinks are not copied; the archive still shows them
// through the merged view.
static std::error_code materialize_tree(const layer& l)
{
	const auto found = lookup(l);
	if (!found) {
		return ec_of(std::errc::no_such_file_or_directory);
	}
	if (found->info.type == rwz::archive::kind::file) {
		const auto path = materialize(l);
		return path ? std::error_code{} : path.error();
	}
	if (found->info.type != rwz::archive::kind::directory) {
		return {};
	}
	std::error_code ec;
	stdfs::create_directories(data_of(l, l.rel), ec);
	if (ec) {
		return ec;
	}
	const auto kids = list(l);
	if (!kids) {
		return ec_of(std::errc::not_a_directory);
	}
	for (const auto& c : *kids) {
		layer child = l;
		child.rel   = l.rel.empty() ? c.name : l.rel + "/" + c.name;
		if (auto err = materialize_tree(child)) {
			return err;
		}
	}
	return {};
}

// Permissions apply to files and directories. A directory copies its whole
// visible tree first, because the mode is stored on the overlay copy of the
// directory.
std::error_code set_mode(const layer& l, std::uint32_t mode_bits)
{
	if (!has_overlay(l)) {
		return ec_of(std::errc::read_only_file_system);
	}
	const auto found = lookup(l);
	if (!found) {
		return ec_of(std::errc::no_such_file_or_directory);
	}
	if (found->info.type == rwz::archive::kind::directory) {
		if (auto err = materialize_tree(l)) {
			return err;
		}
		return host_meta::set_mode(data_of(l, l.rel), mode_bits);
	}
	return change_file_metadata(
	        l,
	        [](const stdfs::path& p, std::uint64_t v) {
		        return host_meta::set_mode(p, static_cast<std::uint32_t>(v));
	        },
	        mode_bits);
}

std::error_code set_mtime(const layer& l, std::int64_t seconds)
{
	return change_file_metadata(
	        l,
	        [](const stdfs::path& p, std::uint64_t v) {
		        return host_meta::set_mtime(p, static_cast<std::int64_t>(v));
	        },
	        static_cast<std::uint64_t>(seconds));
}

} // namespace rwz::overlay::cow
