#pragma once

#include "rwzfs/expected.h"
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <iosfwd>
#include <limits>
#include <optional>
#include <string>

namespace rwz {

// The archive settings (see docs/archive_creation.md). The defaults below apply
// when the caller does not choose: the size tier (kSizeTiers) then sets the
// compression, block size and lookback, and the rest is the mkdwarfs -l9 preset.
inline constexpr const char* kDefaultCompression = "zstd:level=22"; // larger
                                                                    // archives
inline constexpr unsigned kDefaultBlockSizeBits = 20; // 1 MiB (larger archives)
// The segmenter window defaults (mkdwarfs -W6 -w2). The size tier replaces them
// unless the caller set its own.
inline constexpr unsigned kDefaultWindowSize = 6;
inline constexpr unsigned kDefaultWindowStep = 2;

// The size tiers of a directory (or a mounted view): the first tier whose bound
// the tree is no bigger than. The settings are the same for every tier, except
// the compression, the block size, the lookback, and the .wav categorizer,
// which applies to any tier that has .wav files.
struct size_tier {
	// Up to this many bytes (inclusive) the tier applies.
	std::uintmax_t max_bytes;
	// The block compressor (dwarfs's syntax: the name, then its options).
	const char* compression;
	// The block size as a power of two: 25 = 32 MiB.
	unsigned block_size_bits;
	// The maximum number of previous blocks a block may refer to
	// (--max-lookback-blocks).
	unsigned max_lookback_blocks;
	// The segmenter window size as a power of two (--window-size).
	unsigned window_size;
	// The segmenter window step as a power of two (--window-step).
	unsigned window_step;
};

inline constexpr size_tier kSizeTiers[] = {
        // Tiny: up to 64 MiB, lzma, 16 MiB blocks, 1 lookback block, window 12,
        // step 1.
        {                               64ULL << 20, "lzma:level=9:mf=bt4", 24,  1, 12, 1},
        // Small: up to 256 MiB, zstd, 8 MiB blocks, 2 lookback blocks, window
        // 6, step 2.
        {                              256ULL << 20,       "zstd:level=22", 23,  2,  6, 2},
        // Medium: up to 384 MiB, zstd, 4 MiB blocks, 8 lookback blocks, window
        // 6, step 2.
        {                              384ULL << 20,       "zstd:level=22", 22,  8,  6, 2},
        // Large: beyond 384 MiB, zstd, 2 MiB blocks, 12 lookback blocks, window
        // 6, step 2.
        {std::numeric_limits<std::uintmax_t>::max(),       "zstd:level=22", 21, 12,  6, 2},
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

// The longest archive label, in bytes (the superblock's field, less its null).
inline constexpr std::size_t kMaxLabelLength = 63;
// The UUID of an archive that has none, and the default: the nil UUID.
inline constexpr const char* kNilUuid = "nil";

struct create_options {
	std::string compression{kDefaultCompression}; // data blocks
	// Messages from the archive writer (dwarfs's own log), one per line.
	// Null: silent.
	std::ostream* log = nullptr;
	// Called about every progress_interval while writing, and once more
	// when done (create_progress::final).
	std::function<void(const create_progress&)> on_progress;
	std::chrono::milliseconds progress_interval{2500};
	// Every inode gets this time (Unix seconds), as mkdwarfs --set-time.
	// Empty: the files' own times.
	std::optional<std::uint64_t> timestamp{};
	// The archive's label, at most kMaxLabelLength bytes with no null
	// bytes. Empty: no label.
	std::string fs_label{};
	// The archive's UUID: its canonical form, or "random" for a new one.
	// Unset: the nil UUID (kNilUuid).
	std::optional<std::string> uuid{};
	// Overwrite an existing archive of the same name. Without it, an
	// existing archive is an error (create_error::already_exists).
	bool force = false;
	// The block size as a power of two (20 = 1 MiB). The default lets the
	// size tier decide.
	unsigned block_size_bits{kDefaultBlockSizeBits};
	// The lookback (--max-lookback-blocks). 0, the default, lets the size
	// tier decide.
	unsigned max_lookback_blocks{0};
	// The segmenter window size and step (--window-size, --window-step).
	// The defaults let the size tier decide.
	unsigned window_size{kDefaultWindowSize};
	unsigned window_step{kDefaultWindowStep};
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
[[nodiscard]] rwz::expected<void, create_error> create_archive(
        const std::filesystem::path& source_dir,
        const std::filesystem::path& output, const create_options& options = {});

} // namespace rwz
