#pragma once

#include <bfr/index.hpp>
#include <bfr/manifest.hpp>

#include <string>

namespace bfr {

// Current time as an ISO-8601 UTC string, e.g. 2026-12-05T10:00:00Z.
std::string utc_now();

// Standard layout of a run directory:
//   manifest.txt       authoritative record
//   index/             append-only revision chain (*.rec)
//   blocks/            one block inventory per scan revision (<revision>.idx)
//   catalog.sqlite     SQLite catalog written by scan
//   extracted/         files produced by extract
//   logs/commands.log  one line per command run against this directory
struct RunPaths {
  explicit RunPaths(std::string directory) : root(std::move(directory)) {}
  std::string root;

  std::string manifest() const { return root + "/manifest.txt"; }
  std::string index_dir() const { return root + "/index"; }
  std::string blocks_dir() const { return root + "/blocks"; }
  std::string catalog() const { return root + "/catalog.sqlite"; }
  std::string extracted() const { return root + "/extracted"; }
  std::string logs_dir() const { return root + "/logs"; }
  std::string command_log() const { return root + "/logs/commands.log"; }
};

// Creates the run directory and its subdirectories. Existing ones are kept.
bool create_run_layout(const RunPaths& paths, std::string* error);

// Appends one index record carrying the manifest's current statuses, stores the
// new revision in the manifest and saves it. The index record is written first;
// if saving the manifest then fails, the chain is ahead of the manifest, which
// is the safe direction.
bool commit_manifest(Manifest* manifest, const RunPaths& paths, const std::string& note,
                     std::string* error);

// Appends "<utc> <exit code> <argv...>" to logs/commands.log. Best effort.
void log_command(const RunPaths& paths, int argc, char** argv, int exit_code);

}  // namespace bfr
