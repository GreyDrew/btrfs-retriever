#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace bfr::image {

// Read-only reader for VirtualBox VDI images (format version 1.1, dynamic or fixed).
//
// Layout used (checked against QEMU's block/vdi.c and the Kaitai VDI description;
// all integers little-endian, offsets from the start of the file):
//   0   text[64]            "<<< Oracle VM VirtualBox Disk Image >>>\n" and padding
//   64  signature u32       0xBEDA107F
//   68  version u32         major (low 16 bits) 1, minor (high 16 bits) 1
//   72  header size u32
//   76  image type u32      1 dynamic, 2 fixed, 4 differencing (3 undo is refused)
//   340 block map offset u32, 344 data offset u32 (both multiples of 512)
//   360 sector size u32 (512), 368 disk size u64
//   376 block size u32 (1 MiB), 380 block extra u32 (must be 0)
//   384 blocks in image u32, 388 blocks allocated u32
//   392 image UUID[16], 408 last-snapshot UUID[16], 424 link UUID[16], 440 parent UUID[16]
//   A differencing image (type 4) names its parent by UUID. Which of the link and parent
//   fields carries the parent's image UUID is not documented in the sources checked, so
//   a candidate parent is accepted when its image UUID equals either field; the match
//   used is recorded in chain() so it can be audited.
// The block map is one u32 per block. In a base image 0xFFFFFFFF (never allocated) and
// 0xFFFFFFFE (discarded) read as zeros; any smaller value N places the block at
//   data offset + N * block size.
// In a differencing image an unallocated block is read from the parent; a discarded block
// is treated as zeros without consulting the parent (not yet confirmed on a real
// VirtualBox snapshot; compare a flattened `VBoxManage clonemedium` copy to check).
//
// Refused with a message, never guessed at: undo images, other versions, other block
// sizes, non-zero block extra data, a differencing image whose parent cannot be found
// or does not match, and chains deeper than 64 layers.
struct VdiOptions {
    std::string parent_path;  // explicit parent for a differencing image; empty = search
    unsigned depth = 0;       // internal: position in the chain
};

enum class VdiOpen { Ok, Failed, NeedsParent };

class VdiReader {
public:
    VdiReader();
    ~VdiReader();
    VdiReader(const VdiReader&) = delete;
    VdiReader& operator=(const VdiReader&) = delete;

    // True when `header` (at least 72 bytes) carries the VDI signature.
    static bool has_signature(const std::uint8_t* header, std::size_t size);

    // NeedsParent: a differencing image whose parent was not given and not found nearby;
    // `error` says which UUID is wanted.
    VdiOpen open(const std::string& path, std::string* error, const VdiOptions& options = {});

    // Chain, newest layer first. Each entry: "<file name> [dynamic|fixed|differencing] <uuid>".
    std::vector<std::string> chain() const;
    std::shared_ptr<VdiReader> parent() const { return parent_; }
    // How the parent was matched: "" for a base image.
    const std::string& match_note() const { return match_note_; }

    std::uint64_t media_size() const { return disk_size_; }

    // Reads media bytes. Unallocated and discarded blocks read as zeros, as VirtualBox
    // presents them; a block that points outside the file is an error.
    bool read(std::uint64_t offset, void* out, std::size_t len, std::string* error) const;

private:
    std::string path_;
    mutable std::FILE* file_ = nullptr;
    mutable std::mutex mutex_;
    std::uint64_t file_size_ = 0;
    std::uint64_t disk_size_ = 0;
    std::uint64_t data_offset_ = 0;
    std::uint32_t block_size_ = 0;
    std::vector<std::uint32_t> map_;

    std::uint32_t type_ = 1;
    std::uint8_t uuid_image_[16] = {};
    std::uint8_t uuid_link_[16] = {};
    std::uint8_t uuid_parent_[16] = {};
    std::shared_ptr<VdiReader> parent_;
    std::string match_note_;
};

}  // namespace bfr::image
