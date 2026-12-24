#include <bfr/verify.hpp>

#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>

namespace {

namespace fs = std::filesystem;

int g_checks = 0;
int g_failures = 0;

void check(bool condition, const std::string& what) {
  ++g_checks;
  if (!condition) {
    std::cerr << "FAIL: " << what << "\n";
    ++g_failures;
  }
}

struct TempDir {
  fs::path path;
  explicit TempDir(const std::string& name) {
    const std::string unique = name + "_" +
        std::to_string(static_cast<long long>(std::time(nullptr)));
    path = fs::temp_directory_path() / ("bfr_vtest_" + unique);
    std::error_code ec;
    fs::remove_all(path, ec);
    fs::create_directories(path, ec);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

bfr::Manifest make_manifest() {
  bfr::Manifest manifest;
  manifest.tool_version = "test";
  manifest.run_id = "test-run";
  manifest.created_utc = "2026-12-05T00:00:00Z";
  manifest.source.path = "/dev/fake-input";
  manifest.source.size = 4096;

  bfr::Entry extracted;
  extracted.relative_path = "a.txt";
  extracted.status = bfr::Status::kWritten;
  extracted.size = 6;

  bfr::Entry conflicting;
  conflicting.relative_path = "b.txt";
  conflicting.status = bfr::Status::kConflict;
  conflicting.size = 6;

  manifest.entries["a.txt"] = std::move(extracted);
  manifest.entries["b.txt"] = std::move(conflicting);
  return manifest;
}

void write_output(const fs::path& output, const std::string& relative_path,
                  const std::string& contents) {
  const fs::path target = output / relative_path;
  std::error_code ec;
  fs::create_directories(target.parent_path(), ec);
  std::ofstream out(target);
  out << contents;
}

void test_promotes_and_records_evidence() {
  TempDir dir("promote");
  write_output(dir.path, "a.txt", "123456");

  auto manifest = make_manifest();
  bfr::VerificationPolicy policy;
  policy.output_directory = dir.path.string();

  const bfr::VerificationResult result =
      bfr::verify_entries(&manifest, policy, 7);

  check(result.verified.size() == 1, "one entry verified");
  check(result.unverifiable.empty(), "nothing unverifiable");
  check(manifest.find("a.txt")->status == bfr::Status::kVerified, "status promoted to verified");
  check(manifest.find("a.txt")->evidence.size() == 1 &&
            manifest.find("a.txt")->evidence[0] == 7,
        "evidence id recorded");
  check(manifest.find("b.txt")->status == bfr::Status::kConflict, "terminal untouched");
}

void test_size_mismatch_is_unverifiable() {
  TempDir dir("mismatch");
  write_output(dir.path, "a.txt", "123");  // recorded size is 6

  auto manifest = make_manifest();
  bfr::VerificationPolicy policy;
  policy.output_directory = dir.path.string();

  const bfr::VerificationResult result =
      bfr::verify_entries(&manifest, policy, 8);

  check(result.verified.empty(), "nothing verified");
  check(result.unverifiable.size() == 1, "size mismatch reported");
  check(manifest.find("a.txt")->status == bfr::Status::kWritten, "status not downgraded");
  check(manifest.find("a.txt")->evidence.empty(), "no evidence on failure");
}

void test_missing_file_is_unverifiable() {
  TempDir dir("missing");
  auto manifest = make_manifest();
  bfr::VerificationPolicy policy;
  policy.output_directory = dir.path.string();

  const bfr::VerificationResult result =
      bfr::verify_entries(&manifest, policy, 9);

  check(result.unverifiable.size() == 1, "missing output reported");
  check(manifest.find("a.txt")->status == bfr::Status::kWritten,
        "missing output does not demote");
}

void test_terminal_entries_are_reported_not_touched() {
  TempDir dir("terminal");
  write_output(dir.path, "b.txt", "123456");

  auto manifest = make_manifest();
  bfr::VerificationPolicy policy;
  policy.output_directory = dir.path.string();

  const bfr::VerificationResult result =
      bfr::verify_entries(&manifest, policy, 10);

  check(result.already_terminal.size() == 1, "terminal entry reported");
  check(result.verified.empty(), "nothing verified");
  check(manifest.find("b.txt")->evidence.empty(), "terminal entry gets no evidence");
}

void test_can_verify_rejects_duplicate_and_zero_ids() {
  bfr::Entry entry;
  entry.relative_path = "a.txt";
  entry.status = bfr::Status::kWritten;
  entry.evidence.push_back(7);

  check(!bfr::can_verify(entry, 0), "zero id rejected");
  check(!bfr::can_verify(entry, 7), "already recorded id rejected");
  check(bfr::can_verify(entry, 8), "new id accepted");
}

void test_next_evidence_id_is_one_past_the_largest() {
  auto manifest = make_manifest();
  manifest.entries["a.txt"].evidence = {3, 11};

  check(bfr::next_evidence_id(manifest) == 12, "next id is max plus one");

  manifest.entries["a.txt"].evidence.clear();
  check(bfr::next_evidence_id(manifest) == 1, "empty manifest starts at one");
}

void test_path_scope_verifies_only_named_entries() {
  TempDir dir("scope");
  write_output(dir.path, "a.txt", "123456");

  auto manifest = make_manifest();
  bfr::Entry other;
  other.relative_path = "c.txt";
  other.status = bfr::Status::kWritten;
  other.size = 6;
  manifest.entries["c.txt"] = other;

  bfr::VerificationPolicy policy;
  policy.output_directory = dir.path.string();
  policy.only_paths = {"a.txt"};

  const bfr::VerificationResult result =
      bfr::verify_entries(&manifest, policy, 12);

  check(result.verified.size() == 1 && result.verified[0] == "a.txt",
        "only the named path is verified");
  check(manifest.find("a.txt")->status == bfr::Status::kVerified, "named path promoted");
  check(manifest.find("c.txt")->status == bfr::Status::kWritten,
        "entry outside the scope is untouched");
  check(result.already_terminal.empty(), "entries outside the scope are not called terminal");

  bfr::VerificationPolicy unknown;
  unknown.output_directory = dir.path.string();
  unknown.only_paths = {"not-in-manifest.txt"};
  const bfr::VerificationResult missing =
      bfr::verify_entries(&manifest, unknown, 13);
  check(missing.unverifiable.size() == 1 &&
            missing.unverifiable[0] == "not-in-manifest.txt",
        "a named path absent from the manifest is reported");
}

void test_cancellation_stops_the_pass() {
  TempDir dir("cancel");
  write_output(dir.path, "a.txt", "123456");

  auto manifest = make_manifest();
  bfr::VerificationPolicy policy;
  policy.output_directory = dir.path.string();
  int calls = 0;
  policy.cancelled = [&]() { return ++calls > 1; };

  const bfr::VerificationResult result =
      bfr::verify_entries(&manifest, policy, 14);

  check(result.cancelled, "result says the pass was cancelled");
  check(result.verified.size() == 1, "entries before the cancel point are verified");
}

}  // namespace

int main() {
  test_promotes_and_records_evidence();
  test_size_mismatch_is_unverifiable();
  test_missing_file_is_unverifiable();
  test_terminal_entries_are_reported_not_touched();
  test_can_verify_rejects_duplicate_and_zero_ids();
  test_next_evidence_id_is_one_past_the_largest();
  test_path_scope_verifies_only_named_entries();
  test_cancellation_stops_the_pass();

  std::cout << g_checks << " checks, " << g_failures << " failures\n";
  return g_failures == 0 ? 0 : 1;
}
