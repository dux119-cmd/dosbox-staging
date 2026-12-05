#pragma once

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <filesystem>
#include <functional>
#include <iosfwd>
#include <limits>
#include <optional>
#include <string>

namespace rwz {

// Compression used when the caller does not choose one. wlog and strat need a
// zstd build that exposes those parameters (the dwarfs-bundled zstd does). The
// dwarfs level-7 profile (mkdwarfs -l 7): zstd:level=21 for data (the
// per-category overrides below apply to pcmaudio and fits), zstd:level=16 for
// the schema, zstd:level=22 for metadata, window size 12, window step 3, and
// nilsimsa inode ordering. The overrides are the block size, 512 KiB (level 7
// uses 16 MiB, 2^24), and the image level (zstd:level=21 for fits, where level
// 7 uses level 16).
inline constexpr const char* kDefaultCompression = "zstd:level=22"; // larger
                                                                    // archives
inline constexpr unsigned kDefaultBlockSizeBits = 20; // 1 MiB (larger archives)

// The size tiers of a directory (or a mounted view): the first tier whose bound
// the tree is no bigger than. The settings are the same for every tier, except
// the compression and the block size, and the .wav categorizer, which applies
// to any tier that has .wav files.
struct size_tier {
	std::uintmax_t max_bytes;
	const char* compression;
	unsigned block_size_bits;
};

inline constexpr size_tier kSizeTiers[] = {
        {                                8ULL << 20, "lzma:level=9:mf=bt4", 24}, // tiny: up to 8 MiB, lzma, 16
  // MiB blocks
        {                               64ULL << 20,       "zstd:level=22", 24}, // small: up to 64 MiB, zstd, 16 MiB
  // blocks
        {                              384ULL << 20,       "zstd:level=22", 21}, // medium: up to 384 MiB, zstd, 2
  // MiB blocks
        {std::numeric_limits<std::uintmax_t>::max(),       "zstd:level=22", 19}, // large:
  // over
  // 384
  // MiB,
  // zstd,
  // 512
  // KiB
  // blocks
};

// A snapshot of an archive being written, passed to create_options::on_progress.
// Only public information: the writer's internal counters are not visible to
// callers, so progress is the archive file's size so far.
struct create_progress {
	std::uint64_t bytes_written = 0;      // size of the archive file being
	                                      // written so far
	std::chrono::milliseconds elapsed{0}; // time since the write began
	bool final = false; // true for the last call, after the writer has
	                    // finished
};

struct create_options {
	std::string compression{kDefaultCompression};    // data blocks
	unsigned block_size_bits{kDefaultBlockSizeBits}; // block size as a power
	                                                 // of two (20 = 1 MiB)
	// Messages from the archive writer (dwarfs's own log), one per line.
	// Null: silent.
	std::ostream* log = nullptr;
	// Called about every progress_interval while writing, and once more
	// when done (create_progress::final).
	std::function<void(const create_progress&)> on_progress;
	std::chrono::milliseconds progress_interval{2000};
	// Every inode gets this time (Unix seconds), as mkdwarfs --set-time.
	// Empty: the files' own times.
	std::optional<std::uint64_t> timestamp{};
};

// The options for archiving a directory or a mounted view: the size tier's
// compression and block size, unless the caller set its own (then that setting
// is kept). Used by new archives and by revisions.
[[nodiscard]] create_options profile_for(const std::filesystem::path& source,
                                         const create_options& options);

enum class create_error {
	source_missing, // the source is not an existing directory (or nothing
	                // is mounted there)
	tool_failed,    // the writer failed, e.g. an unknown compression option
	                // (see the diagnostic stream)
	io,             // the output could not be written or renamed
	unsupported_platform, // needs the dwarfs writer, which this build does
	                      // not include
	already_exists        // the output file exists; nothing was written
};

// Builds an archive of the host directory `source_dir`, in-process with the
// dwarfs writer (no mkdwarfs binary). It writes to `<output>.tmp` and renames
// it to `output` on success, so a failed run never leaves a partial archive at
// `output`.
[[nodiscard]] std::expected<void, create_error> create_archive(
        const std::filesystem::path& source_dir,
        const std::filesystem::path& output, const create_options& options = {});

} // namespace rwz
