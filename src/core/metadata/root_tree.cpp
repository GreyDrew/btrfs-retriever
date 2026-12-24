#include "core/metadata/root_tree.h"

#include <algorithm>
#include <utility>

#include "core/metadata/ondisk.h"
#include "core/metadata/tree_walk.h"
#include "core/util/endian.h"

namespace bfr::metadata {
namespace {

using util::le16;
using util::le32;
using util::le64;
namespace rt = ondisk::root;

RootStatus classify(const std::vector<RootItem>& newest_first) {
    const RootItem& newest = newest_first.front();

    // Two items at the newest generation that disagree about where the root is.
    for (std::size_t i = 1; i < newest_first.size(); ++i) {
        const RootItem& other = newest_first[i];
        if (other.generation != newest.generation) break;
        if (other.bytenr != newest.bytenr) return RootStatus::Conflict;
    }

    if (newest.bytenr == 0) return RootStatus::Unresolved;
    if (newest.refs == 0) {
        return newest.drop_in_progress ? RootStatus::DropInProgress : RootStatus::Orphan;
    }
    return RootStatus::Current;
}

}  // namespace

const char* ToString(RootStatus status) {
    switch (status) {
        case RootStatus::Current: return "current";
        case RootStatus::Conflict: return "conflict";
        case RootStatus::Orphan: return "orphan";
        case RootStatus::DropInProgress: return "drop_in_progress";
        case RootStatus::Unresolved: return "unresolved";
    }
    return "unknown";
}

const RootIdState* RootTreeResult::find(std::uint64_t root_id) const {
    const auto it = std::lower_bound(
        states.begin(), states.end(), root_id,
        [](const RootIdState& state, std::uint64_t id) { return state.root_id < id; });
    return it != states.end() && it->root_id == root_id ? &*it : nullptr;
}

bool decode_root_item(std::uint64_t root_id, std::uint64_t key_offset, const std::uint8_t* data,
                      std::size_t size, RootItem* out, std::string* detail) {
    if (size < ondisk::kRootItemMinSize) {
        *detail = "root " + std::to_string(root_id) + ": item is shorter than a root item";
        return false;
    }

    RootItem item;
    item.root_id = root_id;
    item.key_offset = key_offset;
    item.generation = le64(data + rt::generation);
    item.dir_id = le64(data + rt::root_dirid);
    item.bytenr = le64(data + rt::bytenr);
    item.flags = le64(data + rt::flags);
    item.refs = le32(data + rt::refs);
    item.level = data[rt::level];
    item.drop_level = data[rt::drop_level];
    // drop_progress is a key; an all-zero key means no deletion was running.
    const std::uint8_t* progress = data + rt::drop_progress;
    item.drop_in_progress = le64(progress) != 0 || progress[8] != 0 || le64(progress + 9) != 0;

    if (size >= ondisk::kRootItemSize && le64(data + rt::generation_v2) == item.generation) {
        item.has_uuids = true;
        std::copy_n(data + rt::uuid, 16, item.uuid.begin());
        std::copy_n(data + rt::parent_uuid, 16, item.parent_uuid.begin());
    }

    if (item.level > ondisk::kMaxLevel) {
        *detail = "root " + std::to_string(root_id) + ": level " + std::to_string(item.level) +
                  " is above the btrfs maximum";
        return false;
    }

    *out = item;
    return true;
}

std::vector<RootIdState> classify_roots(std::vector<RootItem> items) {
    std::sort(items.begin(), items.end(), [](const RootItem& a, const RootItem& b) {
        if (a.root_id != b.root_id) return a.root_id < b.root_id;
        if (a.generation != b.generation) return a.generation > b.generation;  // newest first
        return a.key_offset > b.key_offset;
    });

    std::vector<RootIdState> states;
    for (std::size_t i = 0; i < items.size();) {
        std::size_t j = i;
        while (j < items.size() && items[j].root_id == items[i].root_id) ++j;

        RootIdState state;
        state.root_id = items[i].root_id;
        state.items.assign(items.begin() + static_cast<std::ptrdiff_t>(i),
                           items.begin() + static_cast<std::ptrdiff_t>(j));
        state.status = classify(state.items);
        states.push_back(std::move(state));
        i = j;
    }
    return states;
}

const RootName* RootTreeResult::name_of(std::uint64_t root_id) const {
    for (const RootName& entry : names) {
        if (entry.root_id == root_id) return &entry;
    }
    return nullptr;
}

RootTreeSummary summarize(const std::vector<RootIdState>& states) {
    RootTreeSummary summary;
    summary.distinct_ids = states.size();
    for (const RootIdState& state : states) {
        summary.superseded_items += state.items.size() - 1;
        switch (state.status) {
            case RootStatus::Current: ++summary.current; break;
            case RootStatus::Conflict: ++summary.conflict; break;
            case RootStatus::Orphan: ++summary.orphan; break;
            case RootStatus::DropInProgress: ++summary.drop_in_progress; break;
            case RootStatus::Unresolved: ++summary.unresolved; break;
        }
    }
    return summary;
}

bool read_root_tree(const image::Image& image, const ChunkMap& map, const Superblock& superblock,
                    RootTreeResult& out, std::string& error) {
    out = RootTreeResult{};

    WalkOptions options;
    options.nodesize = superblock.nodesize;
    options.fsid = superblock.node_fsid();
    options.skip_damaged = true;
    options.max_items = 4000000;  // bound the work on a corrupt root tree

    std::vector<RootItem> items;
    TreeWalker walker(image, map);
    WalkStats stats;
    const bool walked = walker.Run(
        RootNode{superblock.root, superblock.root_level}, options,
        [&](const TreeItem& item, std::string&) {
            if (item.key.type == ondisk::kRootBackrefKey) {
                // root_ref: dirid u64, sequence u64, name_len u16, then the name.
                constexpr std::size_t kHeader = 18;
                if (item.data.size() >= kHeader) {
                    const std::size_t name_len = le16(item.data.data() + 16);
                    if (item.data.size() >= kHeader + name_len) {
                        RootName entry;
                        entry.root_id = item.key.object_id;
                        entry.parent_id = item.key.offset;
                        entry.dir_id = le64(item.data.data());
                        entry.name.assign(reinterpret_cast<const char*>(item.data.data()) + kHeader, name_len);
                        out.names.push_back(std::move(entry));
                    }
                }
                return true;
            }
            if (item.key.type != ondisk::kRootItemKey) return true;
            RootItem decoded;
            std::string detail;
            if (!decode_root_item(item.key.object_id, item.key.offset, item.data.data(),
                                  item.data.size(), &decoded, &detail)) {
                out.rejected.push_back(detail);
                return true;
            }
            items.push_back(decoded);
            return true;
        },
        nullptr, &stats, error);
    if (!walked) return false;

    for (const DamagedNode& node : stats.damaged) {
        out.damaged_nodes.push_back("root tree node " + std::to_string(node.lba) + ": " + node.reason);
    }
    if (!stats.damaged.empty() && stats.nodes == 0) {
        error = "the root tree root is unreadable: " + stats.damaged.front().reason;
        return false;
    }

    out.states = classify_roots(std::move(items));
    out.summary = summarize(out.states);
    out.complete = out.damaged_nodes.empty() && out.rejected.empty() && !stats.truncated;
    return true;
}

}  // namespace bfr::metadata
