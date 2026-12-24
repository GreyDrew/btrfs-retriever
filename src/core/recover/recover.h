#pragma once

#include <cstdint>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "core/image/image.h"
#include "core/metadata/chunk_tree.h"
#include "core/metadata/superblock.h"
#include "core/recover/confidence.h"
#include "core/recover/extent.h"

namespace bfr::recover {

struct CandidateFilter;

// What a candidate is relative to the current tree.
enum class Kind {
    Deleted,          // no live file has this path and inode
    PreviousVersion,  // a live file has this path and inode, with different content
};
const char* kind_name(Kind kind);

struct RecoverOptions {
    std::uint64_t fs_root_id = 5;                 // subvolume tree to recover from
    bool all_generations = true;                  // every backup root, not just one
    std::optional<std::uint64_t> only_generation; // a single backup root, by its tree_root generation
    bool find_deleted = false;                    // also sweep metadata chunks for stale leaves
    bool include_snapshots = false;               // also read subvolumes that are snapshots of fs_root_id
    std::uint64_t max_scan_bytes = 0;             // sweep budget, 0 = unbounded
    std::uint64_t max_records = 20000000;         // cap on items kept from the sweep
    bool read_data = true;                        // analyze() reads file data to set tiers
};

// One place metadata was looked for, and what came of it.
struct SourceReport {
    std::string kind;             // current | backup_root | stale_sweep
    std::uint64_t generation = 0;
    std::uint64_t bytenr = 0;
    bool ok = false;
    bool complete = false;        // walked without a damaged node
    std::string detail;
    std::uint64_t files = 0;      // regular files this source described
    std::uint64_t damaged_nodes = 0;
};

struct SweepStats {
    std::uint64_t bytes_scanned = 0;
    std::uint64_t blocks_examined = 0;
    std::uint64_t valid_blocks = 0;
    std::uint64_t valid_leaves = 0;
    std::uint64_t fs_leaves = 0;      // leaves of the chosen subvolume tree
    std::uint64_t csum_leaves = 0;
    std::uint64_t unreadable_ranges = 0;
    bool truncated = false;           // stopped at max_scan_bytes or max_records
    bool ran = false;
};

struct Candidate {
    std::string path;                 // relative, '/'-separated
    Kind kind = Kind::Deleted;
    std::uint64_t inode = 0;
    bool has_inode = false;
    std::uint64_t size = 0;
    std::uint32_t mode = 0;
    bool orphan_inode = false;        // inode present with nlink 0 (deleted, awaiting cleanup)
    std::uint64_t generation = 0;     // newest generation of the best source
    std::uint64_t mtime = 0;          // inode times, seconds since 1970; 0 when there is no inode item
    std::uint64_t ctime = 0;
    std::uint64_t otime = 0;
    std::vector<std::string> links;   // the other names of a hard-linked file
    std::vector<std::uint64_t> seen_generations;  // every old root that described it identically
    std::vector<FileExtent> extents;  // sorted by file offset
    bool is_symlink = false;          // mode is a symbolic link; the data is its target path
    std::string symlink_target;       // set by analyze() for symlinks
    std::vector<std::pair<std::string, std::string>> xattrs;  // extended attributes (name, value)

    Evidence evidence;
    DataState state = DataState::Absent;
    Tier tier = Tier::T5;
    std::uint64_t bytes_readable = 0;
    bool analyzed = false;
    std::string origin;               // set when found in a snapshot, e.g. "snapshot 257"
    std::string notes;                // short human-readable evidence summary
};

enum class ExtractStatus { Written, SkippedExists, Failed };

struct ExtractOutcome {
    ExtractStatus status = ExtractStatus::Failed;
    std::uint64_t bytes_written = 0;
    std::string detail;
};

// Finds files that are gone from the current tree, rates how much of each can be
// read back, and extracts them. Reads the image only.
//
//   find()     metadata: old roots and (optionally) a sweep for stale leaves
//   analyze()  reads file data once to confirm it against data checksums, then
//              assigns each candidate its evidence tier
//   extract()  writes one candidate's bytes to a file
//
// Not thread-safe.
class Recoverer {
  public:
    Recoverer(const image::Image& image, const metadata::ChunkMap& map,
              const metadata::Superblock& superblock, RecoverOptions options);
    ~Recoverer();
    Recoverer(const Recoverer&) = delete;
    Recoverer& operator=(const Recoverer&) = delete;

    bool find(std::string* error);
    // Instead of find(): the files that are in the current tree now, limited to `paths`.
    // Follow with analyze() and extract().
    bool find_live(const std::set<std::string>& paths, std::string* error);
    // Drops candidates the filter rejects; call between find() and analyze() so data is
    // only read for what was asked for. Returns how many were dropped.
    std::size_t apply_filter(const CandidateFilter& filter);
    bool analyze(std::string* error);
    ExtractOutcome extract(const Candidate& candidate, const std::string& destination,
                           bool allow_overwrite);

    const std::vector<Candidate>& candidates() const;
    const std::vector<SourceReport>& sources() const;
    const SweepStats& sweep() const;
    const std::vector<std::string>& warnings() const;
    // False when any source was unreadable or damaged, the sweep was cut short,
    // or the current tree could not be read to tell deleted from live.
    bool complete() const;

  private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace bfr::recover
