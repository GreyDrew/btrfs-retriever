#include <bfr/extraction.hpp>

#include <ctime>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <string>
#include <utility>
#include <vector>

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
    path = fs::temp_directory_path() / ("bfr_test_" + unique);
    std::error_code ec;
    fs::remove_all(path, ec);
    fs::create_directories(path, ec);
  }
  ~TempDir() {
    std::error_code ec;
    fs::remove_all(path, ec);
  }
};

class FakeRunner final : public bfr::ProcessRunner {
 public:
  explicit FakeRunner(fs::path output_directory)
      : output_directory_(std::move(output_directory)) {}

  bfr::CommandResult run(const std::vector<std::string>& argv) override {
    std::string entry;
    for (const std::string& arg : argv) {
      if (arg.rfind("--entry=", 0) == 0) entry = arg.substr(std::string("--entry=").size());
    }
    invoked.push_back(entry);

    int code = 0;
    const auto it = exit_codes.find(entry);
    if (it != exit_codes.end()) code = it->second;

    if (code == 0 && write_output_on_success) {
      std::error_code ec;
      const fs::path target = output_directory_ / entry;
      fs::create_directories(target.parent_path(), ec);
      std::ofstream out(target);
      out << "payload";
    }
    return {code, true, {}};
  }

  fs::path output_directory_;
  std::map<std::string, int> exit_codes;
  bool write_output_on_success = true;
  std::vector<std::string> invoked;
};

bfr::Manifest make_manifest(const std::string& relative_path, bfr::Status status) {
  bfr::Manifest manifest;
  manifest.tool_version = "test";
  manifest.run_id = "test-run";
  manifest.created_utc = "2026-12-05T00:00:00Z";
  manifest.source.path = "/dev/fake-input";
  manifest.source.size = 4096;

  bfr::Entry entry;
  entry.relative_path = relative_path;
  entry.status = status;
  entry.size = 10;
  manifest.entries[relative_path] = std::move(entry);
  return manifest;
}

bfr::ExtractionPolicy policy_for(const fs::path& output_directory) {
  bfr::ExtractionPolicy policy;
  policy.external_tool = "/usr/bin/fake-tool";
  policy.argument_template = {"extract", "--entry={{entry}}", "--out={{output_dir}}"};
  policy.output_directory = output_directory.string();
  return policy;
}

void test_promotes_status() {
  TempDir dir("promote");
  auto manifest = make_manifest("dir/file.txt", bfr::Status::kPartial);
  FakeRunner runner(dir.path);
  const bfr::ExtractionResult result = bfr::extract_entries(&manifest, policy_for(dir.path),
                                                            &runner);

  check(result.extracted.size() == 1, "entry extracted");
  check(result.failures.empty(), "no failures");
  check(manifest.find("dir/file.txt")->status == bfr::Status::kWritten,
        "status promoted to written");
  check(fs::exists(dir.path / "dir/file.txt"), "output file exists");
  check(runner.invoked.size() == 1, "tool invoked once");
}

void test_skips_when_absent() {
  TempDir dir("absent");
  auto manifest = make_manifest("ghost.bin", bfr::Status::kPartial);
  FakeRunner runner(dir.path);
  runner.exit_codes["ghost.bin"] = 1;
  const bfr::ExtractionResult result = bfr::extract_entries(&manifest, policy_for(dir.path),
                                                            &runner);

  check(result.skipped.size() == 1, "entry skipped");
  check(result.extracted.empty(), "nothing extracted");
  check(!fs::exists(dir.path / "ghost.bin"), "no output created");
  check(manifest.find("ghost.bin")->status == bfr::Status::kPartial,
        "status unchanged when absent from source");
}

void test_fails_when_output_missing() {
  TempDir dir("nooutput");
  auto manifest = make_manifest("file.bin", bfr::Status::kPartial);
  FakeRunner runner(dir.path);
  runner.write_output_on_success = false;
  const bfr::ExtractionResult result = bfr::extract_entries(&manifest, policy_for(dir.path),
                                                            &runner);

  check(result.failures.size() == 1, "exit 0 without output is a failure");
  check(manifest.find("file.bin")->status == bfr::Status::kPartial,
        "status not promoted on a silent success");
}

void test_conflicts_with_existing_output() {
  TempDir dir("conflict");
  fs::create_directories(dir.path / "dir");
  {
    std::ofstream out(dir.path / "dir/file.txt");
    out << "pre-existing";
  }
  auto manifest = make_manifest("dir/file.txt", bfr::Status::kPartial);
  FakeRunner runner(dir.path);
  const bfr::ExtractionResult result = bfr::extract_entries(&manifest, policy_for(dir.path),
                                                            &runner);

  check(result.conflicts.size() == 1, "entry reported as conflict");
  check(result.extracted.empty(), "nothing extracted");
  check(runner.invoked.empty(), "tool not invoked when output exists");
  check(manifest.find("dir/file.txt")->conflict_with_existing_output,
        "conflict recorded on the entry");
  check(manifest.find("dir/file.txt")->status == bfr::Status::kPartial,
        "status left alone on conflict");

  std::ifstream in(dir.path / "dir/file.txt");
  std::string contents((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  check(contents == "pre-existing", "pre-existing output untouched");
}

void test_allows_overwrite_when_requested() {
  TempDir dir("overwrite");
  fs::create_directories(dir.path / "dir");
  {
    std::ofstream out(dir.path / "dir/file.txt");
    out << "pre-existing";
  }
  auto manifest = make_manifest("dir/file.txt", bfr::Status::kPartial);
  FakeRunner runner(dir.path);
  bfr::ExtractionPolicy policy = policy_for(dir.path);
  policy.allow_overwrite = true;
  const bfr::ExtractionResult result = bfr::extract_entries(&manifest, policy, &runner);

  check(result.extracted.size() == 1, "entry extracted with overwrite allowed");
  check(result.conflicts.empty(), "no conflict reported");
  std::ifstream in(dir.path / "dir/file.txt");
  std::string contents((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
  check(contents == "payload", "output replaced when overwrite allowed");
}

void test_rejects_traversal() {
  TempDir dir("traversal");
  auto manifest = make_manifest("../../evil.txt", bfr::Status::kPartial);
  FakeRunner runner(dir.path);
  const bfr::ExtractionResult result = bfr::extract_entries(&manifest, policy_for(dir.path),
                                                            &runner);

  check(result.failures.size() == 1, "traversal entry failed");
  check(runner.invoked.empty(), "tool not invoked for traversal entry");
  check(!fs::exists(dir.path.parent_path() / "evil.txt"), "nothing written outside output");
  check(!fs::exists(dir.path / "evil.txt"), "nothing written inside output either");
}

}  // namespace

int main() {
  test_promotes_status();
  test_skips_when_absent();
  test_fails_when_output_missing();
  test_conflicts_with_existing_output();
  test_allows_overwrite_when_requested();
  test_rejects_traversal();

  std::cout << g_checks << " checks, " << g_failures << " failures\n";
  return g_failures == 0 ? 0 : 1;
}
