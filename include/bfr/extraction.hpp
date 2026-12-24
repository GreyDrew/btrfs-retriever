#pragma once

#include <bfr/manifest.hpp>

#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace bfr {

// The external tool is injected, not linked, so the library never owns its
// behavior. argv reaches the process directly: no shell, so nothing in a path
// is re-interpreted by a command line.
struct CommandResult {
  int exit_code = 0;
  bool launched = false;
  std::string error;
};

class ProcessRunner {
 public:
  virtual ~ProcessRunner() = default;
  virtual CommandResult run(const std::vector<std::string>& argv) = 0;
};

struct ExtractionPolicy {
  std::string external_tool;  // single executable path, no arguments
  // Placeholders: {{source}}, {{entry}}, {{output_dir}} and {{entry_regex}}, the
  // anchored POSIX extended regex that selects exactly this entry (and the
  // directories above it) for `btrfs restore --path-regex`.
  std::vector<std::string> argument_template;
  std::string output_directory;
  bool allow_overwrite = false;
};

struct ExtractionResult {
  std::vector<std::string> extracted;
  std::vector<std::string> skipped;  // not extractable, or absent from the source
  std::vector<std::string> conflicts;
  std::vector<std::string> failures;
  std::string error;
  bool cancelled = false;

  bool ok() const { return error.empty(); }
};

// Optional cooperative control for extract_entries. Everything is optional; the
// default extracts every extractable entry with no progress reporting.
struct ExtractionOptions {
  // Empty: every extractable entry. Otherwise only these paths are attempted;
  // a path that is not extractable is reported in skipped, not silently dropped.
  std::vector<std::string> only_paths;
  // Called once per entry (before the tool runs), with the number already
  // handled and the total for this request.
  std::function<void(std::uint64_t handled, std::uint64_t total,
                     const std::string& path)> progress;
  // Checked before each entry; a true result stops the run and sets
  // ExtractionResult::cancelled.
  std::function<bool()> cancelled;
};

// Extractable statuses: kPartial and kWritten. kVerified entries are already
// extracted and checked, and kUnknown, kConflict and kUnrecoverable entries have
// nothing defensible to extract; all of those are skipped, not attempted.
// The tool's exit code 1 means "entry not present in the source" (skipped); any
// other non-zero code, or exit 0 without the expected output, is a failure.
ExtractionResult extract_entries(Manifest* manifest, const ExtractionPolicy& policy,
                                ProcessRunner* runner,
                                const ExtractionOptions& options = {});

// Builds the argv for one entry. Returns false for an empty path or an empty
// template. The tool path is one argument and must not contain spaces or flags.
bool build_argv(const Manifest& manifest, const ExtractionPolicy& policy,
                const std::string& relative_path, std::vector<std::string>* argv);

// Records the outcome of one extraction. Returns false when the manifest cannot
// be updated; does not perform any I/O.
bool apply_extraction(Manifest* manifest, const std::string& relative_path,
                      bool tool_succeeded, bool destination_existed,
                      bool allow_overwrite, std::string* message);

// Entry names are treated as untrusted input: absolute paths and "." or ".."
// components are rejected before anything is resolved against the output
// directory.
bool is_safe_relative_path(const std::string& relative_path);

// Anchored POSIX extended regex that matches the path "/<relative_path>" and each
// of its parent directories, and nothing else. Regex metacharacters in names
// are escaped. Returns an empty string for an unsafe path.
std::string restore_path_regex(const std::string& relative_path);

}  // namespace bfr
