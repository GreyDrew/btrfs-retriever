#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

#include "core/image/image.h"

namespace bfr::image {

// One region of the medium that may hold a filesystem.
struct PartitionInfo {
    int index = 0;                 // 1-based position in the listing
    std::string scheme;            // "gpt", "mbr", "scan" (found by probing) or "whole"
    std::uint64_t offset = 0;      // bytes from the start of the medium
    std::uint64_t length = 0;      // bytes
    std::string type;              // "Linux filesystem", "0x83", ... (informational)
    std::string name;              // GPT partition name, empty otherwise
    bool btrfs = false;            // a btrfs superblock magic sits at offset + 64 KiB + 64
    std::string btrfs_label;       // label from that superblock, when present
    bool length_estimated = false; // length came from the superblock, not a table
};

struct Layout {
    std::string table;                       // "gpt", "mbr", "gpt+mbr", "none"
    std::vector<PartitionInfo> partitions;   // in the order shown to the user
    std::vector<std::string> notes;          // what was tried, in plain words
};

// Reads the partition tables of the whole medium (any window must be cleared by the
// caller) and probes every region for a btrfs superblock. When the tables yield no
// btrfs region, probes the medium directly: offset 0, then 512-byte steps through the
// first 2 MiB, then 1 MiB steps to the end, so a damaged or missing table does not hide
// the volume. `cancelled` may be null.
Layout discover_layout(const Image& image, bool (*cancelled)(void*) = nullptr, void* cookie = nullptr);

// What the user asked for.
struct SourceSelection {
    std::optional<int> partition;          // 1-based index into the listing
    std::optional<std::uint64_t> offset;   // explicit byte offset of the filesystem
    std::optional<std::uint64_t> length;   // explicit length (default: to the end of the medium)
    std::string vdi_parent;                // VDI differencing image: explicit parent file
    unsigned vdi_layer = 0;                // VDI chain layer (0 = newest)
};

enum class SelectOutcome {
    Ok,
    NoSuchPartition,   // --partition N beyond the listing
    Ambiguous,         // several btrfs volumes and no choice made
    BadRange,          // --offset/--length outside the medium
    OpenFailed,
};

struct SelectResult {
    SelectOutcome outcome = SelectOutcome::Ok;
    std::string error;
    Layout layout;
    PartitionInfo chosen;     // valid when Ok; offset/length are what the window uses
    bool window_set = false;  // false when the whole medium was used unchanged
};

// Opens `path` read-only and applies the selection to the image:
//   --offset given            -> that window
//   --partition N             -> the N-th listed region
//   neither                   -> the only btrfs region when exactly one exists; the whole
//                                medium when none is found (the scan then reports why);
//                                Ambiguous when several exist
OpenError open_source(const std::string& path, const SourceSelection& selection, Image& image,
                      SelectResult& result);

// Reopens the image a run was made from: same path, the recorded window, and the
// recorded medium size must still match. `length` 0 means the whole medium (runs made
// before windows existed).
OpenError reopen_recorded(const std::string& path, std::uint64_t media_size, std::uint64_t offset,
                          std::uint64_t length, Image& image, std::string& error,
                          const OpenOptions& options = {});

}  // namespace bfr::image
