#pragma once

// Builds small btrfs-format images in memory for tests. Written against the
// layout table in src/core/metadata/ondisk.h, independently of the parsers: it
// only writes bytes, it shares no decoding code with the engine.
//
// Layout of the default image (32 MiB, nodesize 16 KiB, sectorsize 4 KiB):
//   system chunk    logical  1 MiB, 4 MiB long, single, physical 1 MiB
//   metadata chunk  logical 16 MiB, 4 MiB long, DUP, physical 8 MiB and 12 MiB
//   chunk tree root  logical 1 MiB            (leaf)
//   root tree root   logical 16 MiB           (leaf)
//   fs tree          logical 16 MiB + 32 KiB  (internal node over two leaves)

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "core/metadata/csum.h"
#include "core/metadata/ondisk.h"
#include "core/util/endian.h"

namespace bfr::testing {

using Bytes = std::vector<std::uint8_t>;

struct BuilderItem {
    std::uint64_t objectid = 0;
    std::uint8_t type = 0;
    std::uint64_t offset = 0;
    Bytes data;
};

struct FileSpec {
    std::string name;
    std::uint64_t inode = 0;
    std::uint64_t size = 0;
    bool with_inode = true;
    std::uint32_t nlink = 1;   // 0 = an unlinked (orphan) inode
};

struct ImageOptions {
    std::uint64_t num_devices = 1;
    std::uint64_t incompat_flags = 0x1 | 0x8 | 0x100;  // mixed backref, lzo, skinny metadata
    std::uint64_t metadata_chunk_type = ondisk::kBgMetadata | ondisk::kBgDup;
    bool metadata_second_stripe = true;
    std::uint64_t generation = 10;
    std::uint16_t csum_type = 0;
    std::vector<FileSpec> top_level_files = {{"alpha.txt", 257, 11}, {"beta.bin", 258, 5}};
    bool include_subdir = true;  // dir "docs" (inode 259) holding "note.txt" (inode 260)
};

inline Bytes encode_key_at(std::uint64_t objectid, std::uint8_t type, std::uint64_t offset) {
    Bytes b(17);
    util::put_le64(b.data(), objectid);
    b[8] = type;
    util::put_le64(b.data() + 9, offset);
    return b;
}

inline void seal_block(Bytes& block) {
    const std::uint32_t crc =
        metadata::csum::crc32c(block.data() + ondisk::kCsumFieldSize, block.size() - ondisk::kCsumFieldSize);
    std::memset(block.data(), 0, ondisk::kCsumFieldSize);
    util::put_le32(block.data(), crc);
}

inline Bytes make_header(std::size_t nodesize, const std::uint8_t* fsid, std::uint64_t bytenr,
                         std::uint64_t generation, std::uint64_t owner, std::uint32_t nritems,
                         std::uint8_t level) {
    Bytes b(nodesize, 0);
    std::memcpy(b.data() + ondisk::hdr::fsid, fsid, 16);
    util::put_le64(b.data() + ondisk::hdr::bytenr, bytenr);
    util::put_le64(b.data() + ondisk::hdr::generation, generation);
    util::put_le64(b.data() + ondisk::hdr::owner, owner);
    util::put_le32(b.data() + ondisk::hdr::nritems, nritems);
    b[ondisk::hdr::level] = level;
    return b;
}

inline Bytes make_leaf(std::size_t nodesize, const std::uint8_t* fsid, std::uint64_t bytenr,
                       std::uint64_t generation, std::uint64_t owner,
                       const std::vector<BuilderItem>& items) {
    Bytes b = make_header(nodesize, fsid, bytenr, generation, owner,
                          static_cast<std::uint32_t>(items.size()), 0);
    std::size_t data_end = nodesize - ondisk::kHeaderSize;  // offsets are relative to the header end
    for (std::size_t i = 0; i < items.size(); ++i) {
        data_end -= items[i].data.size();
        std::uint8_t* slot = b.data() + ondisk::kHeaderSize + i * ondisk::kItemSize;
        const Bytes key = encode_key_at(items[i].objectid, items[i].type, items[i].offset);
        std::memcpy(slot, key.data(), 17);
        util::put_le32(slot + 17, static_cast<std::uint32_t>(data_end));
        util::put_le32(slot + 21, static_cast<std::uint32_t>(items[i].data.size()));
        std::memcpy(b.data() + ondisk::kHeaderSize + data_end, items[i].data.data(), items[i].data.size());
    }
    seal_block(b);
    return b;
}

struct ChildPtr {
    std::uint64_t objectid = 0;
    std::uint8_t type = 0;
    std::uint64_t offset = 0;
    std::uint64_t blockptr = 0;
};

inline Bytes make_internal(std::size_t nodesize, const std::uint8_t* fsid, std::uint64_t bytenr,
                           std::uint64_t generation, std::uint64_t owner, std::uint8_t level,
                           const std::vector<ChildPtr>& children) {
    Bytes b = make_header(nodesize, fsid, bytenr, generation, owner,
                          static_cast<std::uint32_t>(children.size()), level);
    for (std::size_t i = 0; i < children.size(); ++i) {
        std::uint8_t* slot = b.data() + ondisk::kHeaderSize + i * ondisk::kKeyPtrSize;
        const Bytes key = encode_key_at(children[i].objectid, children[i].type, children[i].offset);
        std::memcpy(slot, key.data(), 17);
        util::put_le64(slot + 17, children[i].blockptr);
        util::put_le64(slot + 25, generation);
    }
    seal_block(b);
    return b;
}

inline Bytes make_chunk_item(std::uint64_t length, std::uint64_t type,
                             const std::vector<std::pair<std::uint64_t, std::uint64_t>>& stripes) {
    Bytes b(ondisk::kChunkHeaderSize + stripes.size() * ondisk::kStripeSize, 0);
    util::put_le64(b.data() + ondisk::chunk::length, length);
    util::put_le64(b.data() + ondisk::chunk::owner, 2);
    util::put_le64(b.data() + ondisk::chunk::stripe_len, 65536);
    util::put_le64(b.data() + ondisk::chunk::type, type);
    util::put_le32(b.data() + ondisk::chunk::io_align, 65536);
    util::put_le32(b.data() + ondisk::chunk::io_width, 65536);
    util::put_le32(b.data() + ondisk::chunk::sector_size, 4096);
    util::put_le16(b.data() + ondisk::chunk::num_stripes, static_cast<std::uint16_t>(stripes.size()));
    util::put_le16(b.data() + ondisk::chunk::sub_stripes, 1);
    for (std::size_t i = 0; i < stripes.size(); ++i) {
        std::uint8_t* s = b.data() + ondisk::chunk::stripes + i * ondisk::kStripeSize;
        util::put_le64(s, stripes[i].first);       // devid
        util::put_le64(s + 8, stripes[i].second);  // offset
        s[16] = 0xD0;                              // device uuid, arbitrary
    }
    return b;
}

inline Bytes make_root_item(std::uint64_t generation, std::uint64_t bytenr, std::uint8_t level,
                            std::uint32_t refs, std::uint64_t root_dirid = 256) {
    Bytes b(439, 0);
    util::put_le64(b.data() + ondisk::root::generation, generation);
    util::put_le64(b.data() + ondisk::root::root_dirid, root_dirid);
    util::put_le64(b.data() + ondisk::root::bytenr, bytenr);
    util::put_le32(b.data() + ondisk::root::refs, refs);
    b[ondisk::root::level] = level;
    return b;
}

inline Bytes make_inode_item(std::uint64_t size, std::uint32_t mode, std::uint64_t mtime = 0,
                             std::uint32_t nlink = 1) {
    Bytes b(ondisk::kInodeItemSize, 0);
    util::put_le64(b.data() + ondisk::inode::size, size);
    util::put_le32(b.data() + ondisk::inode::nlink, nlink);
    util::put_le32(b.data() + ondisk::inode::uid, 1000);
    util::put_le32(b.data() + ondisk::inode::gid, 1000);
    util::put_le32(b.data() + ondisk::inode::mode, mode);
    util::put_le64(b.data() + ondisk::inode::mtime, mtime);
    util::put_le64(b.data() + ondisk::inode::ctime, mtime);
    return b;
}

inline Bytes make_dir_item(std::uint64_t child_inode, std::uint8_t file_type, const std::string& name,
                           std::uint8_t location_type = ondisk::kInodeItemKey) {
    Bytes b(ondisk::kDirItemHeaderSize + name.size(), 0);
    util::put_le64(b.data(), child_inode);
    b[8] = location_type;
    util::put_le16(b.data() + ondisk::dir::name_len, static_cast<std::uint16_t>(name.size()));
    b[ondisk::dir::type] = file_type;
    std::memcpy(b.data() + ondisk::dir::name, name.data(), name.size());
    return b;
}

class SyntheticImage {
  public:
    static constexpr std::uint64_t kSize = 32ULL << 20;
    static constexpr std::size_t kNodeSize = 16384;
    static constexpr std::uint64_t kSystemLogical = 1ULL << 20;
    static constexpr std::uint64_t kMetaLogical = 16ULL << 20;
    static constexpr std::uint64_t kMetaPhysical0 = 8ULL << 20;
    static constexpr std::uint64_t kMetaPhysical1 = 12ULL << 20;
    static constexpr std::uint64_t kRootTreeLogical = kMetaLogical;
    static constexpr std::uint64_t kFsInternalLogical = kMetaLogical + 32768;
    static constexpr std::uint64_t kFsLeafALogical = kMetaLogical + 49152;
    static constexpr std::uint64_t kFsLeafBLogical = kMetaLogical + 65536;

    explicit SyntheticImage(const ImageOptions& options = {}) : options_(options), bytes_(kSize, 0) {
        for (int i = 0; i < 16; ++i) fsid_[i] = static_cast<std::uint8_t>(0xA0 + i);
        build();
    }

    Bytes& bytes() { return bytes_; }
    const Bytes& bytes() const { return bytes_; }
    const std::uint8_t* fsid() const { return fsid_; }

    // Physical position of a metadata-chunk logical address (first or second copy).
    static std::uint64_t meta_physical(std::uint64_t logical, int copy = 0) {
        return (copy == 0 ? kMetaPhysical0 : kMetaPhysical1) + (logical - kMetaLogical);
    }

    void flip_byte(std::uint64_t physical) { bytes_[physical] ^= 0xFF; }

    Bytes read_meta(std::uint64_t logical) const {
        return Bytes(bytes_.begin() + static_cast<std::ptrdiff_t>(meta_physical(logical, 0)),
                     bytes_.begin() + static_cast<std::ptrdiff_t>(meta_physical(logical, 0) + kNodeSize));
    }
    // Replaces a metadata block in every copy.
    void write_meta(std::uint64_t logical, const Bytes& block) { place_meta(logical, block); }

    bool write_to(const std::string& path) const {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes_.data()), static_cast<std::streamsize>(bytes_.size()));
        return static_cast<bool>(out);
    }

    // Rewrites the superblock copy at `offset` with another generation, resealed.
    void set_superblock_generation(std::uint64_t offset, std::uint64_t generation) {
        util::put_le64(bytes_.data() + offset + ondisk::sb::generation, generation);
        reseal_superblock(offset);
    }

    void reseal_superblock(std::uint64_t offset) {
        Bytes block(bytes_.begin() + static_cast<std::ptrdiff_t>(offset),
                    bytes_.begin() + static_cast<std::ptrdiff_t>(offset + ondisk::kSuperblockSize));
        seal_block(block);
        std::memcpy(bytes_.data() + offset, block.data(), block.size());
    }

  private:
    void place_meta(std::uint64_t logical, const Bytes& block) {
        std::memcpy(bytes_.data() + meta_physical(logical, 0), block.data(), block.size());
        if (options_.metadata_second_stripe) {
            std::memcpy(bytes_.data() + meta_physical(logical, 1), block.data(), block.size());
        }
    }

    void build() {
        const std::uint64_t gen = options_.generation;

        // Chunk tree (one leaf, in the system chunk).
        std::vector<std::pair<std::uint64_t, std::uint64_t>> meta_stripes = {{1, kMetaPhysical0}};
        if (options_.metadata_second_stripe) meta_stripes.push_back({1, kMetaPhysical1});
        const Bytes system_chunk = make_chunk_item(4ULL << 20, ondisk::kBgSystem, {{1, kSystemLogical}});
        const Bytes meta_chunk = make_chunk_item(4ULL << 20, options_.metadata_chunk_type, meta_stripes);
        const Bytes chunk_leaf = make_leaf(
            kNodeSize, fsid_, kSystemLogical, gen, ondisk::kChunkTreeObjectid,
            {{ondisk::kFirstChunkTreeObjectid, ondisk::kChunkItemKey, kSystemLogical, system_chunk},
             {ondisk::kFirstChunkTreeObjectid, ondisk::kChunkItemKey, kMetaLogical, meta_chunk}});
        std::memcpy(bytes_.data() + kSystemLogical, chunk_leaf.data(), chunk_leaf.size());

        // Filesystem tree: two leaves under one internal node.
        std::vector<BuilderItem> leaf_a;
        std::vector<BuilderItem> leaf_b;
        // Reserving up front keeps GCC 16 from reporting a false -Wstringop-overflow on vector growth.
        leaf_a.reserve(32);
        leaf_b.reserve(32);
        leaf_a.push_back({256, ondisk::kInodeItemKey, 0, make_inode_item(0, 040755)});
        std::uint64_t index = 2;
        for (const FileSpec& file : options_.top_level_files) {
            if (file.with_inode) {
                leaf_a.push_back({file.inode, ondisk::kInodeItemKey, 0, make_inode_item(file.size, 0100644, 0, file.nlink)});
            }
        }
        for (const FileSpec& file : options_.top_level_files) {
            leaf_a.push_back({256, ondisk::kDirIndexKey, index++,
                              make_dir_item(file.inode, ondisk::kFtRegFile, file.name)});
        }
        if (options_.include_subdir) {
            leaf_a.push_back({259, ondisk::kInodeItemKey, 0, make_inode_item(0, 040755)});
            leaf_a.push_back({256, ondisk::kDirIndexKey, index++, make_dir_item(259, ondisk::kFtDir, "docs")});
            leaf_b.push_back({260, ondisk::kInodeItemKey, 0, make_inode_item(42, 0100644)});
            leaf_b.push_back({259, ondisk::kDirIndexKey, 2,
                              make_dir_item(260, ondisk::kFtRegFile, "note.txt")});
        }
        // The two leaves must be in key order across the pair: leaf B holds
        // objectids 259 (dir index) and 260, so move the 259 inode into leaf A
        // only when it sorts before; sort within each leaf as btrfs requires.
        auto key_less = [](const BuilderItem& a, const BuilderItem& b) {
            if (a.objectid != b.objectid) return a.objectid < b.objectid;
            if (a.type != b.type) return a.type < b.type;
            return a.offset < b.offset;
        };
        // Inode 259's own item sits in leaf A; its dir index entries sit in leaf B.
        // Leaf A ends at objectid 259 type 1; leaf B starts at 259 type 96. Ordered.
        std::sort(leaf_a.begin(), leaf_a.end(), key_less);
        std::sort(leaf_b.begin(), leaf_b.end(), key_less);
        if (leaf_b.empty()) {  // keep two leaves
            BuilderItem filler;
            filler.objectid = 999;
            filler.type = 250;
            filler.data.assign(1, 0);
            leaf_b.push_back(std::move(filler));
        }

        const Bytes leaf_a_block = make_leaf(kNodeSize, fsid_, kFsLeafALogical, gen, 5, leaf_a);
        const Bytes leaf_b_block = make_leaf(kNodeSize, fsid_, kFsLeafBLogical, gen, 5, leaf_b);
        const Bytes internal = make_internal(
            kNodeSize, fsid_, kFsInternalLogical, gen, 5, 1,
            {{leaf_a.front().objectid, leaf_a.front().type, leaf_a.front().offset, kFsLeafALogical},
             {leaf_b.front().objectid, leaf_b.front().type, leaf_b.front().offset, kFsLeafBLogical}});
        place_meta(kFsLeafALogical, leaf_a_block);
        place_meta(kFsLeafBLogical, leaf_b_block);
        place_meta(kFsInternalLogical, internal);

        // Root tree (one leaf): the roots the superblock and this tree describe.
        const Bytes root_leaf = make_leaf(
            kNodeSize, fsid_, kRootTreeLogical, gen, ondisk::kRootTreeObjectid,
            {{ondisk::kRootTreeObjectid, ondisk::kRootItemKey, 0, make_root_item(gen, kRootTreeLogical, 0, 1)},
             {ondisk::kChunkTreeObjectid, ondisk::kRootItemKey, 0, make_root_item(gen, kSystemLogical, 0, 1)},
             {ondisk::kFsTreeObjectid, ondisk::kRootItemKey, 0, make_root_item(gen, kFsInternalLogical, 1, 1)}});
        place_meta(kRootTreeLogical, root_leaf);

        write_superblock(ondisk::kSuperblockOffsets[0], system_chunk);
        // The 64 MiB mirror only exists on images that are big enough to hold it.
        if (ondisk::kSuperblockOffsets[1] + ondisk::kSuperblockSize <= kSize) {
            write_superblock(ondisk::kSuperblockOffsets[1], system_chunk);
        }
    }

    void write_superblock(std::uint64_t offset, const Bytes& system_chunk) {
        Bytes sb(ondisk::kSuperblockSize, 0);
        std::memcpy(sb.data() + ondisk::sb::fsid, fsid_, 16);
        util::put_le64(sb.data() + ondisk::sb::bytenr, offset);
        std::memcpy(sb.data() + ondisk::sb::magic, ondisk::kMagic, 8);
        util::put_le64(sb.data() + ondisk::sb::generation, options_.generation);
        util::put_le64(sb.data() + ondisk::sb::root, kRootTreeLogical);
        util::put_le64(sb.data() + ondisk::sb::chunk_root, kSystemLogical);
        util::put_le64(sb.data() + ondisk::sb::total_bytes, kSize);
        util::put_le64(sb.data() + ondisk::sb::bytes_used, 1 << 20);
        util::put_le64(sb.data() + ondisk::sb::root_dir_objectid, 6);
        util::put_le64(sb.data() + ondisk::sb::num_devices, options_.num_devices);
        util::put_le32(sb.data() + ondisk::sb::sectorsize, 4096);
        util::put_le32(sb.data() + ondisk::sb::nodesize, static_cast<std::uint32_t>(kNodeSize));
        util::put_le32(sb.data() + ondisk::sb::stripesize, 4096);
        util::put_le64(sb.data() + ondisk::sb::chunk_root_generation, options_.generation);
        util::put_le64(sb.data() + ondisk::sb::incompat_flags, options_.incompat_flags);
        util::put_le16(sb.data() + ondisk::sb::csum_type, options_.csum_type);
        sb[ondisk::sb::root_level] = 0;
        sb[ondisk::sb::chunk_root_level] = 0;
        util::put_le64(sb.data() + ondisk::sb::dev_item, 1);  // devid 1
        std::memcpy(sb.data() + ondisk::sb::label, "synthetic", 9);

        // sys_chunk_array: key (256, CHUNK_ITEM, logical) + chunk item.
        const Bytes key = encode_key_at(ondisk::kFirstChunkTreeObjectid, ondisk::kChunkItemKey, kSystemLogical);
        std::memcpy(sb.data() + ondisk::sb::sys_chunk_array, key.data(), key.size());
        std::memcpy(sb.data() + ondisk::sb::sys_chunk_array + key.size(), system_chunk.data(),
                    system_chunk.size());
        util::put_le32(sb.data() + ondisk::sb::sys_chunk_array_size,
                       static_cast<std::uint32_t>(key.size() + system_chunk.size()));

        seal_block(sb);
        std::memcpy(bytes_.data() + offset, sb.data(), sb.size());
    }

    ImageOptions options_;
    Bytes bytes_;
    std::uint8_t fsid_[16];
};

}  // namespace bfr::testing
