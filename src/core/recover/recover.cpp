#include "core/recover/recover.h"

#include "core/recover/filter.h"

#include <algorithm>
#include <map>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <set>
#include <sstream>
#include <unordered_map>

#include "core/metadata/csum.h"
#include "core/metadata/fs_tree.h"
#include "core/metadata/ondisk.h"
#include "core/metadata/root_tree.h"
#include "core/metadata/tree_walk.h"
#include "core/util/endian.h"

namespace bfr::recover {
namespace fs = std::filesystem;
namespace od = ondisk;
using metadata::ItemKey;
using metadata::RootNode;
using metadata::TreeItem;
using metadata::TreeWalker;
using metadata::WalkOptions;
using metadata::WalkStats;
using util::le16;
using util::le32;
using util::le64;

const char* kind_name(Kind kind) {
    return kind == Kind::Deleted ? "deleted" : "previous_version";
}

namespace {

constexpr std::uint64_t kRootDirInode = 256;
constexpr std::uint64_t kMaxDiskBytes = 1ULL << 30;  // sanity bound on one extent read
constexpr std::uint32_t kModeTypeMask = 0170000;
constexpr std::uint32_t kModeReg = 0100000;
constexpr std::uint32_t kModeDir = 0040000;
constexpr std::uint32_t kModeLnk = 0120000;
constexpr std::size_t kMaxVersions = 8;      // history kept per inode / extent key
constexpr std::size_t kMaxXattrsPerInode = 256;
constexpr std::size_t kMaxXattrValue = 65536;
constexpr std::size_t kMaxSymlinkTarget = 4096;
constexpr std::size_t kMaxEarlierStates = 6;  // earlier versions rebuilt for one emptied file

// ---- tree blocks ---------------------------------------------------------------------

struct BlockHeader {
    std::uint64_t bytenr = 0;
    std::uint64_t generation = 0;
    std::uint64_t owner = 0;
    std::uint32_t nritems = 0;
    std::uint8_t level = 0;
};

bool check_block(const std::uint8_t* block, std::uint32_t nodesize, std::uint64_t lba,
                 const metadata::Uuid& fsid, BlockHeader* h) {
    if (!metadata::csum::block_checksum_ok(block, nodesize)) return false;
    if (std::equal(fsid.begin(), fsid.end(), block + od::hdr::fsid) == false) return false;
    h->bytenr = le64(block + od::hdr::bytenr);
    if (h->bytenr != lba) return false;
    h->generation = le64(block + od::hdr::generation);
    h->owner = le64(block + od::hdr::owner);
    h->nritems = le32(block + od::hdr::nritems);
    h->level = block[od::hdr::level];
    if (h->level > od::kMaxLevel) return false;
    const std::uint64_t entry = h->level == 0 ? od::kItemSize : od::kKeyPtrSize;
    if (od::kHeaderSize + static_cast<std::uint64_t>(h->nritems) * entry > nodesize) return false;
    return true;
}

// Calls fn(key, data, size) for each item of a validated leaf. Items whose data
// range falls outside the block are skipped, not trusted.
template <typename Fn>
void for_each_leaf_item(const std::uint8_t* block, std::uint32_t nodesize, std::uint32_t nritems,
                        Fn&& fn) {
    const std::uint64_t items_end = od::kHeaderSize + static_cast<std::uint64_t>(nritems) * od::kItemSize;
    for (std::uint32_t i = 0; i < nritems; ++i) {
        const std::uint8_t* it = block + od::kHeaderSize + static_cast<std::size_t>(i) * od::kItemSize;
        ItemKey key;
        key.object_id = le64(it);
        key.type = it[8];
        key.offset = le64(it + 9);
        const std::uint64_t off = le32(it + od::kKeySize);
        const std::uint64_t size = le32(it + od::kKeySize + 4);
        const std::uint64_t start = od::kHeaderSize + off;
        if (start < items_end || start + size > nodesize) continue;
        fn(key, block + start, static_cast<std::size_t>(size));
    }
}

// ---- item pool -----------------------------------------------------------------------

struct InodeInfo {
    std::uint64_t size = 0;
    std::uint32_t mode = 0;
    std::uint32_t nlink = 0;
    std::uint64_t gen = 0;
    std::uint64_t mtime = 0, ctime = 0, otime = 0;
};

struct NameRef {
    std::uint64_t parent = 0;
    std::string name;
    std::uint64_t index = 0;
    bool operator<(const NameRef& o) const {
        if (parent != o.parent) return parent < o.parent;
        if (index != o.index) return index < o.index;
        return name < o.name;
    }
    bool operator==(const NameRef& o) const { return parent == o.parent && name == o.name; }
};

// Items of one subvolume tree, merged from one complete tree or from many leaves.
// When the same key shows up twice, the item from the higher-generation leaf wins.
struct TreePool {
    std::map<std::uint64_t, InodeInfo> inodes;
    std::map<std::uint64_t, std::vector<NameRef>> names;  // child inode -> its names
    std::map<std::uint64_t, std::map<std::uint64_t, FileExtent>> extents;
    std::map<std::pair<std::uint64_t, std::uint64_t>, std::uint64_t> extent_gen;
    std::set<std::uint64_t> dirs;
    std::uint64_t records = 0;

    // Older versions of items, kept only for items found in leaves with a known generation
    // (the stale-leaf sweep). Each distinct content is stored once, with the first generation
    // it was seen at; at most kMaxVersions per key (the earliest and the latest are kept).
    struct InodeVersion { std::uint64_t gen = 0; InodeInfo info; };
    struct ExtentVersion { std::uint64_t gen = 0; FileExtent extent; };
    std::map<std::uint64_t, std::vector<InodeVersion>> inode_hist;
    std::map<std::pair<std::uint64_t, std::uint64_t>, std::vector<ExtentVersion>> extent_hist;
    // inode -> attribute name -> (generation, value)
    std::map<std::uint64_t, std::map<std::string, std::pair<std::uint64_t, std::string>>> xattrs;

    template <typename V>
    static void trim_history(std::vector<V>* v) {
        if (v->size() <= kMaxVersions) return;
        std::sort(v->begin(), v->end(), [](const V& a, const V& b) { return a.gen < b.gen; });
        v->erase(v->begin() + static_cast<std::ptrdiff_t>(kMaxVersions / 2));
    }

    static bool same_extent(const FileExtent& a, const FileExtent& b) {
        return a.file_offset == b.file_offset && a.type == b.type && a.compression == b.compression &&
               a.disk_bytenr == b.disk_bytenr && a.disk_num_bytes == b.disk_num_bytes && a.offset == b.offset &&
               a.num_bytes == b.num_bytes && a.ram_bytes == b.ram_bytes && a.inline_data == b.inline_data;
    }

    void note_inode(std::uint64_t ino, const InodeInfo& info, std::uint64_t gen) {
        if (gen == 0) return;
        auto& v = inode_hist[ino];
        for (InodeVersion& e : v) {
            if (e.info.size == info.size && e.info.mtime == info.mtime && e.info.ctime == info.ctime &&
                e.info.mode == info.mode) {
                e.gen = std::min(e.gen, gen);
                return;
            }
        }
        v.push_back({gen, info});
        trim_history(&v);
    }

    void note_extent(const std::pair<std::uint64_t, std::uint64_t>& key, const FileExtent& ext, std::uint64_t gen) {
        if (gen == 0) return;
        auto& v = extent_hist[key];
        for (ExtentVersion& e : v) {
            if (same_extent(e.extent, ext)) {
                e.gen = std::min(e.gen, gen);
                return;
            }
        }
        v.push_back({gen, ext});
        trim_history(&v);
    }

    void add_name(std::uint64_t child, NameRef ref) {
        auto& v = names[child];
        if (std::find(v.begin(), v.end(), ref) == v.end()) v.push_back(std::move(ref));
    }

    void add(const ItemKey& key, const std::uint8_t* data, std::size_t size, std::uint64_t leaf_gen) {
        switch (key.type) {
            case od::kInodeItemKey: {
                if (size < od::kInodeItemSize) return;
                InodeInfo info;
                info.size = le64(data + od::inode::size);
                info.nlink = le32(data + od::inode::nlink);
                info.mode = le32(data + od::inode::mode);
                info.mtime = le64(data + od::inode::mtime);
                info.ctime = le64(data + od::inode::ctime);
                info.otime = le64(data + od::inode::otime);
                info.gen = leaf_gen;
                note_inode(key.object_id, info, leaf_gen);
                auto it = inodes.find(key.object_id);
                if (it != inodes.end() && it->second.gen > leaf_gen) return;
                inodes[key.object_id] = info;
                if ((info.mode & kModeTypeMask) == kModeDir) dirs.insert(key.object_id);
                ++records;
                break;
            }
            case od::kInodeRefKey: {
                // key = (inode, INODE_REF, parent); item = packed {index u64, name_len u16, name}
                std::size_t at = 0;
                while (size - at >= 10) {
                    const std::uint64_t index = le64(data + at);
                    const std::size_t len = le16(data + at + 8);
                    if (at + 10 + len > size) break;
                    add_name(key.object_id, {key.offset, std::string(reinterpret_cast<const char*>(data + at + 10), len), index});
                    at += 10 + len;
                    ++records;
                }
                break;
            }
            case od::kDirIndexKey: {
                // key = (parent, DIR_INDEX, index); item = dir_item(s)
                std::size_t at = 0;
                while (size - at >= od::kDirItemHeaderSize) {
                    const std::uint8_t* d = data + at;
                    const std::size_t name_len = le16(d + od::dir::name_len);
                    const std::size_t data_len = le16(d + od::dir::data_len);
                    if (at + od::kDirItemHeaderSize + name_len + data_len > size) break;
                    const std::uint64_t child = le64(d + od::dir::location);
                    const std::uint8_t child_key_type = d[od::dir::location + 8];
                    if (child_key_type == od::kInodeItemKey) {
                        add_name(child, {key.object_id,
                                         std::string(reinterpret_cast<const char*>(d + od::dir::name), name_len),
                                         key.offset});
                        if (d[od::dir::type] == od::kFtDir) dirs.insert(child);
                    }
                    at += od::kDirItemHeaderSize + name_len + data_len;
                    ++records;
                }
                break;
            }
            case od::kExtentDataKey: {
                FileExtent e;
                std::string why;
                if (!decode_file_extent(key.offset, data, size, &e, &why)) return;
                const auto gk = std::make_pair(key.object_id, key.offset);
                note_extent(gk, e, leaf_gen);
                auto g = extent_gen.find(gk);
                if (g != extent_gen.end() && g->second > leaf_gen) return;
                extent_gen[gk] = leaf_gen;
                extents[key.object_id][key.offset] = std::move(e);
                ++records;
                break;
            }
            case od::kXattrItemKey: {
                std::size_t at = 0;
                while (size - at >= od::kDirItemHeaderSize) {
                    const std::uint8_t* d = data + at;
                    const std::size_t name_len = le16(d + od::dir::name_len);
                    const std::size_t data_len = le16(d + od::dir::data_len);
                    if (at + od::kDirItemHeaderSize + name_len + data_len > size) break;
                    if (name_len > 0 && data_len <= kMaxXattrValue) {
                        std::string name(reinterpret_cast<const char*>(d + od::dir::name), name_len);
                        auto& slot = xattrs[key.object_id];
                        const auto found = slot.find(name);
                        if (found != slot.end() ? found->second.first <= leaf_gen : slot.size() < kMaxXattrsPerInode) {
                            slot[name] = {leaf_gen, std::string(reinterpret_cast<const char*>(d + od::dir::name + name_len),
                                                                data_len)};
                        }
                    }
                    at += od::kDirItemHeaderSize + name_len + data_len;
                    ++records;
                }
                break;
            }
            default: break;
        }
    }
};

// ---- candidates from a pool -------------------------------------------------------------

struct PathResult {
    std::string path;
    bool complete = true;
};

std::string safe_component(const std::string& name, std::uint64_t inode, bool* changed) {
    if (metadata::is_safe_component(name)) return name;
    *changed = true;
    return "__unsafe_name_" + std::to_string(inode);
}

PathResult resolve_path(const TreePool& pool, std::uint64_t inode) {
    PathResult out;
    std::vector<std::string> parts;
    std::set<std::uint64_t> seen;
    std::uint64_t cur = inode;
    bool reached_root = false;
    bool changed = false;
    for (int depth = 0; depth < 4096; ++depth) {
        if (cur == kRootDirInode) { reached_root = true; break; }
        if (!seen.insert(cur).second) break;  // loop
        auto it = pool.names.find(cur);
        if (it == pool.names.end() || it->second.empty()) {
            if (depth == 0) parts.push_back("ino_" + std::to_string(inode));
            else parts.push_back("__lost_parent_" + std::to_string(cur));
            break;
        }
        std::vector<NameRef> refs = it->second;
        std::sort(refs.begin(), refs.end());
        parts.push_back(safe_component(refs.front().name, cur, &changed));
        cur = refs.front().parent;
    }
    std::reverse(parts.begin(), parts.end());
    if (!reached_root) parts.insert(parts.begin(), parts.empty() || parts.front().rfind("ino_", 0) != 0 ? "__unrooted" : "__unnamed");
    for (std::size_t i = 0; i < parts.size(); ++i) out.path += (i ? "/" : "") + parts[i];
    out.complete = reached_root && !changed;
    return out;
}

// The paths of a hard-linked inode other than the one resolve_path picks (the first name by
// parent, index, name). Each is the path of its parent directory plus that name.
std::vector<std::string> other_names(const TreePool& pool, std::uint64_t inode) {
    std::vector<std::string> out;
    const auto it = pool.names.find(inode);
    if (it == pool.names.end() || it->second.size() < 2) return out;
    std::vector<NameRef> refs = it->second;
    std::sort(refs.begin(), refs.end());
    for (std::size_t i = 1; i < refs.size(); ++i) {
        bool changed = false;
        const std::string leaf = safe_component(refs[i].name, inode, &changed);
        const std::string parent = refs[i].parent == kRootDirInode ? std::string() : resolve_path(pool, refs[i].parent).path;
        out.push_back(parent.empty() ? leaf : parent + "/" + leaf);
    }
    return out;
}

std::string extents_signature(const Candidate& c) {
    std::ostringstream sig;
    sig << c.size << '|' << c.has_inode;
    for (const FileExtent& e : c.extents) {
        sig << ';' << e.file_offset << ',' << e.disk_bytenr << ',' << e.disk_num_bytes << ','
            << e.offset << ',' << e.num_bytes << ',' << int(e.compression) << ',' << int(e.type);
        if (e.type == od::kExtentInline) {
            sig << ',' << e.inline_data.size() << ','
                << metadata::csum::crc32c(e.inline_data.data(), e.inline_data.size());
        }
    }
    return sig.str();
}

// Earlier states of a file whose newest inode says "0 bytes" (shred -u, truncate, > file).
// Each generation at which the file's extent map changed gives one state: for every extent
// key, the newest version first seen at or before that generation. Only distinct states are
// returned, earliest first, and each is marked earlier_version (tier capped at T3). The
// data is not trusted here; analyze() checks it against the data checksums as for any file.
std::vector<Candidate> earlier_states(const TreePool& pool, const Candidate& base) {
    std::vector<Candidate> out;
    std::set<std::uint64_t> gens;
    for (auto it = pool.extent_hist.lower_bound({base.inode, 0});
         it != pool.extent_hist.end() && it->first.first == base.inode; ++it) {
        for (const auto& v : it->second) gens.insert(v.gen);
    }
    const auto ih = pool.inode_hist.find(base.inode);
    std::set<std::string> seen;
    seen.insert(extents_signature(base));
    for (std::uint64_t g : gens) {
        Candidate c = base;
        c.extents.clear();
        std::uint64_t max_end = 0;
        for (auto it = pool.extent_hist.lower_bound({base.inode, 0});
             it != pool.extent_hist.end() && it->first.first == base.inode; ++it) {
            const FileExtent* pick = nullptr;
            std::uint64_t pick_gen = 0;
            for (const auto& v : it->second) {
                if (v.gen <= g && (pick == nullptr || v.gen >= pick_gen)) {
                    pick = &v.extent;
                    pick_gen = v.gen;
                }
            }
            if (pick != nullptr) {
                c.extents.push_back(*pick);
                max_end = std::max(max_end, pick->file_end());
            }
        }
        if (c.extents.empty()) continue;
        const TreePool::InodeVersion* chosen = nullptr;
        if (ih != pool.inode_hist.end()) {
            for (const auto& v : ih->second) {
                if (v.info.size > 0 && v.gen <= g && (chosen == nullptr || v.gen >= chosen->gen)) chosen = &v;
            }
        }
        if (chosen != nullptr) {
            c.size = chosen->info.size;
            c.mtime = chosen->info.mtime;
            c.ctime = chosen->info.ctime;
            c.evidence.size_inferred = false;
        } else {
            c.size = max_end;
            c.evidence.size_inferred = true;
        }
        c.generation = g;
        c.evidence.earlier_version = true;
        if (!seen.insert(extents_signature(c)).second) continue;
        out.push_back(std::move(c));
        if (out.size() >= kMaxEarlierStates) break;
    }
    return out;
}

std::vector<Candidate> reconstruct(const TreePool& pool, MetaSource source, std::uint64_t source_gen,
                                   bool walk_complete) {
    std::vector<Candidate> out;
    std::set<std::uint64_t> inos;
    for (const auto& kv : pool.inodes) inos.insert(kv.first);
    for (const auto& kv : pool.extents) inos.insert(kv.first);
    for (std::uint64_t ino : inos) {
        if (ino <= kRootDirInode) continue;
        if (pool.dirs.count(ino)) continue;
        const auto inode_it = pool.inodes.find(ino);
        const bool has_inode = inode_it != pool.inodes.end();
        const std::uint32_t type_bits = has_inode ? (inode_it->second.mode & kModeTypeMask) : kModeReg;
        if (type_bits != kModeReg && type_bits != kModeLnk) continue;
        const auto ext_it = pool.extents.find(ino);
        if (!has_inode && ext_it == pool.extents.end()) continue;

        Candidate c;
        const PathResult pr = resolve_path(pool, ino);
        c.path = pr.path;
        c.links = other_names(pool, ino);
        c.inode = ino;
        c.has_inode = has_inode;
        c.is_symlink = type_bits == kModeLnk;
        {
            const auto xa = pool.xattrs.find(ino);
            if (xa != pool.xattrs.end()) {
                for (const auto& kv : xa->second) c.xattrs.emplace_back(kv.first, kv.second.second);
            }
        }
        std::uint64_t gen = source_gen;
        if (has_inode) {
            c.size = inode_it->second.size;
            c.mode = inode_it->second.mode;
            c.orphan_inode = inode_it->second.nlink == 0;
            c.mtime = inode_it->second.mtime;
            c.ctime = inode_it->second.ctime;
            c.otime = inode_it->second.otime;
            if (source == MetaSource::StaleLeaves) gen = std::max(gen, inode_it->second.gen);
        }
        std::uint64_t max_end = 0;
        if (ext_it != pool.extents.end()) {
            for (const auto& kv : ext_it->second) {
                c.extents.push_back(kv.second);
                max_end = std::max(max_end, kv.second.file_end());
                if (source == MetaSource::StaleLeaves) {
                    const auto g = pool.extent_gen.find({ino, kv.first});
                    if (g != pool.extent_gen.end()) gen = std::max(gen, g->second);
                }
            }
        }
        if (!has_inode) c.size = max_end;
        c.generation = gen;
        c.evidence.source = source;
        c.evidence.metadata_complete = source == MetaSource::OldRoot ? walk_complete : true;
        c.evidence.inode_present = has_inode;
        c.evidence.name_complete = pr.complete;
        c.evidence.size_inferred = !has_inode;
        if (source == MetaSource::StaleLeaves && has_inode && !c.is_symlink && c.size == 0) {
            for (Candidate& earlier : earlier_states(pool, c)) out.push_back(std::move(earlier));
        }
        out.push_back(std::move(c));
    }
    return out;
}

struct LiveRange {
    std::uint64_t start = 0;
    std::uint64_t end = 0;
};

// ---- checksum lookup ----------------------------------------------------------------------

class CsumIndex {
  public:
    void set_needed(std::vector<LiveRange> ranges, std::uint32_t sectorsize) {
        sectorsize_ = sectorsize;
        std::sort(ranges.begin(), ranges.end(),
                  [](const LiveRange& a, const LiveRange& b) { return a.start < b.start; });
        needed_.clear();
        for (const LiveRange& r : ranges) {
            if (!needed_.empty() && r.start <= needed_.back().end) {
                needed_.back().end = std::max(needed_.back().end, r.end);
            } else {
                needed_.push_back(r);
            }
        }
    }

    void add_item(std::uint64_t start, const std::uint8_t* data, std::size_t size) {
        const std::size_t sectors = size / 4;
        for (std::size_t i = 0; i < sectors; ++i) {
            const std::uint64_t logical = start + static_cast<std::uint64_t>(i) * sectorsize_;
            if (!needed(logical)) continue;
            const std::uint32_t crc = le32(data + i * 4);
            auto& v = by_sector_[logical];
            if (std::find(v.begin(), v.end(), crc) == v.end()) v.push_back(crc);
        }
    }

    const std::vector<std::uint32_t>* find(std::uint64_t logical) const {
        auto it = by_sector_.find(logical);
        return it == by_sector_.end() ? nullptr : &it->second;
    }

  private:
    bool needed(std::uint64_t logical) const {
        auto it = std::upper_bound(needed_.begin(), needed_.end(), logical,
                                   [](std::uint64_t v, const LiveRange& r) { return v < r.start; });
        if (it == needed_.begin()) return false;
        --it;
        return logical >= it->start && logical < it->end;
    }

    std::uint32_t sectorsize_ = 4096;
    std::vector<LiveRange> needed_;
    std::unordered_map<std::uint64_t, std::vector<std::uint32_t>> by_sector_;
};

struct ByteSink {
    virtual ~ByteSink() = default;
    virtual bool write_at(std::uint64_t offset, const std::uint8_t* data, std::size_t len,
                          std::string* error) = 0;
};

// Collects a small file in memory (a symlink target).
struct MemSink final : ByteSink {
    std::string data;
    bool write_at(std::uint64_t offset, const std::uint8_t* bytes, std::size_t len, std::string* error) override {
        if (offset + len > kMaxSymlinkTarget) {
            *error = "symlink target is longer than " + std::to_string(kMaxSymlinkTarget) + " bytes";
            return false;
        }
        if (data.size() < offset + len) data.resize(static_cast<std::size_t>(offset + len));
        std::copy(bytes, bytes + len, data.begin() + static_cast<std::ptrdiff_t>(offset));
        return true;
    }
};

struct FileSink final : ByteSink {
    std::ofstream out;
    std::uint64_t written = 0;
    bool write_at(std::uint64_t offset, const std::uint8_t* data, std::size_t len,
                  std::string* error) override {
        out.seekp(static_cast<std::streamoff>(offset));
        out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
        if (!out) {
            *error = "write failed";
            return false;
        }
        written += len;
        return true;
    }
};

}  // namespace

// ---- Recoverer -------------------------------------------------------------------------------

struct Recoverer::Impl {
    const image::Image& image;
    const metadata::ChunkMap& map;
    const metadata::Superblock& sb;
    RecoverOptions opts;

    std::vector<Candidate> candidates;
    std::vector<SourceReport> sources;
    SweepStats sweep;
    std::vector<std::string> warnings;
    bool complete = true;
    bool found = false;

    std::vector<RootNode> csum_roots;
    std::vector<std::pair<std::uint64_t, std::uint64_t>> sweep_csum_leaves;  // lba, generation
    std::vector<LiveRange> live_ranges;       // sorted by start
    std::vector<std::uint64_t> live_prefix_max;
    CsumIndex csum;

    Impl(const image::Image& i, const metadata::ChunkMap& m, const metadata::Superblock& s, RecoverOptions o)
        : image(i), map(m), sb(s), opts(std::move(o)) {}

    void warn(std::string text) { warnings.push_back(std::move(text)); }

    bool read_block(std::uint64_t lba, std::vector<std::uint8_t>* block, BlockHeader* h) const {
        std::vector<std::uint64_t> copies;
        if (!map.locate(lba, sb.nodesize, &copies)) return false;
        block->resize(sb.nodesize);
        for (std::uint64_t phys : copies) {
            std::string err;
            if (!image.read_at(phys, block->data(), block->size(), err)) continue;
            if (check_block(block->data(), sb.nodesize, lba, sb.node_fsid(), h)) return true;
        }
        return false;
    }

    // Walks one complete tree into `pool`. Returns false when the root itself is unusable.
    bool walk_into_pool(const RootNode& root, TreePool* pool, WalkStats* stats, std::string* error) {
        WalkOptions w;
        w.nodesize = sb.nodesize;
        w.fsid = sb.node_fsid();
        w.skip_damaged = true;
        TreeWalker walker(image, map);
        return walker.Run(
            root, w,
            [&](const TreeItem& item, std::string&) {
                pool->add(item.key, item.data.data(), item.data.size(), 0);
                return true;
            },
            nullptr, stats, *error);
    }

    void add_live_range(const std::map<std::uint64_t, std::map<std::uint64_t, FileExtent>>& extents) {
        for (const auto& per_inode : extents) {
            for (const auto& kv : per_inode.second) {
                const FileExtent& e = kv.second;
                if (e.type != od::kExtentRegular || e.disk_bytenr == 0 || e.disk_num_bytes == 0) continue;
                live_ranges.push_back({e.disk_bytenr, e.disk_bytenr + e.disk_num_bytes});
            }
        }
    }

    // True when [start,end) overlaps a live extent that is not exactly this extent.
    bool overlaps_other_live(std::uint64_t start, std::uint64_t end) const {
        auto it = std::lower_bound(live_ranges.begin(), live_ranges.end(), end,
                                   [](const LiveRange& r, std::uint64_t v) { return r.start < v; });
        std::size_t i = static_cast<std::size_t>(it - live_ranges.begin());
        while (i > 0) {
            --i;
            if (live_prefix_max[i] <= start) break;
            const LiveRange& r = live_ranges[i];
            if (r.end > start && r.start < end && !(r.start == start && r.end == end)) return true;
        }
        return false;
    }

    void finish_live_ranges() {
        std::sort(live_ranges.begin(), live_ranges.end(), [](const LiveRange& a, const LiveRange& b) {
            return a.start != b.start ? a.start < b.start : a.end < b.end;
        });
        live_prefix_max.resize(live_ranges.size());
        std::uint64_t m = 0;
        for (std::size_t i = 0; i < live_ranges.size(); ++i) {
            m = std::max(m, live_ranges[i].end);
            live_prefix_max[i] = m;
        }
    }

    bool find(std::string* error);
    bool find_live(const std::set<std::string>& paths, std::string* error);
    void run_sweep(TreePool* pool);
    bool analyze(std::string* error);
    bool process(const Candidate& c, Evidence* ev, std::uint64_t* bytes_read, ByteSink* sink,
                 std::string* error);
};

Recoverer::Recoverer(const image::Image& image, const metadata::ChunkMap& map,
                     const metadata::Superblock& superblock, RecoverOptions options)
    : impl_(std::make_unique<Impl>(image, map, superblock, std::move(options))) {}
Recoverer::~Recoverer() = default;

bool Recoverer::find(std::string* error) { return impl_->find(error); }
bool Recoverer::find_live(const std::set<std::string>& paths, std::string* error) {
    return impl_->find_live(paths, error);
}
std::size_t Recoverer::apply_filter(const CandidateFilter& filter) {
    auto& all = impl_->candidates;
    const std::size_t before = all.size();
    all.erase(std::remove_if(all.begin(), all.end(),
                             [&](const Candidate& c) {
                                 return !filter_keeps(filter, c.path, kind_name(c.kind));
                             }),
              all.end());
    return before - all.size();
}
bool Recoverer::analyze(std::string* error) { return impl_->analyze(error); }
const std::vector<Candidate>& Recoverer::candidates() const { return impl_->candidates; }
const std::vector<SourceReport>& Recoverer::sources() const { return impl_->sources; }
const SweepStats& Recoverer::sweep() const { return impl_->sweep; }
const std::vector<std::string>& Recoverer::warnings() const { return impl_->warnings; }
bool Recoverer::complete() const { return impl_->complete; }

void Recoverer::Impl::run_sweep(TreePool* pool) {
    sweep.ran = true;
    std::vector<std::uint8_t> buffer;
    constexpr std::uint64_t kBuffer = 4ULL << 20;
    for (const metadata::Chunk& chunk : map.chunks()) {
        if (!chunk.IsSupported() || !chunk.IsMetadata() || chunk.stripes.empty()) continue;
        const std::uint64_t phys0 = chunk.stripes[0].physical_offset;
        for (std::uint64_t base = 0; base + sb.nodesize <= chunk.length; base += kBuffer) {
            const std::uint64_t len = std::min<std::uint64_t>(kBuffer, chunk.length - base);
            const std::uint64_t usable = len - len % sb.nodesize;
            if (usable == 0) break;
            buffer.resize(static_cast<std::size_t>(usable));
            std::string err;
            if (!image.read_at(phys0 + base, buffer.data(), buffer.size(), err)) {
                ++sweep.unreadable_ranges;
                continue;
            }
            for (std::uint64_t off = 0; off < usable; off += sb.nodesize) {
                if (opts.max_scan_bytes != 0 && sweep.bytes_scanned >= opts.max_scan_bytes) {
                    sweep.truncated = true;
                    return;
                }
                if (pool->records >= opts.max_records) {
                    sweep.truncated = true;
                    return;
                }
                sweep.bytes_scanned += sb.nodesize;
                ++sweep.blocks_examined;
                const std::uint8_t* block = buffer.data() + off;
                const std::uint64_t lba = chunk.logical + base + off;
                BlockHeader h;
                if (!check_block(block, sb.nodesize, lba, sb.node_fsid(), &h)) continue;
                ++sweep.valid_blocks;
                if (h.level != 0) continue;
                ++sweep.valid_leaves;
                if (h.owner == opts.fs_root_id) {
                    ++sweep.fs_leaves;
                    for_each_leaf_item(block, sb.nodesize, h.nritems,
                                       [&](const ItemKey& key, const std::uint8_t* d, std::size_t n) {
                                           pool->add(key, d, n, h.generation);
                                       });
                } else if (h.owner == od::kCsumTreeObjectid) {
                    ++sweep.csum_leaves;
                    sweep_csum_leaves.push_back({lba, h.generation});
                }
            }
        }
    }
}

bool Recoverer::Impl::find_live(const std::set<std::string>& paths, std::string* error) {
    candidates.clear();
    sources.clear();
    csum_roots.clear();
    live_ranges.clear();
    finish_live_ranges();
    found = false;

    metadata::RootTreeResult roots;
    if (!metadata::read_root_tree(image, map, sb, roots, *error)) return false;
    const metadata::RootIdState* st = roots.find(opts.fs_root_id);
    const metadata::RootItem* item = st == nullptr ? nullptr : st->current();
    if (item == nullptr || item->bytenr == 0) {
        *error = "root " + std::to_string(opts.fs_root_id) + " has no usable current item";
        return false;
    }
    TreePool live;
    WalkStats ws;
    if (!walk_into_pool(RootNode{item->bytenr, item->level}, &live, &ws, error)) return false;
    complete = ws.damaged.empty() && !ws.truncated;
    for (Candidate& c : reconstruct(live, MetaSource::OldRoot, sb.generation, complete)) {
        if (paths.count(c.path) != 0) candidates.push_back(std::move(c));
    }
    const metadata::RootIdState* cs = roots.find(od::kCsumTreeObjectid);
    if (cs != nullptr && cs->current() != nullptr && cs->current()->bytenr != 0) {
        csum_roots.push_back({cs->current()->bytenr, cs->current()->level});
    }
    found = true;
    return true;
}

bool Recoverer::Impl::find(std::string* error) {
    candidates.clear();
    sources.clear();
    csum_roots.clear();
    live_ranges.clear();
    bool live_known = false;
    std::map<std::pair<std::string, std::uint64_t>, std::string> live_sig;

    // Current tree: what is live, and where the current checksum tree is.
    metadata::RootTreeResult current_roots;
    std::string rt_error;
    const bool roots_ok = metadata::read_root_tree(image, map, sb, current_roots, rt_error);
    if (!roots_ok) {
        warn("current root tree unreadable (" + rt_error +
             "); files cannot be told apart from live ones, every finding is reported as deleted");
        complete = false;
    } else {
        SourceReport rep;
        rep.kind = "current";
        rep.generation = sb.generation;
        rep.bytenr = sb.root;
        const metadata::RootIdState* st = current_roots.find(opts.fs_root_id);
        const metadata::RootItem* item = st == nullptr ? nullptr : st->current();
        if (item != nullptr && item->bytenr != 0) {
            TreePool live;
            WalkStats ws;
            std::string we;
            if (walk_into_pool(RootNode{item->bytenr, item->level}, &live, &ws, &we)) {
                rep.ok = true;
                rep.complete = ws.damaged.empty() && !ws.truncated;
                rep.damaged_nodes = ws.damaged.size();
                live_known = true;
                if (!rep.complete) {
                    warn("current tree of root " + std::to_string(opts.fs_root_id) +
                         " is damaged; some live files may be reported as deleted");
                    complete = false;
                }
                std::vector<Candidate> live_files = reconstruct(live, MetaSource::OldRoot, sb.generation, rep.complete);
                rep.files = live_files.size();
                for (const Candidate& c : live_files) live_sig[{c.path, c.inode}] = extents_signature(c);
                add_live_range(live.extents);
            } else {
                rep.detail = we;
                warn("current tree of root " + std::to_string(opts.fs_root_id) + " unreadable: " + we);
                complete = false;
            }
        } else {
            rep.detail = "root " + std::to_string(opts.fs_root_id) + " has no usable current item";
            warn(rep.detail);
            complete = false;
        }
        sources.push_back(rep);
        const metadata::RootIdState* cs = current_roots.find(od::kCsumTreeObjectid);
        if (cs != nullptr && cs->current() != nullptr && cs->current()->bytenr != 0) {
            csum_roots.push_back({cs->current()->bytenr, cs->current()->level});
        }
    }
    finish_live_ranges();

    // Older roots from the superblock's backup slots.
    std::vector<const metadata::BackupRoot*> chosen;
    for (const metadata::BackupRoot& b : sb.backup_roots) {
        if (b.tree_root == sb.root && b.tree_root_gen == sb.generation) continue;
        chosen.push_back(&b);
    }
    if (opts.only_generation) {
        std::vector<const metadata::BackupRoot*> one;
        for (const auto* b : chosen) if (b->tree_root_gen == *opts.only_generation) one.push_back(b);
        if (one.empty()) {
            std::string have;
            for (const auto* b : chosen) have += (have.empty() ? "" : ", ") + std::to_string(b->tree_root_gen);
            *error = "no backup root has generation " + std::to_string(*opts.only_generation) +
                     (have.empty() ? " (the superblock lists none)" : " (available: " + have + ")");
            return false;
        }
        chosen = one;
    } else if (!opts.all_generations && chosen.size() > 1) {
        chosen.resize(1);  // newest only; backup_roots is sorted newest first
    }

    std::vector<Candidate> raw;

    // Snapshots of the chosen subvolume: each is a complete, current tree, so a file that is
    // missing from the chosen tree but present there is deleted and fully readable.
    if (opts.include_snapshots) {
        const metadata::RootIdState* target = roots_ok ? current_roots.find(opts.fs_root_id) : nullptr;
        const metadata::RootItem* target_item = target == nullptr ? nullptr : target->current();
        if (target_item == nullptr || !target_item->has_uuids) {
            warn("snapshots were requested but root " + std::to_string(opts.fs_root_id) +
                 " has no readable uuid, so its snapshots cannot be identified");
            complete = false;
        } else {
            for (const metadata::RootIdState& state : current_roots.states) {
                const metadata::RootItem* item = state.current();
                if (state.root_id == opts.fs_root_id || item == nullptr || item->bytenr == 0) continue;
                if (state.root_id != od::kFsTreeObjectid && state.root_id < 256) continue;
                if (!item->has_uuids || item->parent_uuid != target_item->uuid) continue;

                SourceReport rep;
                rep.kind = "snapshot";
                rep.generation = item->generation;
                rep.bytenr = item->bytenr;
                rep.detail = "root " + std::to_string(state.root_id);
                TreePool pool;
                WalkStats ws;
                std::string we;
                if (!walk_into_pool(RootNode{item->bytenr, item->level}, &pool, &ws, &we)) {
                    rep.detail += ": tree unreadable: " + we;
                    warn("snapshot " + rep.detail);
                    complete = false;
                    sources.push_back(rep);
                    continue;
                }
                rep.ok = true;
                rep.complete = ws.damaged.empty() && !ws.truncated;
                rep.damaged_nodes = ws.damaged.size();
                if (!rep.complete) {
                    warn("snapshot " + std::to_string(state.root_id) + " is damaged (" +
                         std::to_string(ws.damaged.size()) + " node(s)); files from it are rated down");
                    complete = false;
                }
                std::vector<Candidate> files = reconstruct(pool, MetaSource::OldRoot, item->generation, rep.complete);
                rep.files = files.size();
                for (Candidate& c : files) {
                    c.origin = "snapshot " + std::to_string(state.root_id);
                    raw.push_back(std::move(c));
                }
                sources.push_back(rep);
            }
        }
    }

    for (const metadata::BackupRoot* b : chosen) {
        SourceReport rep;
        rep.kind = "backup_root";
        rep.generation = b->tree_root_gen;
        rep.bytenr = b->tree_root;

        RootNode fs_node{0, 0};
        metadata::Superblock old_sb = sb;
        old_sb.root = b->tree_root;
        old_sb.root_level = b->tree_root_level;
        old_sb.generation = b->tree_root_gen;
        metadata::RootTreeResult old_roots;
        std::string oe;
        if (metadata::read_root_tree(image, map, old_sb, old_roots, oe)) {
            const metadata::RootIdState* st = old_roots.find(opts.fs_root_id);
            if (st != nullptr && !st->items.empty() && st->items.front().bytenr != 0) {
                fs_node = {st->items.front().bytenr, st->items.front().level};
            }
            const metadata::RootIdState* cs = old_roots.find(od::kCsumTreeObjectid);
            if (cs != nullptr && !cs->items.empty() && cs->items.front().bytenr != 0) {
                csum_roots.push_back({cs->items.front().bytenr, cs->items.front().level});
            }
        } else {
            rep.detail = "old root tree unreadable: " + oe;
        }
        if (fs_node.lba == 0 && opts.fs_root_id == od::kFsTreeObjectid && b->fs_root != 0) {
            fs_node = {b->fs_root, b->fs_root_level};
            rep.detail += (rep.detail.empty() ? "" : "; ") + std::string("used the backup entry's fs_root");
        }
        if (b->csum_root != 0) csum_roots.push_back({b->csum_root, b->csum_root_level});

        if (fs_node.lba == 0) {
            if (rep.detail.empty()) rep.detail = "no location for root " + std::to_string(opts.fs_root_id);
            warn("backup root generation " + std::to_string(b->tree_root_gen) + ": " + rep.detail);
            complete = false;
            sources.push_back(rep);
            continue;
        }
        TreePool pool;
        WalkStats ws;
        std::string we;
        if (!walk_into_pool(fs_node, &pool, &ws, &we)) {
            rep.detail += (rep.detail.empty() ? "" : "; ") + std::string("tree unreadable: ") + we;
            warn("backup root generation " + std::to_string(b->tree_root_gen) + ": " + rep.detail);
            complete = false;
            sources.push_back(rep);
            continue;
        }
        rep.ok = true;
        rep.complete = ws.damaged.empty() && !ws.truncated;
        rep.damaged_nodes = ws.damaged.size();
        if (!rep.complete) {
            warn("backup root generation " + std::to_string(b->tree_root_gen) + " is partly overwritten (" +
                 std::to_string(ws.damaged.size()) + " damaged node(s)); files from it are rated down");
            complete = false;
        }
        std::vector<Candidate> files = reconstruct(pool, MetaSource::OldRoot, b->tree_root_gen, rep.complete);
        rep.files = files.size();
        for (Candidate& c : files) {
            c.seen_generations.push_back(b->tree_root_gen);
            raw.push_back(std::move(c));
        }
        sources.push_back(rep);
    }

    if (opts.find_deleted) {
        TreePool pool;
        run_sweep(&pool);
        SourceReport rep;
        rep.kind = "stale_sweep";
        rep.ok = true;
        rep.complete = !sweep.truncated && sweep.unreadable_ranges == 0;
        std::vector<Candidate> files = reconstruct(pool, MetaSource::StaleLeaves, 0, true);
        rep.files = files.size();
        rep.detail = std::to_string(sweep.valid_leaves) + " valid leaves, " + std::to_string(sweep.fs_leaves) +
                     " of root " + std::to_string(opts.fs_root_id);
        if (sweep.truncated) {
            warn("sweep stopped at its limit; later metadata was not examined");
            complete = false;
        }
        if (sweep.unreadable_ranges != 0) {
            warn("sweep could not read " + std::to_string(sweep.unreadable_ranges) + " metadata range(s)");
            complete = false;
        }
        for (Candidate& c : files) raw.push_back(std::move(c));
        sources.push_back(rep);
    }

    // Classify against the live tree, merge identical findings, mark ambiguity.
    struct Merged { Candidate c; };
    std::map<std::tuple<std::string, std::uint64_t, std::string>, Candidate> merged;
    for (Candidate& c : raw) {
        const std::string sig = extents_signature(c);
        const auto live = live_sig.find({c.path, c.inode});
        if (live != live_sig.end()) {
            if (live->second == sig) continue;  // still the same as the live file
            c.kind = Kind::PreviousVersion;
        } else {
            c.kind = Kind::Deleted;
        }
        auto key = std::make_tuple(c.path, c.inode, sig);
        auto it = merged.find(key);
        if (it == merged.end()) {
            merged.emplace(std::move(key), std::move(c));
            continue;
        }
        Candidate& have = it->second;
        for (std::uint64_t g : c.seen_generations) {
            if (std::find(have.seen_generations.begin(), have.seen_generations.end(), g) == have.seen_generations.end()) {
                have.seen_generations.push_back(g);
            }
        }
        const bool better = (c.evidence.source == MetaSource::OldRoot && have.evidence.source != MetaSource::OldRoot) ||
                            (c.evidence.source == have.evidence.source && c.generation > have.generation);
        if (better) {
            auto gens = have.seen_generations;
            have = std::move(c);
            have.seen_generations = std::move(gens);
        }
    }
    std::map<std::string, int> per_path;
    for (auto& kv : merged) ++per_path[kv.second.path];
    for (auto& kv : merged) {
        Candidate c = std::move(kv.second);
        c.evidence.ambiguous = per_path[c.path] > 1;
        std::sort(c.seen_generations.begin(), c.seen_generations.end());
        candidates.push_back(std::move(c));
    }
    std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
        if (a.path != b.path) return a.path < b.path;
        return a.generation > b.generation;
    });
    if (!live_known && !candidates.empty()) complete = false;
    found = true;
    return true;
}

bool Recoverer::Impl::process(const Candidate& c, Evidence* ev, std::uint64_t* bytes_read,
                              ByteSink* sink, std::string* error) {
    const std::uint32_t sector = sb.sectorsize ? sb.sectorsize : 4096;
    *ev = c.evidence;
    ev->sectors_total = ev->sectors_matched = ev->sectors_mismatched = ev->sectors_no_csum = 0;
    ev->extents_total = ev->extents_unreadable = ev->gap_bytes = 0;
    ev->data_reused = false;
    std::uint64_t cursor = 0;
    std::uint64_t covered = 0;
    std::vector<std::uint8_t> raw, plain;

    for (const FileExtent& e : c.extents) {
        if (e.num_bytes == 0) continue;
        std::uint64_t skip = 0;
        if (e.file_offset < cursor) {
            skip = cursor - e.file_offset;
            if (skip >= e.num_bytes) continue;
        } else if (e.file_offset > cursor) {
            ev->gap_bytes += e.file_offset - cursor;
        }
        ++ev->extents_total;
        const std::uint8_t* bytes = nullptr;  // the extent's file bytes starting at e.offset
        std::size_t avail = 0;

        if (e.type == od::kExtentPrealloc || (e.type == od::kExtentRegular && e.disk_bytenr == 0)) {
            // unwritten or a hole: reads as zeros, nothing to confirm
            cursor = std::max(cursor, e.file_end());
            continue;
        }

        if (e.type == od::kExtentInline) {
            if (e.compression == 0) {
                bytes = e.inline_data.data();
                avail = e.inline_data.size();
            } else {
                std::string derr;
                if (!decompress(e.compression, e.inline_data.data(), e.inline_data.size(),
                                static_cast<std::size_t>(e.ram_bytes), sector, &plain, &derr)) {
                    ++ev->extents_unreadable;
                    cursor = std::max(cursor, e.file_end());
                    continue;
                }
                bytes = plain.data();
                avail = plain.size();
            }
        } else {
            if (e.disk_num_bytes == 0 || e.disk_num_bytes > kMaxDiskBytes) {
                ++ev->extents_unreadable;
                cursor = std::max(cursor, e.file_end());
                continue;
            }
            if (overlaps_other_live(e.disk_bytenr, e.disk_bytenr + e.disk_num_bytes)) ev->data_reused = true;
            std::vector<std::uint64_t> copies;
            if (!map.locate(e.disk_bytenr, e.disk_num_bytes, &copies)) {
                ++ev->extents_unreadable;
                cursor = std::max(cursor, e.file_end());
                continue;
            }
            // Choose the copy that matches its checksums best (DUP data has two).
            bool have = false;
            std::uint64_t best_match = 0, best_mismatch = ~0ULL, best_nocsum = 0;
            std::vector<std::uint8_t> tmp(static_cast<std::size_t>(e.disk_num_bytes));
            for (std::uint64_t phys : copies) {
                std::string rerr;
                if (!image.read_at(phys, tmp.data(), tmp.size(), rerr)) continue;
                std::uint64_t m = 0, mm = 0, nc = 0;
                for (std::size_t off = 0; off + sector <= tmp.size(); off += sector) {
                    const std::vector<std::uint32_t>* want = csum.find(e.disk_bytenr + off);
                    if (want == nullptr) { ++nc; continue; }
                    const std::uint32_t got = metadata::csum::crc32c(tmp.data() + off, sector);
                    if (std::find(want->begin(), want->end(), got) != want->end()) ++m; else ++mm;
                }
                if (!have || mm < best_mismatch || (mm == best_mismatch && m > best_match)) {
                    have = true;
                    best_match = m; best_mismatch = mm; best_nocsum = nc;
                    raw = tmp;
                }
                if (mm == 0) break;
            }
            if (!have) {
                ++ev->extents_unreadable;
                cursor = std::max(cursor, e.file_end());
                continue;
            }
            ev->sectors_total += best_match + best_mismatch + best_nocsum;
            ev->sectors_matched += best_match;
            ev->sectors_mismatched += best_mismatch;
            ev->sectors_no_csum += best_nocsum;
            if (e.compression == 0) {
                bytes = raw.data() + e.offset;
                avail = raw.size() > e.offset ? raw.size() - static_cast<std::size_t>(e.offset) : 0;
            } else {
                std::string derr;
                if (!decompress(e.compression, raw.data(), raw.size(), static_cast<std::size_t>(e.ram_bytes),
                                sector, &plain, &derr)) {
                    ++ev->extents_unreadable;
                    cursor = std::max(cursor, e.file_end());
                    continue;
                }
                bytes = plain.data() + e.offset;
                avail = plain.size() > e.offset ? plain.size() - static_cast<std::size_t>(e.offset) : 0;
            }
        }

        const std::uint64_t want_bytes = e.num_bytes - skip;
        if (skip >= avail || avail - skip < want_bytes) {
            ++ev->extents_unreadable;  // the extent claims more bytes than it holds
            cursor = std::max(cursor, e.file_end());
            continue;
        }
        if (sink != nullptr && !sink->write_at(e.file_offset + skip, bytes + skip,
                                              static_cast<std::size_t>(want_bytes), error)) {
            return false;
        }
        covered += want_bytes;
        cursor = std::max(cursor, e.file_end());
    }
    if (c.size > cursor) ev->gap_bytes += c.size - cursor;
    *bytes_read = covered;
    return true;
}

bool Recoverer::Impl::analyze(std::string* error) {
    if (!found) {
        *error = "find() has not run";
        return false;
    }
    if (!opts.read_data) return true;
    std::vector<LiveRange> needed;
    for (const Candidate& c : candidates) {
        for (const FileExtent& e : c.extents) {
            if (e.type == od::kExtentRegular && e.disk_bytenr != 0 && e.disk_num_bytes != 0) {
                needed.push_back({e.disk_bytenr, e.disk_bytenr + e.disk_num_bytes});
            }
        }
    }
    csum.set_needed(std::move(needed), sb.sectorsize ? sb.sectorsize : 4096);

    // Checksums: current csum tree, every backup csum tree, and stale csum leaves.
    for (const RootNode& root : csum_roots) {
        WalkOptions w;
        w.nodesize = sb.nodesize;
        w.fsid = sb.node_fsid();
        w.skip_damaged = true;
        TreeWalker walker(image, map);
        WalkStats ws;
        std::string we;
        walker.Run(
            root, w,
            [&](const TreeItem& item, std::string&) {
                if (item.key.object_id == od::kExtentCsumObjectid && item.key.type == od::kExtentCsumKey) {
                    csum.add_item(item.key.offset, item.data.data(), item.data.size());
                }
                return true;
            },
            nullptr, &ws, we);
    }
    for (const auto& leaf : sweep_csum_leaves) {
        std::vector<std::uint8_t> block;
        BlockHeader h;
        if (!read_block(leaf.first, &block, &h) || h.level != 0) continue;
        for_each_leaf_item(block.data(), sb.nodesize, h.nritems,
                           [&](const ItemKey& key, const std::uint8_t* d, std::size_t n) {
                               if (key.object_id == od::kExtentCsumObjectid && key.type == od::kExtentCsumKey) {
                                   csum.add_item(key.offset, d, n);
                               }
                           });
    }

    for (Candidate& c : candidates) {
        Evidence ev;
        std::uint64_t read = 0;
        std::string perr;
        MemSink target;
        if (!process(c, &ev, &read, c.is_symlink ? &target : nullptr, &perr)) {
            ev = c.evidence;
            ev.extents_total = c.extents.size();
            ev.extents_unreadable = c.extents.size();
        } else if (c.is_symlink) {
            // The target is the first c.size bytes, up to a NUL.
            std::string t = target.data.substr(0, static_cast<std::size_t>(std::min<std::uint64_t>(c.size, target.data.size())));
            const std::size_t nul = t.find('\0');
            c.symlink_target = nul == std::string::npos ? t : t.substr(0, nul);
        }
        c.evidence = ev;
        c.bytes_readable = read;
        c.state = data_state(ev, read);
        c.tier = assign_tier(ev, c.state);
        c.analyzed = true;

        std::ostringstream n;
        n << source_name(ev.source) << " gen " << c.generation;
        if (!c.seen_generations.empty() && ev.source == MetaSource::OldRoot) {
            n << " (seen in " << c.seen_generations.size() << " root" << (c.seen_generations.size() > 1 ? "s" : "") << ")";
        }
        n << "; sectors " << ev.sectors_matched << " ok/" << ev.sectors_mismatched << " bad/"
          << ev.sectors_no_csum << " unchecked";
        if (ev.extents_unreadable) n << "; " << ev.extents_unreadable << "/" << ev.extents_total << " extents unreadable";
        if (ev.gap_bytes) n << "; " << ev.gap_bytes << " gap bytes";
        if (ev.data_reused) n << "; blocks overlap live data";
        if (!ev.inode_present) n << "; no inode item";
        if (!ev.name_complete) n << "; path incomplete";
        if (c.orphan_inode) n << "; unlinked inode";
        if (!c.origin.empty()) n << "; from " << c.origin;
        if (!c.links.empty()) {
            n << "; also linked as";
            for (std::size_t i = 0; i < c.links.size(); ++i) n << (i ? ", " : " ") << c.links[i];
        }
        if (ev.ambiguous) n << "; other versions of this path exist";
        if (ev.earlier_version) n << "; earlier version of a file later truncated to 0 bytes";
        if (c.is_symlink) n << "; symlink -> " << (c.symlink_target.empty() ? "(target unreadable)" : c.symlink_target);
        if (!c.xattrs.empty()) n << "; " << c.xattrs.size() << " xattr" << (c.xattrs.size() > 1 ? "s" : "");
        c.notes = n.str();
    }
    return true;
}

ExtractOutcome Recoverer::extract(const Candidate& c, const std::string& destination, bool allow_overwrite) {
    ExtractOutcome out;
    std::error_code ec;
    if (fs::exists(fs::symlink_status(destination, ec)) && !allow_overwrite) {
        out.status = ExtractStatus::SkippedExists;
        out.detail = "already exists";
        return out;
    }
    fs::create_directories(fs::path(destination).parent_path(), ec);
    if (ec) {
        out.detail = "cannot create directory: " + ec.message();
        return out;
    }
    const std::string tmp = destination + ".partial";
    if (c.is_symlink) {
        // A recovered link is written as a text file holding its target. A real symlink is
        // never created: it could point outside the output folder.
        if (c.symlink_target.empty()) {
            out.detail = "symlink target could not be read";
            return out;
        }
        {
            std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
            f << c.symlink_target << '\n';
            if (!f) {
                fs::remove(tmp, ec);
                out.detail = "cannot write " + tmp;
                return out;
            }
        }
        fs::remove(destination, ec);
        fs::rename(tmp, destination, ec);
        if (ec) {
            fs::remove(tmp, ec);
            out.detail = "cannot move output into place: " + ec.message();
            return out;
        }
        out.status = ExtractStatus::Written;
        out.bytes_written = c.symlink_target.size() + 1;
        return out;
    }
    FileSink sink;
    sink.out.open(tmp, std::ios::binary | std::ios::trunc);
    if (!sink.out) {
        out.detail = "cannot open " + tmp;
        return out;
    }
    Evidence ev;
    std::uint64_t read = 0;
    std::string err;
    const bool ok = impl_->process(c, &ev, &read, &sink, &err);
    sink.out.close();
    if (!ok) {
        fs::remove(tmp, ec);
        out.detail = err;
        return out;
    }
    fs::resize_file(tmp, c.size, ec);
    if (ec) {
        fs::remove(tmp, ec);
        out.detail = "cannot size output";
        return out;
    }
    fs::rename(tmp, destination, ec);
    if (ec) {
        // rename onto an existing file can fail on some platforms
        std::error_code ec2;
        fs::remove(destination, ec2);
        fs::rename(tmp, destination, ec);
        if (ec) {
            fs::remove(tmp, ec2);
            out.detail = "cannot move output into place: " + ec.message();
            return out;
        }
    }
    out.status = ExtractStatus::Written;
    out.bytes_written = sink.written;
    return out;
}

}  // namespace bfr::recover
