#include <bfr/extraction.hpp>

#include <cstdint>
#include <filesystem>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace bfr {
namespace {

// Single pass: text that was substituted in is never scanned again, so an entry
// name containing "{{source}}" cannot expand into anything.
std::string expand(const std::string& text,
                   const std::vector<std::pair<std::string_view, std::string>>& values) {
  std::string out;
  std::size_t pos = 0;
  while (pos < text.size()) {
    bool matched = false;
    if (text.compare(pos, 2, "{{") == 0) {
      for (const auto& [name, value] : values) {
        if (text.compare(pos, name.size(), name) == 0) {
          out += value;
          pos += name.size();
          matched = true;
          break;
        }
      }
    }
    if (!matched) out += text[pos++];
  }
  return out;
}

}  // namespace

bool is_safe_relative_path(const std::string& relative_path) {
  if (relative_path.empty() || relative_path.front() == '/') return false;
  if (relative_path.find('\0') != std::string::npos) return false;
  // Split by hand: std::filesystem::path would collapse "a//b" and trailing
  // separators, which are not valid entry names here.
  std::size_t start = 0;
  while (true) {
    const std::size_t slash = relative_path.find('/', start);
    const std::string_view component(
        relative_path.data() + start,
        (slash == std::string::npos ? relative_path.size() : slash) - start);
    if (component.empty() || component == "." || component == "..") return false;
    if (slash == std::string::npos) break;
    start = slash + 1;
  }
  return true;
}

std::string restore_path_regex(const std::string& relative_path) {
  if (!is_safe_relative_path(relative_path)) return {};

  std::vector<std::string> components;
  std::size_t start = 0;
  while (true) {
    const std::size_t slash = relative_path.find('/', start);
    components.push_back(relative_path.substr(
        start, slash == std::string::npos ? std::string::npos : slash - start));
    if (slash == std::string::npos) break;
    start = slash + 1;
  }

  auto escaped = [](const std::string& text) {
    // POSIX ERE specials. "]" and "}" are literal outside a bracket expression or
    // bound, and escaping them is rejected by some regex engines.
    static constexpr std::string_view kMeta = ".[{()\\*+?|^$";
    std::string out;
    for (char c : text) {
      if (kMeta.find(c) != std::string_view::npos) out += '\\';
      out += c;
    }
    return out;
  };

  // "^/(a(/b(/c)?)?)?$": every prefix of the path matches, siblings do not. No
  // empty alternation, which POSIX leaves undefined.
  std::string regex = "^/(";
  for (std::size_t i = 0; i < components.size(); ++i) {
    if (i != 0) regex += '/';
    regex += escaped(components[i]);
    if (i + 1 < components.size()) regex += '(';
  }
  for (std::size_t i = 0; i < components.size(); ++i) regex += ")?";
  regex += '$';
  return regex;
}

bool build_argv(const Manifest& manifest, const ExtractionPolicy& policy,
                const std::string& relative_path, std::vector<std::string>* argv) {
  if (argv == nullptr || relative_path.empty() || policy.external_tool.empty() ||
      policy.argument_template.empty()) {
    return false;
  }

  const std::vector<std::pair<std::string_view, std::string>> values = {
      {"{{entry_regex}}", restore_path_regex(relative_path)},
      {"{{entry}}", relative_path},
      {"{{source}}", manifest.source.path},
      {"{{output_dir}}", policy.output_directory},
  };

  argv->clear();
  argv->push_back(policy.external_tool);
  for (const std::string& template_argument : policy.argument_template) {
    argv->push_back(expand(template_argument, values));
  }
  return true;
}

bool apply_extraction(Manifest* manifest, const std::string& relative_path,
                      bool tool_succeeded, bool destination_existed,
                      bool allow_overwrite, std::string* message) {
  if (manifest == nullptr) return false;

  Entry* entry = manifest->find(relative_path);
  if (entry == nullptr) {
    if (message != nullptr) *message = "entry not present in manifest";
    return false;
  }

  if (destination_existed && !allow_overwrite) {
    // Never clobber. The pre-existing file is evidence, not something to
    // replace, and the entry's status is left alone rather than promoted.
    entry->conflict_with_existing_output = true;
    if (message != nullptr) *message = "output file already existed and was left untouched";
    return true;
  }

  if (tool_succeeded && entry->status != Status::kVerified &&
      allows_promotion(entry->status, Status::kWritten)) {
    entry->status = Status::kWritten;
  }
  return true;
}

ExtractionResult extract_entries(Manifest* manifest, const ExtractionPolicy& policy,
                                ProcessRunner* runner,
                                const ExtractionOptions& options) {
  ExtractionResult result;
  if (manifest == nullptr || runner == nullptr || policy.output_directory.empty() ||
      policy.argument_template.empty() || policy.external_tool.empty()) {
    result.error = "incomplete extraction policy";
    return result;
  }

  std::error_code ec;
  if (!std::filesystem::is_directory(policy.output_directory, ec)) {
    result.error = "output directory does not exist: " + policy.output_directory;
    return result;
  }

  const std::filesystem::path output(policy.output_directory);

  // Work list: the caller's scope (which may name paths that are not in the
  // manifest) or every manifest entry in path order.
  std::vector<std::pair<std::string, const Entry*>> work;
  if (options.only_paths.empty()) {
    work.reserve(manifest->entries.size());
    for (const auto& [relative_path, entry] : manifest->entries) {
      work.emplace_back(relative_path, &entry);
    }
  } else {
    work.reserve(options.only_paths.size());
    for (const std::string& relative_path : options.only_paths) {
      const Entry* entry = manifest->find(relative_path);
      work.emplace_back(relative_path, entry);
    }
  }

  const std::uint64_t total = static_cast<std::uint64_t>(work.size());
  std::uint64_t handled = 0;

  for (const auto& [relative_path, entry] : work) {
    if (options.cancelled && options.cancelled()) {
      result.cancelled = true;
      break;
    }
    if (options.progress) options.progress(handled, total, relative_path);

    if (entry == nullptr) {
      // Named by the caller but not in the manifest: report it rather than
      // silently dropping the request.
      result.skipped.push_back(relative_path);
      ++handled;
      continue;
    }
    if (entry->status != Status::kPartial && entry->status != Status::kWritten) {
      result.skipped.push_back(relative_path);
      ++handled;
      continue;
    }
    if (!is_safe_relative_path(relative_path)) {
      result.failures.push_back(relative_path);
      ++handled;
      continue;
    }

    const std::filesystem::path destination = output / relative_path;

    // symlink_status: a dangling symlink at the destination still counts as
    // something already there, and is never followed.
    std::error_code exists_ec;
    const std::filesystem::file_status before =
        std::filesystem::symlink_status(destination, exists_ec);
    const bool existed = !exists_ec && std::filesystem::exists(before);
    if (exists_ec && exists_ec != std::errc::no_such_file_or_directory) {
      result.failures.push_back(relative_path);
      ++handled;
      continue;
    }

    std::uintmax_t size_before = 0;
    std::filesystem::file_time_type time_before{};
    if (existed) {
      if (!policy.allow_overwrite) {
        if (Entry* mutable_entry = manifest->find(relative_path)) {
          mutable_entry->conflict_with_existing_output = true;
        }
        result.conflicts.push_back(relative_path);
        ++handled;
        continue;
      }
      std::error_code stat_ec;
      if (!std::filesystem::is_regular_file(before)) {
        // Overwrite permission covers regular files only; never replace a
        // directory or follow a symlink out of the output tree.
        result.failures.push_back(relative_path);
        ++handled;
        continue;
      }
      size_before = std::filesystem::file_size(destination, stat_ec);
      time_before = std::filesystem::last_write_time(destination, stat_ec);
    }

    std::vector<std::string> argv;
    if (!build_argv(*manifest, policy, relative_path, &argv)) {
      result.failures.push_back(relative_path);
      ++handled;
      continue;
    }

    const CommandResult command = runner->run(argv);
    if (!command.launched) {
      result.failures.push_back(relative_path);
      ++handled;
      continue;
    }
    if (command.exit_code == 1) {
      // Tool convention: exit 1 means the entry is not present in the source.
      result.skipped.push_back(relative_path);
      ++handled;
      continue;
    }
    if (command.exit_code != 0) {
      result.failures.push_back(relative_path);
      ++handled;
      continue;
    }

    std::error_code after_ec;
    if (!std::filesystem::exists(destination, after_ec) || after_ec) {
      // Exit 0 without output is not a success; do not promote on its say-so.
      result.failures.push_back(relative_path);
      ++handled;
      continue;
    }
    if (existed) {
      std::error_code stat_ec;
      const std::uintmax_t size_after = std::filesystem::file_size(destination, stat_ec);
      const auto time_after = std::filesystem::last_write_time(destination, stat_ec);
      if (!stat_ec && size_after == size_before && time_after == time_before) {
        // The old file is still there untouched: the tool wrote nothing.
        result.failures.push_back(relative_path);
        ++handled;
        continue;
      }
    }

    std::string message;
    if (!apply_extraction(manifest, relative_path, true, false, policy.allow_overwrite,
                          &message)) {
      result.failures.push_back(relative_path);
      ++handled;
      continue;
    }
    result.extracted.push_back(relative_path);
    ++handled;
  }

  if (options.progress) options.progress(handled, total, {});
  return result;
}

}  // namespace bfr
