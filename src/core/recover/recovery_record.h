#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/recover/recover.h"

namespace bfr::recover {

// One row of a run's recovery.txt: what was found, how well it is supported, and
// where it was written (empty when nothing was written).
struct RecordRow {
    std::string path;
    std::string kind;          // deleted | previous_version
    std::string tier;          // T1..T5
    std::string source;        // old_root | stale_leaves
    std::uint64_t generation = 0;
    std::uint64_t inode = 0;
    std::uint64_t size = 0;
    std::string data_state;    // verified | unverified | partial | absent
    std::uint64_t bytes_readable = 0;
    std::string output;        // path relative to the run directory, or empty
    std::string notes;
    std::uint64_t mtime = 0;   // seconds since 1970, 0 = unknown
    std::uint64_t ctime = 0;
};

struct RecoveryRecord {
    int format_version = 2;   // 1 rows lack the two times; both are read
    std::string run_id;
    std::string created_utc;
    std::string options;       // the options the recovery ran with, one line
    std::vector<RecordRow> rows;
};

// "YYYY-MM-DDTHH:MM:SSZ" for a UTC time in seconds, or "-" when it is 0.
std::string format_utc(std::uint64_t seconds);

RecordRow make_row(const Candidate& candidate, const std::string& output);

// recovery.txt is a line-based, tab-separated, escaped text file like the
// manifest. A leading note says tiers are evidence levels, not probabilities.
bool save_record(const RecoveryRecord& record, const std::string& path, std::string* error);
bool load_record(const std::string& path, RecoveryRecord* out, std::string* error);

// A file-system-safe relative output path for a candidate: control characters and
// characters Windows rejects become '_', trailing dots and spaces are trimmed.
std::string output_relative_path(const Candidate& candidate);

}  // namespace bfr::recover
