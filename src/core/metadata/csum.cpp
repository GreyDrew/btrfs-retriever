#include "core/metadata/csum.h"

#include <array>

#include "core/metadata/ondisk.h"
#include "core/util/endian.h"

#if defined(__SSE4_2__)
#include <nmmintrin.h>
#include <cstring>
#endif

namespace bfr::metadata::csum {
namespace {

constexpr std::uint32_t kPoly = 0x82F63B78u;

const std::array<std::uint32_t, 256>& table() {
    static const auto t = [] {
        std::array<std::uint32_t, 256> out{};
        for (std::uint32_t i = 0; i < 256; ++i) {
            std::uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1u) ? ((c >> 1) ^ kPoly) : (c >> 1);
            out[i] = c;
        }
        return out;
    }();
    return t;
}

// Portable reference implementation. The SSE4.2 path below must agree with it.
std::uint32_t update_portable(std::uint32_t crc, const std::uint8_t* data, std::size_t len) {
    const auto& t = table();
    std::uint32_t c = ~crc;
    for (std::size_t i = 0; i < len; ++i) c = t[(c ^ data[i]) & 0xFFu] ^ (c >> 8);
    return ~c;
}

#if defined(__SSE4_2__)
std::uint32_t update_sse42(std::uint32_t crc, const std::uint8_t* data, std::size_t len) {
    std::uint64_t c = ~crc & 0xFFFFFFFFu;
    std::size_t i = 0;
    for (; i + 8 <= len; i += 8) {
        std::uint64_t v;
        std::memcpy(&v, data + i, sizeof v);
        c = _mm_crc32_u64(c, v);
    }
    std::uint32_t c32 = static_cast<std::uint32_t>(c);
    for (; i < len; ++i) c32 = _mm_crc32_u8(c32, data[i]);
    return ~c32;
}
#endif

}  // namespace

std::uint32_t update(std::uint32_t crc, const std::uint8_t* data, std::size_t len) {
#if defined(__SSE4_2__)
    return update_sse42(crc, data, len);
#else
    return update_portable(crc, data, len);
#endif
}

std::uint32_t crc32c(const std::uint8_t* data, std::size_t len) { return update(0u, data, len); }

bool block_checksum_ok(const std::uint8_t* block, std::size_t size) {
    if (size <= ondisk::kCsumFieldSize) return false;
    const std::uint32_t stored = util::le32(block + ondisk::hdr::csum);
    return stored == crc32c(block + ondisk::kCsumFieldSize, size - ondisk::kCsumFieldSize);
}

}  // namespace bfr::metadata::csum
