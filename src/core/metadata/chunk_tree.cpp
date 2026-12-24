#include "core/metadata/chunk_tree.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>

#include "core/metadata/ondisk.h"
#include "core/metadata/tree_walk.h"
#include "core/util/endian.h"

namespace bfr::metadata {
namespace {

using util::le16;
using util::le32;
using util::le64;
namespace ck = ondisk::chunk;

constexpr std::uint64_t kMaxChunkLength = 1ULL << 40;  // 1 TiB: a sanity bound, not a btrfs limit
constexpr std::uint16_t kMaxStripes = 16;

std::size_t expected_stripes(ChunkProfile profile) {
    switch (profile) {
        case ChunkProfile::Single: return 1;
        case ChunkProfile::Dup: return 2;
        default: return 0;  // other profiles are not mapped by this build
    }
}

// False when `type` names more than one profile, which no filesystem writes.
bool profile_from_type(std::uint64_t type, ChunkProfile* out) {
    const std::uint64_t bits = type & ondisk::kBgProfileMask;
    if (bits != 0 && (bits & (bits - 1)) != 0) return false;
    switch (bits) {
        case 0: *out = ChunkProfile::Single; return true;
        case ondisk::kBgDup: *out = ChunkProfile::Dup; return true;
        case ondisk::kBgRaid0: *out = ChunkProfile::Raid0; return true;
        case ondisk::kBgRaid1: *out = ChunkProfile::Raid1; return true;
        case ondisk::kBgRaid1C3: *out = ChunkProfile::Raid1C3; return true;
        case ondisk::kBgRaid1C4: *out = ChunkProfile::Raid1C4; return true;
        case ondisk::kBgRaid5: *out = ChunkProfile::Raid5; return true;
        case ondisk::kBgRaid6: *out = ChunkProfile::Raid6; return true;
        case ondisk::kBgRaid10: *out = ChunkProfile::Raid10; return true;
        default: return false;
    }
}

std::uint64_t end_of(std::uint64_t start, std::uint64_t length) {
    return start > std::numeric_limits<std::uint64_t>::max() - length
               ? std::numeric_limits<std::uint64_t>::max()
               : start + length;
}

}  // namespace

const char* ToString(ChunkProfile profile) {
    switch (profile) {
        case ChunkProfile::Single: return "single";
        case ChunkProfile::Dup: return "dup";
        case ChunkProfile::Raid0: return "RAID0";
        case ChunkProfile::Raid1: return "RAID1";
        case ChunkProfile::Raid1C3: return "RAID1C3";
        case ChunkProfile::Raid1C4: return "RAID1C4";
        case ChunkProfile::Raid5: return "RAID5";
        case ChunkProfile::Raid6: return "RAID6";
        case ChunkProfile::Raid10: return "RAID10";
    }
    return "unknown";
}

bool IsSupportedProfile(ChunkProfile profile) {
    return profile == ChunkProfile::Single || profile == ChunkProfile::Dup;
}

bool Chunk::IsData() const { return (type & ondisk::kBgData) != 0; }
bool Chunk::IsMetadata() const { return (type & ondisk::kBgMetadata) != 0; }
bool Chunk::IsSystem() const { return (type & ondisk::kBgSystem) != 0; }

// ---- ChunkMap -----------------------------------------------------------------

bool ChunkMap::add(const Chunk& chunk, std::string& reason) {
    const std::uint64_t chunk_end = end_of(chunk.logical, chunk.length);
    auto position = std::lower_bound(
        chunks_.begin(), chunks_.end(), chunk.logical,
        [](const Chunk& existing, std::uint64_t logical) { return existing.logical < logical; });

    if (position != chunks_.end() && position->logical < chunk_end) {
        reason = "chunk range overlaps the chunk at " + std::to_string(position->logical);
        return false;
    }
    if (position != chunks_.begin()) {
        const Chunk& before = *(position - 1);
        if (end_of(before.logical, before.length) > chunk.logical) {
            reason = "chunk range overlaps the chunk at " + std::to_string(before.logical);
            return false;
        }
    }
    chunks_.insert(position, chunk);
    return true;
}

void ChunkMap::add_unsupported(std::uint64_t logical, std::uint64_t length) {
    unsupported_.push_back({logical, length});
}

const Chunk* ChunkMap::find(std::uint64_t logical) const {
    auto it = std::upper_bound(
        chunks_.begin(), chunks_.end(), logical,
        [](std::uint64_t value, const Chunk& chunk) { return value < chunk.logical; });
    if (it == chunks_.begin()) return nullptr;
    --it;
    return logical < end_of(it->logical, it->length) ? &*it : nullptr;
}

bool ChunkMap::locate(std::uint64_t logical, std::uint64_t length,
                      std::vector<std::uint64_t>* physical_copies) const {
    if (length == 0) return false;
    const Chunk* chunk = find(logical);
    if (chunk == nullptr) return false;
    if (end_of(logical, length) > end_of(chunk->logical, chunk->length)) return false;

    const std::uint64_t within = logical - chunk->logical;
    physical_copies->clear();
    for (const Stripe& stripe : chunk->stripes) {
        physical_copies->push_back(stripe.physical_offset + within);
    }
    return !physical_copies->empty();
}

RangeMap ChunkMap::map_range(std::uint64_t logical, std::uint64_t length) const {
    RangeMap result;
    if (length == 0) return result;
    const std::uint64_t range_end = end_of(logical, length);

    auto count_unsupported = [&](std::uint64_t from, std::uint64_t to) {
        std::uint64_t bytes = 0;
        for (const Range& range : unsupported_) {
            const std::uint64_t lo = std::max(from, range.logical);
            const std::uint64_t hi = std::min(to, end_of(range.logical, range.length));
            if (lo < hi) bytes += hi - lo;
        }
        return std::min(bytes, to - from);
    };
    auto account_gap = [&](std::uint64_t from, std::uint64_t to) {
        if (from >= to) return;
        const std::uint64_t unsupported = count_unsupported(from, to);
        result.unsupported_bytes += unsupported;
        result.uncovered_bytes += (to - from) - unsupported;
    };

    std::uint64_t cursor = logical;
    auto it = std::upper_bound(
        chunks_.begin(), chunks_.end(), logical,
        [](std::uint64_t value, const Chunk& chunk) { return value < chunk.logical; });
    if (it != chunks_.begin()) --it;

    for (; it != chunks_.end() && cursor < range_end; ++it) {
        const std::uint64_t chunk_end = end_of(it->logical, it->length);
        if (chunk_end <= cursor) continue;
        if (it->logical >= range_end) break;
        if (it->logical > cursor) {
            account_gap(cursor, it->logical);
            cursor = it->logical;
        }

        const std::uint64_t take_end = std::min(range_end, chunk_end);
        MappingSegment segment;
        segment.chunk_logical = it->logical;
        segment.offset_in_chunk = cursor - it->logical;
        segment.length = take_end - cursor;
        segment.device_id = it->stripes.front().device_id;
        segment.physical = it->stripes.front().physical_offset + segment.offset_in_chunk;
        for (std::size_t i = 1; i < it->stripes.size(); ++i) {
            segment.alternate_physical.push_back(it->stripes[i].physical_offset +
                                                 segment.offset_in_chunk);
        }
        result.segments.push_back(std::move(segment));
        cursor = take_end;
    }
    account_gap(cursor, range_end);

    if (result.segments.empty()) {
        result.status = result.unsupported_bytes == length ? MapStatus::UnsupportedProfile
                                                           : MapStatus::Uncovered;
    } else if (result.uncovered_bytes == 0 && result.unsupported_bytes == 0) {
        result.status = MapStatus::Mapped;
    } else {
        result.status = MapStatus::Partial;
    }
    return result;
}

// ---- Decoding ------------------------------------------------------------------------

bool decode_chunk(const std::uint8_t* data, std::size_t size, std::uint64_t logical, Chunk* out,
                  std::string* detail) {
    if (size < ondisk::kChunkHeaderSize) {
        *detail = "chunk item shorter than its fixed part";
        return false;
    }

    Chunk chunk;
    chunk.logical = logical;
    chunk.length = le64(data + ck::length);
    chunk.stripe_length = le64(data + ck::stripe_len);
    chunk.type = le64(data + ck::type);
    if (!profile_from_type(chunk.type, &chunk.profile)) {
        *detail = "chunk type 0x" + [&] {
            char buffer[24];
            std::snprintf(buffer, sizeof buffer, "%llx", static_cast<unsigned long long>(chunk.type));
            return std::string(buffer);
        }() + " names more than one profile";
        return false;
    }

    const std::uint16_t num_stripes = le16(data + ck::num_stripes);
    if (num_stripes == 0 || num_stripes > kMaxStripes) {
        *detail = "implausible stripe count " + std::to_string(num_stripes);
        return false;
    }
    if (size < ondisk::kChunkHeaderSize + static_cast<std::size_t>(num_stripes) * ondisk::kStripeSize) {
        *detail = "chunk item is truncated inside its stripe array";
        return false;
    }

    chunk.stripes.reserve(num_stripes);
    for (std::uint16_t i = 0; i < num_stripes; ++i) {
        const std::uint8_t* s = data + ck::stripes + static_cast<std::size_t>(i) * ondisk::kStripeSize;
        Stripe stripe;
        stripe.device_id = le64(s);
        stripe.physical_offset = le64(s + 8);
        std::memcpy(stripe.device_uuid.data(), s + 16, 16);
        chunk.stripes.push_back(stripe);
    }

    *out = std::move(chunk);
    return true;
}

std::string validate_chunk(const Chunk& chunk, const ChunkGeometry& geometry) {
    if (chunk.length == 0 || chunk.length > kMaxChunkLength) {
        return "chunk length " + std::to_string(chunk.length) + " is outside the supported bounds";
    }
    if (geometry.sectorsize == 0 || chunk.length % geometry.sectorsize != 0) {
        return "chunk length is not a multiple of the sector size";
    }
    if (chunk.stripe_length == 0) return "stripe length is zero";
    if (end_of(chunk.logical, chunk.length) == std::numeric_limits<std::uint64_t>::max()) {
        return "chunk range wraps the address space";
    }
    if (chunk.IsSupported() && chunk.stripes.size() != expected_stripes(chunk.profile)) {
        return std::string(ToString(chunk.profile)) + " chunk has " +
               std::to_string(chunk.stripes.size()) + " stripe(s)";
    }

    const std::uint64_t device = chunk.stripes.front().device_id;
    for (const Stripe& stripe : chunk.stripes) {
        if (stripe.device_id != device ||
            (geometry.device_id != 0 && stripe.device_id != geometry.device_id)) {
            return "chunk uses more than one device (or another device than this image): "
                   "multi-device filesystems are not supported";
        }
        if (stripe.physical_offset % geometry.sectorsize != 0) {
            return "stripe offset is not sector aligned";
        }
    }
    if (chunk.stripes.size() == 2 &&
        chunk.stripes[0].physical_offset == chunk.stripes[1].physical_offset) {
        return "both stripes of a DUP chunk point at the same place";
    }
    return {};
}

bool parse_sys_chunk_array(const std::vector<std::uint8_t>& array, std::vector<Chunk>* out,
                           std::string* detail) {
    out->clear();
    std::size_t cursor = 0;
    while (cursor < array.size()) {
        if (array.size() - cursor < ondisk::kKeySize + ondisk::kChunkHeaderSize) {
            *detail = "sys_chunk_array ends inside an entry";
            return false;
        }
        const std::uint8_t* key = array.data() + cursor;
        if (key[8] != ondisk::kChunkItemKey) {
            *detail = "sys_chunk_array holds a key that is not a chunk item";
            return false;
        }
        const std::uint64_t logical = le64(key + 9);
        cursor += ondisk::kKeySize;

        const std::uint16_t stripes = le16(array.data() + cursor + ck::num_stripes);
        const std::size_t item_size = ondisk::kChunkHeaderSize + stripes * ondisk::kStripeSize;
        if (array.size() - cursor < item_size) {
            *detail = "sys_chunk_array ends inside a chunk item";
            return false;
        }
        Chunk chunk;
        if (!decode_chunk(array.data() + cursor, item_size, logical, &chunk, detail)) return false;
        out->push_back(std::move(chunk));
        cursor += item_size;
    }
    return true;
}

// ---- Reading the chunk tree ------------------------------------------------------------

bool read_chunk_tree(const image::Image& image, const Superblock& superblock, ChunkTreeResult& out,
                     std::string& error) {
    out = ChunkTreeResult{};
    const ChunkGeometry geometry{superblock.sectorsize, superblock.device_id};

    std::vector<Chunk> bootstrap;
    if (!parse_sys_chunk_array(superblock.sys_chunk_array, &bootstrap, &error)) return false;
    if (bootstrap.empty()) {
        error = "the superblock carries no bootstrap chunks, so the chunk tree cannot be located";
        return false;
    }

    ChunkMap bootstrap_map;
    for (const Chunk& chunk : bootstrap) {
        if (!chunk.IsSupported()) {
            error = std::string("a system chunk uses the ") + ToString(chunk.profile) +
                    " profile, which is not supported";
            return false;
        }
        const std::string problem = validate_chunk(chunk, geometry);
        if (!problem.empty()) {
            error = "bootstrap chunk at " + std::to_string(chunk.logical) + ": " + problem;
            return false;
        }
        std::string reason;
        if (!bootstrap_map.add(chunk, reason)) {
            error = "bootstrap chunk at " + std::to_string(chunk.logical) + ": " + reason;
            return false;
        }
    }

    WalkOptions options;
    options.nodesize = superblock.nodesize;
    options.fsid = superblock.node_fsid();
    options.skip_damaged = true;

    std::vector<Chunk> found;
    TreeWalker walker(image, bootstrap_map);
    WalkStats stats;
    const bool walked = walker.Run(
        RootNode{superblock.chunk_root, superblock.chunk_root_level}, options,
        [&](const TreeItem& item, std::string&) {
            if (item.key.type != ondisk::kChunkItemKey ||
                item.key.object_id != ondisk::kFirstChunkTreeObjectid) {
                return true;
            }
            Chunk chunk;
            std::string detail;
            if (!decode_chunk(item.data.data(), item.data.size(), item.key.offset, &chunk, &detail)) {
                out.rejected.push_back({item.key.offset, detail});
                return true;
            }
            found.push_back(std::move(chunk));
            return true;
        },
        nullptr, &stats, error);
    if (!walked) return false;

    for (const DamagedNode& node : stats.damaged) {
        out.damaged_nodes.push_back("chunk tree node " + std::to_string(node.lba) + ": " + node.reason);
    }
    if (stats.damaged.size() >= 1 && stats.nodes == 0) {
        error = "the chunk tree root is unreadable: " + stats.damaged.front().reason;
        return false;
    }

    // Bootstrap chunks first, then the tree's chunks. A chunk that appears in both
    // must agree; a disagreement is reported and the bootstrap copy is kept.
    for (const Chunk& chunk : bootstrap) {
        std::string reason;
        out.map.add(chunk, reason);
    }
    for (const Chunk& chunk : found) {
        if (!chunk.IsSupported()) {
            const std::string problem = validate_chunk(chunk, geometry);
            out.unsupported.push_back(
                {chunk.logical, std::string(ToString(chunk.profile)) + " profile is not supported" +
                                    (problem.empty() ? "" : "; " + problem)});
            out.map.add_unsupported(chunk.logical, chunk.length);
            continue;
        }
        const std::string problem = validate_chunk(chunk, geometry);
        if (!problem.empty()) {
            out.rejected.push_back({chunk.logical, problem});
            continue;
        }
        const bool duplicate = std::any_of(bootstrap.begin(), bootstrap.end(), [&](const Chunk& b) {
            return b.logical == chunk.logical;
        });
        if (duplicate) continue;  // the bootstrap copy is already in the map
        std::string reason;
        if (!out.map.add(chunk, reason)) out.rejected.push_back({chunk.logical, reason});
    }

    out.complete = out.damaged_nodes.empty() && !stats.truncated;
    return true;
}

}  // namespace bfr::metadata
