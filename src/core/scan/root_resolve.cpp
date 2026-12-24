#include "core/scan/root_resolve.h"

#include "core/metadata/fs_tree.h"
#include "core/metadata/ondisk.h"

namespace bfr::scan {

ResolvedRoot resolve_fs_root(const image::Image& image, const metadata::ChunkMap& map,
                             const metadata::Superblock& superblock,
                             const metadata::RootTreeResult& roots, std::uint64_t requested) {
    ResolvedRoot resolved;
    resolved.root_id = requested;
    const metadata::RootIdState* state = roots.find(requested);
    resolved.item = state != nullptr ? state->current() : nullptr;
    if (resolved.item == nullptr || requested != ondisk::kFsTreeObjectid) return resolved;

    metadata::FsEnumerationOptions options;
    metadata::FsEnumeration probe;
    std::string error;
    if (!metadata::enumerate_files(image, map, superblock, *resolved.item, options, probe, error)) {
        return resolved;
    }
    if (!probe.files.empty() || probe.directories != 0) return resolved;

    if (probe.subvolumes.size() == 1) {
        const metadata::FsSubvolume& subvolume = probe.subvolumes.front();
        const metadata::RootIdState* sub_state = roots.find(subvolume.root_id);
        if (sub_state != nullptr && sub_state->current() != nullptr) {
            resolved.warnings.push_back("top-level tree " + std::to_string(requested) +
                                        " holds the single subvolume '" + subvolume.path +
                                        "' (root " + std::to_string(subvolume.root_id) +
                                        "); reading that root");
            resolved.root_id = subvolume.root_id;
            resolved.item = sub_state->current();
        }
    } else if (probe.subvolumes.size() > 1) {
        resolved.warnings.push_back("top-level tree " + std::to_string(requested) + " holds " +
                                    std::to_string(probe.subvolumes.size()) +
                                    " subvolumes and no files; choose one with --root ID");
        for (const metadata::FsSubvolume& subvolume : probe.subvolumes) {
            resolved.warnings.push_back("  root " + std::to_string(subvolume.root_id) + "  " +
                                        subvolume.path);
        }
    }
    return resolved;
}

}  // namespace bfr::scan
