#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/image/image.h"
#include "core/index/block_index.h"
#include "core/metadata/chunk_tree.h"
#include "core/metadata/fs_tree.h"
#include "core/metadata/root_tree.h"
#include "core/metadata/superblock.h"
#include "core/scan/scan_options.h"

namespace bfr::scan {

// Why a scan stopped. The CLI maps these to exit codes (docs/cli.md).
enum class ScanOutcome {
    Ok,                 // finished; ScanResult::complete says whether it was clean
    InvalidOptions,     // usage
    NoSuperblock,       // no valid superblock copy: the input is unusable
    Unsupported,        // multi-device, unknown incompat flag, unsupported checksum or profile
    Unreadable,         // metadata needed to continue could not be read
};

// A disagreement the scan found but is not allowed to resolve.
struct Finding {
    std::string kind;    // superblock_fsid | root_conflict | path_conflict
    std::string path;    // subject: an offset, a root id or a file path
    std::string detail;
};

struct ScanResult {
    ScanOutcome outcome = ScanOutcome::Ok;
    std::string error;                    // set when outcome != Ok
    std::vector<std::string> unsupported; // the specific unsupported items, for the log

    metadata::Selection superblocks;
    metadata::ChunkTreeResult chunks;
    metadata::RootTreeResult roots;
    index::BlockIndex blocks;
    metadata::FsEnumeration files;
    bool files_enumerated = false;
    // The tree the file list was actually read from. Usually the requested root;
    // when the top-level tree holds a single subvolume and nothing else, that
    // subvolume is read instead, so paths match how the filesystem is mounted.
    std::uint64_t files_root_id = 0;

    std::vector<Finding> findings;
    std::vector<std::string> warnings;
    bool complete = false;  // every layer read without damage, caps or conflicts
};

// superblock -> chunk map -> root tree -> block inventory -> file list.
// Reads the image and writes nothing. Failure modes are in ScanOutcome; a damaged
// but usable image returns Ok with complete == false and the damage in warnings.
ScanResult scan_image(const image::Image& image, const ScanOptions& options);

}  // namespace bfr::scan
