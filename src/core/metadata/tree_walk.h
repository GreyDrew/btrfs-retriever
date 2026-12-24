#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/image/image.h"
#include "core/metadata/chunk_tree.h"

namespace bfr::metadata {

struct ItemKey {
    std::uint64_t object_id = 0;
    std::uint8_t type = 0;
    std::uint64_t offset = 0;
};

// btrfs key order: objectid, then type, then offset.
bool operator<(const ItemKey& a, const ItemKey& b);
bool operator==(const ItemKey& a, const ItemKey& b);

struct TreeItem {
    ItemKey key;
    std::vector<std::uint8_t> data;
    std::uint64_t leaf_lba = 0;  // logical address of the leaf this item came from
};

// One tree block as the walker saw it, delivered before its children.
struct NodeInfo {
    std::uint64_t lba = 0;
    std::uint64_t physical = 0;   // device offset the block was read from
    std::uint64_t generation = 0;
    std::uint64_t owner = 0;      // objectid of the tree this block belongs to
    std::uint32_t nritems = 0;
    std::uint8_t level = 0;
};

// Return false from a visitor to abort the walk; set `error` to say why.
using ItemVisitor = std::function<bool(const TreeItem& item, std::string& error)>;
using NodeVisitor = std::function<bool(const NodeInfo& node, std::string& error)>;

struct WalkOptions {
    std::uint32_t nodesize = 16384;
    std::array<std::uint8_t, 16> fsid{};  // node headers must carry this fsid
    bool check_fsid = true;
    bool verify_csum = true;
    std::uint64_t max_items = 0;          // 0 = unbounded; a cap for untrusted images
    std::uint64_t max_nodes = 4000000;    // a corrupt tree cannot make the walk endless
    // false: the first unreadable or inconsistent node ends the walk with an
    // error. true: it is recorded in WalkStats::damaged and the rest of the tree
    // is still walked, so a damaged image yields everything that survived.
    bool skip_damaged = false;
};

struct DamagedNode {
    std::uint64_t lba = 0;
    std::string reason;
};

struct WalkStats {
    std::uint64_t nodes = 0;
    std::uint64_t items = 0;
    bool truncated = false;  // stopped at a cap, not at the end of the tree
    std::vector<DamagedNode> damaged;
};

// The node to start from: a root pointer (lba and level) from the superblock or
// from a root item.
struct RootNode {
    std::uint64_t lba = 0;
    std::uint8_t level = 0;
};

// Depth-first traversal in key order: items arrive in ascending
// (objectid, type, offset) order across the whole tree.
//
// Each node is checked before it is trusted: it must map to a supported chunk,
// pass its checksum (on DUP the second copy is tried), carry the expected fsid,
// name its own address, and sit at the level its parent promised. A node visited
// twice is reported as damage, which is also what stops a loop.
//
// Not thread-safe.
class TreeWalker {
  public:
    TreeWalker(const image::Image& image, const ChunkMap& map);

    // `on_item` may be empty to walk blocks only; leaf items are then not copied.
    bool Run(const RootNode& root, const WalkOptions& options, const ItemVisitor& on_item,
             const NodeVisitor& on_node, WalkStats* stats, std::string& error);

  private:
    const image::Image& image_;
    const ChunkMap& map_;
};

}  // namespace bfr::metadata
