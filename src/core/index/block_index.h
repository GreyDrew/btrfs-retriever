#pragma once

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace bfr::index {

// One tree block found in the image.
struct BlockRecord {
    std::uint64_t file_offset = 0;  // where the block sits in the image (strictly increasing)
    std::uint64_t logical = 0;      // its logical address
    std::uint64_t generation = 0;   // generation from the block header
    std::uint64_t tree = 0;         // objectid of the owning tree
    std::uint8_t level = 0;
};

enum class LoadState {
    Clean,      // every declared record read and checked
    TornTail,   // the file ends in a partial or unchecked last record; the prefix is good
    Corrupt,    // a record before the end failed its check; the prefix before it is kept
};

// A sorted inventory of tree blocks, persisted as a flat file with a per-record
// CRC32C. A scan writes a new file per run revision and never rewrites an old one.
//
// File: magic "BFRBLK02", u32 version, u64 declared count, then records of
// 40 bytes body + u32 crc32c(body), all little-endian.
class BlockIndex {
  public:
    // Records must arrive with strictly increasing file_offset. Returns false
    // (with a reason) for an out-of-order record or a level above 7.
    bool append(const BlockRecord& record, std::string* error);

    std::size_t size() const { return records_.size(); }
    bool empty() const { return records_.empty(); }
    const BlockRecord& at(std::size_t i) const { return records_[i]; }
    const std::vector<BlockRecord>& records() const { return records_; }

    // Finds the record whose logical address is exactly `logical`.
    const BlockRecord* find_logical(std::uint64_t logical) const;

    // Writes to a temporary file and renames it into place.
    bool save(const std::string& path, std::string* error) const;

    // Replaces the contents. `state` says how much of the file could be trusted;
    // a TornTail or Corrupt file still loads its good prefix and returns true.
    // Returns false only when the file cannot be read or is not a block index.
    bool load(const std::string& path, LoadState* state, std::string* error);

  private:
    std::vector<BlockRecord> records_;
    std::map<std::uint64_t, std::size_t> by_logical_;
};

}  // namespace bfr::index
