#pragma once

// A 32 MiB image for the recovery tests: one live file, files that exist only in
// an older root (reachable through a superblock backup root), files that exist
// only in stale leaves, a compressed file, a file whose blocks overlap live data,
// and an unreadable backup root. Written from the layout table in ondisk.h; it
// shares no decoding code with the engine.
//
//   system chunk    logical  1 MiB,  4 MiB, physical  1 MiB   (chunk tree leaf)
//   metadata chunk  logical 16 MiB,  4 MiB, physical  8 MiB   (single)
//   data chunk      logical 24 MiB,  4 MiB, physical 20 MiB   (single)
//
//   metadata blocks (16 KiB each) at kMeta + k * 16 KiB:
//     k0 current root tree   k1 current fs leaf   k2 current csum leaf
//     k3 old root tree (gen 15)   k4 old fs leaf (gen 15)   k5 old csum leaf (gen 15)
//     k6 stale fs leaf (gen 12)   k7 stale csum leaf (gen 12)   k8 garbage block
//
//   data (4 KiB sectors) at kData + ...:
//     0      keep.txt     live, 1 sector
//     4096   gone.txt     old root, 2 sectors
//     12288  comp.txt     old root, zlib, 1 compressed sector -> 16384 bytes
//     16384  stale.bin    stale leaves, 2 sectors
//     reused.bin          old root, extent [kData, kData + 8192) overlaps keep.txt

#include <cstdint>
#include <cstring>
#include <string>

#include "support/synthetic_image.h"

#ifdef BFR_HAVE_ZLIB
#include <zlib.h>
#endif

namespace bfr::testing {

struct RecoveryImageOptions {
    bool with_zlib_file = true;
    bool second_backup_unreadable = true;
    bool backups_in_superblock = true;
    // The layout of a typical Linux install: the top-level tree (5) holds one subvolume
    // "@" (tree 256) and nothing else, and the files live in tree 256.
    bool subvolume_layout = false;
    // With subvolume_layout: also a snapshot of tree 256 (tree 257, parent uuid = 256's uuid)
    // that still holds "snap.txt", which is not in tree 256. Its data is gone.txt's sectors.
    bool snapshot_tree = false;
    // Adds three stale leaves (blocks 11-13) describing a file that was truncated to 0
    // bytes after it had content ("shred.bin", inode 270, 2 sectors at kData + 24576, with
    // an extended attribute) and a symbolic link ("link", inode 271, target "target").
    //   leaf gen 13: shred.bin with size 8192 + its extent + xattr, and the link
    //   leaf gen 14: shred.bin's inode again, with size 0
    bool truncated_file = false;
};

class RecoveryImage {
  public:
    static constexpr std::uint64_t kSize = 32ULL << 20;
    static constexpr std::size_t kNode = 16384;
    static constexpr std::uint64_t kSysLogical = 1ULL << 20;
    static constexpr std::uint64_t kMeta = 16ULL << 20;
    static constexpr std::uint64_t kMetaPhys = 8ULL << 20;
    static constexpr std::uint64_t kData = 24ULL << 20;
    static constexpr std::uint64_t kDataPhys = 20ULL << 20;
    static constexpr std::uint64_t kGen = 20;

    static std::uint64_t meta(int k) { return kMeta + static_cast<std::uint64_t>(k) * kNode; }
    static std::uint64_t meta_phys(int k) { return kMetaPhys + static_cast<std::uint64_t>(k) * kNode; }
    static std::uint64_t data_phys(std::uint64_t logical) { return kDataPhys + (logical - kData); }

    static Bytes keep_data() { return Bytes(4096, 'K'); }
    static Bytes gone_data() { return pattern("GONE-", 8192); }
    static Bytes comp_plain() { return pattern("compressed text line\n", 16384); }
    static Bytes stale_data() { return pattern("STALE", 8192); }
    static Bytes shred_data() { return pattern("SHRED-ORIGINAL", 8192); }
    static std::string inline_text() { return "hello inline"; }

    using Options = RecoveryImageOptions;

    explicit RecoveryImage(const RecoveryImageOptions& o = RecoveryImageOptions()) : opt_(o), bytes_(kSize, 0) {
        for (int i = 0; i < 16; ++i) fsid_[i] = static_cast<std::uint8_t>(0x30 + i);
        build();
    }

    Bytes& bytes() { return bytes_; }
    bool write_to(const std::string& path) const {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(bytes_.data()), static_cast<std::streamsize>(bytes_.size()));
        return static_cast<bool>(out);
    }
    void flip_meta_byte(int k, std::size_t at) { bytes_[meta_phys(k) + at] ^= 0xFF; }
    void flip_data_byte(std::uint64_t logical) { bytes_[data_phys(logical)] ^= 0xFF; }
    void zero_meta(int k) { std::memset(bytes_.data() + meta_phys(k), 0, kNode); }

  private:
    static Bytes pattern(const std::string& unit, std::size_t length) {
        Bytes b(length);
        for (std::size_t i = 0; i < length; ++i) b[i] = static_cast<std::uint8_t>(unit[i % unit.size()]);
        return b;
    }

    static std::uint32_t crc(const Bytes& b, std::size_t off) {
        return metadata::csum::crc32c(b.data() + off, 4096);
    }

    static Bytes crcs(const Bytes& data) {
        Bytes out;
        for (std::size_t off = 0; off + 4096 <= data.size(); off += 4096) {
            Bytes four(4);
            util::put_le32(four.data(), crc(data, off));
            out.insert(out.end(), four.begin(), four.end());
        }
        return out;
    }

    static Bytes extent_regular(std::uint64_t disk, std::uint64_t disk_len, std::uint64_t off,
                                std::uint64_t num, std::uint64_t ram, std::uint8_t compression) {
        Bytes b(ondisk::kFileExtentRegularSize, 0);
        util::put_le64(b.data() + ondisk::extent::generation, 1);
        util::put_le64(b.data() + ondisk::extent::ram_bytes, ram);
        b[ondisk::extent::compression] = compression;
        b[ondisk::extent::type] = ondisk::kExtentRegular;
        util::put_le64(b.data() + ondisk::extent::disk_bytenr, disk);
        util::put_le64(b.data() + ondisk::extent::disk_num_bytes, disk_len);
        util::put_le64(b.data() + ondisk::extent::offset, off);
        util::put_le64(b.data() + ondisk::extent::num_bytes, num);
        return b;
    }

    static Bytes extent_inline(const std::string& text) {
        Bytes b(ondisk::extent::inline_data + text.size(), 0);
        util::put_le64(b.data() + ondisk::extent::generation, 1);
        util::put_le64(b.data() + ondisk::extent::ram_bytes, text.size());
        b[ondisk::extent::type] = ondisk::kExtentInline;
        std::memcpy(b.data() + ondisk::extent::inline_data, text.data(), text.size());
        return b;
    }

    static Bytes inode_ref(std::uint64_t index, const std::string& name) {
        Bytes b(10 + name.size(), 0);
        util::put_le64(b.data(), index);
        util::put_le16(b.data() + 8, static_cast<std::uint16_t>(name.size()));
        std::memcpy(b.data() + 10, name.data(), name.size());
        return b;
    }

    static Bytes csum_item(const Bytes& data) { return crcs(data); }

    void put_data(std::uint64_t logical, const Bytes& data) {
        std::memcpy(bytes_.data() + data_phys(logical), data.data(), data.size());
    }
    void put_meta(int k, const Bytes& block) { std::memcpy(bytes_.data() + meta_phys(k), block.data(), block.size()); }

    void build() {
        const Bytes sys = make_chunk_item(4ULL << 20, ondisk::kBgSystem, {{1, kSysLogical}});
        const Bytes meta_chunk = make_chunk_item(4ULL << 20, ondisk::kBgMetadata, {{1, kMetaPhys}});
        const Bytes data_chunk = make_chunk_item(4ULL << 20, ondisk::kBgData, {{1, kDataPhys}});
        const Bytes chunk_leaf = make_leaf(
            kNode, fsid_, kSysLogical, kGen, ondisk::kChunkTreeObjectid,
            {{256, ondisk::kChunkItemKey, kSysLogical, sys},
             {256, ondisk::kChunkItemKey, kMeta, meta_chunk},
             {256, ondisk::kChunkItemKey, kData, data_chunk}});
        std::memcpy(bytes_.data() + kSysLogical, chunk_leaf.data(), chunk_leaf.size());

        // Data.
        const Bytes keep = keep_data(), gone = gone_data(), stale = stale_data();
        put_data(kData + 0, keep);
        put_data(kData + 4096, gone);
        put_data(kData + 16384, stale);
        Bytes comp_disk(4096, 0);
        std::uint64_t comp_len = 0;
#ifdef BFR_HAVE_ZLIB
        if (opt_.with_zlib_file) {
            const Bytes plain = comp_plain();
            uLongf out_len = compressBound(static_cast<uLong>(plain.size()));
            Bytes z(out_len);
            compress2(z.data(), &out_len, plain.data(), static_cast<uLong>(plain.size()), 9);
            comp_len = out_len;
            std::memcpy(comp_disk.data(), z.data(), out_len);
        }
#endif
        const bool have_comp = comp_len != 0;
        put_data(kData + 12288, comp_disk);

        const std::uint64_t fs_owner = opt_.subvolume_layout ? 256 : 5;
        const Bytes root_dir = make_inode_item(0, 040755);
        auto file_inode = [](std::uint64_t size) { return make_inode_item(size, 0100644); };

        // k1: current fs leaf (gen 20). Only keep.txt is live.
        put_meta(1, make_leaf(kNode, fsid_, meta(1), kGen, fs_owner,
            {{256, ondisk::kInodeItemKey, 0, root_dir},
             {256, ondisk::kDirIndexKey, 2, make_dir_item(257, ondisk::kFtRegFile, "keep.txt")},
             {257, ondisk::kInodeItemKey, 0, file_inode(4096)},
             {257, ondisk::kInodeRefKey, 256, inode_ref(2, "keep.txt")},
             {257, ondisk::kExtentDataKey, 0, extent_regular(kData, 4096, 0, 4096, 4096, 0)}}));
        // k2: current csum leaf.
        put_meta(2, make_leaf(kNode, fsid_, meta(2), kGen, 7,
            {{ondisk::kExtentCsumObjectid, ondisk::kExtentCsumKey, kData, csum_item(keep)}}));
        // k0: current root tree.
        std::vector<BuilderItem> root_items = {
            {1, ondisk::kRootItemKey, 0, make_root_item(kGen, meta(0), 0, 1)},
            {3, ondisk::kRootItemKey, 0, make_root_item(kGen, kSysLogical, 0, 1)},
            {5, ondisk::kRootItemKey, 0, make_root_item(kGen, opt_.subvolume_layout ? meta(9) : meta(1), 0, 1)},
            {7, ondisk::kRootItemKey, 0, make_root_item(kGen, meta(2), 0, 1)}};
        if (opt_.subvolume_layout) {
            Bytes item256 = make_root_item(kGen, meta(1), 0, 1);
            if (opt_.snapshot_tree) {
                util::put_le64(item256.data() + ondisk::root::generation_v2, kGen);
                for (int i = 0; i < 16; ++i) item256[ondisk::root::uuid + i] = static_cast<std::uint8_t>(0xA0 + i);
            }
            root_items.push_back({256, ondisk::kRootItemKey, 0, item256});
            // ROOT_BACKREF (256 -> parent 5): dirid, sequence, name_len, name.
            Bytes backref(18 + 1, 0);
            util::put_le64(backref.data(), 256);
            util::put_le16(backref.data() + 16, 1);
            backref[18] = '@';
            root_items.push_back({256, ondisk::kRootBackrefKey, 5, backref});
            if (opt_.snapshot_tree) {
                Bytes item257 = make_root_item(kGen, meta(10), 0, 1);
                util::put_le64(item257.data() + ondisk::root::generation_v2, kGen);
                for (int i = 0; i < 16; ++i) {
                    item257[ondisk::root::uuid + i] = static_cast<std::uint8_t>(0xB0 + i);
                    item257[ondisk::root::parent_uuid + i] = static_cast<std::uint8_t>(0xA0 + i);
                }
                root_items.push_back({257, ondisk::kRootItemKey, 0, item257});
                put_meta(10, make_leaf(kNode, fsid_, meta(10), kGen, 257,
                    {{256, ondisk::kInodeItemKey, 0, root_dir},
                     {256, ondisk::kDirIndexKey, 2, make_dir_item(300, ondisk::kFtRegFile, "snap.txt")},
                     {300, ondisk::kInodeItemKey, 0, file_inode(8192)},
                     {300, ondisk::kInodeRefKey, 256, inode_ref(2, "snap.txt")},
                     {300, ondisk::kExtentDataKey, 0, extent_regular(kData + 4096, 8192, 0, 8192, 8192, 0)}}));
            }
            // k9: the top-level tree, with one directory entry that points at tree 256.
            put_meta(9, make_leaf(kNode, fsid_, meta(9), kGen, 5,
                {{256, ondisk::kInodeItemKey, 0, root_dir},
                 {256, ondisk::kDirIndexKey, 2, make_dir_item(256, ondisk::kFtDir, "@", ondisk::kRootItemKey)}}));
        }
        put_meta(0, make_leaf(kNode, fsid_, meta(0), kGen, 1, root_items));

        // k4: old fs leaf (gen 15).
        std::vector<BuilderItem> old_fs = {
            {256, ondisk::kInodeItemKey, 0, root_dir},
            {256, ondisk::kDirIndexKey, 2, make_dir_item(257, ondisk::kFtRegFile, "keep.txt")},
            {256, ondisk::kDirIndexKey, 3, make_dir_item(258, ondisk::kFtRegFile, "gone.txt")},
        };
        if (have_comp) old_fs.push_back({256, ondisk::kDirIndexKey, 4, make_dir_item(259, ondisk::kFtRegFile, "comp.txt")});
        old_fs.push_back({256, ondisk::kDirIndexKey, 5, make_dir_item(262, ondisk::kFtRegFile, "reused.bin")});
        old_fs.push_back({256, ondisk::kDirIndexKey, 6, make_dir_item(258, ondisk::kFtRegFile, "gone-link.txt")});  // hard link
        old_fs.push_back({257, ondisk::kInodeItemKey, 0, file_inode(4096)});
        old_fs.push_back({257, ondisk::kInodeRefKey, 256, inode_ref(2, "keep.txt")});
        old_fs.push_back({257, ondisk::kExtentDataKey, 0, extent_regular(kData, 4096, 0, 4096, 4096, 0)});
        old_fs.push_back({258, ondisk::kInodeItemKey, 0, make_inode_item(8192, 0100644, 1700000000)});
        old_fs.push_back({258, ondisk::kInodeRefKey, 256, inode_ref(3, "gone.txt")});
        old_fs.push_back({258, ondisk::kExtentDataKey, 0, extent_regular(kData + 4096, 8192, 0, 8192, 8192, 0)});
        if (have_comp) {
            old_fs.push_back({259, ondisk::kInodeItemKey, 0, file_inode(16384)});
            old_fs.push_back({259, ondisk::kInodeRefKey, 256, inode_ref(4, "comp.txt")});
            old_fs.push_back({259, ondisk::kExtentDataKey, 0, extent_regular(kData + 12288, 4096, 0, 16384, 16384, 1)});
        }
        old_fs.push_back({262, ondisk::kInodeItemKey, 0, file_inode(8192)});
        old_fs.push_back({262, ondisk::kInodeRefKey, 256, inode_ref(5, "reused.bin")});
        old_fs.push_back({262, ondisk::kExtentDataKey, 0, extent_regular(kData, 8192, 0, 8192, 8192, 0)});
        put_meta(4, make_leaf(kNode, fsid_, meta(4), 15, fs_owner, old_fs));

        // k5: old csum leaf: keep (1 sector), gone (2), comp's compressed sector (1).
        Bytes old_csums = crcs(keep);
        const Bytes gone_c = crcs(gone);
        old_csums.insert(old_csums.end(), gone_c.begin(), gone_c.end());
        const Bytes comp_c = crcs(comp_disk);
        old_csums.insert(old_csums.end(), comp_c.begin(), comp_c.end());
        put_meta(5, make_leaf(kNode, fsid_, meta(5), 15, 7,
            {{ondisk::kExtentCsumObjectid, ondisk::kExtentCsumKey, kData, old_csums}}));
        // k3: old root tree.
        std::vector<BuilderItem> old_root_items = {
            {1, ondisk::kRootItemKey, 0, make_root_item(15, meta(3), 0, 1)},
            {3, ondisk::kRootItemKey, 0, make_root_item(15, kSysLogical, 0, 1)},
            {5, ondisk::kRootItemKey, 0, make_root_item(15, opt_.subvolume_layout ? meta(9) : meta(4), 0, 1)},
            {7, ondisk::kRootItemKey, 0, make_root_item(15, meta(5), 0, 1)}};
        if (opt_.subvolume_layout) old_root_items.push_back({256, ondisk::kRootItemKey, 0, make_root_item(15, meta(4), 0, 1)});
        put_meta(3, make_leaf(kNode, fsid_, meta(3), 15, 1, old_root_items));

        // k6: stale fs leaf (gen 12), not referenced by any root: stale.bin has an
        // inode and a name; inline.txt has only a directory entry and an inline extent.
        put_meta(6, make_leaf(kNode, fsid_, meta(6), 12, fs_owner,
            {{256, ondisk::kDirIndexKey, 7, make_dir_item(261, ondisk::kFtRegFile, "inline.txt")},
             {260, ondisk::kInodeItemKey, 0, file_inode(8192)},
             {260, ondisk::kInodeRefKey, 256, inode_ref(6, "stale.bin")},
             {260, ondisk::kExtentDataKey, 0, extent_regular(kData + 16384, 8192, 0, 8192, 8192, 0)},
             {261, ondisk::kExtentDataKey, 0, extent_inline(inline_text())}}));
        // k7: stale csum leaf for stale.bin.
        put_meta(7, make_leaf(kNode, fsid_, meta(7), 12, 7,
            {{ondisk::kExtentCsumObjectid, ondisk::kExtentCsumKey, kData + 16384, csum_item(stale)}}));
        if (opt_.truncated_file) {
            put_data(kData + 24576, shred_data());
            Bytes xattr = make_dir_item(0, 8, "user.note");
            util::put_le16(xattr.data() + ondisk::dir::data_len, 4);
            xattr.insert(xattr.end(), {'k', 'e', 'p', 't'});
            put_meta(11, make_leaf(kNode, fsid_, meta(11), 13, fs_owner,
                {{270, ondisk::kInodeItemKey, 0, make_inode_item(8192, 0100644, 1700000100)},
                 {270, ondisk::kInodeRefKey, 256, inode_ref(8, "shred.bin")},
                 {270, ondisk::kXattrItemKey, 0x1234, xattr},
                 {270, ondisk::kExtentDataKey, 0, extent_regular(kData + 24576, 8192, 0, 8192, 8192, 0)},
                 {271, ondisk::kInodeItemKey, 0, make_inode_item(6, 0120777, 1700000100)},
                 {271, ondisk::kInodeRefKey, 256, inode_ref(9, "link")},
                 {271, ondisk::kExtentDataKey, 0, extent_inline("target")}}));
            put_meta(12, make_leaf(kNode, fsid_, meta(12), 14, fs_owner,
                {{270, ondisk::kInodeItemKey, 0, make_inode_item(0, 0100644, 1700000200)}}));
            put_meta(13, make_leaf(kNode, fsid_, meta(13), 13, 7,
                {{ondisk::kExtentCsumObjectid, ondisk::kExtentCsumKey, kData + 24576, csum_item(shred_data())}}));
        }
        // k8: a block that fails its checksum.
        std::memset(bytes_.data() + meta_phys(8), 0xEE, kNode);

        write_superblock();
    }

    void write_superblock() {
        Bytes sb(ondisk::kSuperblockSize, 0);
        std::memcpy(sb.data() + ondisk::sb::fsid, fsid_, 16);
        util::put_le64(sb.data() + ondisk::sb::bytenr, ondisk::kSuperblockOffsets[0]);
        std::memcpy(sb.data() + ondisk::sb::magic, ondisk::kMagic, 8);
        util::put_le64(sb.data() + ondisk::sb::generation, kGen);
        util::put_le64(sb.data() + ondisk::sb::root, meta(0));
        util::put_le64(sb.data() + ondisk::sb::chunk_root, kSysLogical);
        util::put_le64(sb.data() + ondisk::sb::total_bytes, kSize);
        util::put_le64(sb.data() + ondisk::sb::bytes_used, 1 << 20);
        util::put_le64(sb.data() + ondisk::sb::root_dir_objectid, 6);
        util::put_le64(sb.data() + ondisk::sb::num_devices, 1);
        util::put_le32(sb.data() + ondisk::sb::sectorsize, 4096);
        util::put_le32(sb.data() + ondisk::sb::nodesize, static_cast<std::uint32_t>(kNode));
        util::put_le32(sb.data() + ondisk::sb::stripesize, 4096);
        util::put_le64(sb.data() + ondisk::sb::chunk_root_generation, kGen);
        util::put_le64(sb.data() + ondisk::sb::incompat_flags, 0x1 | 0x8 | 0x100);
        util::put_le16(sb.data() + ondisk::sb::csum_type, 0);
        util::put_le64(sb.data() + ondisk::sb::dev_item, 1);
        std::memcpy(sb.data() + ondisk::sb::label, "recovery", 8);
        const Bytes key = encode_key_at(256, ondisk::kChunkItemKey, kSysLogical);
        const Bytes sys = make_chunk_item(4ULL << 20, ondisk::kBgSystem, {{1, kSysLogical}});
        std::memcpy(sb.data() + ondisk::sb::sys_chunk_array, key.data(), key.size());
        std::memcpy(sb.data() + ondisk::sb::sys_chunk_array + key.size(), sys.data(), sys.size());
        util::put_le32(sb.data() + ondisk::sb::sys_chunk_array_size, static_cast<std::uint32_t>(key.size() + sys.size()));

        if (opt_.backups_in_superblock) {
            // Slot = generation % 4: gen 15 -> slot 3, gen 17 -> slot 1.
            write_backup(sb, 3, meta(3), 15, meta(4), meta(5));
            if (opt_.second_backup_unreadable) write_backup(sb, 1, meta(8), 17, meta(8), meta(8));
        }
        seal_block(sb);
        std::memcpy(bytes_.data() + ondisk::kSuperblockOffsets[0], sb.data(), sb.size());
    }

    static void write_backup(Bytes& sb, int slot, std::uint64_t tree_root, std::uint64_t gen,
                             std::uint64_t fs_root, std::uint64_t csum_root) {
        std::uint8_t* b = sb.data() + ondisk::sb::super_roots + static_cast<std::size_t>(slot) * ondisk::kBackupRootSize;
        util::put_le64(b + ondisk::backup::tree_root, tree_root);
        util::put_le64(b + ondisk::backup::tree_root_gen, gen);
        util::put_le64(b + ondisk::backup::chunk_root, kSysLogical);
        util::put_le64(b + ondisk::backup::chunk_root_gen, gen);
        util::put_le64(b + ondisk::backup::fs_root, fs_root);
        util::put_le64(b + ondisk::backup::fs_root_gen, gen);
        util::put_le64(b + ondisk::backup::csum_root, csum_root);
        util::put_le64(b + ondisk::backup::csum_root_gen, gen);
        util::put_le64(b + ondisk::backup::total_bytes, kSize);
        util::put_le64(b + ondisk::backup::num_devices, 1);
    }

    Options opt_;
    Bytes bytes_;
    std::uint8_t fsid_[16];
};

}  // namespace bfr::testing
