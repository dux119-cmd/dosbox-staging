// SPDX-License-Identifier: GPL-2.0-or-later

#include "archive/archive_cli.h"

#include "dosbox.h"

#include "config/config.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <iterator>
#include <optional>
#include <ostream>
#include <algorithm>
#include <array>
#include <cctype>
#include <random>

#include "rwzfs/archive/info.h"
#include "rwzfs/archive/list.h"
#include <streambuf>
#include <string>
#include <vector>

#include "misc/cross.h"

// rwzfs: the session API and the archive operations.
#include "rwzfs/rwz.h"

// Output for the archive actions. They run before the logger is initialised, so
// they use printf: progress to stdout, errors to stderr. Each line is flushed
// as it is written, so a long operation shows its progress.

namespace archive_cli {

// The canonical extension is .dwarfs; .dfs is accepted as well. Case-insensitive.
bool is_archive_name(const std::string& arg)
{
	const auto dot = arg.rfind('.');
	if (dot == std::string::npos) {
		return false;
	}
	std::string ext = arg.substr(dot);
	std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) {
		return static_cast<char>(std::tolower(c));
	});
	return ext == ".dwarfs" || ext == ".dfs";
}

namespace {

namespace fs = std::filesystem;

// Forwards each line written to it (dwarfs's own log) to LOG_INFO, so the
// archive writer's detail reaches the log.
class log_streambuf : public std::streambuf {
public:
	explicit log_streambuf(std::string tag) : tag_(std::move(tag)), line_()
	{}
	~log_streambuf() override
	{
		flush_line();
	}

	log_streambuf(const log_streambuf&)            = delete;
	log_streambuf& operator=(const log_streambuf&) = delete;

protected:
	int_type overflow(int_type ch) override
	{
		if (ch == traits_type::eof()) {
			return traits_type::not_eof(ch);
		}
		if (ch == '\n') {
			flush_line();
		} else {
			line_.push_back(static_cast<char>(ch));
		}
		return ch;
	}

	int sync() override
	{
		flush_line();
		return 0;
	}

private:
	void flush_line()
	{
		if (!line_.empty()) {
			std::printf("%s%s\n", tag_.c_str(), line_.c_str());
			line_.clear();
		}
	}

	std::string tag_;
	std::string line_;
};

// A size for progress and completion messages: 12.3 MiB.
std::string human_size(std::uint64_t bytes)
{
	const char* units[] = {"B", "KiB", "MiB", "GiB", "TiB"};
	double value        = static_cast<double>(bytes);
	std::size_t unit    = 0;
	while (value >= 1024.0 && unit + 1 < std::size(units)) {
		value /= 1024.0;
		++unit;
	}
	char text[32];
	std::snprintf(text,
	              sizeof(text),
	              unit == 0 ? "%.0f %s" : "%.1f %s",
	              value,
	              units[unit]);
	return text;
}

// The archive's file name, for messages: the name as the user knows it, not the
// full path.
std::string file_name(const fs::path& p)
{
	return p.filename().string();
}

// Where overlays (saved changes) are kept: under the DOSBox configuration
// directory.
fs::path overlay_root()
{
	return get_config_dir() / "overlays";
}

// The overlay location: --archive-overlay-root (a common root),
// --archive-overlay-dir (this archive's own directory), or neither (the default
// under the configuration directory).
rwz::session_options session_options(const CommandLineArguments& args)
{
	rwz::session_options options = {};
	options.overlay_root         = args.archive_overlay_root.empty()
	                                       ? overlay_root()
	                                       : fs::absolute(args.archive_overlay_root)
	                                                 .lexically_normal();
	if (!args.archive_overlay_dir.empty()) {
		options.overlay_dir =
		        fs::absolute(args.archive_overlay_dir).lexically_normal();
	}
	return options;
}

// The default name for --create-archive: the directory's own name, with the
// canonical extension.
fs::path default_archive_name(const std::string& directory)
{
	auto dir = fs::absolute(fs::path(directory)).lexically_normal();
	if (dir.filename().empty()) {
		dir = dir.parent_path(); // a trailing separator: use the
		                         // directory's own name
	}
	return dir.filename().string() + ".dwarfs";
}

// Messages name the archive by its file name, and say what went wrong with it.

// The mounted archive, kept until exit. Released by an atexit handler, which
// runs before DOSBox's own cleanup.
std::optional<rwz::session>& mounted_session()
{
	static std::optional<rwz::session> session;
	return session;
}

// --archive-kiosk: the temporary overlay of the mounted archive. Its directory
// goes at exit, with the changes in it.
std::optional<fs::path>& kiosk_directory()
{
	static std::optional<fs::path> dir;
	return dir;
}

// A new kiosk directory under `root`, or under the system temporary directory.
fs::path make_kiosk_directory(const std::string& root)
{
	std::random_device source;
	char name[32];
	std::snprintf(name, sizeof(name), "dosbox-kiosk-%08x", source());
	const fs::path base = root.empty() ? fs::temp_directory_path()
	                                   : fs::absolute(root);
	return base / name;
}

void discard_kiosk_directory()
{
	if (!kiosk_directory()) {
		return;
	}
	std::error_code ec = {};
	fs::remove_all(*kiosk_directory(), ec);
	kiosk_directory().reset();
}

void unmount_at_exit()
{
	mounted_session().reset();
	discard_kiosk_directory();
}

// "1m05s" style, for progress lines.
std::string elapsed_text(std::chrono::milliseconds elapsed)
{
	const auto total = static_cast<unsigned long long>(elapsed.count() / 1000);
	char text[32];
	std::snprintf(text, sizeof(text), "%llum%02llus", total / 60, total % 60);
	return text;
}

// Sizes for the progress lines. The units come from the source size (the
// uncompressed size, the largest an archive can be): KB with one decimal under
// 5 MB, MB with one decimal otherwise. The field width comes from the same
// size, so the numbers stay right-justified in one column as the archive grows.
struct size_format {
	double divisor;
	const char* suffix;
	int width;
};

size_format size_format_for(std::uint64_t source_bytes)
{
	constexpr std::uint64_t kFiveMiB = 5ULL * 1024 * 1024;
	size_format f                    = {};
	if (source_bytes < kFiveMiB) {
		f.divisor = 1024.0;
		f.suffix  = "KB";
	} else {
		f.divisor = 1024.0 * 1024.0;
		f.suffix  = "MB";
	}
	char text[32];
	std::snprintf(text,
	              sizeof(text),
	              "%.1f",
	              static_cast<double>(source_bytes) / f.divisor);
	f.width = static_cast<int>(std::strlen(text));
	return f;
}

// A size in the source's units, right-justified to the source's field width.
std::string sized(std::uint64_t bytes, const size_format& f)
{
	char text[64];
	std::snprintf(text,
	              sizeof(text),
	              "%*.1f %s",
	              f.width,
	              static_cast<double>(bytes) / f.divisor,
	              f.suffix);
	return text;
}

// The compression ratio as source:archive, e.g. 2.3:1 (the source is 2.3 times
// the archive).
std::string ratio_text(std::uint64_t source_bytes, std::uint64_t archive_bytes)
{
	if (archive_bytes == 0) {
		return "n/a";
	}
	char text[32];
	std::snprintf(text,
	              sizeof(text),
	              "%.1f:1",
	              static_cast<double>(source_bytes) /
	                      static_cast<double>(archive_bytes));
	return text;
}

// The bytes under a host directory (the source of --create-archive). Unreadable
// entries count as zero.
std::uint64_t host_tree_size(const fs::path& dir)
{
	std::uint64_t total = 0;
	std::error_code ec  = {};
	for (fs::recursive_directory_iterator
	             it(dir, fs::directory_options::skip_permission_denied, ec),
	     end;
	     !ec && it != end;
	     it.increment(ec)) {
		std::error_code entry_ec = {};
		if (it->is_regular_file(entry_ec) && !entry_ec) {
			const auto size = fs::file_size(it->path(), entry_ec);
			if (!entry_ec) {
				total += size;
			}
		}
	}
	return total;
}

// The bytes under a directory of the mounted view (the source of --revise): the
// merged tree, as the writer reads it.
std::uint64_t view_tree_size(const fs::path& dir)
{
	std::uint64_t total = 0;
	try {
		for (const auto& entry : rwz::fs::directory_iterator(dir)) {
			std::error_code ec = {};
			if (entry.is_directory(ec)) {
				total += view_tree_size(entry.path());
			} else if (entry.is_regular_file(ec)) {
				total += entry.file_size();
			}
		}
	} catch (const std::exception&) {
		// an unreadable folder: the size is what could be read
	}
	return total;
}

namespace {

bool digits(const std::string& text, std::size_t from, std::size_t count)
{
	for (std::size_t i = from; i < from + count; ++i) {
		if (i >= text.size() || text[i] < '0' || text[i] > '9') {
			return false;
		}
	}
	return true;
}

int number(const std::string& text, std::size_t from, std::size_t count)
{
	int value = 0;
	for (std::size_t i = from; i < from + count; ++i) {
		value = value * 10 + (text[i] - '0');
	}
	return value;
}

// Days from 1970-01-01 to a civil date in the proleptic Gregorian calendar
// (Howard Hinnant's algorithm).
std::int64_t days_from_civil(std::int64_t year, unsigned month, unsigned day)
{
	year -= month <= 2 ? 1 : 0;
	const std::int64_t era = (year >= 0 ? year : year - 399) / 400;
	const auto yoe         = static_cast<unsigned>(year - era * 400);
	const unsigned doy = (153 * (month + (month > 2 ? -3 : 9)) + 2) / 5 + day - 1;
	const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
	return era * 146097 + static_cast<std::int64_t>(doe) - 719468;
}

} // namespace

} // namespace

bool is_archive_date(const std::string& text)
{
	return text.size() == 10 && digits(text, 0, 4) && text[4] == '-' &&
	       digits(text, 5, 2) && text[7] == '-' && digits(text, 8, 2);
}

bool is_archive_time(const std::string& text)
{
	return text.size() == 8 && digits(text, 0, 2) && text[2] == ':' &&
	       digits(text, 3, 2) && text[5] == ':' && digits(text, 6, 2);
}

bool is_archive_zone(const std::string& text)
{
	const bool signed_hours = text.size() >= 2 &&
	                          (text[0] == '+' || text[0] == '-');
	return signed_hours && text.size() <= 4 && digits(text, 1, text.size() - 1);
}

namespace {

// The Unix time of a date, with an optional time (default 00:00:00) and zone
// (default: the host's local zone). No date: no timestamp.
rwz::expected<std::optional<std::uint64_t>, std::string> archive_timestamp(
        const std::string& date, const std::string& time, const std::string& zone)
{
	if (date.empty()) {
		return std::optional<std::uint64_t>{};
	}
	if (!is_archive_date(date)) {
		return rwz::unexpected(std::string("the date must be YYYY-MM-DD"));
	}
	const int year  = number(date, 0, 4);
	const int month = number(date, 5, 2);
	const int day   = number(date, 8, 2);
	if (month < 1 || month > 12 || day < 1 || day > 31) {
		return rwz::unexpected(std::string("the date is not valid"));
	}

	int hour = 0, minute = 0, second = 0;
	if (!time.empty()) {
		if (!is_archive_time(time)) {
			return rwz::unexpected(
			        std::string("the time must be HH:MM:SS"));
		}
		hour   = number(time, 0, 2);
		minute = number(time, 3, 2);
		second = number(time, 6, 2);
		if (hour > 23 || minute > 59 || second > 60) {
			return rwz::unexpected(std::string("the time is not valid"));
		}
	}

	if (zone.empty()) {
		// No zone: the host's own time zone on that date (daylight
		// saving included), as mktime interprets a local time.
		std::tm local_time  = {};
		local_time.tm_year  = year - 1900;
		local_time.tm_mon   = month - 1;
		local_time.tm_mday  = day;
		local_time.tm_hour  = hour;
		local_time.tm_min   = minute;
		local_time.tm_sec   = second;
		local_time.tm_isdst = -1; // let the host decide whether
		                          // daylight saving applies
		const std::time_t when = std::mktime(&local_time);
		if (when == static_cast<std::time_t>(-1)) {
			return rwz::unexpected(std::string(
			        "the date cannot be converted to local time"));
		}
		return std::optional<std::uint64_t>{static_cast<std::uint64_t>(when)};
	}

	if (!is_archive_zone(zone)) {
		return rwz::unexpected(std::string("the zone must be +N or -N hours"));
	}
	const int offset_hours = number(zone, 1, zone.size() - 1) *
	                         (zone[0] == '-' ? -1 : 1);
	if (offset_hours < -14 || offset_hours > 14) {
		return rwz::unexpected(std::string("the zone is out of range"));
	}

	const std::int64_t local = days_from_civil(year,
	                                           static_cast<unsigned>(month),
	                                           static_cast<unsigned>(day)) *
	                                   86400 +
	                           hour * 3600 + minute * 60 + second;
	const std::int64_t utc = local -
	                         static_cast<std::int64_t>(offset_hours) * 3600;
	if (utc < 0) {
		return rwz::unexpected(std::string("the date is before 1970"));
	}
	return std::optional<std::uint64_t>{static_cast<std::uint64_t>(utc)};
}

// Options for an archive write: the defaults, with dwarfs's log routed through
// `dwarfs_log`. No progress lines: the writer's own log is the report.
rwz::create_options write_options(std::ostream& dwarfs_log)
{
	rwz::create_options options = {};
	options.log                 = &dwarfs_log;
	return options;
}

// The label and UUID an archive is written with (the writer's settings).
struct archive_identity {
	std::string label{};
	std::string uuid{rwz::kNilUuid};
};

constexpr const char* kAutoUuid   = "auto";
constexpr const char* kRandomUuid = "random"; // the writer's name for a new one
constexpr std::size_t kUuidLength = 36;
constexpr std::size_t kUuidVariantPos = 19; // the RFC 9562 variant nibble
constexpr std::array<std::size_t, 4> kUuidDashes = {8, 13, 18, 23};

bool is_canonical_uuid(const std::string& uuid)
{
	if (uuid.size() != kUuidLength) {
		return false;
	}
	for (std::size_t i = 0; i < uuid.size(); ++i) {
		const bool dash = std::find(kUuidDashes.begin(), kUuidDashes.end(), i) !=
		                  kUuidDashes.end();
		const bool ok   = dash ? uuid[i] == '-'
		                       : std::isxdigit(static_cast<unsigned char>(uuid[i])) != 0;
		if (!ok) {
			return false;
		}
	}
	return std::string("89abAB").find(uuid[kUuidVariantPos]) != std::string::npos;
}

// The --label and --uuid flags, checked before anything is written.
bool identity_flags_valid(const CommandLineArguments& args)
{
	if (args.archive_label.size() > rwz::kMaxLabelLength ||
	    args.archive_label.find('\0') != std::string::npos) {
		std::fprintf(stderr,
		             "ARCHIVE error: --label must be at most %zu bytes, with no null bytes\n",
		             rwz::kMaxLabelLength);
		return false;
	}
	if (!args.archive_uuid.empty() && args.archive_uuid != kAutoUuid &&
	    !is_canonical_uuid(args.archive_uuid)) {
		std::fprintf(stderr,
		             "ARCHIVE error: --uuid must be 'auto' or a UUID in the form 8-4-4-4-12 hex digits\n");
		return false;
	}
	return true;
}

// The flags override `base` (the prior archive's, for a revision; none for a
// new archive) where they are given.
archive_identity identity_for(const CommandLineArguments& args,
                              archive_identity base)
{
	if (!args.archive_label.empty()) {
		base.label = args.archive_label;
	}
	if (!args.archive_uuid.empty()) {
		base.uuid = args.archive_uuid == kAutoUuid ? std::string(kRandomUuid)
		                                           : args.archive_uuid;
	}
	return base;
}

std::string or_none(const std::string& text)
{
	return text.empty() ? std::string("(none)") : text;
}

int run_revise(const std::string& path_text,
               std::optional<std::uint64_t> timestamp,
               const rwz::session_options& session_opts,
               const CommandLineArguments& args)
{
	if (!identity_flags_valid(args)) {
		return 1;
	}
	const fs::path archive = fs::absolute(path_text);
	auto opened            = rwz::session::open(archive, session_opts);
	if (!opened) {
		std::fprintf(stderr,
		             "ARCHIVE error: '%s': %s\n",
		             file_name(archive).c_str(),
		             rwz::error_to_cstring(opened.error()));
		return 1;
	}

	const auto changes = opened->changes();
	const auto name    = file_name(archive);
	if (changes.empty()) {
		std::printf("ARCHIVE: '%s' has no changes to revise\n",
		            name.c_str());
		return 0;
	}

	const std::uint64_t source = view_tree_size(opened->root());
	const auto f               = size_format_for(source);
	std::printf("ARCHIVE: '%s': segmenting and de-duplicating (source %s, %zu written, %zu deleted, %zu new folders)\n",
	            name.c_str(),
	            sized(source, f).c_str(),
	            changes.written,
	            changes.deleted,
	            changes.new_dirs);

	log_streambuf dwarfs_buf("ARCHIVE: dwarfs: ");
	std::ostream dwarfs_log(&dwarfs_buf);
	const auto started = std::chrono::steady_clock::now();
	const auto prior = rwz::archive::read_archive_info(archive);
	if (!prior) {
		std::fprintf(stderr,
		             "ARCHIVE error: '%s': could not read its label and UUID\n",
		             name.c_str());
		return 1;
	}
	auto options       = write_options(dwarfs_log);
	options.timestamp  = timestamp; // the revised archive's files get this
	                                // time, as --create-archive
	const auto identity = identity_for(
	        args,
	        archive_identity{prior->label,
	                         prior->uuid.empty() ? std::string(rwz::kNilUuid)
	                                             : prior->uuid});
	options.fs_label = identity.label;
	options.uuid    = identity.uuid;
	const auto revised = opened->revise(options);
	if (!revised) {
		std::fprintf(stderr,
		             "ARCHIVE error: '%s': %s\n",
		             name.c_str(),
		             rwz::error_to_cstring(revised.error()));
		return 1;
	}

	std::error_code size_ec = {};
	const auto archived     = fs::file_size(*revised, size_ec);
	const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(
	        std::chrono::steady_clock::now() - started);
	const auto shown = fs::path(path_text).parent_path() / revised->filename();
	std::printf("ARCHIVE: revised '%s' to '%s': source %s, archive %s, compression ratio %s (took %s)\n",
	            name.c_str(),
	            shown.string().c_str(),
	            sized(source, f).c_str(),
	            size_ec ? "unknown" : sized(archived, f).c_str(),
	            size_ec ? "n/a" : ratio_text(source, archived).c_str(),
	            elapsed_text(took).c_str());
	return 0;
}

int run_clear_changes(const std::string& path_text,
                      const rwz::session_options& options)
{
	const fs::path archive = fs::absolute(path_text);
	const auto overlay     = rwz::overlay::overlay_location(
	        archive, options.overlay_root, options.overlay_dir,
	        rwz::overlay::process_environment());
	std::error_code ec = {};
	if (!overlay || !fs::exists(*overlay, ec)) {
		std::printf("ARCHIVE: '%s' has no changes to clear\n",
		            file_name(archive).c_str());
		return 0;
	}
	const auto cleared = rwz::clear_changes(archive, options);
	if (!cleared) {
		std::fprintf(stderr,
		             "ARCHIVE error: '%s': %s\n",
		             file_name(archive).c_str(),
		             rwz::error_to_cstring(cleared.error()));
		return 1;
	}
	std::printf("ARCHIVE: cleared the changes of '%s'\n",
	            file_name(archive).c_str());
	return 0;
}

int run_create_archive(const std::string& directory,
                       std::optional<std::uint64_t> timestamp,
                       const CommandLineArguments& args)
{
	if (!identity_flags_valid(args)) {
		return 1;
	}
	const fs::path name        = default_archive_name(directory);
	const fs::path source_dir  = fs::absolute(directory);
	const std::uint64_t source = host_tree_size(source_dir);
	const auto f               = size_format_for(source);
	std::printf("ARCHIVE: '%s': segmenting and de-duplicating (source %s from '%s')\n",
	            name.string().c_str(),
	            sized(source, f).c_str(),
	            directory.c_str());

	log_streambuf dwarfs_buf("ARCHIVE: dwarfs: ");
	std::ostream dwarfs_log(&dwarfs_buf);
	const auto started = std::chrono::steady_clock::now();
	auto options       = write_options(dwarfs_log);
	options.timestamp = timestamp; // every file gets this time, as mkdwarfs
	                               // --set-time; empty keeps the files' times
	const auto identity = identity_for(args, archive_identity{});
	options.fs_label    = identity.label;
	options.uuid       = identity.uuid;
	options.force      = args.archive_force;
	const auto created = rwz::archive_directory(name, source_dir, options);
	if (!created) {
		std::fprintf(stderr,
		             "ARCHIVE error: '%s': %s\n",
		             name.string().c_str(),
		             rwz::error_to_cstring(created.error()));
		return 1;
	}

	std::error_code size_ec = {};
	const auto archived     = fs::file_size(*created, size_ec);
	const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(
	        std::chrono::steady_clock::now() - started);
	std::printf("ARCHIVE: created '%s': source %s, archive %s, compression ratio %s (took %s)\n",
	            name.string().c_str(),
	            sized(source, f).c_str(),
	            size_ec ? "unknown" : sized(archived, f).c_str(),
	            size_ec ? "n/a" : ratio_text(source, archived).c_str(),
	            elapsed_text(took).c_str());
	return 0;
}

// --list-archive: the files of an archive. Plain: one path per line. --verbose
// adds the mode, owner and size columns; --sha256 adds the SHA-256 column (for
// regular files). Columns are padded to their widest cell; directories are
// shown with a trailing '/'. Nothing is mounted or written.
constexpr std::size_t kPathColumn    = 4;
constexpr std::size_t kListingColumns = 5;

using listing_row = std::array<std::string, kListingColumns>;

listing_row listing_cells(const rwz::archive::list_entry& entry)
{
	return {
	        entry.mode,
	        std::to_string(entry.uid) + ":" + std::to_string(entry.gid),
	        entry.is_directory ? std::string("-") : std::to_string(entry.size),
	        entry.sha256.empty() ? std::string("-") : entry.sha256,
	        entry.is_directory ? entry.path + "/" : entry.path,
	};
}

void print_listing(const std::vector<rwz::archive::list_entry>& entries,
                   bool verbose, bool sha256)
{
	const listing_row titles = {"MODE", "OWNER", "SIZE", "SHA-256", "PATH"};
	const std::array<bool, kListingColumns> shown = {verbose, verbose, verbose,
	                                                 sha256, true};
	const std::array<bool, kListingColumns> right_aligned = {false, false, true,
	                                                         false, false};

	std::vector<listing_row> rows;
	rows.reserve(entries.size());
	for (const auto& entry : entries) {
		rows.push_back(listing_cells(entry));
	}

	std::array<std::size_t, kListingColumns> width{};
	for (std::size_t c = 0; c < kListingColumns; ++c) {
		width[c] = titles[c].size();
		for (const auto& row : rows) {
			width[c] = std::max(width[c], row[c].size());
		}
	}

	const auto format = [&](const listing_row& cells) {
		std::string line;
		bool first = true;
		for (std::size_t c = 0; c < kListingColumns; ++c) {
			if (!shown[c]) {
				continue;
			}
			if (!first) {
				line += "  ";
			}
			first              = false;
			const std::string pad(width[c] - cells[c].size(), ' ');
			if (right_aligned[c]) {
				line += pad + cells[c];
			} else if (c == kPathColumn) {
				line += cells[c];
			} else {
				line += cells[c] + pad;
			}
		}
		return line;
	};

	if (verbose || sha256) {
		std::printf("%s\n", format(titles).c_str());
	}
	for (const auto& row : rows) {
		std::printf("%s\n", format(row).c_str());
	}
}

int run_list(const CommandLineArguments& args)
{
	const fs::path archive = fs::absolute(args.archive_list);
	const auto name        = file_name(archive);
	const auto listed =
	        rwz::archive::list_archive(archive, args.archive_sha256);
	if (!listed) {
		std::fprintf(stderr, "ARCHIVE error: '%s': could not list its files\n",
		             name.c_str());
		return 1;
	}
	print_listing(*listed, args.archive_verbose, args.archive_sha256);
	return 0;
}

// --check-archive: a verification tool. Reads every block (each is checksummed
// as it is read) and every file in full, then prints the result and exits. The
// archive is not mounted into DOSBox, and nothing is written.
int run_check_archive(const std::string& path_text,
                      const rwz::session_options& options)
{
	const fs::path archive = fs::absolute(path_text);
	const auto name        = file_name(archive);
	std::printf("ARCHIVE: checking '%s': reading and verifying every block\n",
	            name.c_str());
	const auto started = std::chrono::steady_clock::now();
	const auto checked = rwz::check_archive(archive, options);
	const auto took = std::chrono::duration_cast<std::chrono::milliseconds>(
	        std::chrono::steady_clock::now() - started);
	if (!checked) {
		std::fprintf(stderr,
		             "ARCHIVE error: '%s': %s\n",
		             name.c_str(),
		             rwz::error_to_cstring(checked.error()));
		return 1;
	}
	const auto info = rwz::archive::read_archive_info(archive);
	if (!info) {
		std::fprintf(stderr,
		             "ARCHIVE error: '%s': could not read its label and UUID\n",
		             name.c_str());
		return 1;
	}
	std::printf("ARCHIVE: '%s' label: %s\n", name.c_str(), or_none(info->label).c_str());
	std::printf("ARCHIVE: '%s' UUID: %s\n", name.c_str(), or_none(info->uuid).c_str());
	std::printf("ARCHIVE: '%s' digest algorithm: %s\n", name.c_str(), or_none(info->digest_algorithm).c_str());
	std::printf("ARCHIVE: '%s' attribute digest: %s\n", name.c_str(), or_none(info->attr_digest).c_str());
	std::printf("ARCHIVE: '%s' tree digest: %s\n", name.c_str(), or_none(info->tree_digest).c_str());
	std::printf("ARCHIVE: '%s': all checksums pass; %zu files, %s verified, no corruption found (took %s)\n",
	            name.c_str(),
	            checked->files,
	            human_size(checked->bytes).c_str(),
	            elapsed_text(took).c_str());
	return 0;
}

int run_extract(const std::string& archive_text,
                const std::string& dest_text,
                const rwz::session_options& options)
{
	const fs::path archive = fs::absolute(archive_text);
	const auto name        = file_name(archive);
	std::printf("ARCHIVE: extracting '%s' to '%s'\n",
	            name.c_str(),
	            dest_text.c_str());
	const auto copied = rwz::extract_archive(
	        archive,
	        fs::absolute(dest_text),
	        options,
	        [name](const rwz::extract_stats& stats) {
		        std::printf("ARCHIVE: extracting '%s': %zu files, %s copied\n",
			            name.c_str(),
			            stats.files,
			            human_size(stats.bytes).c_str());
	        });
	if (!copied) {
		std::fprintf(stderr,
		             "ARCHIVE error: '%s': %s\n",
		             name.c_str(),
		             rwz::error_to_cstring(copied.error()));
		return 1;
	}
	std::printf("ARCHIVE: extracted '%s' to '%s': %zu files, %zu folders, %zu links (%s)\n",
	            name.c_str(),
	            dest_text.c_str(),
	            copied->files,
	            copied->directories,
	            copied->symlinks,
	            human_size(copied->bytes).c_str());
	return 0;
}

// Mounts the bare archive. On success DOSBox continues, starting inside the
// mount root. Two log lines in all.
int run_mount(const CommandLineArguments& args)
{
	const fs::path archive = fs::absolute(args.archive_mount);
	const auto name        = file_name(archive);
	auto options           = session_options(args);
	if (args.archive_kiosk) {
		std::error_code dir_ec = {};
		if (!args.archive_kiosk_root.empty() &&
		    !fs::is_directory(args.archive_kiosk_root, dir_ec)) {
			LOG_ERR("ARCHIVE error: --archive-kiosk: '%s' is not a directory (put --archive-kiosk after the archive name to leave out the directory)",
			        args.archive_kiosk_root.c_str());
			return 1;
		}
		const auto dir = make_kiosk_directory(args.archive_kiosk_root);
		fs::create_directories(dir, dir_ec);
		if (dir_ec) {
			LOG_ERR("ARCHIVE error: could not create '%s': %s",
			        dir.string().c_str(),
			        dir_ec.message().c_str());
			return 1;
		}
		kiosk_directory()    = dir;
		options.overlay_root = dir;
		options.overlay_dir.reset();
	}

	LOG_MSG("ARCHIVE: Opening '%s'", name.c_str());
	auto opened = rwz::session::open(archive, options);
	if (!opened) {
		discard_kiosk_directory();
		LOG_ERR("ARCHIVE error: '%s': %s",
		        name.c_str(),
		        rwz::error_to_cstring(opened.error()));
		return 1;
	}

	const auto overlay_path = rwz::overlay::overlay_location(
	        archive,
	        options.overlay_root,
	        options.overlay_dir,
	        rwz::overlay::process_environment());
	LOG_MSG("ARCHIVE: Overlay for '%s' at '%s'%s",
	        name.c_str(),
	        overlay_path ? overlay_path->string().c_str() : "unknown",
	        args.archive_kiosk ? " (kiosk: changes are discarded at exit)" : "");
	LOG_MSG("ARCHIVE: mounted '%s' at '%s'",
	        args.archive_mount.c_str(),
	        opened->root().string().c_str());

	static bool registered = false;
	if (!registered) {
		std::atexit(unmount_at_exit);
		registered = true;
	}
	// The working directory is inside the archive, so relative paths
	// resolve there.
	std::error_code cwd_ec = {};
	rwz::fs::current_path(opened->root(), cwd_ec);
	if (cwd_ec) {
		LOG_ERR("ARCHIVE error: could not enter '%s': %s",
		        opened->root().string().c_str(),
		        cwd_ec.message().c_str());
		discard_kiosk_directory();
		return 1;
	}
	mounted_session().emplace(std::move(*opened));
	return -1; // continue startup
}

} // namespace

std::optional<int> run_archive_actions(const CommandLineArguments& args)
{
	if (!args.archive_error.empty()) {
		std::fprintf(stderr, "ARCHIVE error: %s\n", args.archive_error.c_str());
		return 2;
	}
	if (!args.archive_revise.empty()) {
		const auto stamp = archive_timestamp(args.archive_date,
		                                     args.archive_time,
		                                     args.archive_zone);
		if (!stamp) {
			std::fprintf(stderr,
			             "ARCHIVE error: %s\n",
			             stamp.error().c_str());
			return 2;
		}
		return run_revise(args.archive_revise, *stamp, session_options(args), args);
	}
	if (!args.archive_clear_changes.empty()) {
		return run_clear_changes(args.archive_clear_changes, session_options(args));
	}
	if (!args.archive_create.empty()) {
		const auto stamp = archive_timestamp(args.archive_date,
		                                     args.archive_time,
		                                     args.archive_zone);
		if (!stamp) {
			std::fprintf(stderr,
			             "ARCHIVE error: %s\n",
			             stamp.error().c_str());
			return 2;
		}
		return run_create_archive(args.archive_create, *stamp, args);
	}
	if (!args.archive_check.empty()) {
		return run_check_archive(args.archive_check, session_options(args));
	}
	if (args.archive_extract) {
		return run_extract(args.archive_extract->first,
		                   args.archive_extract->second,
		                   session_options(args));
	}
	if (!args.archive_list.empty()) {
		return run_list(args);
	}
	return std::nullopt;
}

std::optional<int> mount_archive_argument(const CommandLineArguments& args)
{
	if (args.archive_mount.empty()) {
		return std::nullopt;
	}
	const int rc = run_mount(args);
	return rc < 0 ? std::nullopt : std::optional<int>(rc);
}

} // namespace archive_cli
