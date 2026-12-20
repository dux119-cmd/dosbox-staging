#include "rwzfs/archive/dwarfs_backend.h"

#include <dwarfs/reader/filesystem_options.h>
#include <dwarfs/superblock.h>

#include "rwzfs/archive/info.h"
#include "rwzfs/archive/list.h"
#include "rwzfs/archive/sha256.h"

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <string_view>
#include <system_error>
#include <vector>

namespace rwz::archive {

namespace {

kind kind_of(const dwarfs::reader::inode_view& iv)
{
	if (iv.is_directory()) {
		return kind::directory;
	}
	if (iv.is_regular_file()) {
		return kind::file;
	}
	if (iv.is_symlink()) {
		return kind::symlink;
	}
	return kind::other;
}

} // namespace

namespace {

// Tuned by benchmark (docs/BENCHMARK.md). Read-ahead of 32 KiB for sequential
// reads, a 1 GiB block cache, and 2 workers. Block integrity is always verified:
// the check is cheap, and a corrupt block must never reach a game silently.
constexpr std::size_t kReadAheadBytes    = 32 * 1024;            // 32 KiB
constexpr std::size_t kBlockCacheBytes   = std::size_t{1} << 30; // 1 GiB
constexpr std::size_t kBlockCacheWorkers = 2;

dwarfs::reader::filesystem_options reader_options()
{
	dwarfs::reader::filesystem_options options{};
	options.inode_reader.readahead                    = kReadAheadBytes;
	options.block_cache.max_bytes                     = kBlockCacheBytes;
	options.block_cache.num_workers                   = kBlockCacheWorkers;
	options.block_cache.disable_block_integrity_check = false;
	return options;
}

} // namespace

namespace {

// An archive with blocks bigger than 2 MiB and smaller than 250 MiB is loaded
// whole when it is mounted. A large block costs a long decompression on the
// first read from it, so the small archive is decompressed once, up front.
constexpr std::uintmax_t kPreloadMaxArchiveBytes = 250ULL * 1024 * 1024; // 250 MiB
constexpr std::size_t kPreloadMinBlockBytes = 2ULL * 1024 * 1024; // 2 MiB

} // namespace

dwarfs_backend::dwarfs_backend(const std::filesystem::path& image)
        : fs_(lgr_, os_, image, reader_options())
{
	std::error_code ec;
	const auto archive_bytes = std::filesystem::file_size(image, ec);
	if (!ec && archive_bytes < kPreloadMaxArchiveBytes &&
	    fs_.block_size() > kPreloadMinBlockBytes) {
		fs_.cache_all_blocks();
	}
}

std::optional<entry> dwarfs_backend::entry_of(const dwarfs::reader::inode_view& iv) const
{
	std::error_code ec;
	const auto st = fs_.getattr(iv, ec);
	if (ec) {
		return std::nullopt;
	}
	entry e{iv.inode_num(),
	        static_cast<std::uint64_t>(st.size()),
	        0,
	        static_cast<std::uint32_t>(st.mode()),
	        kind_of(iv)};
	e.mtime = static_cast<std::int64_t>(st.mtime());
	return e;
}

std::optional<entry> dwarfs_backend::lookup(std::string_view rel) const
{
	assert(rel.empty() || rel.front() != '/'); // archive paths are relative
	                                           // to the archive root
	const auto dir_entry = fs_.find(rel);
	if (!dir_entry) {
		return std::nullopt;
	}
	return entry_of(dir_entry->inode());
}

std::size_t dwarfs_backend::read(std::uint64_t inode, char* buf, std::size_t count,
                                 std::uint64_t offset, std::error_code& ec) const
{
	assert(inode <= std::numeric_limits<std::uint32_t>::max()); // dwarfs
	                                                            // inode
	                                                            // numbers
	                                                            // are
	                                                            // 32-bit
	assert(offset <= static_cast<std::uint64_t>(
	                         std::numeric_limits<std::int64_t>::max()));
	return fs_.read(static_cast<std::uint32_t>(inode),
	                buf,
	                count,
	                static_cast<std::int64_t>(offset),
	                ec);
}

std::optional<std::string> dwarfs_backend::link_target(std::string_view rel) const
{
	const auto dir_entry = fs_.find(rel);
	if (!dir_entry) {
		return std::nullopt;
	}
	const auto iv = dir_entry->inode();
	if (!iv.is_symlink()) {
		return std::nullopt;
	}
	std::error_code ec;
	auto target = fs_.readlink(iv, ec);
	if (ec) {
		return std::nullopt;
	}
	return target;
}

std::optional<std::vector<child>> dwarfs_backend::list(std::string_view rel) const
{
	assert(rel.empty() || rel.front() != '/');
	const auto dir_entry = fs_.find(rel);
	if (!dir_entry) {
		return std::nullopt;
	}
	const auto iv = dir_entry->inode();
	if (!iv.is_directory()) {
		return std::nullopt;
	}
	const auto dir = fs_.opendir(iv);
	if (!dir) {
		return std::nullopt;
	}
	std::vector<child> out;
	for (const auto& e : *dir) {
		const auto info = entry_of(e.inode());
		if (!info) {
			return std::nullopt;
		}
		out.push_back(child{e.name(), *info});
	}
	return out;
}

rwz::expected<archive_info, info_error> read_archive_info(const std::filesystem::path& archive)
{
	std::error_code ec;
	if (!std::filesystem::is_regular_file(archive, ec)) {
		return rwz::unexpected(info_error::source_missing);
	}
	try {
		dwarfs::null_logger lgr;
		dwarfs::os_access_generic os;
		const dwarfs::reader::filesystem_v2 fs(lgr, os, archive, reader_options());
		const auto digests = fs.digests();

		archive_info info{};
		info.label = fs.filesystem_label();
		info.uuid  = fs.filesystem_uuid().value_or(std::string{});
		if (digests.algorithm != dwarfs::digest_algorithm::UNINITIALIZED) {
			info.digest_algorithm = dwarfs::get_digest_algorithm_name(
			        digests.algorithm);
			info.attr_digest = digests.attr_digest.hex();
			info.tree_digest = digests.tree_digest.hex();
		}
		return info;
	} catch (const std::exception&) {
		return rwz::unexpected(info_error::damaged);
	}
}

namespace {

// The bytes read at a time when hashing a file's content.
constexpr std::size_t kHashChunkSize = std::size_t{1} << 20;

// Visits the entries below `dir`, depth-first: each entry, then its children.
template <typename Visit>
void visit_tree(const dwarfs::reader::filesystem_v2& fs,
                const dwarfs::reader::inode_view& dir,
                const std::string& prefix, const Visit& visit)
{
	const auto children = fs.opendir(dir);
	if (!children) {
		return;
	}
	for (const auto& child : *children) {
		const auto node = child.inode();
		const auto path = prefix + child.name();
		visit(path, node);
		if (node.is_directory()) {
			visit_tree(fs, node, path + "/", visit);
		}
	}
}

std::string hash_file(const dwarfs::reader::filesystem_v2& fs, std::uint32_t inode)
{
	rwz::archive::sha256_hasher hasher;
	std::vector<char> chunk(kHashChunkSize);
	dwarfs::file_off_t offset = 0;
	for (;;) {
		std::error_code ec;
		const auto got = fs.read(inode, chunk.data(), chunk.size(), offset, ec);
		if (ec) {
			throw std::system_error(ec, "reading a file's content");
		}
		if (got == 0) {
			break;
		}
		hasher.update(std::string_view(chunk.data(), got));
		offset += static_cast<dwarfs::file_off_t>(got);
	}
	return hasher.finish();
}

} // namespace

rwz::expected<std::vector<list_entry>, list_error> list_archive(
        const std::filesystem::path& archive, bool with_sha256)
{
	std::error_code ec;
	if (!std::filesystem::is_regular_file(archive, ec)) {
		return rwz::unexpected(list_error::source_missing);
	}
	try {
		dwarfs::null_logger lgr;
		dwarfs::os_access_generic os;
		const dwarfs::reader::filesystem_v2 fs(lgr, os, archive, reader_options());
		const auto root = fs.find(std::string_view{}); // the archive root
		if (!root) {
			return rwz::unexpected(list_error::damaged);
		}

		std::vector<list_entry> entries;
		visit_tree(fs,
		           root->inode(),
		           "",
		           [&](const std::string& path,
		               const dwarfs::reader::inode_view& node) {
			           list_entry entry{};
			           entry.path         = path;
			           entry.is_directory = node.is_directory();
			           entry.mode         = node.mode_string();
			           entry.uid          = node.getuid();
			           entry.gid          = node.getgid();
			           entry.size = entry.is_directory
				                      ? 0
				                      : dwarfs::file_stat::off_type{
			                                        fs.getattr(node).size()};
			           if (with_sha256 && node.is_regular_file()) {
				           entry.sha256 = hash_file(fs,
					                            node.inode_num());
			           }
			           entries.push_back(std::move(entry));
		           });
		return entries;
	} catch (const std::exception&) {
		return rwz::unexpected(list_error::damaged);
	}
}

} // namespace rwz::archive
