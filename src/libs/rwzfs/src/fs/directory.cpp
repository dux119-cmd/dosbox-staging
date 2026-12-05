#include "rwzfs/fs/directory.h"
#include "rwzfs/fs/time.h"

#include <cassert>
#include <cstdint>
#include <string>
#include <system_error>
#include <utility>

#include "rwzfs/fs/cwd.h"
#include "rwzfs/fs/filesystem.h"
#include "rwzfs/fs/mount_table.h"
#include "rwzfs/fs/resolve.h"
#include "rwzfs/overlay/cow.h"

namespace rwz::fs {

namespace stdfs = std::filesystem;

namespace {

stdfs::file_type file_type_of(rwz::archive::kind k)
{
	switch (k) {
	case rwz::archive::kind::file: return stdfs::file_type::regular;
	case rwz::archive::kind::directory: return stdfs::file_type::directory;
	case rwz::archive::kind::symlink: return stdfs::file_type::symlink;
	case rwz::archive::kind::other: break;
	}
	return stdfs::file_type::unknown;
}

std::string join_rel(const std::string& parent, const std::string& name)
{
	return parent.empty() ? name : parent + "/" + name;
}

directory_entry entry_at(const detail::archive_cursor& c)
{
	const auto& child = (*c.children)[c.index];
	return directory_entry::from_archive(c.parent_absolute / child.name,
	                                     child.info);
}

// Opens a merged (archive + overlay) directory. Returns false with `ec` set
// when the path is not a listable directory.
bool open_archive_listing(const mounts::route& r, detail::archive_cursor& out,
                          std::error_code& ec)
{
	if (!r.backend) {
		ec = std::make_error_code(std::errc::not_supported);
		return false;
	}
	const auto l = rwz::overlay::cow::layer_of(r);
	const auto e = rwz::overlay::cow::lookup(l);
	if (!e) {
		ec = std::make_error_code(std::errc::no_such_file_or_directory);
		return false;
	}
	if (e->info.type != rwz::archive::kind::directory) {
		ec = std::make_error_code(std::errc::not_a_directory);
		return false;
	}
	auto children = rwz::overlay::cow::list(l);
	if (!children) {
		ec = std::make_error_code(std::errc::not_a_directory);
		return false;
	}
	out.backend         = r.backend;
	out.overlay         = r.overlay;
	out.parent_absolute = r.absolute;
	out.parent_rel      = r.rel;
	out.children = std::make_shared<const std::vector<rwz::archive::child>>(
	        std::move(*children));
	out.index = 0;
	ec.clear();
	return true;
}

} // namespace

// directory_entry

directory_entry directory_entry::from_host(const stdfs::directory_entry& e)
{
	directory_entry d;
	d.path_ = e.path();
	d.host_ = e;
	return d;
}

directory_entry directory_entry::from_archive(stdfs::path absolute,
                                              rwz::archive::entry info)
{
	directory_entry d;
	d.path_ = std::move(absolute);
	d.info_ = info;
	return d;
}

// Like std::filesystem::directory_entry: status-style queries follow symlinks,
// is_symlink does not.
stdfs::file_status directory_entry::status(std::error_code& ec) const
{
	if (host_) {
		return host_->status(ec);
	}
	if (info_.type == rwz::archive::kind::symlink) {
		return rwz::fs::status(path_, ec);
	}
	ec.clear();
	return stdfs::file_status(file_type_of(info_.type),
	                          static_cast<stdfs::perms>(info_.mode & 07777));
}

stdfs::file_status directory_entry::symlink_status(std::error_code& ec) const
{
	if (host_) {
		return host_->symlink_status(ec);
	}
	ec.clear();
	return stdfs::file_status(file_type_of(info_.type),
	                          static_cast<stdfs::perms>(info_.mode & 07777));
}

bool directory_entry::exists(std::error_code& ec) const
{
	const auto s = status(ec);
	return !ec && stdfs::exists(s);
}

bool directory_entry::is_directory(std::error_code& ec) const
{
	const auto s = status(ec);
	return !ec && stdfs::is_directory(s);
}

bool directory_entry::is_regular_file(std::error_code& ec) const
{
	const auto s = status(ec);
	return !ec && stdfs::is_regular_file(s);
}

bool directory_entry::is_symlink(std::error_code& ec) const
{
	const auto s = symlink_status(ec);
	return !ec && stdfs::is_symlink(s);
}

bool directory_entry::is_other(std::error_code& ec) const
{
	const auto s = status(ec);
	return !ec && stdfs::is_other(s);
}

std::uintmax_t directory_entry::file_size(std::error_code& ec) const
{
	if (host_) {
		return host_->file_size(ec);
	}
	ec.clear();
	return info_.size;
}

std::filesystem::file_time_type directory_entry::last_write_time(std::error_code& ec) const
{
	if (host_) {
		return stdfs::last_write_time(host_->path(), ec);
	}
	ec.clear();
	return rwz::fs::from_unix_seconds(info_.mtime);
}

// directory_iterator

directory_iterator::directory_iterator(const stdfs::path& in,
                                       stdfs::directory_options options,
                                       std::error_code& ec)
{
	const auto p = resolve(in, ec);
	if (ec) {
		return;
	}
	if (const auto r = mounts::find(p)) {
		detail::archive_cursor cursor;
		if (!open_archive_listing(*r, cursor, ec)) {
			return;
		}
		if (cursor.children->empty()) {
			return; // empty listing: equal to end()
		}
		archive_ = std::move(cursor);
		entry_   = entry_at(*archive_);
		valid_   = true;
		return;
	}
	stdfs::directory_iterator it(p, options, ec);
	if (ec) {
		return;
	}
	if (it == stdfs::directory_iterator{}) {
		ec.clear();
		return;
	}
	host_  = std::make_shared<stdfs::directory_iterator>(it);
	entry_ = directory_entry::from_host(*it);
	valid_ = true;
	ec.clear();
}

directory_iterator& directory_iterator::operator++()
{
	if (!valid_) {
		return *this;
	}
	assert(archive_ || host_); // a valid iterator is backed by an archive
	                           // listing or a host iterator
	if (archive_) {
		assert(archive_->children != nullptr);
		if (++archive_->index < archive_->children->size()) {
			entry_ = entry_at(*archive_);
		} else {
			archive_.reset();
			entry_ = {};
			valid_ = false;
		}
		return *this;
	}
	std::error_code ec;
	host_->increment(ec);
	if (ec) {
		throw stdfs::filesystem_error("rwz::fs::directory_iterator::operator++",
		                              ec);
	}
	if (*host_ == stdfs::directory_iterator{}) {
		host_.reset();
		entry_ = {};
		valid_ = false;
	} else {
		entry_ = directory_entry::from_host(**host_);
	}
	return *this;
}

directory_iterator directory_iterator::operator++(int)
{
	auto old = *this;
	++*this;
	return old;
}

bool operator==(const directory_iterator& a, const directory_iterator& b)
{
	if (a.valid_ != b.valid_) {
		return false;
	}
	if (!a.valid_) {
		return true;
	}
	if (a.archive_ || b.archive_) {
		return a.archive_ && b.archive_ &&
		       a.archive_->backend == b.archive_->backend &&
		       a.archive_->parent_rel == b.archive_->parent_rel &&
		       a.archive_->index == b.archive_->index;
	}
	return *a.host_ == *b.host_;
}

// recursive_directory_iterator

recursive_directory_iterator::recursive_directory_iterator(const stdfs::path& in,
                                                           stdfs::directory_options options,
                                                           std::error_code& ec)
        : options_(options)
{
	const auto p = resolve(in, ec);
	if (ec) {
		return;
	}
	if (const auto r = mounts::find(p)) {
		detail::archive_cursor cursor;
		if (!open_archive_listing(*r, cursor, ec)) {
			return;
		}
		if (cursor.children->empty()) {
			return;
		}
		stack_.push_back(std::move(cursor));
		entry_ = entry_at(stack_.back());
		valid_ = true;
		return;
	}
	stdfs::recursive_directory_iterator it(p, options, ec);
	if (ec) {
		return;
	}
	if (it == stdfs::recursive_directory_iterator{}) {
		ec.clear();
		return;
	}
	host_  = std::make_shared<stdfs::recursive_directory_iterator>(it);
	entry_ = directory_entry::from_host(*it);
	valid_ = true;
	ec.clear();
}

void recursive_directory_iterator::advance_archive()
{
	while (!stack_.empty()) {
		auto& top = stack_.back();
		if (++top.index < top.children->size()) {
			entry_   = entry_at(top);
			pending_ = true;
			return;
		}
		stack_.pop_back();
	}
	entry_ = {};
	valid_ = false;
}

recursive_directory_iterator& recursive_directory_iterator::operator++()
{
	if (!valid_) {
		return *this;
	}
	if (host_) {
		std::error_code ec;
		host_->increment(ec);
		if (ec) {
			throw stdfs::filesystem_error("rwz::fs::recursive_directory_iterator::operator++",
			                              ec);
		}
		if (*host_ == stdfs::recursive_directory_iterator{}) {
			host_.reset();
			entry_ = {};
			valid_ = false;
		} else {
			entry_ = directory_entry::from_host(**host_);
		}
		return *this;
	}

	// Descend into the current entry if it is a directory and recursion has
	// not been disabled.
	std::error_code is_dir_ec;
	if (pending_ && entry_.is_directory(is_dir_ec)) {
		const auto& parent = stack_.back();
		const auto child_rel = join_rel(parent.parent_rel,
		                                entry_.path().filename().generic_string());
		const auto child_layer = rwz::overlay::cow::layer{parent.backend,
		                                                  child_rel,
		                                                  parent.overlay};
		if (auto children = rwz::overlay::cow::list(child_layer);
		    children && !children->empty()) {
			detail::archive_cursor frame;
			frame.backend         = parent.backend;
			frame.overlay         = parent.overlay;
			frame.parent_absolute = entry_.path();
			frame.parent_rel      = child_rel;
			frame.children =
			        std::make_shared<const std::vector<rwz::archive::child>>(
			                std::move(*children));
			stack_.push_back(std::move(frame));
			entry_   = entry_at(stack_.back());
			pending_ = true;
			return *this;
		}
	}
	advance_archive();
	return *this;
}

recursive_directory_iterator recursive_directory_iterator::operator++(int)
{
	auto old = *this;
	++*this;
	return old;
}

int recursive_directory_iterator::depth() const noexcept
{
	if (host_) {
		return host_->depth();
	}
	if (!valid_ || stack_.empty()) {
		return 0;
	}
	return static_cast<int>(stack_.size()) - 1;
}

bool recursive_directory_iterator::recursion_pending() const noexcept
{
	if (host_) {
		return host_->recursion_pending();
	}
	return pending_;
}

void recursive_directory_iterator::disable_recursion_pending() noexcept
{
	if (host_) {
		host_->disable_recursion_pending();
		return;
	}
	pending_ = false;
}

bool operator==(const recursive_directory_iterator& a,
                const recursive_directory_iterator& b)
{
	if (a.valid_ != b.valid_) {
		return false;
	}
	if (!a.valid_) {
		return true;
	}
	if (a.host_ || b.host_) {
		return a.host_ && b.host_ && *a.host_ == *b.host_;
	}
	return a.stack_.size() == b.stack_.size() &&
	       a.entry_.path() == b.entry_.path();
}

} // namespace rwz::fs

namespace rwz::fs {

directory_iterator::directory_iterator(const stdfs::path& in,
                                       stdfs::directory_options options)
{
	std::error_code ec = {};
	directory_iterator listed(in, options, ec);
	if (ec) {
		throw stdfs::filesystem_error("directory_iterator", in, ec);
	}
	*this = std::move(listed);
}

directory_iterator::directory_iterator(const stdfs::path& in)
        : directory_iterator(in, stdfs::directory_options::none)
{}

} // namespace rwz::fs
