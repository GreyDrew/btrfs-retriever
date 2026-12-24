#pragma once

#include <cstddef>
#include <cstdint>

namespace bfr::metadata::csum {

// CRC32C (Castagnoli): reflected polynomial 0x82F63B78, initial value
// 0xFFFFFFFF, final XOR 0xFFFFFFFF. This is the checksum btrfs stores for
// superblocks and tree blocks (csum_type 0), and the standard check value is
// crc32c("123456789") == 0xE3069283.
std::uint32_t crc32c(const std::uint8_t* data, std::size_t len);

// Continues a CRC32C computation: `crc` is the value returned for the previous
// part, or 0 to start.
std::uint32_t update(std::uint32_t crc, const std::uint8_t* data, std::size_t len);

// A btrfs block (superblock or tree node) stores the checksum of bytes
// [32, size) in the first four bytes, little-endian. True when it matches.
bool block_checksum_ok(const std::uint8_t* block, std::size_t size);

}  // namespace bfr::metadata::csum
