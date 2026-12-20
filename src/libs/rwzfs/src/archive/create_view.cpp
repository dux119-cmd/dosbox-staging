#include "rwzfs/archive/create_view.h"
#include "rwzfs/expected.h"
#include <cassert>

#include "rwzfs/fs/mount_table.h"
#include "rwzfs/fs/resolve.h"

#if defined(RWZFS_HAVE_DWARFS)
#include "rwzfs/fs/directory.h"
#include <algorithm>
#include <array>
#include <cctype>

#include <dwarfs/block_compressor.h>
#include <dwarfs/config.h>
#include <dwarfs/detail/file_extent_info.h>
#include <dwarfs/detail/file_segment_impl.h>
#include <dwarfs/detail/file_view_impl.h>
#include <dwarfs/extent_kind.h>
#include <dwarfs/file_access.h>
#include <dwarfs/file_access_generic.h>
#include <dwarfs/file_extents_iterable.h>
#include <dwarfs/file_range.h>
#include <dwarfs/file_segment.h>
#include <dwarfs/file_stat.h>
#include <dwarfs/file_view.h>
#include <dwarfs/fstypes.h>
#include <dwarfs/logger.h>
#include <dwarfs/os_access.h>
#include <dwarfs/os_access_generic.h>
#include <dwarfs/thread_pool.h>
#ifndef DWARFS_HAVE_FLAC
#error "rwzfs needs dwarfs built with FLAC: the archive profile compresses PCM audio with FLAC"
#endif
#include <chrono>
#include <dwarfs/block_compressor_parser.h>
#include <dwarfs/integral_value_parser.h>
#include <dwarfs/terminal.h>
#include <dwarfs/terminal_ansi.h>
#include <dwarfs/tool/iolayer.h>
#include <dwarfs/tool/sys_char.h>
#include <sstream>

// The mkdwarfs entry point, declared as in dwarfs's dwarfs_tool_main.h (that
// header is not installed).
namespace dwarfs::tool {
int mkdwarfs_main(int argc, sys_char** argv, const iolayer& iol);
} // namespace dwarfs::tool
#include <dwarfs/superblock_editor.h>
#include <dwarfs/writer/categorizer.h>
#include <dwarfs/writer/category_parser.h>
#include <dwarfs/writer/contextual_option.h>
#include <dwarfs/writer/filesystem_writer.h>
#include <dwarfs/writer/filesystem_writer_options.h>

static_assert(rwz::kMaxLabelLength == dwarfs::superblock_editor::kMaxLabelLength);
#include <dwarfs/writer/fragment_order_options.h>
#include <dwarfs/writer/fragment_order_parser.h>
#include <dwarfs/writer/inode_options.h>
#include <dwarfs/writer/scanner.h>
#include <dwarfs/writer/scanner_options.h>
#include <dwarfs/writer/segmenter.h>
#include <dwarfs/writer/segmenter_factory.h>
#include <dwarfs/writer/writer_progress.h>

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iostream>
#include <memory>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>
#include <system_error>
#include <thread>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
#define NOMINMAX // min and max as functions, not the windows.h macros
#include <windows.h>
#else
#include <dirent.h>
#endif

#include "rwzfs/fs/archive_path.h"
#include "rwzfs/fs/filesystem.h"
#include "rwzfs/fs/mount_table.h"
#include "rwzfs/fs/resolve.h"
#if defined(_WIN32)
#include "rwzfs/io/win32.h"
#else
#include "rwzfs/io/posix.h"
#endif
#include "rwzfs/overlay/cow.h"

namespace rwz {

namespace {

namespace dw  = dwarfs;
namespace fs  = rwz::fs;
namespace cow = rwz::overlay::cow;
#if !defined(_WIN32)
namespace posix = rwz::posix;
#endif

constexpr dw::file_size_t kDefaultSegmentSize = 1 << 20;

// Reads exactly `count` bytes at `offset` from an archive file. Throws on error
// or short read.
void read_exact(const rwz::archive::backend& be, std::uint64_t inode,
                std::uint64_t offset, char* dest, std::size_t count)
{
	std::size_t done = 0;
	while (done < count) {
		std::error_code ec;
		const auto got = be.read(
		        inode, dest + done, count - done, offset + done, ec);
		if (ec) {
			throw std::system_error(ec, "archive read");
		}
		if (got == 0) {
			throw std::runtime_error("archive read: unexpected end of file");
		}
		done += got;
	}
}

// A segment of an archive file: owns its bytes.
class archive_segment final : public dw::detail::file_segment_impl {
public:
	archive_segment(dw::file_off_t offset, std::vector<std::byte> data)
	        : offset_{offset},
	          data_{std::move(data)}
	{}

	dw::file_off_t offset() const noexcept override
	{
		return offset_;
	}
	dw::file_size_t size() const noexcept override
	{
		return static_cast<dw::file_size_t>(data_.size());
	}
	dw::file_range range() const noexcept override
	{
		return dw::file_range{offset_, size()};
	}
	bool is_zero() const noexcept override
	{
		return std::all_of(data_.begin(), data_.end(), [](std::byte b) {
			return b == std::byte{0};
		});
	}
	std::span<const std::byte> raw_bytes() const override
	{
		return data_;
	}
	void advise(dw::io_advice, std::error_code&) const override {}
	void lock(std::error_code&) const override {}

private:
	dw::file_off_t offset_{};
	std::vector<std::byte> data_{};
};

// Contents of one archive-only file, read through the backend. The file is a
// single data extent.
class archive_view final : public dw::detail::file_view_impl {
public:
	// Created only through create(): extents() must hand out a shared_ptr
	// to this same object.
	static std::shared_ptr<archive_view> create(
	        std::shared_ptr<const rwz::archive::backend> be, std::uint64_t inode,
	        dw::file_size_t size, std::filesystem::path path)
	{
		auto view = std::shared_ptr<archive_view>(
		        new archive_view(std::move(be), inode, size, std::move(path)));
		view->self_ = view;
		return view;
	}

	dw::file_size_t size() const override
	{
		return size_;
	}
	const std::filesystem::path& path() const override
	{
		return path_;
	}

	dw::file_segment segment_at(dw::file_range range) const override
	{
		std::vector<std::byte> data(static_cast<std::size_t>(range.size()));
		read_exact(*be_,
		           inode_,
		           static_cast<std::uint64_t>(range.offset()),
		           reinterpret_cast<char*>(data.data()),
		           data.size());
		return dw::file_segment(
		        std::make_shared<archive_segment>(range.offset(),
			                                  std::move(data)));
	}

	dw::file_extents_iterable extents(std::optional<dw::file_range> range) const override
	{
		return dw::file_extents_iterable(self_.lock(),
		                                 extents_,
		                                 range.value_or(
		                                         dw::file_range{0, size_}));
	}

	bool supports_raw_bytes() const noexcept override
	{
		return false;
	}
	std::span<const std::byte> raw_bytes() const override
	{
		return {};
	}

	void copy_bytes(void* dest, dw::file_range range, std::error_code& ec) const override
	{
		try {
			read_exact(*be_,
			           inode_,
			           static_cast<std::uint64_t>(range.offset()),
			           static_cast<char*>(dest),
			           static_cast<std::size_t>(range.size()));
		} catch (const std::system_error& e) {
			ec = e.code();
		} catch (const std::exception&) {
			ec = std::make_error_code(std::errc::io_error);
		}
	}

	size_t default_segment_size() const override
	{
		return kDefaultSegmentSize;
	}
	void release_until(dw::file_off_t, std::error_code&) const override {}
	void advise(dw::io_advice, dw::file_range, std::error_code&) const override
	{}

private:
	archive_view(std::shared_ptr<const rwz::archive::backend> be,
	             std::uint64_t inode, dw::file_size_t size,
	             std::filesystem::path path)
	        : be_{std::move(be)},
	          inode_{inode},
	          size_{size},
	          path_{std::move(path)}
	{
		if (size_ > 0) {
			extents_.emplace_back(dw::extent_kind::data,
			                      dw::file_range{0, size_});
		}
	}

	std::shared_ptr<const rwz::archive::backend> be_{};
	std::weak_ptr<archive_view> self_{};
	std::uint64_t inode_{};
	dw::file_size_t size_{};
	std::filesystem::path path_{};
	std::vector<dw::detail::file_extent_info> extents_{};
};

// Where a path lives in the merged view: the mount it routes to and the entry
// it names.
struct located {
	cow::node node;
	cow::layer layer;
};

std::optional<located> locate(const std::filesystem::path& path)
{
	const auto p = rwz::fs::resolve_lexical(path);
	const auto r = rwz::fs::mounts::find(p);
	if (!r) {
		return std::nullopt;
	}
	const auto l = cow::layer_of(*r);
	const auto n = cow::lookup(l);
	if (!n) {
		return std::nullopt;
	}
	return located{*n, l};
}

// Directory listing (merged view). The scanner expects each name as a full path
// (directory plus entry name), since it passes that path to symlink_info. POSIX
// uses the library's opendir/readdir; Windows uses its
// FindFirstFileW/FindNextFileW, which list archive directories the same way.
#if defined(_WIN32)
class view_dir_reader final : public dw::dir_reader {
public:
	view_dir_reader(const view_dir_reader&)            = delete;
	view_dir_reader& operator=(const view_dir_reader&) = delete;
	view_dir_reader(void* find, WIN32_FIND_DATAW first,
	                std::filesystem::path dir_path)
	        : find_{find},
	          pending_{first},
	          pending_valid_{true},
	          dir_path_{std::move(dir_path)}
	{}
	~view_dir_reader() override
	{
		if (find_ != INVALID_HANDLE_VALUE) {
			(void)rwz::win32::find_close(find_);
		}
	}

	using dwarfs::dir_reader::read;
	bool read(std::filesystem::path& name) override
	{
		for (;;) {
			if (!pending_valid_) {
				if (!rwz::win32::find_next_file(find_, &pending_)) {
					return false;
				}
			}
			pending_valid_           = false;
			const std::wstring entry = pending_.cFileName;
			if (entry == L"." || entry == L"..") {
				continue;
			}
			name = dir_path_ / std::filesystem::path(entry);
			return true;
		}
	}

private:
	void* find_;
	WIN32_FIND_DATAW pending_{};
	bool pending_valid_{};
	std::filesystem::path dir_path_{};
};
#else
class view_dir_reader final : public dw::dir_reader {
public:
	view_dir_reader(const view_dir_reader&)            = delete;
	view_dir_reader& operator=(const view_dir_reader&) = delete;
	view_dir_reader(DIR* dir, std::filesystem::path dir_path)
	        : dir_{dir},
	          dir_path_{std::move(dir_path)}
	{}
	~view_dir_reader() override
	{
		if (dir_ != nullptr) {
			posix::closedir(dir_);
		}
	}
	bool read(std::filesystem::path& name) override
	{
		while (const struct dirent* e = posix::readdir(dir_)) {
			const std::string_view n{e->d_name};
			if (n == "." || n == "..") {
				continue;
			}
			name = dir_path_ / std::string(n);
			return true;
		}
		return false;
	}

private:
	DIR* dir_;
	std::filesystem::path dir_path_{};
};
#endif

// os_access for the scanner: directories, metadata, and contents come from the
// merged view. Host paths (no mount) fall through to the generic implementation.
class view_os_access final : public dw::os_access_generic {
public:
	view_os_access()                                 = default;
	view_os_access(const view_os_access&)            = delete;
	view_os_access& operator=(const view_os_access&) = delete;
	view_os_access(view_os_access&&)                 = delete;
	view_os_access& operator=(view_os_access&&)      = delete;

	std::unique_ptr<dw::dir_reader> opendir(const std::filesystem::path& path) const override
	{
#if defined(_WIN32)
		// Every directory listing starts with "." and "..", so the
		// first record is always there.
		WIN32_FIND_DATAW first{};
		const auto pattern = (path / L"*").wstring();
		void* find = rwz::win32::find_first_file(pattern.c_str(), &first);
		if (find == INVALID_HANDLE_VALUE) {
			throw std::system_error(static_cast<int>(GetLastError()),
			                        std::system_category(),
			                        path.string());
		}
		return std::make_unique<view_dir_reader>(find, first, path);
#else
		DIR* dir = posix::opendir(path.string().c_str());
		if (dir == nullptr) {
			throw std::system_error(errno,
			                        std::generic_category(),
			                        path.string());
		}
		return std::make_unique<view_dir_reader>(dir, path);
#endif
	}

	dw::file_stat symlink_info(const std::filesystem::path& path) const override
	{
		const auto loc = locate(path);
		if (!loc) {
			return dw::os_access_generic::symlink_info(path);
		}
		if (loc->node.where == cow::origin::overlay) {
			auto st = dw::os_access_generic::symlink_info(loc->node.host);
			st.set_uid(0); // no owners in the archive, whatever the
			               // host file's owner is
			st.set_gid(0);
			return st;
		}
		// The writer requires every field to be valid, so fill them
		// all. Archive entries carry mode, size, time and inode; the
		// rest take the values a regular archive entry would have.
		const auto& e = loc->node.info;
		const auto mtime = static_cast<dw::file_stat::time_type>(e.mtime);
		const auto size = static_cast<dw::file_size_t>(e.size);
		dw::file_stat st;
		st.set_dev(0);
		st.set_ino(e.inode);
		st.set_nlink(1);
		st.set_mode(e.mode);
		st.set_uid(0); // the archive stores no owners (see docs/USAGE.md)
		st.set_gid(0);
		st.set_rdev(0);
		st.set_size(size);
		st.set_blksize(4096);
		st.set_blocks((size + 511) / 512);
		st.set_allocated_size(size);
		st.set_atime(mtime);
		st.set_mtime(mtime);
		st.set_ctime(mtime);
		return st;
	}

	std::filesystem::path read_symlink(const std::filesystem::path& path) const override
	{
		const auto loc = locate(path);
		if (!loc || loc->node.where == cow::origin::overlay) {
			return dw::os_access_generic::read_symlink(
			        loc ? loc->node.host : path);
		}
		std::error_code ec;
		auto target = rwz::fs::read_symlink(path, ec);
		if (ec) {
			throw std::system_error(ec, path.string());
		}
		return target;
	}

	dw::file_view open_file_opts(const std::filesystem::path& path,
	                             const dw::open_file_options& opts) const override
	{
		const auto loc = locate(path);
		if (!loc) {
			return dw::os_access_generic::open_file_opts(path, opts);
		}
		if (loc->node.where == cow::origin::overlay) {
			return dw::os_access_generic::open_file_opts(loc->node.host,
			                                             opts);
		}
		return dw::file_view(archive_view::create(
		        loc->layer.backend,
		        loc->node.info.inode,
		        static_cast<dw::file_size_t>(loc->node.info.size),
		        path));
	}

	int access(const std::filesystem::path& path, int mode) const override
	{
#if defined(_WIN32)
		// Windows has no POSIX permission bits; the scanner only needs
		// to know the entry is there.
		(void)mode;
		// The library's own check: std::filesystem would look only at
		// the host disk, and archive paths are answered from the merged
		// view.
		std::error_code ec;
		const bool present = rwz::fs::exists(path, ec);
		return (present && !ec) ? 0 : -1;
#else
		return posix::access(path.string().c_str(), mode);
#endif
	}

	std::filesystem::path canonical(const std::filesystem::path& path) const override
	{
		return path;
	}
};

// Removes the temporary output and reports an error.
rwz::expected<void, create_error> fail(const std::filesystem::path& tmp,
                                       create_error e)
{
	std::error_code ec;
	std::filesystem::remove(tmp, ec);
	return rwz::unexpected(e);
}

} // namespace

// A file extension (lowercase, with the dot) and the category it selects.
struct category_rule {
	std::string_view extension;
	std::string_view category;
};

constexpr std::array kCategoryRules{
        category_rule{".wav", "pcmaudio"},
        category_rule{".cue",  "cdimage"},
};

using found_categories = std::array<bool, kCategoryRules.size()>;

// Marks the category of a file whose extension (any case) has one.
static void mark_category(const std::filesystem::path& file, found_categories& found)
{
	auto extension = file.extension().string();
	std::transform(extension.begin(),
	               extension.end(),
	               extension.begin(),
	               [](unsigned char ch) {
		               return static_cast<char>(std::tolower(ch));
	               });
	for (std::size_t i = 0; i < kCategoryRules.size(); ++i) {
		if (kCategoryRules[i].extension == extension) {
			found[i] = true;
		}
	}
}

// Walks dir (on the host or a mounted view, through the library's iterator),
// stopping once every category is found.
static void scan_categories(const std::filesystem::path& dir, found_categories& found)
{
	for (const auto& entry : fs::directory_iterator(dir)) {
		if (std::all_of(found.begin(), found.end(), [](bool f) {
			    return f;
		    })) {
			return;
		}
		std::error_code ec = {};
		if (entry.is_directory(ec)) {
			scan_categories(entry.path(), found);
		} else if (entry.is_regular_file(ec)) {
			mark_category(entry.path(), found);
		}
	}
}

// The categories of the files under dir, in the order of kCategoryRules.
static std::vector<std::string_view> detect_categories(const std::filesystem::path& dir)
{
	found_categories found{};
	scan_categories(dir, found);
	std::vector<std::string_view> categories;
	for (std::size_t i = 0; i < kCategoryRules.size(); ++i) {
		if (found[i]) {
			categories.push_back(kCategoryRules[i].category);
		}
	}
	return categories;
}

// Writes the archive of the tree at `root`. Every path the writer sees goes
// through view_os_access, which routes mounted paths to the merged view and
// leaves all other paths to the host.
static rwz::expected<void, create_error> write_archive(
        const std::filesystem::path& root, const std::filesystem::path& output,
        const create_options& options, std::ostream* log)
{
	assert(!output.empty()); // the archive is written to output + ".tmp",
	                         // then renamed into place
	auto tmp = output;
	tmp += ".tmp";
	{
		std::ofstream probe(tmp, std::ios::binary | std::ios::trunc);
		if (!probe) {
			return rwz::unexpected(create_error::io);
		}
	}
	std::ofstream os(tmp, std::ios::binary | std::ios::trunc);
	if (!os) {
		return rwz::unexpected(create_error::io);
	}
	const auto started = std::chrono::steady_clock::now();

	try {
		view_os_access access;
		dw::null_logger silent;
		std::optional<dw::stream_logger> diag;
		std::ostream* dwarfs_log = log != nullptr ? log : options.log;
		if (dwarfs_log != nullptr) {
			diag.emplace(*dwarfs_log, access);
		}
		dw::logger& lgr = diag ? static_cast<dw::logger&>(*diag)
		                       : static_cast<dw::logger&>(silent);
		// Progress: the size of the archive file so far and the elapsed
		// time, about every interval, and once more at the end. Only
		// public information is used (the writer's counters are private
		// to dwarfs). The writer calls this on its own thread.
		dw::writer::writer_progress prog(
		        [&options, &tmp, started](dw::writer::writer_progress&,
			                          bool final) {
			        // The writer's final call comes before the
			        // archive file is closed (its data may still be
			        // buffered), so it is not reported: the
			        // completion is reported after the rename,
			        // below.
			        if (final || !options.on_progress) {
				        return;
			        }
			        create_progress snapshot;
			        std::error_code size_ec = {};
			        const auto size = std::filesystem::file_size(tmp, size_ec);
			        snapshot.bytes_written =
			                size_ec ? 0
					        : static_cast<std::uint64_t>(size);
			        snapshot.elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
			                std::chrono::steady_clock::now() - started);
			        options.on_progress(snapshot);
		        },
		        std::chrono::duration_cast<std::chrono::microseconds>(
		                options.progress_interval));
		const auto workers = static_cast<std::size_t>(
		        (std::max)(1u, std::thread::hardware_concurrency()));
		const auto fa = std::shared_ptr<const dw::file_access>(
		        dw::create_file_access_generic());

		// A directory with .wav files gets the pcmaudio categorizer
		// (its files are compressed with FLAC level 8). Any other
		// directory gets no categorizers at all: one default category,
		// and no category data.
		const auto categories = detect_categories(root);
		const bool pcm = std::find(categories.begin(),
		                           categories.end(),
		                           std::string_view{"pcmaudio"}) !=
		                 categories.end();
		auto catmgr = std::make_shared<dw::writer::categorizer_manager>(lgr, root);
		std::unordered_set<std::string_view> accepted_categories;
		if (pcm) {
			dw::writer::categorizer_registry catreg;
			auto categorizer = catreg.create(lgr, "pcmaudio", fa);
			for (auto cat : categorizer->categories()) {
				accepted_categories.insert(cat);
			}
			catmgr->add(std::shared_ptr<dw::writer::categorizer>(
			        std::move(categorizer)));
		}
		dw::writer::category_parser cp(catmgr, accepted_categories);
		dw::writer::scanner_options sopts;

		dw::writer::segmenter_factory::config cfg;
		cfg.block_size_bits = options.block_size_bits;
		cfg.max_active_blocks.set_default(options.max_lookback_blocks); // --max-lookback-blocks

		// Legacy view writer (create_archive_from_view only): nilsimsa
		// ordering, with PCM audio ordered by reverse path, as mkdwarfs
		// -l7 does.
		{
			dw::writer::contextual_option_parser cop(
			        "--order",
			        sopts.inode.fragment_order,
			        cp,
			        dw::writer::fragment_order_parser(lgr, fa));
			cop.parse("nilsimsa");
			if (pcm) {
				cop.parse("pcmaudio/waveform::revpath");
			}
		}

		// Segmenter: window size 6 (--window-size=6), window step 2
		// (--window-step=2), bloom filter size 10
		// (--bloom-filter-size=10).
		const dw::writer::segmenter::config seg_defaults{};
		cfg.max_active_blocks.set_default(seg_defaults.max_active_blocks);
		cfg.bloom_filter_size.set_default(10);
		cfg.window_increment_shift.set_default(2);
		cfg.blockhash_window_size.set_default(6);
		if (pcm) { // legacy writer: PCM audio's waveform uses a window
		           // of 20, as mkdwarfs -l7 does
			dw::integral_value_parser<unsigned> window_size_parser(0, 24);
			dw::writer::contextual_option_parser cop("--window-size",
			                                         cfg.blockhash_window_size,
			                                         cp,
			                                         window_size_parser);
			cop.parse("pcmaudio/waveform::20");
		}

		dw::thread_pool compress_pool(lgr, access, "compress", workers);
		dw::writer::filesystem_writer_options fswopts;
		fswopts.fs_label = options.fs_label;
		fswopts.uuid     = options.uuid.value_or(rwz::kNilUuid);
		fswopts.worst_case_block_size = UINT64_C(1) << cfg.block_size_bits;
		dw::writer::filesystem_writer fsw(os, lgr, compress_pool, prog, fswopts);

		// Data compression: options.compression (the size tier's
		// compressor, unless the caller set one). Legacy writer: PCM
		// audio, when present, is compressed with FLAC level 5
		// (mkdwarfs -l7).
		{
			dw::writer::categorized_option<dw::block_compressor> compression_opt;
			dw::block_compressor_parser cparser;
			dw::writer::contextual_option_parser cop("--compression",
			                                         compression_opt,
			                                         cp,
			                                         cparser);
			compression_opt.set_default(
			        dw::block_compressor(options.compression));
			if (pcm) {
				cop.parse("pcmaudio/waveform::flac:level=5");
			}
			const auto bc = compression_opt.get();
			if (!bc.metadata_requirements().empty()) {
				throw std::runtime_error(
				        "the default compression cannot be used without a category");
			}
			fsw.add_default_compressor(bc);
			compression_opt.visit_contextual(
			        [catmgr, &fsw](auto cat,
				               const dw::block_compressor& cbc) {
				        catmgr->set_metadata_requirements(
				                cat, cbc.metadata_requirements());
				        fsw.add_category_compressor(cat, cbc);
			        });
		}

		// Metadata: zstd:level=16 for the schema, zstd:level=22 for the
		// metadata (--schema-compression, --metadata-compression).
		fsw.add_section_compressor(dw::section_type::METADATA_V2_SCHEMA,
		                           dw::block_compressor("zstd:level=16"));
		fsw.add_section_compressor(dw::section_type::METADATA_V2,
		                           dw::block_compressor("zstd:level=22"));

		const std::shared_ptr<dw::writer::categorizer_manager> scan_catmgr =
		        pcm ? catmgr
			    : std::shared_ptr<dw::writer::categorizer_manager>{};
		dw::writer::segmenter_factory sf(lgr, prog, scan_catmgr, cfg);
		dw::thread_pool scanner_pool(lgr, access, "scanner", workers);
		sopts.enable_history        = false; // --no-history
		sopts.inode.categorizer_mgr = scan_catmgr;
		// The metadata options of dwarfs's default (mkdwarfs
		// --pack-metadata=auto): packed names and packed symlinks,
		// mtime_only (keep_all_times off) and inodes_have_nlink (the
		// hardlink table is kept).
		if (options.timestamp) {
			sopts.metadata.timestamp = dw::parsed_timestamp{
			        std::chrono::seconds{static_cast<std::int64_t>(
			                *options.timestamp)}};
		}
		// The creation timestamp is left out, as mkdwarfs
		// --no-create-timestamp: the same input gives the same image.
		// (Together with --no-history, this is the reproducible setup
		// of newer mkdwarfs releases.)
		sopts.metadata.no_create_timestamp     = true;
		sopts.metadata.pack_names              = true;
		sopts.metadata.pack_names_index        = false;
		sopts.metadata.pack_symlinks           = true;
		sopts.metadata.pack_symlinks_index     = false;
		sopts.metadata.pack_chunk_table        = false;
		sopts.metadata.pack_directories        = false;
		sopts.metadata.pack_shared_files_table = false;
		sopts.metadata.keep_all_times          = false;
		sopts.metadata.no_hardlink_table       = false;
		dw::writer::scanner scanner(lgr, scanner_pool, sf, access, sopts);
		dw::writer::scan_request request;
		request.sources.push_back(dw::writer::scan_source{root});
		request.fa = fa;
		scanner.scan(fsw, request, prog);
	} catch (const std::exception& e) {
		if (log != nullptr) {
			*log << "create_archive_from_view: " << e.what() << "\n";
		}
		os.close();
		return fail(tmp, create_error::tool_failed);
	}

	os.close();
	if (!os) {
		return fail(tmp, create_error::io);
	}
	std::error_code ec;
	std::filesystem::rename(tmp, output, ec);
	if (ec) {
		return fail(tmp, create_error::io);
	}
	if (options.on_progress) {
		// The completion: the archive is closed and in place, so its
		// size is final.
		create_progress done;
		std::error_code size_ec = {};
		const auto size = std::filesystem::file_size(output, size_ec);
		done.bytes_written = size_ec ? 0 : static_cast<std::uint64_t>(size);
		done.elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
		        std::chrono::steady_clock::now() - started);
		done.final = true;
		options.on_progress(done);
	}
	return {};
}

rwz::expected<void, create_error> create_archive_from_view(
        const std::filesystem::path& root, const std::filesystem::path& output,
        const create_options& options, std::ostream* log)
{
	if (!rwz::fs::mounts::find(rwz::fs::resolve_lexical(root))) {
		return rwz::unexpected(create_error::source_missing);
	}
	return write_archive(root, output, options, log);
}

namespace mkdwarfs_cli {

// Internal to this file: only create_archive calls run.
namespace {

// mkdwarfs's entry point (dwarfs_mkdwarfs): the mkdwarfs command with its own
// options and defaults. The arguments are the level-9 preset (-l9, the defaults
// for archives generally) with the settings rwzfs chooses on top of it: the
// size tier's block size, lookback and compression, and the segmenter window
// (6) and step (2).
using sys_string = std::basic_string<dwarfs::tool::sys_char>;

sys_string sys_text(std::string_view text)
{
	return std::filesystem::path(text).native();
}

sys_string sys_path(const std::filesystem::path& path)
{
	return path.native();
}

// "pcmaudio,cdimage": the value of the --category option.
static std::string join_categories(const std::vector<std::string_view>& categories)
{
	std::string joined;
	for (const auto category : categories) {
		if (!joined.empty()) {
			joined += ',';
		}
		joined += category;
	}
	return joined;
}

std::vector<sys_string> arguments(const std::filesystem::path& root,
                                  const std::filesystem::path& output,
                                  const create_options& options,
                                  const std::vector<std::string_view>& categories)
{
	std::vector<sys_string> args{
	        sys_text("mkdwarfs"),
	        sys_text("-i"),
	        sys_path(root),
	        sys_text("-o"),
	        sys_path(output),
	        sys_text("-l9"),
	        sys_text("-S" + std::to_string(options.block_size_bits)),
	        sys_text("-B" + std::to_string(options.max_lookback_blocks)),
	        sys_text("-W" + std::to_string(options.window_size)),
	        sys_text("-w" + std::to_string(options.window_step)),
	        sys_text("--compression=" + options.compression),
	        sys_text("--no-history"),
	        sys_text("--log-level=warn"),
	        sys_text("--no-create-timestamp"),
	        sys_text("--bloom-filter-size=10"),
	        sys_text("--pack-metadata=all"),
	        sys_text("--no-backwards-compat"),
	        sys_text("--set-owner=0"),
	        sys_text("--set-group=0"),
	        sys_text("--no-hardlink-table"),
	        sys_text("--no-section-index"),
	        sys_text("--no-sparse-files"),
	        sys_text("--progress=simple"), // plain lines: no redrawn bars,
		                               // so no cursor movement in a log
	};
	if (!categories.empty()) {
		args.push_back(
		        sys_text("--categorize=" + join_categories(categories)));
	}
	if (options.timestamp) {
		args.push_back(sys_text("--set-time=" +
		                        std::to_string(*options.timestamp)));
	}
	// The label and the UUID. A UUID that is not given is nil, as mkdwarfs
	// --uuid=nil. The label is left out when empty.
	args.push_back(sys_text("--uuid=" + options.uuid.value_or(rwz::kNilUuid)));
	if (!options.fs_label.empty()) {
		args.push_back(sys_text("--label=" + options.fs_label));
	}
	return args;
}

// A terminal with no escape sequences: mkdwarfs's output goes into a log, so
// colours, cursor movement and line rewriting would only garble it. Lines are
// separated by newlines; the width is fixed.
class plain_terminal final : public dwarfs::terminal {
	static constexpr size_t kPlainWidth = 80;
	static constexpr size_t kPlainRows  = 24;

public:
	dwarfs::terminal_dimensions dimensions() const override
	{
		return {kPlainWidth, kPlainRows};
	}
	bool is_tty(std::ostream&) const override
	{
		return false;
	}
	bool is_fancy() const override
	{
		return false;
	}
	std::string_view color(dwarfs::termcolor,
	                       dwarfs::termstyle = dwarfs::termstyle::NORMAL) const override
	{
		return {};
	}
	std::string_view bgcolor(dwarfs::termcolor) const override
	{
		return {};
	}
	std::string colored(std::string text, dwarfs::termcolor, bool = true,
	                    dwarfs::termstyle = dwarfs::termstyle::NORMAL) const override
	{
		return text;
	}
	std::string_view carriage_return() const override
	{
		return "\n";
	}
	std::string_view rewind_line() const override
	{
		return {};
	}
	std::string_view clear_line() const override
	{
		return {};
	}
};

rwz::expected<void, create_error> run(const std::filesystem::path& root,
                                      const std::filesystem::path& output,
                                      const create_options& options,
                                      const std::vector<std::string_view>& categories)
{
	// mkdwarfs's messages and progress go to the caller's log, or to
	// standard error when there is none. The caller's stream is flushed,
	// and mkdwarfs gets a fresh stream over the same buffer: default flags,
	// precision and locale, and no error state left by anyone else.
	// Progress is shown while segmenting, so a long run is not mistaken for
	// a frozen one.
	std::ostream& sink = options.log != nullptr ? *options.log : std::cerr;
	sink.flush();
	std::ostream messages(sink.rdbuf());
	const auto started = std::chrono::steady_clock::now();

	auto args = arguments(root, output, options, categories);
	std::vector<dwarfs::tool::sys_char*> argv;
	argv.reserve(args.size());
	for (auto& arg : args) {
		argv.push_back(arg.data());
	}

	const dwarfs::tool::iolayer iol{
	        .os   = std::make_shared<dwarfs::os_access_generic>(),
	        .term = std::make_shared<plain_terminal>(),
	        .file = std::shared_ptr<const dwarfs::file_access>(
	                dwarfs::create_file_access_generic()),
	        .in             = std::cin,
	        .out            = messages,
	        .err            = messages,
	        .is_utf8_locale = false, // simple progress is plain ASCII
	};
	const int status = dwarfs::tool::mkdwarfs_main(static_cast<int>(argv.size()),
	                                               argv.data(),
	                                               iol);
	if (status != 0) {
		messages << "mkdwarfs failed with exit code " << status << "\n";
		std::error_code ec; // mkdwarfs writes the output in place: a
		                    // failed run leaves nothing behind
		std::filesystem::remove(output, ec);
		return rwz::unexpected(create_error::tool_failed);
	}
	// mkdwarfs reports no progress of its own, so the creator reports the
	// one call the caller is owed: the final one.
	if (options.on_progress) {
		std::error_code size_ec;
		const auto bytes = std::filesystem::file_size(output, size_ec);
		options.on_progress(create_progress{
		        .bytes_written = size_ec ? 0 : static_cast<std::uint64_t>(bytes),
		        .elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
		                std::chrono::steady_clock::now() - started),
		        .final = true,
		});
	}
	return {};
}

} // namespace

} // namespace mkdwarfs_cli

rwz::expected<void, create_error> create_archive(const std::filesystem::path& source_dir,
                                                 const std::filesystem::path& output,
                                                 const create_options& options)
{
	std::error_code ec;
	if (!std::filesystem::is_directory(source_dir, ec)) {
		return rwz::unexpected(create_error::source_missing);
	}
	return mkdwarfs_cli::run(source_dir, output, options, detect_categories(source_dir));
}

} // namespace rwz

#else // !RWZFS_HAVE_DWARFS

namespace rwz {

rwz::expected<void, create_error> create_archive_from_view(
        const std::filesystem::path& root, const std::filesystem::path&,
        const create_options&, std::ostream*)
{
	if (!rwz::fs::mounts::find(rwz::fs::resolve_lexical(root))) {
		return rwz::unexpected(create_error::source_missing);
	}
	return rwz::unexpected(create_error::unsupported_platform);
}

rwz::expected<void, create_error> create_archive(const std::filesystem::path& source_dir,
                                                 const std::filesystem::path&,
                                                 const create_options&)
{
	std::error_code ec;
	if (!std::filesystem::is_directory(source_dir, ec)) {
		return rwz::unexpected(create_error::source_missing);
	}
	return rwz::unexpected(create_error::unsupported_platform);
}

} // namespace rwz

#endif // RWZFS_HAVE_DWARFS
