#pragma once

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "core/recover/filter.h"
#include "core/recover/recover.h"
#include "core/recover/recovery_record.h"

namespace bfr::recover {

struct RunRecoverRequest {
    std::string run_directory;
    RecoverOptions options;
    std::vector<std::uint64_t> superblock_offsets;
    CandidateFilter filter;         // default: deleted files only
    Tier min_tier = Tier::T3;       // extract candidates up to this tier
    bool extract = true;            // false: rate and record, write no files
    bool write_record = true;       // false: a dry run writes nothing at all
    bool allow_overwrite = false;
    std::string output_directory;   // default: <run>/recovered
    std::function<void(const std::string&)> stage;  // progress text, may be empty
    std::function<bool()> cancelled;                // true = stop at the next safe point, may be empty
};

enum class RunRecoverOutcome {
    Ok,
    BadRun,       // manifest missing or unreadable
    ImageProblem, // image missing, unreadable, mounted, or changed size
    Unsupported,  // the scan refused the image (profile, flags, devices)
    NoSuchRoot,   // --generation names no backup root
    Cancelled,
    Internal,
};

struct RunRecoverResult {
    RunRecoverOutcome outcome = RunRecoverOutcome::Ok;
    std::string error;
    std::vector<std::string> unsupported;
    std::vector<SourceReport> sources;
    SweepStats sweep;
    std::vector<std::string> warnings;
    std::uint64_t filtered_out = 0;     // found, but rejected by the filter
    std::uint64_t root_id = 0;          // the subvolume tree that was actually read
    std::vector<Candidate> candidates;
    RecoveryRecord record;
    std::uint64_t written = 0;
    std::uint64_t skipped = 0;
    std::uint64_t failed = 0;
    std::vector<std::string> problems;  // skipped and failed outputs, one line each
    std::string output_directory;
    bool complete = false;              // every source read cleanly and nothing failed
};

// Opens the run's image, finds and rates deleted files, extracts the ones at or
// above min_tier into <output>/T<n>/<path>, and writes recovery.txt. The CLI and
// the GUI both use this, so they cannot drift apart.
RunRecoverResult run_recover(const RunRecoverRequest& request);

// recovery.txt, with the tier of each row; empty `error` on success.
bool load_run_record(const std::string& run_directory, RecoveryRecord* record, std::string* error);

}  // namespace bfr::recover
