// bfr-verify: checks extracted files against the manifest and records the
// result. Exit codes follow docs/cli.md.

#include <bfr/index.hpp>
#include <bfr/manifest.hpp>
#include <bfr/run.hpp>
#include <bfr/verify.hpp>

#include <iostream>
#include <string>

namespace {

constexpr int kExitOk = 0;
constexpr int kExitUsage = 2;
constexpr int kExitInput = 4;
constexpr int kExitPartial = 5;   // some entries could not be verified
constexpr int kExitInternal = 6;

void print_usage(std::ostream& out) {
  out << "usage: bfr-verify --manifest <file> --index <dir> --output-dir <dir>"
         " [--evidence-id <n>]\n";
}

bool parse_uint(const std::string& text, std::uint64_t* out) {
  if (text.empty()) return false;
  std::uint64_t value = 0;
  for (char c : text) {
    if (c < '0' || c > '9') return false;
    const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
    if (value > (UINT64_MAX - digit) / 10) return false;
    value = value * 10 + digit;
  }
  *out = value;
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  std::string manifest_path, index_directory, output_directory;
  std::uint64_t evidence_id = 0;

  for (int i = 1; i < argc; ++i) {
    const std::string flag = argv[i];
    auto take = [&](std::string* target) {
      if (i + 1 >= argc) return false;
      *target = argv[++i];
      return true;
    };
    bool ok = true;
    if (flag == "--manifest") ok = take(&manifest_path);
    else if (flag == "--index") ok = take(&index_directory);
    else if (flag == "--output-dir") ok = take(&output_directory);
    else if (flag == "--evidence-id") {
      std::string value;
      ok = take(&value) && parse_uint(value, &evidence_id);
    } else if (flag == "--help" || flag == "-h") {
      print_usage(std::cout);
      return kExitOk;
    } else {
      ok = false;
    }
    if (!ok) {
      print_usage(std::cerr);
      return kExitUsage;
    }
  }
  if (manifest_path.empty() || index_directory.empty() || output_directory.empty()) {
    print_usage(std::cerr);
    return kExitUsage;
  }

  bfr::Manifest manifest;
  std::string error;
  if (!bfr::load_manifest(manifest_path, &manifest, &error)) {
    std::cerr << "manifest: " << error << "\n";
    return kExitInput;
  }

  if (evidence_id == 0) evidence_id = bfr::next_evidence_id(manifest);

  bfr::VerificationPolicy policy;
  policy.output_directory = output_directory;
  const bfr::VerificationResult result = bfr::verify_entries(&manifest, policy, evidence_id);
  if (!result.ok()) {
    std::cerr << "verification: " << result.error << "\n";
    return kExitUsage;  // a bad evidence id or output directory is a usage problem
  }

  if (result.unverifiable.empty()) manifest.phase = "verified";

  bfr::Index index(index_directory);
  if (!index.load(&error)) {
    std::cerr << "index: " << error << "\n";
    return kExitInternal;
  }
  bfr::IndexRecord record;
  record.created_utc = bfr::utc_now();
  record.source_sha256 = manifest.source.identity();
  record.note = "verify evidence=" + std::to_string(evidence_id);
  for (const auto& [relative_path, entry] : manifest.entries) record.statuses[relative_path] = entry.status;
  if (!index.append(record, &error)) {
    std::cerr << "index: " << error << "\n";
    return kExitInternal;
  }
  manifest.index_revision = index.records().back().revision;
  if (!bfr::save_manifest(manifest, manifest_path, &error)) {
    std::cerr << "manifest: " << error << "\n";
    return kExitInternal;
  }

  std::cout << "verified " << result.verified.size() << " unverifiable " << result.unverifiable.size()
            << " already_terminal " << result.already_terminal.size() << "\n";
  for (const auto& path : result.unverifiable) std::cout << "unverifiable " << path << "\n";

  return result.unverifiable.empty() ? kExitOk : kExitPartial;
}
