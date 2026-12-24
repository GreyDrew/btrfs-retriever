#pragma once

#include <cstdint>
#include <string>

#include <bfr/manifest.hpp>
#include <bfr/run.hpp>

#include "core/scan/scan.h"

namespace bfr::scan {

// Everything a scan needs to record itself in a run directory, apart from the
// scan result. The CLI and the GUI both go through commit_scan, so the two cannot
// drift apart in what they write.
struct CommitInput {
    std::string image_path;        // absolute, normalised
    std::uint64_t image_size = 0;  // size of the whole medium
    std::string container = "raw"; // "raw", "block" or "e01"
    std::uint64_t window_offset = 0;
    std::uint64_t window_length = 0;   // 0 = the whole medium
    std::string vdi_parent;        // VDI differencing image: parent file used
    unsigned vdi_layer = 0;        // VDI chain layer read (0 = newest)
    std::string image_sha256;      // hex of the window; empty = not computed
    std::string image_fingerprint; // "q1:..." quick fingerprint; empty = not computed
    std::string tool_version;
    std::string started_utc;
    std::uint64_t fs_root_id = 5;
};

struct CommitOutput {
    Manifest manifest;
    std::uint64_t added = 0;       // manifest entries created by this scan
    std::string catalog_error;     // empty when the catalog was written
};

// Loads the run's manifest when one exists and refuses it when it was built from
// a different image. Returns false with `error` set on refusal or failure;
// `*existed` says whether a manifest was already there.
//
// Identity is compared on what both sides have: the medium size and the window always;
// the fingerprint and the full hash only when both the run and the new scan carry one,
// so a run made without hashing can be reopened, and a hash computed later is accepted.
bool load_run_manifest(const RunPaths& paths, const CommitInput& input, Manifest* manifest,
                       bool* existed, std::string* error);

// Records a finished scan: new manifest entries only (an entry that already moved
// along the status ladder is never demoted), one index revision, the block index
// and the catalog. A catalog failure does not fail the commit; it is returned in
// `out->catalog_error` so each front end can decide how loud to be.
bool commit_scan(const ScanResult& result, const CommitInput& input, const RunPaths& paths,
                 Manifest existing, bool existed, CommitOutput* out, std::string* error);

}  // namespace bfr::scan
