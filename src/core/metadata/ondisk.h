#pragma once

// btrfs on-disk layout constants, from the btrfs on-disk format documentation
// (btrfs.readthedocs.io, "On-disk Format") and btrfs-progs kernel-shared/ctree.h
// and uapi/linux/btrfs_tree.h. Every multi-byte field is little-endian.
//
// This is the one file that knows offsets. If a layout question comes up, it is
// answered here, and the synthetic image builder in tests/ is written against the
// same table, so a mistake would have to be made twice.

#include <cstddef>
#include <cstdint>

namespace bfr::ondisk {

// ---- Superblock ---------------------------------------------------------------

inline constexpr std::size_t kSuperblockSize = 4096;
inline constexpr std::uint64_t kSuperblockOffsets[] = {
    64ULL << 10,    // 64 KiB: primary
    64ULL << 20,    // 64 MiB: first mirror
    256ULL << 30,   // 256 GiB: second mirror
};
inline constexpr std::uint8_t kMagic[8] = {'_', 'B', 'H', 'R', 'f', 'S', '_', 'M'};
inline constexpr std::size_t kSysChunkArrayMax = 2048;

namespace sb {
inline constexpr std::size_t csum = 0x00;                  // 32 bytes
inline constexpr std::size_t fsid = 0x20;                  // 16 bytes
inline constexpr std::size_t bytenr = 0x30;
inline constexpr std::size_t flags = 0x38;
inline constexpr std::size_t magic = 0x40;                 // 8 bytes
inline constexpr std::size_t generation = 0x48;
inline constexpr std::size_t root = 0x50;
inline constexpr std::size_t chunk_root = 0x58;
inline constexpr std::size_t log_root = 0x60;
inline constexpr std::size_t total_bytes = 0x70;
inline constexpr std::size_t bytes_used = 0x78;
inline constexpr std::size_t root_dir_objectid = 0x80;
inline constexpr std::size_t num_devices = 0x88;
inline constexpr std::size_t sectorsize = 0x90;            // u32
inline constexpr std::size_t nodesize = 0x94;              // u32
inline constexpr std::size_t stripesize = 0x9c;            // u32
inline constexpr std::size_t sys_chunk_array_size = 0xa0;  // u32
inline constexpr std::size_t chunk_root_generation = 0xa4;
inline constexpr std::size_t compat_flags = 0xac;
inline constexpr std::size_t compat_ro_flags = 0xb4;
inline constexpr std::size_t incompat_flags = 0xbc;
inline constexpr std::size_t csum_type = 0xc4;             // u16
inline constexpr std::size_t root_level = 0xc6;            // u8
inline constexpr std::size_t chunk_root_level = 0xc7;      // u8
inline constexpr std::size_t log_root_level = 0xc8;        // u8
inline constexpr std::size_t dev_item = 0xc9;              // 98 bytes; devid is its first u64
inline constexpr std::size_t label = 0x12b;                // 256 bytes
inline constexpr std::size_t metadata_uuid = 0x23b;        // 16 bytes
inline constexpr std::size_t sys_chunk_array = 0x32b;      // 2048 bytes
inline constexpr std::size_t super_roots = 0xb2b;          // 4 x btrfs_root_backup, 168 bytes each
}  // namespace sb

// btrfs_root_backup: the superblock keeps the root pointers of the last four
// transactions. Slot = generation % 4, so slots are unordered. 15 u64 fields, a
// 32-byte unused block, six level bytes and 10 unused bytes: 168 bytes, and four
// of them end at 0xb2b + 672 = 0xdcb, leaving 565 bytes of padding to 4096.
inline constexpr std::size_t kBackupRootSize = 168;
inline constexpr std::size_t kBackupRootCount = 4;
namespace backup {
inline constexpr std::size_t tree_root = 0;
inline constexpr std::size_t tree_root_gen = 8;
inline constexpr std::size_t chunk_root = 16;
inline constexpr std::size_t chunk_root_gen = 24;
inline constexpr std::size_t extent_root = 32;
inline constexpr std::size_t extent_root_gen = 40;
inline constexpr std::size_t fs_root = 48;
inline constexpr std::size_t fs_root_gen = 56;
inline constexpr std::size_t dev_root = 64;
inline constexpr std::size_t dev_root_gen = 72;
inline constexpr std::size_t csum_root = 80;
inline constexpr std::size_t csum_root_gen = 88;
inline constexpr std::size_t total_bytes = 96;
inline constexpr std::size_t bytes_used = 104;
inline constexpr std::size_t num_devices = 112;
inline constexpr std::size_t tree_root_level = 152;
inline constexpr std::size_t chunk_root_level = 153;
inline constexpr std::size_t extent_root_level = 154;
inline constexpr std::size_t fs_root_level = 155;
inline constexpr std::size_t dev_root_level = 156;
inline constexpr std::size_t csum_root_level = 157;
}  // namespace backup

inline constexpr std::uint16_t kCsumTypeCrc32c = 0;

// Incompat feature bits (btrfs_tree.h BTRFS_FEATURE_INCOMPAT_*).
inline constexpr std::uint64_t kIncompatMetadataUuid = 1ULL << 10;

// ---- Tree nodes -----------------------------------------------------------------

namespace hdr {
inline constexpr std::size_t csum = 0x00;       // 32 bytes
inline constexpr std::size_t fsid = 0x20;       // 16 bytes
inline constexpr std::size_t bytenr = 0x30;
inline constexpr std::size_t flags = 0x38;
inline constexpr std::size_t chunk_tree_uuid = 0x40;
inline constexpr std::size_t generation = 0x50;
inline constexpr std::size_t owner = 0x58;
inline constexpr std::size_t nritems = 0x60;    // u32
inline constexpr std::size_t level = 0x64;      // u8
}  // namespace hdr

inline constexpr std::size_t kHeaderSize = 101;
inline constexpr std::size_t kCsumFieldSize = 32;
inline constexpr std::size_t kKeySize = 17;      // objectid u64, type u8, offset u64
inline constexpr std::size_t kItemSize = 25;     // key, data offset u32, data size u32
inline constexpr std::size_t kKeyPtrSize = 33;   // key, blockptr u64, generation u64
inline constexpr std::size_t kMaxLevel = 7;

// ---- Objectids and key types ------------------------------------------------------

inline constexpr std::uint64_t kRootTreeObjectid = 1;
inline constexpr std::uint64_t kExtentTreeObjectid = 2;
inline constexpr std::uint64_t kChunkTreeObjectid = 3;
inline constexpr std::uint64_t kFsTreeObjectid = 5;
inline constexpr std::uint64_t kFirstChunkTreeObjectid = 256;
inline constexpr std::uint64_t kFirstFreeObjectid = 256;
inline constexpr std::uint64_t kCsumTreeObjectid = 7;
inline constexpr std::uint64_t kExtentCsumObjectid = 0xFFFFFFFFFFFFFFF6ULL;  // (u64)-10

inline constexpr std::uint8_t kInodeItemKey = 1;
inline constexpr std::uint8_t kInodeRefKey = 12;
inline constexpr std::uint8_t kXattrItemKey = 24;   // dir_item layout: name = attribute name, data = value
inline constexpr std::uint8_t kDirItemKey = 84;
inline constexpr std::uint8_t kDirIndexKey = 96;
inline constexpr std::uint8_t kExtentDataKey = 108;
inline constexpr std::uint8_t kExtentCsumKey = 128;
inline constexpr std::uint8_t kRootItemKey = 132;
inline constexpr std::uint8_t kRootBackrefKey = 144;  // key (child, 144, parent): where a subvolume sits
inline constexpr std::uint8_t kChunkItemKey = 228;

// ---- Chunk items ---------------------------------------------------------------------

namespace chunk {
inline constexpr std::size_t length = 0x00;
inline constexpr std::size_t owner = 0x08;
inline constexpr std::size_t stripe_len = 0x10;
inline constexpr std::size_t type = 0x18;
inline constexpr std::size_t io_align = 0x20;
inline constexpr std::size_t io_width = 0x24;
inline constexpr std::size_t sector_size = 0x28;
inline constexpr std::size_t num_stripes = 0x2c;   // u16
inline constexpr std::size_t sub_stripes = 0x2e;   // u16
inline constexpr std::size_t stripes = 0x30;
}  // namespace chunk
inline constexpr std::size_t kChunkHeaderSize = 48;
inline constexpr std::size_t kStripeSize = 32;     // devid u64, offset u64, dev_uuid[16]

// Block group type flags (btrfs_tree.h BTRFS_BLOCK_GROUP_*).
inline constexpr std::uint64_t kBgData = 1ULL << 0;
inline constexpr std::uint64_t kBgSystem = 1ULL << 1;
inline constexpr std::uint64_t kBgMetadata = 1ULL << 2;
inline constexpr std::uint64_t kBgRaid0 = 1ULL << 3;
inline constexpr std::uint64_t kBgRaid1 = 1ULL << 4;
inline constexpr std::uint64_t kBgDup = 1ULL << 5;
inline constexpr std::uint64_t kBgRaid10 = 1ULL << 6;
inline constexpr std::uint64_t kBgRaid5 = 1ULL << 7;
inline constexpr std::uint64_t kBgRaid6 = 1ULL << 8;
inline constexpr std::uint64_t kBgRaid1C3 = 1ULL << 9;
inline constexpr std::uint64_t kBgRaid1C4 = 1ULL << 10;
inline constexpr std::uint64_t kBgProfileMask = kBgRaid0 | kBgRaid1 | kBgDup | kBgRaid10 |
                                                kBgRaid5 | kBgRaid6 | kBgRaid1C3 | kBgRaid1C4;

// ---- Root items --------------------------------------------------------------------

namespace root {
inline constexpr std::size_t generation = 160;
inline constexpr std::size_t root_dirid = 168;
inline constexpr std::size_t bytenr = 176;
inline constexpr std::size_t flags = 208;
inline constexpr std::size_t refs = 216;           // u32
inline constexpr std::size_t drop_progress = 220;  // a key: 17 bytes
inline constexpr std::size_t drop_level = 237;     // u8
inline constexpr std::size_t level = 238;          // u8
inline constexpr std::size_t generation_v2 = 239;  // u64; the uuids below count only when it equals generation
inline constexpr std::size_t uuid = 247;           // 16 bytes
inline constexpr std::size_t parent_uuid = 263;    // 16 bytes: the subvolume this one is a snapshot of
}  // namespace root
inline constexpr std::size_t kRootItemMinSize = 239;  // legacy root item, through `level`
inline constexpr std::size_t kRootItemSize = 439;     // with the v2 fields

// ---- Inodes and directory entries -------------------------------------------------------

namespace inode {
inline constexpr std::size_t size = 16;
inline constexpr std::size_t nlink = 40;           // u32
inline constexpr std::size_t uid = 44;             // u32
inline constexpr std::size_t gid = 48;             // u32
inline constexpr std::size_t mode = 52;            // u32
inline constexpr std::size_t ctime = 124;          // btrfs_timespec: seconds u64, nanoseconds u32
inline constexpr std::size_t mtime = 136;
inline constexpr std::size_t otime = 148;          // creation time
}  // namespace inode
inline constexpr std::size_t kInodeItemSize = 160;

// btrfs_file_extent_item. Inline data starts at `inline_data`; regular and
// prealloc extents carry the four u64 fields after `type`.
namespace extent {
inline constexpr std::size_t generation = 0;
inline constexpr std::size_t ram_bytes = 8;
inline constexpr std::size_t compression = 16;    // u8
inline constexpr std::size_t encryption = 17;     // u8
inline constexpr std::size_t other_encoding = 18; // u16
inline constexpr std::size_t type = 20;           // u8
inline constexpr std::size_t inline_data = 21;
inline constexpr std::size_t disk_bytenr = 21;
inline constexpr std::size_t disk_num_bytes = 29;
inline constexpr std::size_t offset = 37;
inline constexpr std::size_t num_bytes = 45;
}  // namespace extent
inline constexpr std::size_t kFileExtentRegularSize = 53;
inline constexpr std::uint8_t kExtentInline = 0;
inline constexpr std::uint8_t kExtentRegular = 1;
inline constexpr std::uint8_t kExtentPrealloc = 2;
inline constexpr std::uint8_t kCompressNone = 0;
inline constexpr std::uint8_t kCompressZlib = 1;
inline constexpr std::uint8_t kCompressLzo = 2;
inline constexpr std::uint8_t kCompressZstd = 3;

namespace dir {
inline constexpr std::size_t location = 0;         // a key: 17 bytes
inline constexpr std::size_t transid = 17;
inline constexpr std::size_t data_len = 25;        // u16
inline constexpr std::size_t name_len = 27;        // u16
inline constexpr std::size_t type = 29;            // u8
inline constexpr std::size_t name = 30;
}  // namespace dir
inline constexpr std::size_t kDirItemHeaderSize = 30;

// btrfs_dir_item.type values (BTRFS_FT_*).
inline constexpr std::uint8_t kFtRegFile = 1;
inline constexpr std::uint8_t kFtDir = 2;
inline constexpr std::uint8_t kFtSymlink = 7;

}  // namespace bfr::ondisk
