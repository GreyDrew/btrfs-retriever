#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include "core/image/image.h"
#include "core/metadata/chunk_tree.h"
#include "core/metadata/superblock.h"

namespace bfr::metadata {

// One ROOT_ITEM from the root tree: where one generation of one tree's root block is.
struct RootItem {
    std::uint64_t root_id = 0;        // objectid of the tree (5 = default subvolume)
    std::uint64_t key_offset = 0;     // the item key's offset; distinguishes snapshot items
    std::uint64_t generation = 0;
    std::uint64_t dir_id = 0;
    std::uint64_t bytenr = 0;         // logical address of the root node (0 = unknown)
    std::uint64_t flags = 0;
    std::uint32_t refs = 0;
    std::uint8_t level = 0;
    std::uint8_t drop_level = 0;
    bool drop_in_progress = false;    // drop_progress key is set: a deletion was running
    bool has_uuids = false;           // v2 item whose generation_v2 matches: the uuids are meaningful
    std::array<std::uint8_t, 16> uuid{};
    std::array<std::uint8_t, 16> parent_uuid{};  // all zero unless this is a snapshot
};

enum class RootStatus {
    Current,           // one newest item, position known, referenced
    Conflict,          // two or more different roots at the newest generation
    Orphan,            // unreferenced and nothing being dropped
    DropInProgress,    // unreferenced but a deletion was running
    Unresolved,        // the newest item's position is not usable; nothing is guessed
};

const char* ToString(RootStatus status);

struct RootIdState {
    std::uint64_t root_id = 0;
    RootStatus status = RootStatus::Unresolved;
    std::vector<RootItem> items;  // every generation seen, newest first

    // The item to trust for Current and DropInProgress; null otherwise.
    const RootItem* current() const {
        return status == RootStatus::Current || status == RootStatus::DropInProgress
                   ? &items.front()
                   : nullptr;
    }
};

// One ROOT_BACKREF: the leaf name a subvolume has inside its parent subvolume.
struct RootName {
    std::uint64_t root_id = 0;    // the subvolume
    std::uint64_t parent_id = 0;  // the subvolume that contains it
    std::uint64_t dir_id = 0;     // inode of the containing directory in the parent
    std::string name;             // leaf name only, not a full path
};

struct RootTreeSummary {
    std::uint64_t distinct_ids = 0;
    std::uint64_t current = 0;
    std::uint64_t conflict = 0;
    std::uint64_t orphan = 0;
    std::uint64_t drop_in_progress = 0;
    std::uint64_t unresolved = 0;
    std::uint64_t superseded_items = 0;  // older generations kept alongside a newer one

    bool clean() const { return conflict == 0 && unresolved == 0; }
};

struct RootTreeResult {
    std::vector<RootIdState> states;        // sorted by root id
    std::vector<std::string> rejected;      // root items that could not be decoded
    std::vector<std::string> damaged_nodes; // root tree nodes that could not be read
    std::vector<RootName> names;            // one per ROOT_BACKREF found
    RootTreeSummary summary;
    bool complete = false;                   // the root tree was read without damage

    const RootIdState* find(std::uint64_t root_id) const;

    // The first recorded name of a subvolume, or null when none was found.
    const RootName* name_of(std::uint64_t root_id) const;
};

// Decodes the item data of a ROOT_ITEM. False, with a reason, for a short or
// implausible item.
bool decode_root_item(std::uint64_t root_id, std::uint64_t key_offset, const std::uint8_t* data,
                      std::size_t size, RootItem* out, std::string* detail);

// Groups items by root id and classifies each id. Classification records what
// the on-disk state says; it is not a verdict on which root is good, and no
// caller is allowed to pick between two newest items for a Conflict.
std::vector<RootIdState> classify_roots(std::vector<RootItem> items);

RootTreeSummary summarize(const std::vector<RootIdState>& states);

// Reads the root tree named by the superblock and classifies every root.
bool read_root_tree(const image::Image& image, const ChunkMap& map, const Superblock& superblock,
                    RootTreeResult& out, std::string& error);

}  // namespace bfr::metadata
