// bfr-extract: runs an external recovery tool once per extractable manifest
// entry and records the outcome. Exit codes follow docs/cli.md.

#include <bfr/extraction.hpp>
#include <bfr/index.hpp>
#include <bfr/manifest.hpp>
#include <bfr/run.hpp>
#include <bfr/system_process_runner.hpp>

#include <filesystem>
#include <iostream>
#include <string>
#include <vector>

namespace {

constexpr int kExitOk = 0;
constexpr int kExitUsage = 2;
constexpr int kExitInput = 4;     // manifest unreadable, or the source is not the one scanned
constexpr int kExitPartial = 5;   // finished, with failures or conflicts
constexpr int kExitInternal = 6;  // could not set up, or could not record the result

enum class ParseResult { kOk, kHelp, kError };

struct Options {
  std::string manifest_path;
  std::string index_directory;
  std::string output_directory;
  std::string tool = "btrfs";
  std::vector<std::string> argument_template;
  bool allow_overwrite = false;
};

void print_usage(std::ostream& out) {
  out << "usage: bfr-extract --manifest <file> --index <dir> --output-dir <dir>\n"
         "       [--tool <path>] [--arg <template>]... [--allow-overwrite]\n"
         "  --tool  one executable (default: btrfs, found through PATH)\n"
         "  --arg   argument template with {{source}}, {{entry}}, {{entry_regex}} and\n"
         "          {{output_dir}}; repeat in order. Without any --arg the default is\n"
         "          restore --path-regex {{entry_regex}} -i {{source}} {{output_dir}}\n"
         "  Exit code 1 from the tool means the entry is not in the source.\n";
}

ParseResult parse_args(int argc, char** argv, Options* options) {
  for (int i = 1; i < argc; ++i) {
    const std::string flag = argv[i];
    auto take_value = [&](std::string* target) -> bool {
      if (i + 1 >= argc) return false;
      *target = argv[++i];
      return true;
    };
    if (flag == "--manifest") {
      if (!take_value(&options->manifest_path)) return ParseResult::kError;
    } else if (flag == "--index") {
      if (!take_value(&options->index_directory)) return ParseResult::kError;
    } else if (flag == "--output-dir") {
      if (!take_value(&options->output_directory)) return ParseResult::kError;
    } else if (flag == "--tool") {
      if (!take_value(&options->tool)) return ParseResult::kError;
    } else if (flag == "--arg") {
      std::string value;
      if (!take_value(&value)) return ParseResult::kError;
      options->argument_template.push_back(value);
    } else if (flag == "--allow-overwrite") {
      options->allow_overwrite = true;
    } else if (flag == "--help" || flag == "-h") {
      return ParseResult::kHelp;
    } else {
      return ParseResult::kError;
    }
  }
  return ParseResult::kOk;
}

bool input_is_usable(const bfr::Manifest& manifest, std::string* message) {
  std::error_code ec;
  const auto status = std::filesystem::status(manifest.source.path, ec);
  if (ec || !std::filesystem::exists(status)) {
    *message = "cannot stat " + manifest.source.path + (ec ? ": " + ec.message() : "");
    return false;
  }
  // Block devices report no size through file_size; only regular files are compared.
  if (std::filesystem::is_regular_file(status)) {
    const std::uint64_t size = std::filesystem::file_size(manifest.source.path, ec);
    if (ec) {
      *message = "cannot stat " + manifest.source.path + ": " + ec.message();
      return false;
    }
    // A recorded size of zero means "not yet known"; only compare when known.
    if (manifest.source.size != 0 && size != manifest.source.size) {
      *message = "input size " + std::to_string(size) + " differs from manifest " +
                 std::to_string(manifest.source.size);
      return false;
    }
  }
  return true;
}

}  // namespace

int main(int argc, char** argv) {
  Options options;
  switch (parse_args(argc, argv, &options)) {
    case ParseResult::kHelp:
      print_usage(std::cout);
      return kExitOk;
    case ParseResult::kError:
      print_usage(std::cerr);
      return kExitUsage;
    case ParseResult::kOk:
      break;
  }
  if (options.manifest_path.empty() || options.index_directory.empty() ||
      options.output_directory.empty() || options.tool.empty()) {
    print_usage(std::cerr);
    return kExitUsage;
  }
  if (options.argument_template.empty()) {
    options.argument_template = {"restore", "--path-regex", "{{entry_regex}}",
                                 "-i",      "{{source}}",   "{{output_dir}}"};
  }

  bfr::Manifest manifest;
  std::string error;
  if (!bfr::load_manifest(options.manifest_path, &manifest, &error)) {
    std::cerr << "manifest: " << error << "\n";
    return kExitInput;
  }
  if (!input_is_usable(manifest, &error)) {
    std::cerr << "input: " << error << "\n";
    return kExitInput;
  }

  std::error_code ec;
  std::filesystem::create_directories(options.output_directory, ec);
  if (ec) {
    std::cerr << "output: cannot create " << options.output_directory << ": " << ec.message() << "\n";
    return kExitInternal;
  }

  bfr::ExtractionPolicy policy;
  policy.external_tool = options.tool;
  policy.argument_template = options.argument_template;
  policy.output_directory = options.output_directory;
  policy.allow_overwrite = options.allow_overwrite;

  // Mark the run as mid-extraction first, so an interruption leaves a manifest
  // that says so instead of one that looks finished.
  manifest.phase = "extracting";
  if (!bfr::save_manifest(manifest, options.manifest_path, &error)) {
    std::cerr << "manifest: " << error << "\n";
    return kExitInternal;
  }

  bfr::SystemProcessRunner runner;
  const bfr::ExtractionResult extracted = bfr::extract_entries(&manifest, policy, &runner);
  if (!extracted.ok()) {
    std::cerr << "extraction: " << extracted.error << "\n";
    return kExitInternal;
  }

  manifest.phase = "extracted";
  if (manifest.created_utc.empty()) manifest.created_utc = bfr::utc_now();

  // The index lives next to the manifest in the standard layout, but this tool
  // takes both paths explicitly, so commit through them directly.
  bfr::Index index(options.index_directory);
  if (!index.load(&error)) {
    std::cerr << "index: " << error << "\n";
    return kExitInternal;
  }
  bfr::IndexRecord record;
  record.created_utc = bfr::utc_now();
  record.source_sha256 = manifest.source.identity();
  record.note = "extract";
  for (const auto& [relative_path, entry] : manifest.entries) record.statuses[relative_path] = entry.status;
  if (!index.append(record, &error)) {
    std::cerr << "index: " << error << "\n";
    return kExitInternal;
  }
  manifest.index_revision = index.records().back().revision;
  if (!bfr::save_manifest(manifest, options.manifest_path, &error)) {
    std::cerr << "manifest: " << error << "\n";
    return kExitInternal;
  }

  std::cout << "extracted " << extracted.extracted.size() << " skipped " << extracted.skipped.size()
            << " conflicts " << extracted.conflicts.size() << " failures "
            << extracted.failures.size() << "\n";
  for (const auto& path : extracted.failures) std::cout << "failure " << path << "\n";
  for (const auto& path : extracted.conflicts) std::cout << "conflict " << path << "\n";

  return extracted.failures.empty() && extracted.conflicts.empty() ? kExitOk : kExitPartial;
}
