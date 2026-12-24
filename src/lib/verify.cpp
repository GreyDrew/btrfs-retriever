#include <bfr/verify.hpp>

#include <bfr/extraction.hpp>

#include <cstdint>
#include <filesystem>
#include <string>

namespace bfr {
namespace {

bool is_verifiable(Status status) {
  return status == Status::kPartial || status == Status::kWritten;
}

}  // namespace

bool can_verify(const Entry& entry, std::uint64_t evidence_id) {
  if (evidence_id == 0) return false;
  if (!is_verifiable(entry.status)) return false;
  for (std::uint64_t id : entry.evidence) {
    if (id == evidence_id) return false;
  }
  return true;
}

std::uint64_t next_evidence_id(const Manifest& manifest) {
  std::uint64_t largest = 0;
  for (const auto& [relative_path, entry] : manifest.entries) {
    (void)relative_path;
    for (std::uint64_t id : entry.evidence) {
      if (id > largest) largest = id;
    }
  }
  return largest + 1;
}

VerificationResult verify_entries(Manifest* manifest, const VerificationPolicy& policy,
                                 std::uint64_t evidence_id) {
  VerificationResult result;
  if (manifest == nullptr || policy.output_directory.empty()) {
    result.error = "incomplete verification policy";
    return result;
  }

  std::error_code ec;
  if (!std::filesystem::is_directory(policy.output_directory, ec)) {
    result.error = "output directory does not exist: " + policy.output_directory;
    return result;
  }

  const std::filesystem::path output(policy.output_directory);

  auto verify_one = [&](const std::string& relative_path, const Entry& entry) {
    if (policy.cancelled && policy.cancelled()) {
      result.cancelled = true;
      return;
    }
    if (!is_verifiable(entry.status)) {
      result.already_terminal.push_back(relative_path);
      return;
    }
    if (!can_verify(entry, evidence_id) || !is_safe_relative_path(relative_path)) {
      result.unverifiable.push_back(relative_path);
      return;
    }

    const std::filesystem::path path = output / relative_path;
    std::error_code file_ec;
    // symlink_status: a symlink is not a regular file here, even if its target is.
    const std::filesystem::file_status found = std::filesystem::symlink_status(path, file_ec);
    if (file_ec || !std::filesystem::is_regular_file(found)) {
      result.unverifiable.push_back(relative_path);
      return;
    }
    const std::uint64_t actual_size = std::filesystem::file_size(path, file_ec);
    if (file_ec || actual_size != entry.size) {
      result.unverifiable.push_back(relative_path);
      return;
    }

    if (!manifest->record_status(relative_path, Status::kVerified, evidence_id)) {
      // Not reachable for a status that passed can_verify; treated as
      // unverifiable rather than silently left alone.
      result.unverifiable.push_back(relative_path);
      return;
    }
    result.verified.push_back(relative_path);
  };

  if (policy.only_paths.empty()) {
    for (const auto& [relative_path, entry] : manifest->entries) {
      verify_one(relative_path, entry);
      if (result.cancelled) break;
    }
  } else {
    // The caller asked for a scope. A path that is not in the manifest cannot be
    // verified, but it is still reported rather than silently ignored.
    for (const std::string& relative_path : policy.only_paths) {
      const auto it = manifest->entries.find(relative_path);
      if (it == manifest->entries.end()) {
        result.unverifiable.push_back(relative_path);
        continue;
      }
      verify_one(it->first, it->second);
      if (result.cancelled) break;
    }
  }

  return result;
}

}  // namespace bfr
