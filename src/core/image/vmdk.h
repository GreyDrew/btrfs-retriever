#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

namespace bfr::image {

// Read-only reader for VMware VMDK disks: a text descriptor (or the descriptor embedded in
// a sparse file) plus its extents, with snapshot (delta) chains.
//
// Layout used (checked against two independent write-ups of the format: the libyal libvmdk
// documentation and the Kaitai VMDK description; VMware's own technote could not be fetched
// here, so nothing below rests on it alone). Integers are little-endian, sectors are 512 bytes.
//   Sparse extent header (512 bytes): 0 "KDMV", 4 version (1..3), 8 flags, 12 capacity u64,
//   20 grain size u64 (power of two, > 8), 28 embedded descriptor sector u64, 36 its size in
//   sectors, 44 grain table entries u32 (512), 48 secondary grain directory u64, 56 grain
//   directory u64 (all ones = at the end of the file), 73..76 "\n \r \n" newline check,
//   77 compression u16 (0 none, 1 deflate).
//   Flags: 0x1 newline check valid, 0x2 redundant tables, 0x4 zeroed-grain entries,
//   0x10000 compressed grains, 0x20000 markers (stream optimized).
//   Grain directory entries and grain table entries are u32 sector numbers from the start of
//   the file. A table entry of 0 is "not in this file" (the parent holds it, or zeros when
//   there is no parent); 1 means "zeros" only when flag 0x4 is set.
//   Stream optimized: when the directory offset is all ones the real header is the copy in
//   the footer, 1024 bytes before the end of the file. A compressed grain is stored as
//   u64 first sector, u32 compressed size, then the data. The sources disagree on whether
//   that data carries a zlib wrapper or is raw deflate, so both are accepted (a zlib header
//   is recognised, anything else is inflated raw).
//   Descriptor: "key=value" lines (CID, parentCID, createType, parentFileNameHint, ...) and
//   extent lines `RW <sectors> FLAT|SPARSE|ZERO "<file>" [offset]`.
// A snapshot is a delta disk whose parentCID is the CID of the disk it was taken from
// (ffffffff = no parent). Grains a delta does not hold are read from its parent.
//
// Refused with a message, never guessed at: ESX 3 sparse (COWD), VMFS/SESPARSE/RDM extents,
// FLAT extents with a non-zero offset (the offset unit is not confirmed in the sources),
// extent files named by an absolute path or with "..", compressed grains in a build
// without zlib, a delta whose parent cannot be found or does not match, and chains deeper
// than 64 layers.
struct VmdkOptions {
    std::string parent_path;  // explicit parent for a delta disk; empty = search
    unsigned depth = 0;       // internal: position in the chain
};

enum class VmdkOpen { Ok, Failed, NeedsParent };

class VmdkReader {
public:
    enum class Kind { None, Sparse, Descriptor, Cowd };

    VmdkReader();
    ~VmdkReader();
    VmdkReader(const VmdkReader&) = delete;
    VmdkReader& operator=(const VmdkReader&) = delete;

    // What the first bytes (at least 22) say the file is.
    static Kind detect(const std::uint8_t* header, std::size_t size);

    // NeedsParent: a delta disk whose parent was neither given nor found nearby;
    // `error` says which CID is wanted.
    VmdkOpen open(const std::string& path, std::string* error, const VmdkOptions& options = {});

    // Chain, newest layer first: "<file> [<createType>] CID <hex>".
    std::vector<std::string> chain() const;
    std::shared_ptr<VmdkReader> parent() const { return parent_; }
    // How the parent was matched: "" for a base disk.
    const std::string& match_note() const { return match_note_; }

    std::uint64_t media_size() const { return media_size_; }

    // Reads media bytes. Grains no layer holds read as zeros.
    bool read(std::uint64_t offset, void* out, std::size_t len, std::string* error) const;

private:
    enum class ExtentType { Flat, Sparse, Zero };
    struct Extent {
        ExtentType type = ExtentType::Zero;
        std::uint64_t start = 0;  // byte position in the virtual disk
        std::uint64_t bytes = 0;
        std::string file;
        std::uint64_t file_size = 0;
        // sparse
        std::uint64_t grain_sectors = 0;
        std::uint32_t gtes = 0;
        bool compressed = false;
        bool zeroed_entries = false;
        std::vector<std::uint32_t> directory;
    };
    struct Handle {
        std::FILE* file = nullptr;
        std::uint64_t tick = 0;
    };
    struct CachedGrain {
        std::size_t extent = 0;
        std::uint64_t index = 0;
        std::uint64_t tick = 0;
        std::vector<std::uint8_t> data;
    };

    bool read_extent(std::size_t index, std::uint64_t offset, std::uint8_t* out, std::size_t len,
                     std::string* error) const;
    bool read_file(const std::string& file, std::uint64_t offset, void* out, std::size_t len,
                   std::string* error) const;
    bool load_table(const Extent& extent, std::size_t extent_index, std::uint32_t slot,
                    const std::vector<std::uint32_t>** table, std::string* error) const;
    bool load_grain(const Extent& extent, std::size_t extent_index, std::uint64_t grain,
                    std::uint32_t entry, const std::vector<std::uint8_t>** data, std::string* error) const;

    std::string path_;
    std::string create_type_;
    std::uint32_t cid_ = 0;
    bool has_cid_ = false;
    std::uint32_t parent_cid_ = 0xFFFFFFFFu;
    std::uint64_t media_size_ = 0;
    std::vector<Extent> extents_;
    std::shared_ptr<VmdkReader> parent_;
    std::string match_note_;

    mutable std::mutex mutex_;
    mutable std::map<std::string, Handle> handles_;
    mutable std::uint64_t tick_ = 0;
    mutable std::map<std::pair<std::size_t, std::uint32_t>, std::vector<std::uint32_t>> tables_;
    mutable std::vector<CachedGrain> grains_;
};

}  // namespace bfr::image
