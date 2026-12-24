#include "core/metadata/tree_walk.h"

#include <algorithm>
#include <cstring>
#include <unordered_set>
#include <utility>

#include "core/metadata/csum.h"
#include "core/metadata/ondisk.h"
#include "core/util/endian.h"

namespace bfr::metadata {

bool operator<(const ItemKey& a, const ItemKey& b) {
    if (a.object_id != b.object_id) return a.object_id < b.object_id;
    if (a.type != b.type) return a.type < b.type;
    return a.offset < b.offset;
}

bool operator==(const ItemKey& a, const ItemKey& b) {
    return a.object_id == b.object_id && a.type == b.type && a.offset == b.offset;
}

namespace {

using util::le32;
using util::le64;
namespace hdr = ondisk::hdr;

ItemKey read_key(const std::uint8_t* p) {
    ItemKey key;
    key.object_id = le64(p);
    key.type = p[8];
    key.offset = le64(p + 9);
    return key;
}

// Everything a walk needs, kept in one place so the recursion stays short.
struct Walk {
    const image::Image& image;
    const ChunkMap& map;
    const WalkOptions& options;
    const ItemVisitor& on_item;
    const NodeVisitor& on_node;
    WalkStats& stats;
    std::string& error;

    std::unordered_set<std::uint64_t> visited;
    bool stop = false;  // set when the walk ends early without an error (a cap)

    // One read buffer per tree level. A recursion visits children at level-1, so
    // a buffer is never overwritten while its node is still being iterated.
    std::array<std::vector<std::uint8_t>, ondisk::kMaxLevel + 1> buffers;
    // Reused by read_node; only live during the call.
    std::vector<std::uint64_t> copies;
    // Reused for each leaf item so the data vector keeps its capacity instead of
    // allocating once per item. The visitor must not retain the reference.
    TreeItem item;

    bool damaged(std::uint64_t lba, const std::string& reason) {
        if (options.skip_damaged) {
            stats.damaged.push_back({lba, reason});
            return true;
        }
        error = "node at logical " + std::to_string(lba) + ": " + reason;
        return false;
    }

    // Reads and validates one node. On a validation failure returns false and
    // sets `why`; the caller decides whether that is fatal.
    bool read_node(std::uint64_t lba, std::uint8_t expected_level, std::vector<std::uint8_t>* buffer,
                   std::uint64_t* physical_used, std::string* why) {
        if (!map.locate(lba, options.nodesize, &copies)) {
            *why = "address does not map into one supported chunk";
            return false;
        }

        buffer->resize(options.nodesize);
        std::string last_failure = "no copy could be read";
        for (std::uint64_t physical : copies) {
            std::string io_error;
            if (!image.read_at(physical, buffer->data(), buffer->size(), io_error)) {
                last_failure = io_error;
                continue;
            }
            const std::uint8_t* b = buffer->data();
            if (options.verify_csum && !csum::block_checksum_ok(b, buffer->size())) {
                last_failure = "checksum mismatch";
                continue;
            }
            if (options.check_fsid &&
                std::memcmp(b + hdr::fsid, options.fsid.data(), options.fsid.size()) != 0) {
                last_failure = "fsid does not match this filesystem";
                continue;
            }
            if (le64(b + hdr::bytenr) != lba) {
                last_failure = "header bytenr " + std::to_string(le64(b + hdr::bytenr)) +
                               " does not match the address it was read for";
                continue;
            }
            if (b[hdr::level] != expected_level) {
                last_failure = "level " + std::to_string(b[hdr::level]) + " but the parent expects " +
                               std::to_string(expected_level);
                continue;
            }
            *physical_used = physical;
            return true;
        }
        *why = last_failure;
        return false;
    }

    // Returns false to abort the whole walk (error is set).
    bool visit(std::uint64_t lba, std::uint8_t level) {
        if (stop) return true;

        if (!visited.insert(lba).second) {
            return damaged(lba, "reached twice (a loop, or a node shared inside one tree)");
        }
        if (stats.nodes >= options.max_nodes) {
            stats.truncated = true;
            stop = true;
            return true;
        }
        if (level > ondisk::kMaxLevel) return damaged(lba, "level above the btrfs maximum");

        std::vector<std::uint8_t>& buffer = buffers[level];
        std::uint64_t physical = 0;
        std::string why;
        if (!read_node(lba, level, &buffer, &physical, &why)) return damaged(lba, why);

        const std::uint8_t* b = buffer.data();
        const std::uint32_t nritems = le32(b + hdr::nritems);
        const bool leaf = level == 0;
        const std::size_t slot_size = leaf ? ondisk::kItemSize : ondisk::kKeyPtrSize;
        const std::size_t capacity = (options.nodesize - ondisk::kHeaderSize) / slot_size;
        if (nritems > capacity) {
            return damaged(lba, "nritems " + std::to_string(nritems) + " exceeds what a node holds");
        }

        ++stats.nodes;
        if (on_node) {
            NodeInfo info;
            info.lba = lba;
            info.physical = physical;
            info.generation = le64(b + hdr::generation);
            info.owner = le64(b + hdr::owner);
            info.nritems = nritems;
            info.level = level;
            if (!on_node(info, error)) {
                if (error.empty()) error = "walk aborted by the node visitor";
                return false;
            }
        }

        // Validate the whole slot table before acting on any of it, so a damaged
        // node contributes nothing rather than a prefix.
        ItemKey previous;
        for (std::uint32_t i = 0; i < nritems; ++i) {
            const std::uint8_t* slot = b + ondisk::kHeaderSize + i * slot_size;
            const ItemKey key = read_key(slot);
            if (i != 0 && key < previous) {
                return damaged(lba, "keys are out of order at slot " + std::to_string(i));
            }
            previous = key;
            if (leaf) {
                const std::uint64_t data_start = ondisk::kHeaderSize + le32(slot + 17);
                const std::uint64_t data_size = le32(slot + 21);
                const std::uint64_t slots_end = ondisk::kHeaderSize + nritems * slot_size;
                if (data_start < slots_end || data_start + data_size > options.nodesize) {
                    return damaged(lba, "item " + std::to_string(i) + " has data outside the leaf");
                }
            }
        }

        for (std::uint32_t i = 0; i < nritems && !stop; ++i) {
            const std::uint8_t* slot = b + ondisk::kHeaderSize + i * slot_size;
            if (!leaf) {
                if (!visit(le64(slot + 17), static_cast<std::uint8_t>(level - 1))) return false;
                continue;
            }

            ++stats.items;
            if (on_item) {
                item.key = read_key(slot);
                item.leaf_lba = lba;
                const std::uint64_t data_start = ondisk::kHeaderSize + le32(slot + 17);
                const std::uint32_t data_size = le32(slot + 21);
                item.data.assign(b + data_start, b + data_start + data_size);
                if (!on_item(item, error)) {
                    if (error.empty()) error = "walk aborted by the item visitor";
                    return false;
                }
            }
            if (options.max_items != 0 && stats.items >= options.max_items) {
                stats.truncated = true;
                stop = true;
            }
        }
        return true;
    }
};

}  // namespace

TreeWalker::TreeWalker(const image::Image& image, const ChunkMap& map)
    : image_(image), map_(map) {}

bool TreeWalker::Run(const RootNode& root, const WalkOptions& options, const ItemVisitor& on_item,
                     const NodeVisitor& on_node, WalkStats* stats, std::string& error) {
    WalkStats local;
    WalkStats& out = stats != nullptr ? *stats : local;
    out = WalkStats{};
    error.clear();

    if (options.nodesize < 4096 || (options.nodesize & (options.nodesize - 1)) != 0) {
        error = "walk options carry an invalid nodesize";
        return false;
    }

    Walk walk{image_, map_, options, on_item, on_node, out, error, {}, false, {}, {}, {}};
    return walk.visit(root.lba, root.level);
}

}  // namespace bfr::metadata
