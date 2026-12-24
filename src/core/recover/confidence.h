#pragma once

#include <cstdint>
#include <string>

namespace bfr::recover {

// Where the metadata that describes a recovered file came from.
enum class MetaSource {
    OldRoot,      // read through a complete older root (a superblock backup root)
    StaleLeaves,  // reassembled from tree leaves found by scanning metadata chunks
};

// How far the file's content was confirmed.
enum class DataState {
    Verified,    // every non-hole byte was read and matched a data checksum (or sits in a checksummed leaf)
    Unverified,  // every byte was read; no checksum was available to confirm it
    Partial,     // some bytes could not be read, were suspect, or are missing
    Absent,      // no content could be read at all
};

// Evidence tiers, best first. They describe what was observed, in a fixed order
// of rules (docs/confidence.md). They are not probabilities.
enum class Tier { T1 = 1, T2, T3, T4, T5 };

struct Evidence {
    MetaSource source = MetaSource::OldRoot;
    bool metadata_complete = true;   // the tree that held the metadata was walked without a damaged node
    bool inode_present = true;       // the inode item (size, mode) was found
    bool name_complete = true;       // the parent chain reached the subvolume root
    bool size_inferred = false;      // size taken from the extents, not from an inode item
    bool data_reused = false;        // an extent overlaps a different, live extent
    std::uint64_t sectors_total = 0;     // disk sectors read from regular extents (matched + mismatched + no checksum)
    std::uint64_t sectors_matched = 0;   // matched a checksum
    std::uint64_t sectors_mismatched = 0;// had a checksum that did not match
    std::uint64_t sectors_no_csum = 0;   // had no checksum available
    std::uint64_t extents_total = 0;
    std::uint64_t extents_unreadable = 0;// could not be read or decoded (including unsupported compression)
    std::uint64_t gap_bytes = 0;         // file ranges with no extent
    bool ambiguous = false;              // other versions of this path exist with different content
    bool earlier_version = false;        // rebuilt from older leaf versions of a file that was later emptied
};

// Derived from the evidence alone, by these rules in this order:
//  1. No content readable                                       -> T5
//  2. Any unreadable extent, or a checksum mismatch, or reused
//     data, or (for stale leaves) gaps                         -> T4 (all mismatched -> T5)
//  3. Base: OldRoot+Verified T1, OldRoot+Unverified T2,
//     StaleLeaves+Verified T2, StaleLeaves+Unverified T3
//  4. No inode item, inferred size, incomplete name, an
//     incomplete old-root walk, or an extent map rebuilt from
//     older leaf versions caps the tier at T3.
DataState data_state(const Evidence& e, std::uint64_t bytes_read);
Tier assign_tier(const Evidence& e, DataState state);

const char* tier_name(Tier tier);          // "T1".."T5"
const char* source_name(MetaSource source);
const char* data_state_name(DataState state);
bool parse_tier(const std::string& text, Tier* out);  // "T1".."T5", also "1".."5"

}  // namespace bfr::recover
