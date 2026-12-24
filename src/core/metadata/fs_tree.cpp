#include "core/metadata/fs_tree.h"

#include <algorithm>
#include <map>
#include <unordered_map>
#include <unordered_set>
#include <utility>

#include "core/metadata/ondisk.h"
#include "core/metadata/tree_walk.h"
#include "core/util/endian.h"

namespace bfr::metadata {
namespace {

using util::le16;
using util::le32;
using util::le64;

struct Inode {
    std::uint64_t size = 0;
    std::uint32_t mode = 0;
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
    std::uint32_t nlink = 0;
};

struct DirEntry {
    std::string name;
    std::uint64_t child_inode = 0;
    std::uint8_t child_key_type = 0;
    std::uint8_t file_type = 0;
    std::uint64_t index = 0;
};

}  // namespace

bool is_safe_component(const std::string& name) {
    if (name.empty() || name == "." || name == "..") return false;
    return name.find('/') == std::string::npos && name.find('\0') == std::string::npos;
}

bool enumerate_files(const image::Image& image, const ChunkMap& map, const Superblock& superblock,
                     const RootItem& root, const FsEnumerationOptions& options,
                     FsEnumeration& out, std::string& error) {
    out = FsEnumeration{};
    out.root_id = root.root_id;

    if (root.bytenr == 0) {
        error = "root " + std::to_string(root.root_id) + " has no known location";
        return false;
    }

    std::unordered_map<std::uint64_t, Inode> inodes;
    std::unordered_map<std::uint64_t, std::vector<DirEntry>> children;

    WalkOptions walk;
    walk.nodesize = superblock.nodesize;
    walk.fsid = superblock.node_fsid();
    walk.skip_damaged = true;
    walk.max_items = options.max_items;

    TreeWalker walker(image, map);
    WalkStats stats;
    const bool walked = walker.Run(
        RootNode{root.bytenr, root.level}, walk,
        [&](const TreeItem& item, std::string&) {
            if (item.key.type == ondisk::kInodeItemKey) {
                if (item.data.size() < ondisk::kInodeItemSize) return true;
                Inode inode;
                inode.size = le64(item.data.data() + ondisk::inode::size);
                inode.uid = le32(item.data.data() + ondisk::inode::uid);
                inode.gid = le32(item.data.data() + ondisk::inode::gid);
                inode.mode = le32(item.data.data() + ondisk::inode::mode);
                inode.nlink = le32(item.data.data() + ondisk::inode::nlink);
                inodes[item.key.object_id] = inode;
            } else if (item.key.type == ondisk::kDirIndexKey) {
                // A DIR_INDEX item is one dir_item; the loop tolerates several
                // packed back to back.
                std::size_t at = 0;
                while (item.data.size() - at >= ondisk::kDirItemHeaderSize) {
                    const std::uint8_t* d = item.data.data() + at;
                    const std::size_t name_len = le16(d + ondisk::dir::name_len);
                    const std::size_t data_len = le16(d + ondisk::dir::data_len);
                    const std::size_t total = ondisk::kDirItemHeaderSize + name_len + data_len;
                    if (item.data.size() - at < total) break;

                    DirEntry entry;
                    entry.child_inode = le64(d + ondisk::dir::location);
                    entry.child_key_type = d[ondisk::dir::location + 8];
                    entry.file_type = d[ondisk::dir::type];
                    entry.index = item.key.offset;
                    entry.name.assign(reinterpret_cast<const char*>(d + ondisk::dir::name), name_len);
                    children[item.key.object_id].push_back(std::move(entry));
                    at += total;
                }
            }
            return true;
        },
        options.on_node,
        &stats, error);
    if (!walked) return false;
    for (const auto& entry : inodes) {
        if (entry.second.nlink == 0) ++out.orphan_inodes;
    }

    for (const DamagedNode& node : stats.damaged) {
        out.damaged_nodes.push_back("tree " + std::to_string(root.root_id) + " node " +
                                    std::to_string(node.lba) + ": " + node.reason);
    }
    if (!stats.damaged.empty() && stats.nodes == 0) {
        error = "the root node of tree " + std::to_string(root.root_id) +
                " is unreadable: " + stats.damaged.front().reason;
        return false;
    }
    if (stats.truncated) {
        out.warnings.push_back("tree " + std::to_string(root.root_id) +
                               " was cut off at the item cap; the file list is incomplete");
    }

    // Rebuild paths by walking directories from the root directory inode.
    const std::uint64_t root_dir = root.dir_id != 0 ? root.dir_id : ondisk::kFirstFreeObjectid;
    std::unordered_set<std::uint64_t> visited_dirs;
    std::unordered_map<std::string, std::size_t> file_index;  // path -> out.files slot
    std::vector<std::pair<std::uint64_t, std::string>> pending{{root_dir, options.path_prefix}};
    visited_dirs.insert(root_dir);
    bool capped = false;

    while (!pending.empty()) {
        auto [dir_inode, prefix] = std::move(pending.back());
        pending.pop_back();

        auto found = children.find(dir_inode);
        if (found == children.end()) continue;
        std::vector<DirEntry>& entries = found->second;
        std::stable_sort(entries.begin(), entries.end(),
                         [](const DirEntry& a, const DirEntry& b) { return a.index < b.index; });

        std::map<std::string, std::uint64_t> names_here;
        for (const DirEntry& entry : entries) {
            if (!is_safe_component(entry.name)) {
                ++out.skipped_names;
                out.warnings.push_back("skipped an unsafe name in directory inode " +
                                       std::to_string(dir_inode));
                continue;
            }
            const std::string path = prefix.empty() ? entry.name : prefix + "/" + entry.name;

            const auto duplicate = names_here.find(entry.name);
            if (duplicate != names_here.end()) {
                // The same name twice in one directory. Report it on the file that
                // was kept; do not pick a winner silently.
                if (duplicate->second != entry.child_inode) {
                    const auto indexed = file_index.find(path);
                    if (indexed != file_index.end()) out.files[indexed->second].conflict = true;
                    out.warnings.push_back("two inodes claim the path " + path);
                }
                continue;
            }
            names_here.emplace(entry.name, entry.child_inode);

            if (entry.child_key_type != ondisk::kInodeItemKey) {
                if (entry.child_key_type == ondisk::kRootItemKey) {
                    out.subvolumes.push_back({entry.child_inode, path});
                } else {
                    ++out.other_entries;  // an entry whose target is not a tree
                }
                ++out.subvolume_links;
                continue;
            }

            switch (entry.file_type) {
                case ondisk::kFtDir:
                    ++out.directories;
                    if (visited_dirs.insert(entry.child_inode).second) {
                        pending.emplace_back(entry.child_inode, path);
                    } else {
                        out.warnings.push_back("directory " + path +
                                               " was already reached by another path; not entered again");
                    }
                    break;
                case ondisk::kFtRegFile: {
                    if (out.files.size() >= options.max_files) {
                        capped = true;
                        break;
                    }
                    FsFile file;
                    file.path = path;
                    file.inode = entry.child_inode;
                    const auto inode = inodes.find(entry.child_inode);
                    if (inode != inodes.end()) {
                        file.has_inode = true;
                        file.size = inode->second.size;
                        file.mode = inode->second.mode;
                        file.uid = inode->second.uid;
                        file.gid = inode->second.gid;
                    }
                    out.files.push_back(std::move(file));
                    file_index.emplace(path, out.files.size() - 1);
                    break;
                }
                case ondisk::kFtSymlink: ++out.symlinks; break;
                default: ++out.other_entries; break;
            }
        }
    }

    if (capped) out.warnings.push_back("the file cap was reached; the file list is incomplete");

    std::sort(out.files.begin(), out.files.end(),
              [](const FsFile& a, const FsFile& b) { return a.path < b.path; });
    std::sort(out.subvolumes.begin(), out.subvolumes.end(),
              [](const FsSubvolume& a, const FsSubvolume& b) { return a.path < b.path; });

    out.complete = out.damaged_nodes.empty() && !stats.truncated && !capped;
    return true;
}

}  // namespace bfr::metadata
