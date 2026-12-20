#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace rwz::archive {

inline constexpr std::size_t kSha256BlockSize = 64;

// SHA-256 (FIPS 180-4), fed in pieces. Call finish() once, after the last
// update().
class sha256_hasher {
public:
	void update(std::string_view data);
	// The digest as 64 lowercase hex digits.
	[[nodiscard]] std::string finish();

private:
	void process_block(const std::uint8_t* block);

	std::array<std::uint32_t, 8> state_{0x6a09e667U,
	                                    0xbb67ae85U,
	                                    0x3c6ef372U,
	                                    0xa54ff53aU,
	                                    0x510e527fU,
	                                    0x9b05688cU,
	                                    0x1f83d9abU,
	                                    0x5be0cd19U};
	std::array<std::uint8_t, kSha256BlockSize> buffer_{};
	std::size_t buffered_      = 0;
	std::uint64_t total_bytes_ = 0;
};

} // namespace rwz::archive
