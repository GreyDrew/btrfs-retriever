#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/image/image.h"
#include "core/metadata/chunk_tree.h"
#include "core/metadata/root_tree.h"
#include "core/metadata/superblock.h"
#include "core/metadata/tree_walk.h"

namespace bfr::metadata {

// One regular file found in a subvolume tree.
struct FsFile {
    std::string path;            // relative, '/'-separated, no leading slash
    std::uint64_t inode = 0;
    bool has_inode = false;      // false: a directory entry names it, but its inode item is gone
    bool conflict = false;       // two directory entries claim this path for different inodes
    std::uint64_t size = 0;
    std::uint32_t mode = 0;
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
};

// A directory entry that points at another tree (a subvolume or snapshot). The
// entry is a mount point: its tree is enumerated separately, with this path as
// the prefix.
struct FsSubvolume {
    std::uint64_t root_id = 0;
    std::string path;
};

struct FsEnumeration {
    std::uint64_t root_id = 0;
    std::vector<FsFile> files;              // sorted by path
    std::vector<FsSubvolume> subvolumes;    // sorted by path
    std::uint64_t directories = 0;
    std::uint64_t symlinks = 0;
    std::uint64_t other_entries = 0;        // devices, fifos, sockets
    std::uint64_t subvolume_links = 0;      // nested subvolumes are separate roots, not entered
    std::uint64_t orphan_inodes = 0;        // inode items with nlink 0: deleted, awaiting cleanup
    std::uint64_t skipped_names = 0;        // names that cannot be a safe path component
    std::vector<std::string> warnings;
    std::vector<std::string> damaged_nodes;
    bool complete = false;                  // no damaged node, no cap hit, no unreachable entry
};

struct FsEnumerationOptions {
    std::uint64_t max_items = 40000000;   // leaf items read from the tree
    std::uint64_t max_files = 5000000;    // files reported
    // Prefix for every reported path. Used when a subvolume is reached through
    // its mount point: the prefix is the mount-point path, no leading slash.
    std::string path_prefix;
    // Optional: called for every tree block while the same walk that reads the
    // items visits it. Lets a caller build a block inventory without walking
    // this tree a second time. Return false to stop the walk.
    std::function<bool(const NodeInfo& node, std::string& error)> on_node;
};

// Walks one subvolume tree and rebuilds the file paths from its directory index
// entries. Reads metadata only: no file content, no extent data.
bool enumerate_files(const image::Image& image, const ChunkMap& map, const Superblock& superblock,
                     const RootItem& root, const FsEnumerationOptions& options,
                     FsEnumeration& out, std::string& error);

// True for a name that can be one component of a path under the output
// directory: non-empty, no '/', no NUL, not "." or "..".
bool is_safe_component(const std::string& name);

}  // namespace bfr::metadata
