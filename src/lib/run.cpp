#include <bfr/run.hpp>

#include <ctime>
#include <filesystem>
#include <fstream>

namespace bfr {

std::string utc_now() {
  const std::time_t now = std::time(nullptr);
  std::tm utc{};
#if defined(_WIN32)
  gmtime_s(&utc, &now);
#else
  gmtime_r(&now, &utc);
#endif
  char buffer[32];
  std::strftime(buffer, sizeof(buffer), "%Y-%m-%dT%H:%M:%SZ", &utc);
  return buffer;
}

bool create_run_layout(const RunPaths& paths, std::string* error) {
  std::error_code ec;
  for (const std::string& dir : {paths.root, paths.index_dir(), paths.blocks_dir(),
                                 paths.extracted(), paths.logs_dir()}) {
    std::filesystem::create_directories(dir, ec);
    if (ec) {
      *error = "cannot create " + dir + ": " + ec.message();
      return false;
    }
  }
  return true;
}

bool commit_manifest(Manifest* manifest, const RunPaths& paths, const std::string& note,
                     std::string* error) {
  Index index(paths.index_dir());
  if (!index.load(error)) return false;

  IndexRecord record;
  record.created_utc = utc_now();
  record.source_sha256 = manifest->source.identity();
  record.note = note;
  for (const auto& [relative_path, entry] : manifest->entries) {
    record.statuses[relative_path] = entry.status;
  }
  if (!index.append(record, error)) return false;

  manifest->index_revision = index.records().back().revision;
  return save_manifest(*manifest, paths.manifest(), error);
}

void log_command(const RunPaths& paths, int argc, char** argv, int exit_code) {
  std::error_code ec;
  std::filesystem::create_directories(paths.logs_dir(), ec);
  std::ofstream out(paths.command_log(), std::ios::app);
  if (!out) return;
  out << utc_now() << " exit=" << exit_code;
  for (int i = 0; i < argc; ++i) out << ' ' << argv[i];
  out << '\n';
}

}  // namespace bfr