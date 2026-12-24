#pragma once

#include <bfr/status.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace bfr {

struct SourceIdentity {
  std::string path;
  // Size of the whole medium (the file, device, or the logical size of an E01).
  std::uint64_t size = 0;
  // SHA-256 of the filesystem window, hex. Empty unless a full hash was requested
  // (scan --hash full, or the `hash` command): an empty value means "not computed".
  std::string sha256;
  // "q1:<hex>" quick fingerprint of the window; empty when hashing was off.
  std::string fingerprint;
  // The filesystem's place inside the medium. length 0 means "the whole medium".
  std::string container = "raw";   // "raw", "block" or "e01"
  std::uint64_t offset = 0;
  std::uint64_t length = 0;
  // VDI differencing images: the parent file given or found, and the chain layer read
  // (0 = newest). Empty/0 for every other source.
  std::string vdi_parent;
  unsigned vdi_layer = 0;

  // The strongest identity recorded: the full hash, else the fingerprint, else "".
  std::string identity() const { return !sha256.empty() ? sha256 : fingerprint; }
};

struct Entry {
  std::string relative_path;
  Status status = Status::kUnknown;
  std::uint64_t size = 0;
  std::vector<std::uint64_t> evidence;  // ids of revisions that assert this status
  bool conflict_with_existing_output = false;
};

// The authoritative record of a run. Derived views are generated from this
// and are never edited.
struct Manifest {
  int format_version = 1;
  std::string tool_version;
  std::string run_id;
  std::string created_utc;
  std::string index_revision;
  // Where the run stopped: "scanned", "extracting", "extracted" or "verified".
  // "extracting" left in a saved manifest means an extraction was interrupted.
  std::string phase = "scanned";
  SourceIdentity source;
  std::map<std::string, Entry> entries;  // keyed by relative_path, sorted

  Entry* find(const std::string& relative_path);
  const Entry* find(const std::string& relative_path) const;

  // Creates the entry if absent. Otherwise promotes only along the evidence
  // ladder and appends the id. Returns false when the observation would demote
  // a status, replace a terminal state, or carry an empty id.
  bool record_status(const std::string& relative_path, Status observed,
                     std::uint64_t evidence_id);
};

// v1 grammar: "key value" header lines, a "---" separator, then one entry per
// line:
//   <path> TAB <status> TAB <size> TAB <evidence comma list> TAB <0|1>
// Backslash, tab, newline and carriage return inside paths and header values
// are written as \\, \t, \n and \r, so any btrfs file name survives a round trip.
// The temporary file is renamed into place, so a failed save leaves the
// previous manifest intact.
bool save_manifest(const Manifest& manifest, const std::string& path,
                   std::string* error);

bool load_manifest(const std::string& path, Manifest* out, std::string* error);

}  // namespace bfr
