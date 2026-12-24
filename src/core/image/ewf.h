#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <list>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace bfr::image {

// Read-only reader for Expert Witness Format version 1 images (EnCase E01, FTK
// Imager E01, also S01/L01 are NOT handled: only the "EVF" signature is).
//
// Layout used (checked against the libyal libewf format description):
//   file header, 13 bytes: "EVF\x09\x0d\x0a\xff\x00", 0x01, segment number u16, 0x0000
//   section descriptor, 76 bytes: type[16], next offset u64 (from segment start),
//       section size u64, padding[40], adler32 of the first 72 bytes
//   "volume"/"disk"/"data": chunk count u32 @4, sectors/chunk u32 @8,
//       bytes/sector u32 @12, sector count u64 @16 (u32 in older writers)
//   "table": entries u32 @0, base offset u64 @8, adler32 @20, then entry u32 each;
//       bit 31 = compressed, low 31 bits = offset from the base offset;
//       followed by an adler32 of the entry array
//   chunk: zlib stream when compressed, otherwise raw bytes plus adler32
//   segments: .E01 .. .E99, .EAA .. .EZZ (the reader follows them in order)
//
// Not supported, and refused with a message: EWF2 (Ex01), logical evidence (L01).
// Needs zlib at build time for compressed chunks; an image whose chunks are all
// stored uncompressed does not.
class EwfReader {
public:
    EwfReader();
    ~EwfReader();
    EwfReader(const EwfReader&) = delete;
    EwfReader& operator=(const EwfReader&) = delete;

    // True when `header` (at least 8 bytes) starts with an EWF signature of any
    // flavour; `kind` is set to "ewf1", "ewf2" or "lvf".
    static bool has_signature(const std::uint8_t* header, std::size_t size, std::string* kind);

    // Segment file names for the set that starts at `first` (".E01" etc.), in order,
    // stopping at the first one that does not exist.
    static std::vector<std::string> segment_paths(const std::string& first);

    bool open(const std::string& first_segment, std::string* error);

    std::uint64_t media_size() const { return media_size_; }
    std::uint64_t chunk_count() const { return chunks_.size(); }

    // Reads media bytes. Fails (never zero-fills) when a chunk is missing, cannot be
    // decompressed or fails its checksum.
    bool read(std::uint64_t offset, void* out, std::size_t len, std::string* error) const;

private:
    struct Segment {
        std::string path;
        std::FILE* handle = nullptr;   // opened on first use, closed in the destructor
    };
    struct Chunk {
        std::uint32_t segment = 0;
        std::uint64_t offset = 0;   // file offset of the stored chunk
        std::uint32_t stored = 0;   // stored size in bytes
        bool compressed = false;
    };

    bool parse_segment(std::uint32_t index, std::string* error);
    bool load_chunk(std::uint64_t index, std::vector<std::uint8_t>* out, std::string* error) const;
    bool read_file(std::uint32_t segment, std::uint64_t offset, void* out, std::size_t len,
                   std::string* error) const;

    std::vector<Segment> segments_;
    std::vector<Chunk> chunks_;
    std::uint32_t chunk_size_ = 0;
    std::uint32_t bytes_per_sector_ = 512;
    std::uint64_t volume_sectors_ = 0;
    std::uint64_t media_size_ = 0;
    bool have_volume_ = false;

    mutable std::mutex mutex_;
    mutable std::list<std::uint64_t> lru_;
    mutable std::unordered_map<std::uint64_t,
                               std::pair<std::list<std::uint64_t>::iterator, std::vector<std::uint8_t>>>
        cache_;
};

// Adler-32 as used by EWF.
std::uint32_t adler32(const std::uint8_t* data, std::size_t size, std::uint32_t seed = 1);

}  // namespace bfr::image
