#pragma once

#include <bfr/manifest.hpp>

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace bfr {

struct VerificationPolicy {
  std::string output_directory;
  // Empty: examine every entry in the manifest. Otherwise only the named paths
  // are examined; entries outside the scope are left untouched and are not
  // reported as already terminal.
  std::vector<std::string> only_paths;
  // Optional cooperative cancellation; checked before each entry.
  std::function<bool()> cancelled;
};

struct VerificationResult {
  std::vector<std::string> verified;
  std::vector<std::string> unverifiable;  // absent, not a regular file, or size mismatch
  std::vector<std::string> already_terminal;
  std::string error;
  bool cancelled = false;

  bool ok() const { return error.empty(); }
};

// True when this evidence may move the entry along the ladder: the entry is in
// a verifiable state and the id has not been recorded for it yet.
bool can_verify(const Entry& entry, std::uint64_t evidence_id);

// Structural re-read: the output must exist, be a regular file rather than a
// symlink or directory, and its size must equal the recorded size. It is not a
// content check.
VerificationResult verify_entries(Manifest* manifest, const VerificationPolicy& policy,
                                 std::uint64_t evidence_id);

// One greater than the largest evidence id in the manifest. Zero is not a valid
// id, so an empty manifest yields one.
std::uint64_t next_evidence_id(const Manifest& manifest);

}  // namespace bfr
