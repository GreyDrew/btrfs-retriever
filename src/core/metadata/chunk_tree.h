#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/image/image.h"
#include "core/metadata/superblock.h"

namespace bfr::metadata {

enum class ChunkProfile : std::uint8_t {
    Single = 0,
    Dup,
    Raid0,
    Raid1,
    Raid1C3,
    Raid1C4,
    Raid5,
    Raid6,
    Raid10,
};

// Report spelling: lowercase for single/dup, uppercase RAID names.
const char* ToString(ChunkProfile profile);

// Supported by this build: single and DUP, on one device. Every other profile
// needs more than one device to exist at all. A chunk with such a profile is a
// valid chunk whose mapping this build does not implement, and it is reported as
// unsupported rather than mapped by assumption.
bool IsSupportedProfile(ChunkProfile profile);

struct Stripe {
    std::uint64_t device_id = 0;
    std::uint64_t physical_offset = 0;  // offset within that device
    Uuid device_uuid{};
};

struct Chunk {
    std::uint64_t logical = 0;
    std::uint64_t length = 0;
    std::uint64_t stripe_length = 0;
    std::uint64_t type = 0;  // raw block group flags
    ChunkProfile profile = ChunkProfile::Single;
    std::vector<Stripe> stripes;

    bool IsSupported() const { return IsSupportedProfile(profile); }
    bool IsData() const;
    bool IsMetadata() const;
    bool IsSystem() const;
};

struct ChunkRejection {
    std::uint64_t logical = 0;
    std::string detail;
};

struct MappingSegment {
    std::uint64_t chunk_logical = 0;
    std::uint64_t offset_in_chunk = 0;
    std::uint64_t length = 0;
    std::uint64_t device_id = 0;
    // Stripe 0 is the representative read. For DUP the second copy is offered as
    // an alternate for callers that want a retry path.
    std::uint64_t physical = 0;
    std::vector<std::uint64_t> alternate_physical;
};

enum class MapStatus {
    Mapped,             // every byte is in a supported chunk
    Partial,            // some bytes mapped, some uncovered or unsupported
    Uncovered,          // nothing mapped: no chunk contains this range
    UnsupportedProfile, // the range lands only in chunks this build cannot map
};

struct RangeMap {
    MapStatus status = MapStatus::Uncovered;
    std::vector<MappingSegment> segments;
    std::uint64_t uncovered_bytes = 0;
    std::uint64_t unsupported_bytes = 0;
};

// What a chunk must satisfy to be accepted into the map.
struct ChunkGeometry {
    std::uint32_t sectorsize = 4096;
    std::uint64_t device_id = 0;  // 0 = accept any single device id
};

// A validated logical -> physical map. A chunk that fails a check is rejected
// with its range and reason, never silently skipped.
class ChunkMap {
  public:
    // Adds a supported chunk. Returns false and sets `reason` when it overlaps an
    // existing chunk. Callers validate the chunk first (see validate_chunk).
    bool add(const Chunk& chunk, std::string& reason);

    // Records a valid chunk with an unsupported profile so ranges that land in it
    // are reported as such instead of as "uncovered".
    void add_unsupported(std::uint64_t logical, std::uint64_t length);

    RangeMap map_range(std::uint64_t logical, std::uint64_t length) const;

    // Resolves [logical, logical + length) inside one supported chunk to the
    // device offsets of each copy, stripe 0 first. False when the range is not
    // fully inside a single supported chunk.
    bool locate(std::uint64_t logical, std::uint64_t length,
                std::vector<std::uint64_t>* physical_copies) const;

    const std::vector<Chunk>& chunks() const { return chunks_; }  // sorted by logical
    std::size_t size() const { return chunks_.size(); }

  private:
    struct Range {
        std::uint64_t logical = 0;
        std::uint64_t length = 0;
    };
    const Chunk* find(std::uint64_t logical) const;

    std::vector<Chunk> chunks_;
    std::vector<Range> unsupported_;
};

// Decodes one btrfs_chunk item (the item data, not the key). `logical` is the
// key offset. Structural checks only: it does not know the geometry.
bool decode_chunk(const std::uint8_t* data, std::size_t size, std::uint64_t logical,
                  Chunk* out, std::string* detail);

// Geometry and single-device checks. Empty string when the chunk is acceptable.
std::string validate_chunk(const Chunk& chunk, const ChunkGeometry& geometry);

// Parses the superblock's sys_chunk_array: a run of (disk key, chunk item) pairs.
bool parse_sys_chunk_array(const std::vector<std::uint8_t>& array, std::vector<Chunk>* out,
                           std::string* detail);

struct ChunkTreeResult {
    ChunkMap map;                           // supported chunks
    std::vector<ChunkRejection> rejected;    // structurally malformed or conflicting chunks
    std::vector<ChunkRejection> unsupported; // valid chunks whose profile is not implemented
    std::vector<std::string> damaged_nodes;  // chunk tree nodes that could not be read
    bool complete = false;                   // the chunk tree was read without a damaged node
};

// Builds the chunk map: the superblock's bootstrap chunks first (they are needed
// to find the chunk tree at all), then every chunk item in the chunk tree.
// Fails when the bootstrap is unusable or the chunk tree root cannot be read.
bool read_chunk_tree(const image::Image& image, const Superblock& superblock,
                     ChunkTreeResult& out, std::string& error);

}  // namespace bfr::metadata
