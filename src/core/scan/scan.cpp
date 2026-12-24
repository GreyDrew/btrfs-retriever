#include "core/scan/scan.h"

#include <algorithm>
#include <map>
#include <utility>

#include "core/metadata/ondisk.h"
#include "core/metadata/tree_walk.h"
#include "core/scan/root_resolve.h"

namespace bfr::scan {
namespace {

ScanResult fail(ScanResult result, ScanOutcome outcome, std::string error) {
    result.outcome = outcome;
    result.error = std::move(error);
    return result;
}

}  // namespace

ScanResult scan_image(const image::Image& image, const ScanOptions& options) {
    ScanResult result;

    if (const auto problem = validate_scan_options(options)) {
        return fail(std::move(result), ScanOutcome::InvalidOptions,
                    problem->code + ": " + problem->message);
    }
    if (!image.valid()) {
        return fail(std::move(result), ScanOutcome::NoSuperblock, "image is not open");
    }

    // 1. Superblock: every copy is examined and reported; the highest valid
    //    generation wins. A rejected copy keeps its reason.
    result.superblocks = metadata::scan_superblocks(image, options.superblock_offsets);
    if (!result.superblocks.has_selection) {
        std::string why = "no valid superblock copy was found";
        for (const metadata::CopyCheck& copy : result.superblocks.copies) {
            why += "; offset " + std::to_string(copy.offset) + ": " +
                   metadata::reason_name(copy.reason);
        }
        return fail(std::move(result), ScanOutcome::NoSuperblock, why);
    }
    const metadata::Superblock& sb = result.superblocks.selected;

    if (!result.superblocks.fsid_consistent) {
        for (std::uint64_t offset : result.superblocks.conflicting_offsets) {
            result.findings.push_back({"superblock_fsid", std::to_string(offset),
                                       "a valid superblock copy carries a different fsid"});
        }
        result.warnings.push_back("superblock copies disagree about the filesystem id");
    }
    for (std::uint64_t offset : result.superblocks.stale_offsets) {
        result.warnings.push_back("superblock copy at " + std::to_string(offset) +
                                  " has an older generation than the selected one");
    }

    // 2. Stop conditions: unsupported means stop, not guess.
    if (sb.num_devices != 1) {
        result.unsupported.push_back("num_devices=" + std::to_string(sb.num_devices));
    }
    for (const std::string& flag : metadata::unsupported_incompat_flags(sb.incompat_flags)) {
        result.unsupported.push_back("incompat flag " + flag);
    }
    if (!result.unsupported.empty()) {
        std::string why = "unsupported input:";
        for (const std::string& item : result.unsupported) why += " " + item + ";";
        return fail(std::move(result), ScanOutcome::Unsupported, why);
    }
    if (sb.total_bytes > image.size_bytes()) {
        result.warnings.push_back("the filesystem declares " + std::to_string(sb.total_bytes) +
                                  " bytes but the image holds " + std::to_string(image.size_bytes()) +
                                  ": the image looks truncated");
    }

    // 3. Chunk map.
    std::string error;
    if (!metadata::read_chunk_tree(image, sb, result.chunks, error)) {
        return fail(std::move(result), ScanOutcome::Unreadable, "chunk tree: " + error);
    }
    if (!result.chunks.unsupported.empty()) {
        for (const metadata::ChunkRejection& chunk : result.chunks.unsupported) {
            result.unsupported.push_back("chunk at logical " + std::to_string(chunk.logical) + ": " +
                                         chunk.detail);
        }
        return fail(std::move(result), ScanOutcome::Unsupported,
                    "the filesystem has chunks with an unsupported profile");
    }
    for (const metadata::ChunkRejection& chunk : result.chunks.rejected) {
        result.warnings.push_back("rejected chunk at logical " + std::to_string(chunk.logical) +
                                  ": " + chunk.detail);
    }
    for (const std::string& node : result.chunks.damaged_nodes) result.warnings.push_back(node);

    // 4. Root tree.
    if (!metadata::read_root_tree(image, result.chunks.map, sb, result.roots, error)) {
        return fail(std::move(result), ScanOutcome::Unreadable, "root tree: " + error);
    }
    for (const std::string& line : result.roots.rejected) result.warnings.push_back(line);
    for (const std::string& node : result.roots.damaged_nodes) result.warnings.push_back(node);
    for (const metadata::RootIdState& state : result.roots.states) {
        if (state.status == metadata::RootStatus::Conflict) {
            result.findings.push_back({"root_conflict", std::to_string(state.root_id),
                                       "two root items at generation " +
                                           std::to_string(state.items.front().generation) +
                                           " disagree about the root location"});
        }
    }

    // 4b. Which subvolume tree the file list comes from (see resolve_fs_root).
    std::uint64_t files_root_id = options.fs_root_id;
    const metadata::RootItem* current_fs_root = nullptr;
    if (options.enumerate_files) {
        ResolvedRoot resolved =
            resolve_fs_root(image, result.chunks.map, sb, result.roots, options.fs_root_id);
        files_root_id = resolved.root_id;
        current_fs_root = resolved.item;
        for (std::string& warning : resolved.warnings) result.warnings.push_back(std::move(warning));
    }

    // 5. Block inventory: every tree block reachable from the superblock roots and
    //    from every root item that has a position, including older generations.
    //    The current subvolume tree is walked by step 6 instead of here, and its
    //    blocks are collected during that walk, so no tree is read twice.
    bool inventory_clean = true;
    std::map<std::uint64_t, index::BlockRecord> by_physical;
    bool capped = false;

    // Records one block if there is room. Returns false only for the inventory
    // walk, where the cap means "stop"; during file enumeration the cap is set
    // but the walk continues, because the caller asked for the file list.
    auto record_block = [&](const metadata::NodeInfo& node, bool abort_on_cap) {
        if (by_physical.size() >= options.max_block_records) {
            capped = true;
            return !abort_on_cap;
        }
        index::BlockRecord record;
        record.file_offset = node.physical;
        record.logical = node.lba;
        record.generation = node.generation;
        record.tree = node.owner;
        record.level = node.level;
        by_physical.emplace(node.physical, record);
        return true;
    };

    if (options.build_block_inventory) {
        metadata::WalkOptions walk;
        walk.nodesize = sb.nodesize;
        walk.fsid = sb.node_fsid();
        walk.skip_damaged = true;

        auto inventory = [&](metadata::RootNode root, const std::string& label) {
            metadata::TreeWalker walker(image, result.chunks.map);
            metadata::WalkStats stats;
            std::string walk_error;
            walker.Run(
                root, walk, nullptr,
                [&](const metadata::NodeInfo& node, std::string& stop) {
                    if (!record_block(node, true)) {
                        stop = "block record cap reached";
                        return false;
                    }
                    return true;
                },
                &stats, walk_error);
            if (!stats.damaged.empty()) inventory_clean = false;
            // Damage inside older generations is expected on a live filesystem
            // (their blocks may have been reused), so it is counted, not alarmed.
            if (!stats.damaged.empty() && label == "superblock") {
                result.warnings.push_back(std::to_string(stats.damaged.size()) +
                                          " damaged tree block(s) under the " + label + " roots");
            }
        };

        inventory({sb.chunk_root, sb.chunk_root_level}, "superblock");
        inventory({sb.root, sb.root_level}, "superblock");
        for (const metadata::RootIdState& state : result.roots.states) {
            for (const metadata::RootItem& item : state.items) {
                if (item.bytenr == 0 || capped) continue;
                // The current subvolume tree is read in step 6.
                if (current_fs_root != nullptr && item.root_id == files_root_id &&
                    item.bytenr == current_fs_root->bytenr && item.level == current_fs_root->level) {
                    continue;
                }
                inventory({item.bytenr, item.level}, "root " + std::to_string(item.root_id));
            }
        }
        if (capped) {
            result.warnings.push_back("the block inventory hit its cap and is incomplete");
            inventory_clean = false;
        }
    }

    // 6. File list for the requested subvolume. When the inventory is wanted, its
    //    tree blocks are collected from this same walk.
    bool files_clean = true;
    if (options.enumerate_files) {
        const metadata::RootIdState* state = result.roots.find(files_root_id);
        const metadata::RootItem* root = current_fs_root != nullptr ? current_fs_root
                                     : state != nullptr     ? state->current()
                                                            : nullptr;
        if (root == nullptr) {
            result.warnings.push_back(
                "root " + std::to_string(files_root_id) + " has no usable current root item" +
                (state != nullptr ? std::string(" (status ") + metadata::ToString(state->status) + ")"
                                  : std::string(" (not in the root tree)")) +
                "; no file list was built");
            files_clean = false;
        } else {
            metadata::FsEnumerationOptions fs_options;
            fs_options.max_files = options.max_files;
            if (options.build_block_inventory) {
                fs_options.on_node = [&](const metadata::NodeInfo& node, std::string&) {
                    record_block(node, false);
                    return true;
                };
            }
            std::string fs_error;
            if (!metadata::enumerate_files(image, result.chunks.map, sb, *root, fs_options,
                                           result.files, fs_error)) {
                result.warnings.push_back("file list for root " + std::to_string(root->root_id) +
                                          " could not be built: " + fs_error);
                files_clean = false;
            } else {
                result.files_enumerated = true;
                result.files_root_id = root->root_id;
                for (const std::string& w : result.files.warnings) result.warnings.push_back(w);
                for (const std::string& n : result.files.damaged_nodes) result.warnings.push_back(n);
                for (const metadata::FsFile& file : result.files.files) {
                    if (file.conflict) {
                        result.findings.push_back({"path_conflict", file.path,
                                                   "two directory entries claim this path"});
                    }
                }
                files_clean = result.files.complete;
            }
        }
    }

    if (options.build_block_inventory) {
        for (const auto& [physical, record] : by_physical) {
            std::string append_error;
            if (!result.blocks.append(record, &append_error)) {
                return fail(std::move(result), ScanOutcome::Unreadable,
                            "block inventory: " + append_error);
            }
        }
    }

    result.complete = result.chunks.complete && result.chunks.rejected.empty() &&
                      result.roots.complete && result.roots.summary.clean() && inventory_clean &&
                      files_clean && result.findings.empty();
    return result;
}

}  // namespace bfr::scan
