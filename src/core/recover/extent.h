#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace bfr::recover {

// One EXTENT_DATA item: which bytes of a file live where.
struct FileExtent {
    std::uint64_t file_offset = 0;   // key offset
    std::uint64_t generation = 0;
    std::uint64_t ram_bytes = 0;     // decompressed size of the whole extent
    std::uint8_t compression = 0;    // 0 none, 1 zlib, 2 lzo, 3 zstd
    std::uint8_t type = 0;           // 0 inline, 1 regular, 2 prealloc
    std::uint64_t disk_bytenr = 0;   // logical address; 0 = a hole
    std::uint64_t disk_num_bytes = 0;
    std::uint64_t offset = 0;        // start inside the decompressed extent
    std::uint64_t num_bytes = 0;     // file bytes this item covers
    std::vector<std::uint8_t> inline_data;  // inline extents only (still compressed if compression != 0)

    std::uint64_t file_end() const { return file_offset + num_bytes; }
};

bool operator==(const FileExtent& a, const FileExtent& b);

// Decodes the item data. False, with a reason, for a short or implausible item
// or an encrypted/other-encoded one.
bool decode_file_extent(std::uint64_t file_offset, const std::uint8_t* data, std::size_t size,
                        FileExtent* out, std::string* detail);

// True when this build can decode that compression (zlib/zstd/LZO libraries are
// optional at build time).
bool compression_supported(std::uint8_t compression);
const char* compression_name(std::uint8_t compression);

// Decompresses one extent's on-disk bytes to exactly `out_len` bytes.
// `sectorsize` matters for LZO, whose segments do not cross sector boundaries.
// Never guesses: a failure or a short result is an error.
bool decompress(std::uint8_t compression, const std::uint8_t* in, std::size_t in_len,
                std::size_t out_len, std::uint32_t sectorsize, std::vector<std::uint8_t>* out,
                std::string* error);

}  // namespace bfr::recover
