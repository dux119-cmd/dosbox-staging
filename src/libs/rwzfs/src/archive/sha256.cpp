#include "rwzfs/archive/sha256.h"

#include <algorithm>
#include <cstring>

namespace rwz::archive {
namespace {

constexpr std::size_t kLengthFieldSize = 8;
constexpr std::size_t kRoundCount      = 64;

// The first 32 bits of the fractional parts of the cube roots of the first 64
// primes (FIPS 180-4, 4.2.2).
constexpr std::array<std::uint32_t, kRoundCount> kRoundConstants = {
        0x428a2f98U, 0x71374491U, 0xb5c0fbcfU, 0xe9b5dba5U, 0x3956c25bU,
        0x59f111f1U, 0x923f82a4U, 0xab1c5ed5U, 0xd807aa98U, 0x12835b01U,
        0x243185beU, 0x550c7dc3U, 0x72be5d74U, 0x80deb1feU, 0x9bdc06a7U,
        0xc19bf174U, 0xe49b69c1U, 0xefbe4786U, 0x0fc19dc6U, 0x240ca1ccU,
        0x2de92c6fU, 0x4a7484aaU, 0x5cb0a9dcU, 0x76f988daU, 0x983e5152U,
        0xa831c66dU, 0xb00327c8U, 0xbf597fc7U, 0xc6e00bf3U, 0xd5a79147U,
        0x06ca6351U, 0x14292967U, 0x27b70a85U, 0x2e1b2138U, 0x4d2c6dfcU,
        0x53380d13U, 0x650a7354U, 0x766a0abbU, 0x81c2c92eU, 0x92722c85U,
        0xa2bfe8a1U, 0xa81a664bU, 0xc24b8b70U, 0xc76c51a3U, 0xd192e819U,
        0xd6990624U, 0xf40e3585U, 0x106aa070U, 0x19a4c116U, 0x1e376c08U,
        0x2748774cU, 0x34b0bcb5U, 0x391c0cb3U, 0x4ed8aa4aU, 0x5b9cca4fU,
        0x682e6ff3U, 0x748f82eeU, 0x78a5636fU, 0x84c87814U, 0x8cc70208U,
        0x90befffaU, 0xa4506cebU, 0xbef9a3f7U, 0xc67178f2U};

constexpr std::uint32_t rotate_right(std::uint32_t value, unsigned bits)
{
	return (value >> bits) | (value << (32U - bits));
}

constexpr std::uint32_t load_big_endian(const std::uint8_t* p)
{
	return (static_cast<std::uint32_t>(p[0]) << 24) |
	       (static_cast<std::uint32_t>(p[1]) << 16) |
	       (static_cast<std::uint32_t>(p[2]) << 8) |
	       static_cast<std::uint32_t>(p[3]);
}

} // namespace

void sha256_hasher::process_block(const std::uint8_t* block)
{
	// The rotation and shift amounts are those of FIPS 180-4, 4.1.2.
	std::array<std::uint32_t, kRoundCount> w{};
	for (std::size_t i = 0; i < 16; ++i) {
		w[i] = load_big_endian(block + 4 * i);
	}
	for (std::size_t i = 16; i < kRoundCount; ++i) {
		const auto s0 = rotate_right(w[i - 15], 7) ^
		                rotate_right(w[i - 15], 18) ^ (w[i - 15] >> 3);
		const auto s1 = rotate_right(w[i - 2], 17) ^
		                rotate_right(w[i - 2], 19) ^ (w[i - 2] >> 10);
		w[i]          = w[i - 16] + s0 + w[i - 7] + s1;
	}

	auto v = state_;
	for (std::size_t i = 0; i < kRoundCount; ++i) {
		const auto big_s1 = rotate_right(v[4], 6) ^ rotate_right(v[4], 11) ^
		                    rotate_right(v[4], 25);
		const auto choice = (v[4] & v[5]) ^ (~v[4] & v[6]);
		const auto t1 = v[7] + big_s1 + choice + kRoundConstants[i] + w[i];
		const auto big_s0 = rotate_right(v[0], 2) ^ rotate_right(v[0], 13) ^
		                    rotate_right(v[0], 22);
		const auto majority = (v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]);
		const auto t2 = big_s0 + majority;
		v[7]          = v[6];
		v[6]          = v[5];
		v[5]          = v[4];
		v[4]          = v[3] + t1;
		v[3]          = v[2];
		v[2]          = v[1];
		v[1]          = v[0];
		v[0]          = t1 + t2;
	}
	for (std::size_t i = 0; i < state_.size(); ++i) {
		state_[i] += v[i];
	}
}

void sha256_hasher::update(std::string_view data)
{
	total_bytes_ += data.size();
	const auto* input = reinterpret_cast<const std::uint8_t*>(data.data());
	std::size_t remaining = data.size();
	while (remaining > 0) {
		const auto take = std::min(remaining, kSha256BlockSize - buffered_);
		std::memcpy(buffer_.data() + buffered_, input, take);
		buffered_ += take;
		input += take;
		remaining -= take;
		if (buffered_ == kSha256BlockSize) {
			process_block(buffer_.data());
			buffered_ = 0;
		}
	}
}

std::string sha256_hasher::finish()
{
	// The length is of the message alone, so it is taken before the padding.
	const std::uint64_t bit_length = total_bytes_ * 8;

	const char pad_start = static_cast<char>(0x80);
	update(std::string_view(&pad_start, 1));
	const char zero = '\0';
	while (buffered_ != kSha256BlockSize - kLengthFieldSize) {
		update(std::string_view(&zero, 1));
	}

	std::array<char, kLengthFieldSize> length{};
	for (std::size_t i = 0; i < kLengthFieldSize; ++i) {
		length[i] = static_cast<char>(
		        (bit_length >> (8 * (kLengthFieldSize - 1 - i))) & 0xffU);
	}
	update(std::string_view(length.data(), length.size()));

	static constexpr char kHexDigits[] = "0123456789abcdef";
	std::string hex;
	hex.reserve(2 * state_.size() * 4);
	for (const auto word : state_) {
		for (int shift = 24; shift >= 0; shift -= 8) {
			const auto byte = (word >> shift) & 0xffU;
			hex.push_back(kHexDigits[byte >> 4]);
			hex.push_back(kHexDigits[byte & 0xfU]);
		}
	}
	return hex;
}

} // namespace rwz::archive
