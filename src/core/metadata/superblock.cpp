#include "core/metadata/superblock.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <utility>

#include "core/metadata/csum.h"
#include "core/metadata/ondisk.h"
#include "core/util/endian.h"

namespace bfr::metadata {
namespace {

using util::le16;
using util::le32;
using util::le64;
namespace sb = ondisk::sb;

bool is_power_of_two(std::uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

CopyCheck reject(CopyCheck check, RejectReason reason, std::string detail) {
    check.valid = false;
    check.reason = reason;
    check.detail = std::move(detail);
    return check;
}

struct IncompatFlag {
    std::uint64_t bit;
    const char* name;
    bool supported;
};

// Incompat feature bits from btrfs_tree.h. Supported means the engine can read
// the metadata layout the feature implies. Compression is supported because the
// engine never decompresses: file contents are produced by btrfs restore.
constexpr IncompatFlag kIncompatFlags[] = {
    {1ULL << 0, "MIXED_BACKREF", true},
    {1ULL << 1, "DEFAULT_SUBVOL", true},
    {1ULL << 2, "MIXED_GROUPS", true},
    {1ULL << 3, "COMPRESS_LZO", true},
    {1ULL << 4, "COMPRESS_ZSTD", true},
    {1ULL << 5, "BIG_METADATA", true},
    {1ULL << 6, "EXTENDED_IREF", true},
    {1ULL << 7, "RAID56", false},
    {1ULL << 8, "SKINNY_METADATA", true},
    {1ULL << 9, "NO_HOLES", true},
    {1ULL << 10, "METADATA_UUID", true},
    {1ULL << 11, "RAID1C34", true},
    {1ULL << 12, "ZONED", false},
    {1ULL << 13, "EXTENT_TREE_V2", false},
    {1ULL << 14, "RAID_STRIPE_TREE", false},
    {1ULL << 16, "SIMPLE_QUOTA", true},
};

}  // namespace

const char* reason_name(RejectReason reason) {
    switch (reason) {
        case RejectReason::none: return "ok";
        case RejectReason::short_read: return "short_read";
        case RejectReason::bad_magic: return "bad_magic";
        case RejectReason::bad_csum: return "bad_csum";
        case RejectReason::unsupported_csum: return "unsupported_csum";
        case RejectReason::bytenr_mismatch: return "bytenr_mismatch";
        case RejectReason::sectorsize_invalid: return "sectorsize_invalid";
        case RejectReason::nodesize_invalid: return "nodesize_invalid";
        case RejectReason::geometry_inconsistent: return "geometry_inconsistent";
        case RejectReason::missing_root: return "missing_root";
        case RejectReason::sys_chunk_array_invalid: return "sys_chunk_array_invalid";
    }
    return "unknown";
}

std::vector<std::uint64_t> default_offsets(std::uint64_t image_size) {
    std::vector<std::uint64_t> offsets;
    for (std::uint64_t offset : ondisk::kSuperblockOffsets) {
        if (offset <= image_size && image_size - offset >= ondisk::kSuperblockSize) {
            offsets.push_back(offset);
        }
    }
    return offsets;
}

CopyCheck parse_superblock(const std::uint8_t* bytes, std::size_t size, std::uint64_t offset) {
    CopyCheck out;
    out.offset = offset;

    if (bytes == nullptr || size < ondisk::kSuperblockSize) {
        return reject(out, RejectReason::short_read, "fewer than 4096 bytes available");
    }
    if (std::memcmp(bytes + sb::magic, ondisk::kMagic, sizeof ondisk::kMagic) != 0) {
        return reject(out, RejectReason::bad_magic, "no btrfs magic at this offset");
    }
    if (!csum::block_checksum_ok(bytes, ondisk::kSuperblockSize)) {
        return reject(out, RejectReason::bad_csum, "superblock checksum does not match");
    }

    Superblock s;
    s.csum_type = le16(bytes + sb::csum_type);
    if (s.csum_type != ondisk::kCsumTypeCrc32c) {
        // The CRC32C check above only means something for csum_type 0. Other types
        // (xxhash, sha256, blake2) use a different algorithm, so a pass above would
        // be a coincidence; report the type instead.
        return reject(out, RejectReason::unsupported_csum,
                      "checksum type " + std::to_string(s.csum_type) + " is not supported");
    }

    std::memcpy(s.fsid.data(), bytes + sb::fsid, s.fsid.size());
    s.bytenr = le64(bytes + sb::bytenr);
    s.flags = le64(bytes + sb::flags);
    s.generation = le64(bytes + sb::generation);
    s.root = le64(bytes + sb::root);
    s.chunk_root = le64(bytes + sb::chunk_root);
    s.log_root = le64(bytes + sb::log_root);
    s.total_bytes = le64(bytes + sb::total_bytes);
    s.bytes_used = le64(bytes + sb::bytes_used);
    s.root_dir_objectid = le64(bytes + sb::root_dir_objectid);
    s.num_devices = le64(bytes + sb::num_devices);
    s.sectorsize = le32(bytes + sb::sectorsize);
    s.nodesize = le32(bytes + sb::nodesize);
    s.stripesize = le32(bytes + sb::stripesize);
    s.chunk_root_generation = le64(bytes + sb::chunk_root_generation);
    s.compat_flags = le64(bytes + sb::compat_flags);
    s.compat_ro_flags = le64(bytes + sb::compat_ro_flags);
    s.incompat_flags = le64(bytes + sb::incompat_flags);
    s.root_level = bytes[sb::root_level];
    s.chunk_root_level = bytes[sb::chunk_root_level];
    s.log_root_level = bytes[sb::log_root_level];
    s.device_id = le64(bytes + sb::dev_item);

    s.has_metadata_uuid = (s.incompat_flags & ondisk::kIncompatMetadataUuid) != 0;
    if (s.has_metadata_uuid) {
        std::memcpy(s.metadata_uuid.data(), bytes + sb::metadata_uuid, s.metadata_uuid.size());
    }

    const char* label = reinterpret_cast<const char*>(bytes + sb::label);
    s.label.assign(label, strnlen(label, 256));

    const std::uint32_t array_size = le32(bytes + sb::sys_chunk_array_size);
    if (array_size > ondisk::kSysChunkArrayMax) {
        return reject(out, RejectReason::sys_chunk_array_invalid,
                      "sys_chunk_array_size " + std::to_string(array_size) + " exceeds 2048");
    }
    s.sys_chunk_array.assign(bytes + sb::sys_chunk_array,
                             bytes + sb::sys_chunk_array + array_size);

    for (std::size_t slot = 0; slot < ondisk::kBackupRootCount; ++slot) {
        const std::uint8_t* b = bytes + sb::super_roots + slot * ondisk::kBackupRootSize;
        if (le64(b + ondisk::backup::tree_root) == 0) continue;
        BackupRoot r;
        r.tree_root = le64(b + ondisk::backup::tree_root);
        r.tree_root_gen = le64(b + ondisk::backup::tree_root_gen);
        r.chunk_root = le64(b + ondisk::backup::chunk_root);
        r.chunk_root_gen = le64(b + ondisk::backup::chunk_root_gen);
        r.extent_root = le64(b + ondisk::backup::extent_root);
        r.extent_root_gen = le64(b + ondisk::backup::extent_root_gen);
        r.fs_root = le64(b + ondisk::backup::fs_root);
        r.fs_root_gen = le64(b + ondisk::backup::fs_root_gen);
        r.dev_root = le64(b + ondisk::backup::dev_root);
        r.dev_root_gen = le64(b + ondisk::backup::dev_root_gen);
        r.csum_root = le64(b + ondisk::backup::csum_root);
        r.csum_root_gen = le64(b + ondisk::backup::csum_root_gen);
        r.tree_root_level = b[ondisk::backup::tree_root_level];
        r.chunk_root_level = b[ondisk::backup::chunk_root_level];
        r.extent_root_level = b[ondisk::backup::extent_root_level];
        r.fs_root_level = b[ondisk::backup::fs_root_level];
        r.dev_root_level = b[ondisk::backup::dev_root_level];
        r.csum_root_level = b[ondisk::backup::csum_root_level];
        s.backup_roots.push_back(r);
    }
    std::sort(s.backup_roots.begin(), s.backup_roots.end(),
              [](const BackupRoot& a, const BackupRoot& b) { return a.tree_root_gen > b.tree_root_gen; });

    if (s.bytenr != offset) {
        return reject(out, RejectReason::bytenr_mismatch,
                      "bytenr field " + std::to_string(s.bytenr) +
                          " does not match the copy's own offset");
    }
    if (!is_power_of_two(s.sectorsize) || s.sectorsize < 4096 || s.sectorsize > (64u << 10)) {
        return reject(out, RejectReason::sectorsize_invalid,
                      "sectorsize " + std::to_string(s.sectorsize) + " is not a supported size");
    }
    if (!is_power_of_two(s.nodesize) || s.nodesize < s.sectorsize || s.nodesize > (64u << 10)) {
        return reject(out, RejectReason::nodesize_invalid,
                      "nodesize " + std::to_string(s.nodesize) + " is not a supported size");
    }
    if (s.num_devices == 0 || s.total_bytes == 0 || s.total_bytes % s.sectorsize != 0 ||
        s.bytes_used > s.total_bytes) {
        return reject(out, RejectReason::geometry_inconsistent,
                      "total_bytes, bytes_used and num_devices do not describe one filesystem");
    }
    if (s.root == 0 || s.chunk_root == 0) {
        return reject(out, RejectReason::missing_root, "root or chunk_root pointer is zero");
    }
    if (s.root_level > ondisk::kMaxLevel || s.chunk_root_level > ondisk::kMaxLevel) {
        return reject(out, RejectReason::geometry_inconsistent, "tree level above 7");
    }

    out.superblock = std::move(s);
    out.valid = true;
    out.reason = RejectReason::none;
    out.detail = "generation " + std::to_string(out.superblock.generation);
    return out;
}

CopyCheck read_superblock(const image::Image& image, std::uint64_t offset) {
    std::vector<std::uint8_t> bytes(ondisk::kSuperblockSize);
    std::string error;
    if (!image.read_at(offset, bytes.data(), bytes.size(), error)) {
        CopyCheck check;
        check.offset = offset;
        check.reason = RejectReason::short_read;
        check.detail = error;
        return check;
    }
    return parse_superblock(bytes.data(), bytes.size(), offset);
}

Selection select_copies(std::vector<CopyCheck> copies) {
    Selection selection;
    selection.copies = std::move(copies);

    const CopyCheck* best = nullptr;
    for (const CopyCheck& copy : selection.copies) {
        if (!copy.valid) continue;
        if (best == nullptr || copy.superblock.generation > best->superblock.generation ||
            (copy.superblock.generation == best->superblock.generation &&
             copy.offset < best->offset)) {
            best = &copy;
        }
    }
    if (best == nullptr) return selection;

    selection.has_selection = true;
    selection.selected_offset = best->offset;
    selection.selected = best->superblock;

    for (const CopyCheck& copy : selection.copies) {
        if (!copy.valid || &copy == best) continue;
        if (copy.superblock.fsid != best->superblock.fsid) {
            selection.fsid_consistent = false;
            selection.conflicting_offsets.push_back(copy.offset);
        } else if (copy.superblock.generation < best->superblock.generation) {
            selection.stale_offsets.push_back(copy.offset);
        }
    }
    return selection;
}

Selection scan_superblocks(const image::Image& image, const std::vector<std::uint64_t>& offsets) {
    const std::vector<std::uint64_t> probes =
        offsets.empty() ? default_offsets(image.size_bytes()) : offsets;
    std::vector<CopyCheck> copies;
    copies.reserve(probes.size());
    for (std::uint64_t offset : probes) copies.push_back(read_superblock(image, offset));
    return select_copies(std::move(copies));
}

std::vector<std::string> unsupported_incompat_flags(std::uint64_t incompat_flags) {
    std::vector<std::string> out;
    std::uint64_t known = 0;
    for (const IncompatFlag& flag : kIncompatFlags) {
        known |= flag.bit;
        if ((incompat_flags & flag.bit) != 0 && !flag.supported) out.push_back(flag.name);
    }
    const std::uint64_t unknown = incompat_flags & ~known;
    if (unknown != 0) {
        char buffer[40];
        std::snprintf(buffer, sizeof buffer, "unknown(0x%llx)",
                      static_cast<unsigned long long>(unknown));
        out.emplace_back(buffer);
    }
    return out;
}

std::string uuid_to_string(const Uuid& uuid) {
    char buffer[40];
    std::snprintf(buffer, sizeof buffer,
                  "%02x%02x%02x%02x-%02x%02x-%02x%02x-%02x%02x-%02x%02x%02x%02x%02x%02x",
                  uuid[0], uuid[1], uuid[2], uuid[3], uuid[4], uuid[5], uuid[6], uuid[7],
                  uuid[8], uuid[9], uuid[10], uuid[11], uuid[12], uuid[13], uuid[14], uuid[15]);
    return buffer;
}

}  // namespace bfr::metadata
