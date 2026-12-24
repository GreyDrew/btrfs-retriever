#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "core/image/image.h"

namespace bfr::metadata {

using Uuid = std::array<std::uint8_t, 16>;

// One of the four root pointers sets the superblock keeps from recent
// transactions (btrfs_root_backup). They name older roots whose blocks may still
// be intact on disk, which is where a recently deleted file's metadata survives.
struct BackupRoot {
    std::uint64_t tree_root = 0;
    std::uint64_t tree_root_gen = 0;
    std::uint64_t chunk_root = 0;
    std::uint64_t chunk_root_gen = 0;
    std::uint64_t extent_root = 0;
    std::uint64_t extent_root_gen = 0;
    std::uint64_t fs_root = 0;
    std::uint64_t fs_root_gen = 0;
    std::uint64_t dev_root = 0;
    std::uint64_t dev_root_gen = 0;
    std::uint64_t csum_root = 0;
    std::uint64_t csum_root_gen = 0;
    std::uint8_t tree_root_level = 0;
    std::uint8_t chunk_root_level = 0;
    std::uint8_t extent_root_level = 0;
    std::uint8_t fs_root_level = 0;
    std::uint8_t dev_root_level = 0;
    std::uint8_t csum_root_level = 0;
};

// The fields of a btrfs superblock that the rest of the engine depends on.
struct Superblock {
    Uuid fsid{};
    Uuid metadata_uuid{};            // meaningful only when has_metadata_uuid
    bool has_metadata_uuid = false;
    std::uint64_t bytenr = 0;        // where this copy says it lives
    std::uint64_t flags = 0;
    std::uint64_t generation = 0;
    std::uint64_t root = 0;          // logical address of the root tree root
    std::uint64_t chunk_root = 0;    // logical address of the chunk tree root
    std::uint64_t log_root = 0;
    std::uint64_t total_bytes = 0;
    std::uint64_t bytes_used = 0;
    std::uint64_t root_dir_objectid = 0;
    std::uint64_t num_devices = 0;
    std::uint32_t sectorsize = 0;
    std::uint32_t nodesize = 0;
    std::uint32_t stripesize = 0;
    std::uint64_t chunk_root_generation = 0;
    std::uint64_t compat_flags = 0;
    std::uint64_t compat_ro_flags = 0;
    std::uint64_t incompat_flags = 0;
    std::uint16_t csum_type = 0;
    std::uint8_t root_level = 0;
    std::uint8_t chunk_root_level = 0;
    std::uint8_t log_root_level = 0;
    std::uint64_t device_id = 0;     // devid of this device, from the embedded dev_item
    std::string label;
    std::vector<std::uint8_t> sys_chunk_array;
    // Non-empty slots only (tree_root != 0), newest tree_root_gen first.
    std::vector<BackupRoot> backup_roots;

    // The fsid that tree node headers carry: metadata_uuid when the filesystem
    // was changed with btrfstune -m, otherwise the fsid.
    const Uuid& node_fsid() const { return has_metadata_uuid ? metadata_uuid : fsid; }
};

enum class RejectReason {
    none,
    short_read,
    bad_magic,
    bad_csum,
    unsupported_csum,
    bytenr_mismatch,
    sectorsize_invalid,
    nodesize_invalid,
    geometry_inconsistent,
    missing_root,
    sys_chunk_array_invalid,
};

const char* reason_name(RejectReason reason);

// The verdict on one probed offset. A rejected copy is a result, not an absence:
// the reason is kept so a stale offset list or a damaged copy is visible.
struct CopyCheck {
    std::uint64_t offset = 0;
    bool valid = false;
    RejectReason reason = RejectReason::short_read;
    std::string detail;
    Superblock superblock;  // filled when valid
};

// Outcome of examining every copy. The engine follows the btrfs rule: the valid
// copy with the highest generation wins, and on a tie the lowest offset (the
// primary) wins. Disagreement is reported, never resolved silently.
struct Selection {
    std::vector<CopyCheck> copies;
    bool has_selection = false;
    std::uint64_t selected_offset = 0;
    Superblock selected;
    bool fsid_consistent = true;
    std::vector<std::uint64_t> conflicting_offsets;  // valid copies with another fsid
    std::vector<std::uint64_t> stale_offsets;        // valid copies with an older generation
};

// Offsets of the three standard copies that fit inside an image of this size.
std::vector<std::uint64_t> default_offsets(std::uint64_t image_size);

// Pure parse of one 4096-byte copy. `offset` is where the bytes were read from.
CopyCheck parse_superblock(const std::uint8_t* bytes, std::size_t size, std::uint64_t offset);

CopyCheck read_superblock(const image::Image& image, std::uint64_t offset);

// Probes `offsets`, or the default offsets when empty.
Selection scan_superblocks(const image::Image& image,
                           const std::vector<std::uint64_t>& offsets = {});

Selection select_copies(std::vector<CopyCheck> copies);

// Incompat feature bits this build cannot honour, as readable names. Empty when
// every set bit is supported. Unknown bits are reported as "unknown(0x...)": the
// tool does not guess at a feature it has never heard of.
std::vector<std::string> unsupported_incompat_flags(std::uint64_t incompat_flags);

std::string uuid_to_string(const Uuid& uuid);

}  // namespace bfr::metadata
