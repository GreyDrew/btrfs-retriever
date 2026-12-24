#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/image/image.h"
#include "core/metadata/chunk_tree.h"
#include "core/metadata/root_tree.h"
#include "core/metadata/superblock.h"

namespace bfr::scan {

struct ResolvedRoot {
    std::uint64_t root_id = 0;                  // the tree to read
    const metadata::RootItem* item = nullptr;   // its current root item; null when it has none
    std::vector<std::string> warnings;
};

// Picks the subvolume tree to read. When the top-level tree (id 5) holds exactly one
// subvolume and nothing else, that subvolume is what a user sees mounted as "/", so it
// is read instead and paths stay relative to the filesystem root. With several
// subvolumes and no files the choice is left to the caller and every candidate is
// listed in a warning. Any other request, or any other layout, is returned unchanged.
// `roots` must outlive the result.
ResolvedRoot resolve_fs_root(const image::Image& image, const metadata::ChunkMap& map,
                             const metadata::Superblock& superblock,
                             const metadata::RootTreeResult& roots, std::uint64_t requested);

}  // namespace bfr::scan
