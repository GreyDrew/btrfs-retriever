// bfr-cli: command-line front end. Exit codes follow docs/cli.md:
//   0 success   2 usage   3 unsupported input   4 input unusable or unsafe
//   5 finished with partial, unverified or conflicting results   6 internal or I/O error

#include <bfr/digest.hpp>
#include <bfr/extraction.hpp>
#include <bfr/manifest.hpp>
#include <bfr/run.hpp>
#include <bfr/system_process_runner.hpp>
#include <bfr/verify.hpp>

#include <sys/stat.h>

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <string>
#include <vector>

#include "core/catalog/catalog.h"
#include "core/image/identity.h"
#include "core/image/image.h"
#include "core/image/source.h"
#include "core/index/block_index.h"
#include "core/metadata/superblock.h"
#include "core/scan/audit.h"
#include "core/scan/scan.h"
#include "core/scan/scan_commit.h"
#include "core/recover/recover.h"
#include "core/recover/filter.h"
#include "core/recover/recover_run.h"
#include "core/recover/recovery_record.h"
#include "core/recover/run_tools.h"

#ifndef BTRFS_RETRIEVER_CLI_VERSION
#define BTRFS_RETRIEVER_CLI_VERSION "0.0.0"
#endif

namespace {

namespace fs = std::filesystem;

constexpr int kOk = 0;
constexpr int kUsage = 2;
constexpr int kUnsupported = 3;
constexpr int kInput = 4;
constexpr int kPartial = 5;
constexpr int kInternal = 6;

struct Args {
  std::map<std::string, std::string> values;  // --flag value
  std::vector<std::string> switches;          // --flag
  std::map<std::string, std::vector<std::string>> multi;  // repeatable --flag value
  std::vector<std::string> positional;
  std::string error;

  bool has(const std::string& name) const {
    return std::find(switches.begin(), switches.end(), name) != switches.end();
  }
  std::string get(const std::string& name, const std::string& fallback = {}) const {
    const auto it = values.find(name);
    return it == values.end() ? fallback : it->second;
  }
};

// What a command accepts. A flag outside its command's spec is a usage error, so
// a typo cannot silently turn into a different run.
struct Spec {
  std::vector<std::string> values;    // --flag VALUE
  std::vector<std::string> repeated;  // --flag VALUE, may be given several times
  std::vector<std::string> switches;  // --flag
};

bool in(const std::vector<std::string>& v, const std::string& x) {
  return std::find(v.begin(), v.end(), x) != v.end();
}

Args parse(int argc, char** argv, int first, const Spec& spec) {
  Args args;
  for (int i = first; i < argc; ++i) {
    const std::string token = argv[i];
    if (token.rfind("--", 0) != 0) {
      args.positional.push_back(token);
    } else if (in(spec.values, token) || in(spec.repeated, token)) {
      if (i + 1 >= argc) {
        args.error = token + " needs a value";
        return args;
      }
      if (in(spec.repeated, token)) args.multi[token].push_back(argv[++i]);
      else args.values[token] = argv[++i];
    } else if (in(spec.switches, token)) {
      args.switches.push_back(token);
    } else {
      args.error = "unknown option " + token;
      return args;
    }
  }
  return args;
}

const Spec kImageSpec = {{"--image", "--root", "--max-files", "--partition", "--offset", "--length", "--hash", "--parent", "--layer"},
                         {"--superblock-offset"},
                         {"--quiet"}};

Spec spec_for(const std::string& command) {
  if (command == "info") return {{"--image", "--partition", "--offset", "--length", "--parent", "--layer"}, {"--superblock-offset"}, {}};
  if (command == "hash") return {{"--run"}, {}, {"--quiet"}};
  if (command == "scan") {
    Spec s = kImageSpec;
    s.values.push_back("--run");
    s.switches.insert(s.switches.end(), {"--allow-same-device", "--no-files", "--no-blocks"});
    return s;
  }
  if (command == "ls") return {{"--run", "--status", "--min-confidence", "--kind"}, {"--path", "--exclude"}, {"--deleted", "--timeline"}};
  if (command == "extract") return {{"--run", "--tool"}, {}, {"--allow-overwrite", "--dry-run"}};
  if (command == "recover") {
    return {{"--run", "--root", "--generation", "--max-scan", "--min-confidence", "--output-dir", "--kind"},
            {"--superblock-offset", "--path", "--exclude"},
            {"--all-generations", "--find-deleted", "--snapshots", "--dry-run", "--no-extract", "--allow-overwrite", "--quiet"}};
  }
  if (command == "audit") return {{"--image", "--partition", "--offset", "--length", "--parent", "--layer"}, {"--superblock-offset"}, {}};
  if (command == "diff") return {{"--run", "--other"}, {}, {}};
  if (command == "seal") return {{"--run", "--key", "--pubkey"}, {}, {"--verify"}};
  if (command == "keygen") return {{"--private", "--public"}, {}, {}};
  if (command == "batch") return {{"--list", "--out", "--hash", "--partition", "--root"}, {}, {"--allow-same-device"}};
  return {{"--run"}, {}, {}};  // verify, status, report
}

void usage(std::ostream& out) {
  out << "bfr-cli " BTRFS_RETRIEVER_CLI_VERSION "\n"
         "usage: bfr-cli <command> [options]\n"
         "  info    (--image FILE | FILE) [--partition N | --offset BYTES [--length BYTES]]\n"
         "          [--parent FILE] [--layer N] [--superblock-offset N]...\n"
         "  scan    --run DIR (--image FILE | FILE) [--partition N | --offset BYTES [--length BYTES]]\n"
         "          [--hash none|quick|full] [--root ID] [--superblock-offset N]...\n"
         "          [--parent FILE] [--layer N] [--max-files N] [--no-files] [--no-blocks] [--allow-same-device] [--quiet]\n"
         "  audit   (--image FILE | FILE) [--partition N | --offset BYTES]\n"
         "          [--parent FILE] [--layer N]   (list on-disk inconsistencies)\n"
         "  diff    --run DIR --other DIR    (compare two runs' recovery records)\n"
         "  seal    --run DIR [--key PRIVATE.pem] [--verify [--pubkey PUBLIC.pem]]\n"
         "                                   (record or check SHA-256 digests; --key also signs, Ed25519)\n"
         "  keygen  --private FILE --public FILE   (new Ed25519 signing key pair)\n"
         "  batch   --list FILE --out DIR [--hash none|quick|full] [--allow-same-device]   (scan many images)\n"
         "  hash    --run DIR [--quiet]      (compute the full SHA-256 of a scanned run's volume)\n"
         "  ls      --run DIR [--status STATUS] [--deleted] [--min-confidence T1..T5]\n"
         "          [--kind deleted|previous|all] [--path PATTERN]... [--exclude PATTERN]...\n"
         "  extract --run DIR [--tool PATH] [--allow-overwrite] [--dry-run]\n"
         "  recover --run DIR [--root ID] [--generation N | --all-generations] [--find-deleted] [--snapshots]\n"
         "          [--max-scan BYTES] [--min-confidence T1..T5] [--output-dir DIR]\n"
         "          [--kind deleted|previous|all] [--path PATTERN]... [--exclude PATTERN]...\n"
         "          [--superblock-offset N]... [--dry-run] [--no-extract] [--allow-overwrite] [--quiet]\n"
         "  verify  --run DIR\n"
         "  status  --run DIR\n"
         "  report  --run DIR\n"
         "  --version | --help\n";
}

// Printable form of an untrusted name: control bytes become '?'.
std::string printable(const std::string& text) {
  std::string out = text;
  for (char& c : out) {
    if (static_cast<unsigned char>(c) < 0x20 || c == 0x7f) c = '?';
  }
  return out;
}

bool parse_uint(const std::string& text, std::uint64_t* out) {
  if (text.empty() || text.size() > 19) return false;
  std::uint64_t v = 0;
  for (char c : text) {
    if (c < '0' || c > '9') return false;
    v = v * 10 + static_cast<std::uint64_t>(c - '0');
  }
  *out = v;
  return true;
}

// Run directory from --run, or an error exit.
bool require_run(const Args& args, std::string* run, int* code) {
  *run = args.get("--run");
  if (run->empty()) {
    std::cerr << "--run DIR is required\n";
    *code = kUsage;
    return false;
  }
  return true;
}

std::string image_argument(const Args& args) {
  if (!args.get("--image").empty()) return args.get("--image");
  return args.positional.empty() ? std::string() : args.positional.front();
}

bool parse_selection(const Args& args, bfr::image::SourceSelection* selection) {
  std::uint64_t v = 0;
  if (!args.get("--partition").empty()) {
    if (!parse_uint(args.get("--partition"), &v) || v == 0 || v > 100000) {
      std::cerr << "--partition needs a number from the `info` listing (1, 2, ...)\n";
      return false;
    }
    selection->partition = static_cast<int>(v);
  }
  if (!args.get("--offset").empty()) {
    if (!parse_uint(args.get("--offset"), &v)) {
      std::cerr << "--offset needs a byte offset\n";
      return false;
    }
    selection->offset = v;
  }
  if (!args.get("--length").empty()) {
    if (!parse_uint(args.get("--length"), &v) || v == 0) {
      std::cerr << "--length needs a byte count\n";
      return false;
    }
    selection->length = v;
  }
  selection->vdi_parent = args.get("--parent");
  if (!args.get("--layer").empty()) {
    if (!parse_uint(args.get("--layer"), &v) || v > 64) {
      std::cerr << "--layer needs a number from the chain listed by `info` (0 = newest)\n";
      return false;
    }
    selection->vdi_layer = static_cast<unsigned>(v);
  }
  if (selection->partition && selection->offset) {
    std::cerr << "--partition and --offset exclude each other\n";
    return false;
  }
  if (selection->length && !selection->offset) {
    std::cerr << "--length needs --offset\n";
    return false;
  }
  return true;
}

void print_layout(std::ostream& out, const bfr::image::Layout& layout) {
  out << "partition table: " << layout.table << "\n";
  for (const auto& p : layout.partitions) {
    out << "  [" << p.index << "] " << p.scheme << "  offset " << p.offset << "  length " << p.length
        << (p.length_estimated ? " (from superblock)" : "") << "  " << printable(p.type);
    if (!p.name.empty()) out << "  name '" << printable(p.name) << "'";
    out << (p.btrfs ? "  BTRFS" : "");
    if (p.btrfs && !p.btrfs_label.empty()) out << " label '" << printable(p.btrfs_label) << "'";
    out << "\n";
  }
  for (const auto& note : layout.notes) out << "  note: " << note << "\n";
}

// Opens the image and applies --partition / --offset / --length. Prints the reason and
// returns an exit code on failure; kOk with `image` windowed on success.
int open_selected(const Args& args, const std::string& path, bfr::image::Image* image,
                  bfr::image::SelectResult* selected, bool quiet) {
  bfr::image::SourceSelection selection;
  if (!parse_selection(args, &selection)) return kUsage;
  const auto opened = bfr::image::open_source(path, selection, *image, *selected);
  if (opened != bfr::image::OpenError::None) {
    std::cerr << selected->error << "\n";
    return opened == bfr::image::OpenError::Unsupported ? kUnsupported : kInput;
  }
  if (selected->outcome != bfr::image::SelectOutcome::Ok) {
    if (!selected->layout.partitions.empty()) print_layout(std::cerr, selected->layout);
    std::cerr << selected->error << "\n";
    return selected->outcome == bfr::image::SelectOutcome::BadRange ? kUsage : kInput;
  }
  if (!quiet && selected->window_set) {
    std::cerr << "using " << selected->chosen.scheme << " region at offset " << selected->chosen.offset
              << " (" << selected->chosen.length << " bytes)"
              << (selected->chosen.btrfs ? ", btrfs" : "") << " of " << image->container()
              << " image\n";
  }
  return kOk;
}

void print_unsupported(const bfr::scan::ScanResult& r) {
  for (const std::string& item : r.unsupported) std::cerr << "  unsupported: " << item << "\n";
}

int outcome_code(const bfr::scan::ScanResult& r) {
  switch (r.outcome) {
    case bfr::scan::ScanOutcome::Ok: return kOk;
    case bfr::scan::ScanOutcome::InvalidOptions: return kUsage;
    case bfr::scan::ScanOutcome::Unsupported: return kUnsupported;
    case bfr::scan::ScanOutcome::NoSuperblock:
    case bfr::scan::ScanOutcome::Unreadable: return kInput;
  }
  return kInternal;
}


// Options shared by info, scan and recover.
bool apply_image_options(const Args& args, bfr::scan::ScanOptions* options) {
  if (!args.get("--root").empty() && !parse_uint(args.get("--root"), &options->fs_root_id)) {
    std::cerr << "--root needs a numeric tree id\n";
    return false;
  }
  const auto offsets = args.multi.find("--superblock-offset");
  if (offsets != args.multi.end()) {
    for (const std::string& text : offsets->second) {
      std::uint64_t v = 0;
      if (!parse_uint(text, &v)) {
        std::cerr << "--superblock-offset needs a byte offset\n";
        return false;
      }
      options->superblock_offsets.push_back(v);
    }
  }
  if (!args.get("--max-files").empty() && !parse_uint(args.get("--max-files"), &options->max_files)) {
    std::cerr << "--max-files needs a number\n";
    return false;
  }
  return true;
}

// ---- info --------------------------------------------------------------------

int cmd_info(const Args& args) {
  const std::string path = image_argument(args);
  if (path.empty()) {
    std::cerr << "info needs an image\n";
    return kUsage;
  }
  bfr::image::Image image;
  bfr::image::SelectResult selected;
  if (const int open_code = open_selected(args, path, &image, &selected, true); open_code != kOk) {
    return open_code;
  }

  bfr::scan::ScanOptions options;
  options.build_block_inventory = false;
  options.enumerate_files = false;
  if (!apply_image_options(args, &options)) return kUsage;
  const bfr::scan::ScanResult r = bfr::scan::scan_image(image, options);

  std::cout << "container: " << image.container() << ", medium " << image.media_size() << " bytes\n";
  for (std::size_t i = 0; i < image.chain().size(); ++i) {
    std::cout << "  layer " << i << (i == image.layer() ? " *" : "  ") << " " << printable(image.chain()[i]) << "\n";
  }
  if (!selected.layout.partitions.empty() || selected.layout.table != "none") print_layout(std::cout, selected.layout);
  if (image.window_offset() != 0 || image.size_bytes() != image.media_size()) {
    std::cout << "reading region at offset " << image.window_offset() << ", " << image.size_bytes() << " bytes\n";
  }
  std::cout << "image: " << path << " (" << image.size_bytes() << " bytes)\n";
  for (const auto& copy : r.superblocks.copies) {
    std::cout << "superblock @" << copy.offset << ": "
              << (copy.valid ? "valid, " : "rejected, ") << bfr::metadata::reason_name(copy.reason)
              << " (" << copy.detail << ")\n";
  }
  if (!r.superblocks.has_selection) {
    std::cerr << r.error << "\n";
    return outcome_code(r);
  }
  const auto& sb = r.superblocks.selected;
  std::cout << "selected copy @" << r.superblocks.selected_offset << ", generation " << sb.generation
            << "\nfsid " << bfr::metadata::uuid_to_string(sb.fsid) << " label '" << printable(sb.label)
            << "'\nnodesize " << sb.nodesize << " sectorsize " << sb.sectorsize << " devices "
            << sb.num_devices << " total_bytes " << sb.total_bytes << " bytes_used " << sb.bytes_used
            << "\n";
  for (const auto& warning : r.warnings) std::cout << "warning: " << warning << "\n";
  if (r.outcome != bfr::scan::ScanOutcome::Ok) {
    std::cerr << r.error << "\n";
    print_unsupported(r);
    return outcome_code(r);
  }
  std::cout << "chunks: " << r.chunks.map.size() << " mapped\n";
  for (const auto& chunk : r.chunks.map.chunks()) {
    std::cout << "  logical " << chunk.logical << " length " << chunk.length << " "
              << bfr::metadata::ToString(chunk.profile) << (chunk.IsData() ? " data" : "")
              << (chunk.IsMetadata() ? " metadata" : "") << (chunk.IsSystem() ? " system" : "") << "\n";
  }
  std::cout << "roots: " << r.roots.summary.distinct_ids << " ids, " << r.roots.summary.current
            << " current, " << r.roots.summary.conflict << " conflict, " << r.roots.summary.orphan
            << " orphan\n";
  return r.complete ? kOk : kPartial;
}

// ---- scan --------------------------------------------------------------------

bool same_device(const std::string& a, const std::string& b) {
  struct stat sa{}, sb{};
  if (::stat(a.c_str(), &sa) != 0 || ::stat(b.c_str(), &sb) != 0) return false;
  return sa.st_dev == sb.st_dev;
}

int cmd_scan(const Args& args, std::string* run_out) {
  const std::string image_path = image_argument(args);
  std::string run;
  int code = kOk;
  if (image_path.empty()) {
    std::cerr << "scan needs an image\n";
    return kUsage;
  }
  if (!require_run(args, &run, &code)) return code;
  *run_out = run;

  bfr::scan::ScanOptions options;
  if (!apply_image_options(args, &options)) return kUsage;
  if (args.has("--no-files")) options.enumerate_files = false;
  if (args.has("--no-blocks")) options.build_block_inventory = false;

  bfr::image::HashMode hash_mode = bfr::image::HashMode::Quick;
  if (!args.get("--hash").empty() && !bfr::image::parse_hash_mode(args.get("--hash"), &hash_mode)) {
    std::cerr << "--hash needs none, quick or full\n";
    return kUsage;
  }

  bfr::image::Image image;
  bfr::image::SelectResult selected;
  std::string error;
  if (const int open_code = open_selected(args, image_path, &image, &selected, args.has("--quiet"));
      open_code != kOk) {
    return open_code;
  }

  // Safety: the run directory must not be, or sit on the same device as, the input.
  std::error_code ec;
  const fs::path image_abs = fs::absolute(image_path, ec).lexically_normal();
  const fs::path run_abs = fs::absolute(run, ec).lexically_normal();
  if (run_abs == image_abs) {
    std::cerr << "the run directory is the image itself\n";
    return kInput;
  }
  fs::create_directories(run_abs, ec);
  if (ec) {
    std::cerr << "cannot create " << run << ": " << ec.message() << "\n";
    return kInternal;
  }
  if (same_device(run_abs.string(), image_abs.string()) && !args.has("--allow-same-device")) {
    std::cerr << "the run directory is on the same device as the image; choose another device "
                 "(or pass --allow-same-device if the image is a disposable copy)\n";
    return kInput;
  }

  const bfr::RunPaths paths(run_abs.string());
  if (!bfr::create_run_layout(paths, &error)) {
    std::cerr << error << "\n";
    return kInternal;
  }

  // Identity of the input. `quick` (default) samples the volume; `full` reads all of it;
  // `none` records nothing. See docs/cli.md.
  bfr::scan::CommitInput input;
  input.image_size = image.media_size();
  input.container = image.container();
  input.window_offset = image.window_offset();
  input.window_length = image.size_bytes();
  if (!args.get("--parent").empty()) {
    std::error_code parent_ec;
    input.vdi_parent = std::filesystem::absolute(args.get("--parent"), parent_ec).string();
  }
  input.vdi_layer = image.layer();
  if (hash_mode == bfr::image::HashMode::Full || hash_mode == bfr::image::HashMode::Quick) {
    if (!bfr::image::quick_fingerprint(image, &input.image_fingerprint, &error)) {
      std::cerr << error << "\n";
      return kInput;
    }
  }
  if (hash_mode == bfr::image::HashMode::Full) {
    bool cancelled = false;
    std::uint64_t last_percent = 101;
    const bool quiet = args.has("--quiet");
    if (!quiet) std::cerr << "hashing " << image.size_bytes() << " bytes ...\n";
    const auto progress = [&](std::uint64_t done, std::uint64_t total) {
      const std::uint64_t percent = total == 0 ? 100 : done * 100 / total;
      if (!quiet && percent != last_percent && percent % 5 == 0) {
        std::cerr << "  " << percent << "%\n";
        last_percent = percent;
      }
      return true;
    };
    if (!bfr::image::full_sha256(image, progress, &input.image_sha256, &cancelled, &error)) {
      std::cerr << error << "\n";
      return kInput;
    }
  }
  input.image_path = image_abs.string();

  bfr::Manifest manifest;
  bool existing = false;
  if (!bfr::scan::load_run_manifest(paths, input, &manifest, &existing, &error)) {
    std::cerr << error << "\n";
    return kInput;
  }

  if (!args.has("--quiet")) std::cerr << "scanning ...\n";
  const std::string started = bfr::utc_now();
  bfr::scan::ScanResult result = bfr::scan::scan_image(image, options);
  for (const auto& warning : result.warnings) std::cerr << "warning: " << warning << "\n";
  if (result.outcome != bfr::scan::ScanOutcome::Ok) {
    std::cerr << result.error << "\n";
    print_unsupported(result);
    return outcome_code(result);
  }

  input.tool_version = BTRFS_RETRIEVER_CLI_VERSION;
  input.started_utc = started;
  input.fs_root_id = options.fs_root_id;
  bfr::scan::CommitOutput committed;
  if (!bfr::scan::commit_scan(result, input, paths, std::move(manifest), existing, &committed, &error)) {
    std::cerr << error << "\n";
    return kInternal;
  }
  if (!committed.catalog_error.empty()) {
    std::cerr << "catalog: " << committed.catalog_error << "\n";
    return kInternal;
  }

  std::cout << "scan " << (result.complete ? "complete" : "incomplete") << ": "
            << result.files.files.size() << " files (" << committed.added << " new), "
            << result.blocks.size() << " tree blocks, " << result.roots.summary.distinct_ids
            << " roots, " << result.findings.size() << " conflicts\nrun " << paths.root
            << " revision " << committed.manifest.index_revision << "\n";
  return result.complete ? kOk : kPartial;
}

// ---- manifest-based commands ------------------------------------------------------

bool load_run(const std::string& run, bfr::RunPaths* paths, bfr::Manifest* manifest, int* code) {
  *paths = bfr::RunPaths(run);
  std::string error;
  if (!bfr::load_manifest(paths->manifest(), manifest, &error)) {
    std::cerr << "manifest: " << error << "\n";
    *code = kInput;
    return false;
  }
  return true;
}

// ---- recovery ----------------------------------------------------------------

bool tier_filter(const Args& args, bfr::recover::Tier* tier, const char* fallback) {
  const std::string text = args.get("--min-confidence", fallback);
  if (!bfr::recover::parse_tier(text, tier)) {
    std::cerr << "--min-confidence needs T1, T2, T3, T4 or T5\n";
    return false;
  }
  return true;
}

// --kind, --path and --exclude. `everything` is the default for listing a record that
// recover already filtered; recover itself starts from deleted files only.
bool parse_filter(const Args& args, bool everything, bfr::recover::CandidateFilter* filter) {
  if (everything) filter->previous = true;
  if (!args.get("--kind").empty() && !bfr::recover::parse_kind_filter(args.get("--kind"), filter)) {
    std::cerr << "--kind needs deleted, previous or all\n";
    return false;
  }
  for (const char* flag : {"--path", "--exclude"}) {
    const auto found = args.multi.find(flag);
    if (found == args.multi.end()) continue;
    auto& target = std::string(flag) == "--path" ? filter->include : filter->exclude;
    target.insert(target.end(), found->second.begin(), found->second.end());
  }
  return true;
}

int list_recovered(const Args& args, const bfr::RunPaths& paths) {
  bfr::recover::Tier limit = bfr::recover::Tier::T5;
  if (!tier_filter(args, &limit, "T5")) return kUsage;
  bfr::recover::CandidateFilter filter;
  if (!parse_filter(args, true, &filter)) return kUsage;
  bfr::recover::RecoveryRecord record;
  std::string error;
  if (!fs::exists(paths.root + "/recovery.txt")) {
    std::cerr << "no recovery.txt in this run; run 'bfr-cli recover' first\n";
    return kInput;
  }
  if (!bfr::recover::load_record(paths.root + "/recovery.txt", &record, &error)) {
    std::cerr << error << "\n";
    return kInput;
  }
  std::vector<const bfr::recover::RecordRow*> rows;
  for (const auto& row : record.rows) {
    bfr::recover::Tier t;
    if (!bfr::recover::parse_tier(row.tier, &t) || t > limit) continue;
    if (!bfr::recover::filter_keeps(filter, row.path, row.kind)) continue;
    rows.push_back(&row);
  }
  // --timeline: oldest modification first; files with no inode item (time unknown) go last.
  if (args.has("--timeline")) {
    std::stable_sort(rows.begin(), rows.end(), [](const auto* a, const auto* b) {
      if ((a->mtime == 0) != (b->mtime == 0)) return b->mtime == 0;
      return a->mtime < b->mtime;
    });
  }
  for (const auto* rp : rows) {
    const auto& row = *rp;
    if (args.has("--timeline")) {
      std::cout << bfr::recover::format_utc(row.mtime) << "\t";
    }
    std::cout << row.tier << "\t" << row.kind << "\t" << row.size << "\t" << row.data_state << "\t"
              << printable(row.path) << (row.output.empty() ? "" : "\t-> " + printable(row.output)) << "\n";
  }
  return kOk;
}

int recover_outcome_code(bfr::recover::RunRecoverOutcome outcome) {
  using O = bfr::recover::RunRecoverOutcome;
  switch (outcome) {
    case O::Ok: return kOk;
    case O::BadRun:
    case O::ImageProblem:
    case O::NoSuchRoot: return kInput;
    case O::Unsupported: return kUnsupported;
    case O::Cancelled:
    case O::Internal: return kInternal;
  }
  return kInternal;
}

int cmd_recover(const Args& args) {
  std::string run;
  int code = kOk;
  if (!require_run(args, &run, &code)) return code;

  bfr::recover::RunRecoverRequest request;
  request.run_directory = run;
  bfr::scan::ScanOptions scan_options;
  if (!apply_image_options(args, &scan_options)) return kUsage;
  request.options.fs_root_id = scan_options.fs_root_id;
  request.superblock_offsets = scan_options.superblock_offsets;
  request.options.find_deleted = args.has("--find-deleted");
  request.options.include_snapshots = args.has("--snapshots");
  request.options.all_generations = args.has("--all-generations");
  if (!args.get("--generation").empty()) {
    std::uint64_t g = 0;
    if (!parse_uint(args.get("--generation"), &g)) {
      std::cerr << "--generation needs a generation number\n";
      return kUsage;
    }
    if (args.has("--all-generations")) {
      std::cerr << "--generation and --all-generations exclude each other\n";
      return kUsage;
    }
    request.options.only_generation = g;
  }
  if (!args.get("--max-scan").empty() && !parse_uint(args.get("--max-scan"), &request.options.max_scan_bytes)) {
    std::cerr << "--max-scan needs a byte count\n";
    return kUsage;
  }
  if (!tier_filter(args, &request.min_tier, "T3")) return kUsage;
  if (!parse_filter(args, false, &request.filter)) return kUsage;
  const bool dry_run = args.has("--dry-run");
  request.extract = !(args.has("--no-extract") || dry_run);
  request.write_record = !dry_run;
  request.allow_overwrite = args.has("--allow-overwrite");
  request.output_directory = args.get("--output-dir");
  if (!args.has("--quiet")) request.stage = [](const std::string& text) { std::cerr << text << "\n"; };

  const bfr::recover::RunRecoverResult result = bfr::recover::run_recover(request);
  if (result.outcome != bfr::recover::RunRecoverOutcome::Ok) {
    std::cerr << result.error << "\n";
    for (const std::string& item : result.unsupported) std::cerr << "  unsupported: " << item << "\n";
    return recover_outcome_code(result.outcome);
  }

  for (const auto& source : result.sources) {
    std::cout << "source " << source.kind << " gen " << source.generation << ": "
              << (source.ok ? (source.complete ? "ok" : "damaged") : "unreadable") << ", " << source.files
              << " files" << (source.detail.empty() ? "" : " (" + printable(source.detail) + ")") << "\n";
  }
  if (result.sweep.ran) {
    std::cout << "sweep: " << result.sweep.blocks_examined << " blocks examined, " << result.sweep.valid_leaves
              << " valid leaves, " << result.sweep.fs_leaves << " of tree " << request.options.fs_root_id
              << (result.sweep.truncated ? ", STOPPED AT LIMIT" : "") << "\n";
  }
  for (const auto& w : result.warnings) std::cout << "warning: " << printable(w) << "\n";
  if (result.root_id != request.options.fs_root_id) std::cout << "reading subvolume tree " << result.root_id << "\n";

  std::map<std::string, std::uint64_t> per_tier;
  for (const auto& c : result.candidates) {
    ++per_tier[bfr::recover::tier_name(c.tier)];
    std::cout << bfr::recover::tier_name(c.tier) << "  " << bfr::recover::kind_name(c.kind) << "  " << c.size
              << " bytes  " << printable(c.path) << "  [" << printable(c.notes) << "]\n";
  }
  for (const std::string& p : result.problems) std::cerr << printable(p) << "\n";
  if (result.filtered_out != 0) {
    std::cout << result.filtered_out << " more found but filtered out (" << bfr::recover::describe(request.filter)
              << "); widen with --kind all or fewer --exclude\n";
  }
  std::cout << "candidates: " << result.candidates.size();
  for (const char* t : {"T1", "T2", "T3", "T4", "T5"}) std::cout << "  " << t << " " << per_tier[t];
  std::cout << "\n";
  if (request.extract) {
    std::cout << "extracted " << result.written << " (T1-" << bfr::recover::tier_name(request.min_tier) << "), skipped "
              << result.skipped << ", failed " << result.failed << " into " << result.output_directory << "\n";
  }
  std::cout << "tiers are evidence levels, not probabilities; see docs/confidence.md\n";
  if (dry_run) std::cout << "dry run: nothing was written\n";
  return result.complete ? kOk : kPartial;
}

int cmd_ls(const Args& args) {
  std::string run;
  int code = kOk;
  if (!require_run(args, &run, &code)) return code;
  bfr::RunPaths paths(run);
  bfr::Manifest manifest;
  if (!load_run(run, &paths, &manifest, &code)) return code;

  if (args.has("--deleted") || args.has("--timeline") || !args.get("--min-confidence").empty() || !args.get("--kind").empty() ||
      args.multi.count("--path") != 0 || args.multi.count("--exclude") != 0) {
    return list_recovered(args, paths);
  }
  const std::string wanted = args.get("--status");
  for (const auto& [path, entry] : manifest.entries) {
    if (!wanted.empty() && wanted != bfr::to_string(entry.status)) continue;
    std::cout << bfr::to_string(entry.status) << "\t" << entry.size << "\t" << printable(path) << "\n";
  }
  return kOk;
}

int cmd_extract(const Args& args) {
  std::string run;
  int code = kOk;
  if (!require_run(args, &run, &code)) return code;
  bfr::RunPaths paths(run);
  bfr::Manifest manifest;
  if (!load_run(run, &paths, &manifest, &code)) return code;

  if (args.has("--dry-run")) {
    std::uint64_t n = 0;
    for (const auto& [path, entry] : manifest.entries) {
      if (entry.status != bfr::Status::kPartial && entry.status != bfr::Status::kWritten) continue;
      std::cout << "would extract " << printable(path) << "\n";
      ++n;
    }
    std::cout << n << " entries would be extracted; nothing was written\n";
    return kOk;
  }

  const bool in_container = manifest.source.container != "raw" && manifest.source.container != "block";
  if (in_container ||
      manifest.source.offset != 0 ||
      (manifest.source.length != 0 && manifest.source.length != manifest.source.size)) {
    std::cerr << "extract hands the image to `btrfs restore`, which needs the filesystem at the start of\n"
                 "a file or device. This run reads "
              << (manifest.source.container == "e01" ? std::string("an E01 image")
                  : manifest.source.container == "vdi" ? std::string("a VirtualBox VDI image")
                  : manifest.source.container == "vmdk" ? std::string("a VMware VMDK image")
                  : std::string("a partition inside a larger image"))
              << " (offset " << manifest.source.offset << "), so the tool cannot see it.\n"
                 "Use `recover` (the built-in extractor) for deleted and old files, or attach the\n"
                 "partition as a device first, e.g. losetup --read-only -o "
              << manifest.source.offset << " --sizelimit "
              << (manifest.source.length != 0 ? manifest.source.length : manifest.source.size)
              << " -f IMAGE (raw images only; E01 needs ewfmount first, VDI needs VBoxManage clonemedium to raw, VMDK needs qemu-img convert -O raw).\n";
    return kUnsupported;
  }

  std::error_code ec;
  const auto source_status = fs::status(manifest.source.path, ec);
  if (ec || !fs::exists(source_status)) {
    std::cerr << "input: cannot find " << manifest.source.path << "\n";
    return kInput;
  }
  if (fs::is_regular_file(source_status) && fs::file_size(manifest.source.path, ec) != manifest.source.size) {
    std::cerr << "input: the image no longer has the size recorded at scan time\n";
    return kInput;
  }
  std::string error;
  if (!bfr::create_run_layout(paths, &error)) {
    std::cerr << error << "\n";
    return kInternal;
  }

  bfr::ExtractionPolicy policy;
  policy.external_tool = args.get("--tool", "btrfs");
  policy.argument_template = {"restore", "--path-regex", "{{entry_regex}}", "-i", "{{source}}", "{{output_dir}}"};
  policy.output_directory = paths.extracted();
  policy.allow_overwrite = args.has("--allow-overwrite");

  manifest.phase = "extracting";
  if (!bfr::save_manifest(manifest, paths.manifest(), &error)) {
    std::cerr << "manifest: " << error << "\n";
    return kInternal;
  }
  bfr::SystemProcessRunner runner;
  const bfr::ExtractionResult result = bfr::extract_entries(&manifest, policy, &runner);
  if (!result.ok()) {
    std::cerr << "extraction: " << result.error << "\n";
    return kInternal;
  }
  manifest.phase = "extracted";
  if (!bfr::commit_manifest(&manifest, paths, "extract", &error)) {
    std::cerr << error << "\n";
    return kInternal;
  }
  std::cout << "extracted " << result.extracted.size() << " skipped " << result.skipped.size()
            << " conflicts " << result.conflicts.size() << " failures " << result.failures.size() << "\n";
  for (const auto& p : result.failures) std::cout << "failure " << printable(p) << "\n";
  for (const auto& p : result.conflicts) std::cout << "conflict " << printable(p) << "\n";
  return result.failures.empty() && result.conflicts.empty() ? kOk : kPartial;
}

int cmd_hash(const Args& args) {
  std::string run;
  int code = kOk;
  if (!require_run(args, &run, &code)) return code;
  bfr::RunPaths paths(run);
  bfr::Manifest manifest;
  if (!load_run(run, &paths, &manifest, &code)) return code;

  bfr::image::Image image;
  std::string error;
  bfr::image::OpenOptions reopen_options;
  reopen_options.parent = manifest.source.vdi_parent;
  reopen_options.layer = manifest.source.vdi_layer;
  const auto opened = bfr::image::reopen_recorded(manifest.source.path, manifest.source.size,
                                                  manifest.source.offset, manifest.source.length, image, error, reopen_options);
  if (opened != bfr::image::OpenError::None) {
    std::cerr << error << "\n";
    return kInput;
  }
  const bool quiet = args.has("--quiet");
  std::uint64_t last = 101;
  bool cancelled = false;
  std::string hex;
  if (!quiet) std::cerr << "hashing " << image.size_bytes() << " bytes ...\n";
  const auto progress = [&](std::uint64_t done, std::uint64_t total) {
    const std::uint64_t percent = total == 0 ? 100 : done * 100 / total;
    if (!quiet && percent != last && percent % 5 == 0) {
      std::cerr << "  " << percent << "%\n";
      last = percent;
    }
    return true;
  };
  if (!bfr::image::full_sha256(image, progress, &hex, &cancelled, &error)) {
    std::cerr << error << "\n";
    return kInput;
  }
  if (!manifest.source.sha256.empty() && manifest.source.sha256 != hex) {
    std::cerr << "the image has changed since the run recorded its hash\n  recorded " << manifest.source.sha256
              << "\n  now      " << hex << "\n";
    return kInput;
  }
  const bool had = !manifest.source.sha256.empty();
  manifest.source.sha256 = hex;
  if (!bfr::save_manifest(manifest, paths.manifest(), &error)) {
    std::cerr << "manifest: " << error << "\n";
    return kInternal;
  }
  std::cout << "sha256 " << hex << (had ? " (matches the recorded hash)" : " (recorded in the manifest)") << "\n";
  return kOk;
}

int cmd_verify(const Args& args) {
  std::string run;
  int code = kOk;
  if (!require_run(args, &run, &code)) return code;
  bfr::RunPaths paths(run);
  bfr::Manifest manifest;
  if (!load_run(run, &paths, &manifest, &code)) return code;

  bfr::VerificationPolicy policy;
  policy.output_directory = paths.extracted();
  const bfr::VerificationResult result =
      bfr::verify_entries(&manifest, policy, bfr::next_evidence_id(manifest));
  if (!result.ok()) {
    std::cerr << "verification: " << result.error << "\n";
    return kInternal;
  }
  if (result.unverifiable.empty()) manifest.phase = "verified";
  std::string error;
  if (!bfr::commit_manifest(&manifest, paths, "verify", &error)) {
    std::cerr << error << "\n";
    return kInternal;
  }
  std::cout << "verified " << result.verified.size() << " unverifiable " << result.unverifiable.size()
            << " already_terminal " << result.already_terminal.size() << "\n";
  return result.unverifiable.empty() ? kOk : kPartial;
}

int cmd_status(const Args& args) {
  std::string run;
  int code = kOk;
  if (!require_run(args, &run, &code)) return code;
  bfr::RunPaths paths(run);
  bfr::Manifest manifest;
  if (!load_run(run, &paths, &manifest, &code)) return code;

  std::map<std::string, std::uint64_t> counts;
  for (const auto& [path, entry] : manifest.entries) ++counts[bfr::to_string(entry.status)];

  bfr::Index index(paths.index_dir());
  std::string error;
  const bool index_ok = index.load(&error);

  std::cout << "run " << manifest.run_id << " phase " << manifest.phase << "\nsource "
            << manifest.source.path << " (" << manifest.source.size << " bytes)\nentries "
            << manifest.entries.size() << "\n";
  for (const auto& [status, n] : counts) std::cout << "  " << status << " " << n << "\n";
  std::cout << "container " << manifest.source.container << ", region offset " << manifest.source.offset
            << " length " << manifest.source.length << "\n";
  std::cout << "identity: "
            << (manifest.source.sha256.empty() ? std::string("full hash not computed")
                                               : "sha256 " + manifest.source.sha256)
            << (manifest.source.fingerprint.empty() ? std::string(", no fingerprint")
                                                    : ", fingerprint " + manifest.source.fingerprint)
            << "\n";
  if (index_ok) {
    std::cout << "index " << index.size() << " revision(s), chain verified\n";
  } else {
    std::cout << "index PROBLEM: " << error << "\n";
  }
  if (!manifest.index_revision.empty()) {
    bfr::index::BlockIndex blocks;
    bfr::index::LoadState state;
    // The block log of the latest scan revision, if this revision was a scan.
    for (const auto& record : index.records()) {
      const std::string file = paths.blocks_dir() + "/" + record.revision + ".idx";
      if (!fs::exists(file)) continue;
      if (blocks.load(file, &state, &error)) {
        std::cout << "blocks " << blocks.size() << " in " << record.revision.substr(0, 12) << " ("
                  << (state == bfr::index::LoadState::Clean ? "clean" : "DAMAGED") << ")\n";
      }
    }
  }
  {
    bfr::recover::RecoveryRecord record;
    std::string rec_error;
    if (fs::exists(paths.root + "/recovery.txt")) {
      if (bfr::recover::load_record(paths.root + "/recovery.txt", &record, &rec_error)) {
        std::map<std::string, std::uint64_t> tiers;
        std::uint64_t extracted = 0;
        for (const auto& row : record.rows) {
          ++tiers[row.tier];
          if (!row.output.empty()) ++extracted;
        }
        std::cout << "recovery " << record.rows.size() << " candidate(s), " << extracted << " extracted";
        for (const auto& [t, n] : tiers) std::cout << "  " << t << " " << n;
        std::cout << "\n";
      } else {
        std::cout << "recovery PROBLEM: " << rec_error << "\n";
      }
    }
  }
  return index_ok ? kOk : kInternal;
}

std::string json_escape(const std::string& text) {
  std::string out;
  for (const char ch : text) {
    const auto c = static_cast<unsigned char>(ch);
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          std::snprintf(buf, sizeof buf, "\\u%04x", c);
          out += buf;
        } else {
          out += ch;
        }
    }
  }
  return out;
}

std::string csv_escape(const std::string& text) {
  std::string out = "\"";
  for (char c : text) out += c == '"' ? std::string("\"\"") : std::string(1, c);
  return out + "\"";
}

int cmd_report(const Args& args) {
  std::string run;
  int code = kOk;
  if (!require_run(args, &run, &code)) return code;
  bfr::RunPaths paths(run);
  bfr::Manifest manifest;
  if (!load_run(run, &paths, &manifest, &code)) return code;

  std::ofstream csv(paths.root + "/manifest.csv", std::ios::trunc);
  std::ofstream json(paths.root + "/manifest.json", std::ios::trunc);
  if (!csv || !json) {
    std::cerr << "cannot write the derived views into " << paths.root << "\n";
    return kInternal;
  }
  csv << "path,status,size,evidence,conflict_with_existing_output\n";
  json << "{\n  \"run_id\": \"" << json_escape(manifest.run_id) << "\",\n  \"phase\": \""
       << json_escape(manifest.phase) << "\",\n  \"index_revision\": \""
       << json_escape(manifest.index_revision) << "\",\n  \"source\": {\"path\": \""
       << json_escape(manifest.source.path) << "\", \"size\": " << manifest.source.size
       << ", \"sha256\": \"" << json_escape(manifest.source.sha256) << "\""
       << ", \"fingerprint\": \"" << json_escape(manifest.source.fingerprint) << "\""
       << ", \"container\": \"" << json_escape(manifest.source.container) << "\""
       << ", \"offset\": " << manifest.source.offset << ", \"length\": " << manifest.source.length
       << "},\n  \"entries\": [";
  bool first = true;
  for (const auto& [path, entry] : manifest.entries) {
    std::string evidence;
    for (std::uint64_t id : entry.evidence) evidence += (evidence.empty() ? "" : ";") + std::to_string(id);
    csv << csv_escape(path) << ',' << bfr::to_string(entry.status) << ',' << entry.size << ','
        << evidence << ',' << (entry.conflict_with_existing_output ? 1 : 0) << '\n';
    json << (first ? "\n" : ",\n") << "    {\"path\": \"" << json_escape(path) << "\", \"status\": \""
         << bfr::to_string(entry.status) << "\", \"size\": " << entry.size << ", \"evidence\": [";
    for (std::size_t i = 0; i < entry.evidence.size(); ++i) json << (i ? ", " : "") << entry.evidence[i];
    json << "], \"conflict_with_existing_output\": "
         << (entry.conflict_with_existing_output ? "true" : "false") << "}";
    first = false;
  }
  json << "\n  ]\n}\n";
  std::cout << "wrote manifest.csv and manifest.json (derived views; manifest.txt stays authoritative)\n";

  if (fs::exists(paths.root + "/recovery.txt")) {
    bfr::recover::RecoveryRecord record;
    std::string error;
    if (!bfr::recover::load_record(paths.root + "/recovery.txt", &record, &error)) {
      std::cerr << error << "\n";
      return kInput;
    }
    std::ofstream rcsv(paths.root + "/recovery.csv", std::ios::trunc);
    std::ofstream rjson(paths.root + "/recovery.json", std::ios::trunc);
    if (!rcsv || !rjson) {
      std::cerr << "cannot write the recovery views into " << paths.root << "\n";
      return kInternal;
    }
    rcsv << "tier,kind,source,generation,inode,size,data_state,bytes_readable,output,path,notes\n";
    rjson << "{\n  \"note\": \"Tiers describe the evidence found, not a probability of correctness.\",\n"
          << "  \"run_id\": \"" << json_escape(record.run_id) << "\",\n  \"options\": \""
          << json_escape(record.options) << "\",\n  \"files\": [";
    bool first_row = true;
    for (const auto& r : record.rows) {
      rcsv << r.tier << ',' << r.kind << ',' << r.source << ',' << r.generation << ',' << r.inode << ',' << r.size
           << ',' << r.data_state << ',' << r.bytes_readable << ',' << csv_escape(r.output) << ','
           << csv_escape(r.path) << ',' << csv_escape(r.notes) << '\n';
      rjson << (first_row ? "\n" : ",\n") << "    {\"tier\": \"" << r.tier << "\", \"kind\": \"" << r.kind
            << "\", \"source\": \"" << r.source << "\", \"generation\": " << r.generation << ", \"inode\": "
            << r.inode << ", \"size\": " << r.size << ", \"data_state\": \"" << r.data_state
            << "\", \"bytes_readable\": " << r.bytes_readable << ", \"output\": \"" << json_escape(r.output)
            << "\", \"path\": \"" << json_escape(r.path) << "\", \"notes\": \"" << json_escape(r.notes) << "\"}";
      first_row = false;
    }
    rjson << "\n  ]\n}\n";
    std::cout << "wrote recovery.csv and recovery.json\n";
  }
  return kOk;
}

// ---- audit / diff / seal / batch ------------------------------------------

int cmd_audit(const Args& args) {
  const std::string path = image_argument(args);
  if (path.empty()) {
    std::cerr << "audit needs an image\n";
    return kUsage;
  }
  bfr::image::Image image;
  bfr::image::SelectResult selected;
  if (const int open_code = open_selected(args, path, &image, &selected, true); open_code != kOk) return open_code;
  bfr::scan::ScanOptions options;
  options.build_block_inventory = false;
  options.enumerate_files = true;   // needed to count unlinked (orphan) inodes
  if (!apply_image_options(args, &options)) return kUsage;
  const bfr::scan::ScanResult r = bfr::scan::scan_image(image, options);
  if (!r.superblocks.has_selection) {
    std::cerr << r.error << "\n";
    return outcome_code(r);
  }
  std::size_t problems = 0;
  for (const auto& f : bfr::scan::audit_scan(r)) {
    std::cout << bfr::scan::ToString(f.severity) << "\t" << f.code << "\t" << printable(f.text) << "\n";
    if (f.severity == bfr::scan::AuditSeverity::Warning) ++problems;
  }
  std::cout << "audit reports observations read from the image; none is a finding of tampering\n";
  return problems == 0 ? kOk : kPartial;
}

int cmd_diff(const Args& args) {
  std::string run;
  int code = kOk;
  if (!require_run(args, &run, &code)) return code;
  if (args.get("--other").empty()) {
    std::cerr << "diff needs --other DIR (the second run)\n";
    return kUsage;
  }
  std::vector<bfr::recover::RunDiffRow> rows;
  std::string error;
  if (!bfr::recover::compare_runs(run, args.get("--other"), &rows, &error)) {
    std::cerr << error << "\n";
    return kInput;
  }
  using K = bfr::recover::DiffKind;
  std::size_t added = 0, removed = 0, changed = 0;
  for (const auto& r : rows) {
    if (r.kind == K::Added) { ++added; std::cout << "added\t" << r.tier_b << "\t" << r.size_b; }
    else if (r.kind == K::Removed) { ++removed; std::cout << "removed\t" << r.tier_a << "\t" << r.size_a; }
    else { ++changed; std::cout << "changed\t" << r.tier_a << "->" << r.tier_b << "\t" << r.size_a << "->" << r.size_b; }
    std::cout << "\t" << printable(r.path) << "\n";
  }
  std::cout << "added " << added << ", removed " << removed << ", changed " << changed
            << " (rows keyed by path and generation)\n";
  return kOk;
}

int cmd_keygen(const Args& args) {
  if (args.get("--private").empty() || args.get("--public").empty()) {
    std::cerr << "keygen needs --private FILE and --public FILE\n";
    return kUsage;
  }
  std::string error;
  if (!bfr::recover::generate_signing_key(args.get("--private"), args.get("--public"), &error)) {
    std::cerr << error << "\n";
    return kInput;
  }
  std::cout << "wrote " << args.get("--private") << " (keep it secret) and " << args.get("--public") << "\n";
  return kOk;
}

int cmd_seal(const Args& args) {
  std::string run;
  int code = kOk;
  if (!require_run(args, &run, &code)) return code;
  if (args.has("--verify")) {
    const auto r = bfr::recover::verify_seal(run, args.get("--pubkey"));
    using S = bfr::recover::SealCheck;
    using G = bfr::recover::SealSignature;
    if (r.state == S::Intact) {
      std::cout << "seal ok: " << r.files << " files unchanged since sealing\n";
    } else if (r.state == S::Broken) {
      std::cout << "SEAL BROKEN: the run's files differ from what was sealed\n";
    } else {
      std::cerr << (r.state == S::NoSeal ? "no seal.txt in " + run : r.error) << "\n";
      return kInput;
    }
    if (r.signature == G::Valid) std::cout << "signature valid, key " << r.key_id << "\n";
    else if (r.signature == G::Invalid) std::cout << "SIGNATURE INVALID (wrong key, or the seal was altered)\n";
    else if (r.signature == G::NoKey) std::cout << "signed by key " << r.key_id << "; not verified (pass --pubkey FILE)\n";
    else std::cout << "not signed\n";
    return r.state == S::Intact && r.signature != G::Invalid ? kOk : kPartial;
  }
  std::string key_id;
  const auto r = bfr::recover::seal_run(run, args.get("--key"), &key_id);
  if (!r.ok) {
    std::cerr << r.error << "\n";
    return kInput;
  }
  std::cout << "sealed " << r.files << " files; seal " << r.digest << "\n";
  if (key_id.empty()) std::cout << "digest only (tamper-evident); add --key to sign\n";
  else std::cout << "signed, key " << key_id << "\n";
  return kOk;
}

int cmd_batch(const Args& args) {
  const std::string list = args.get("--list");
  const std::string out = args.get("--out");
  if (list.empty() || out.empty()) {
    std::cerr << "batch needs --list FILE (one image path per line) and --out DIR\n";
    return kUsage;
  }
  std::ifstream in(list);
  if (!in) {
    std::cerr << "cannot read " << list << "\n";
    return kInput;
  }
  std::error_code ec;
  fs::create_directories(out, ec);
  int worst = kOk, index = 0, failed = 0;
  std::string line;
  while (std::getline(in, line)) {
    if (line.empty() || line[0] == '#') continue;
    Args one;
    one.values["--image"] = line;
    char name[16];
    std::snprintf(name, sizeof name, "%03d-", ++index);
    const std::string run = out + "/" + name + fs::path(line).filename().string();
    one.values["--run"] = run;
    one.values["--hash"] = args.get("--hash", "quick");
    one.switches.push_back("--quiet");
    if (args.has("--allow-same-device")) one.switches.push_back("--allow-same-device");
    std::string run_out;
    const int c = cmd_scan(one, &run_out);
    std::cout << (c == kOk ? "ok" : c == kPartial ? "partial" : "failed") << "\t" << line << "\t" << run << "\n";
    if (c != kOk && c != kPartial) ++failed;
    worst = std::max(worst, c);
  }
  std::cout << index << " images, " << failed << " failed\n";
  return failed != 0 ? kPartial : worst;
}

}  // namespace

int main(int argc, char** argv) {
  if (argc < 2) {
    usage(std::cerr);
    return kUsage;
  }
  const std::string command = argv[1];
  if (command == "--help" || command == "-h" || command == "help") {
    usage(std::cout);
    return kOk;
  }
  if (command == "--version") {
    std::cout << "bfr-cli " BTRFS_RETRIEVER_CLI_VERSION "\n";
    return kOk;
  }

  if (command != "scan" && command != "info" && command != "ls" && command != "extract" &&
      command != "recover" && command != "verify" && command != "status" && command != "report" && command != "hash" &&
      command != "audit" && command != "diff" && command != "seal" && command != "batch" && command != "keygen") {
    std::cerr << "unknown command '" << command << "'\n";
    usage(std::cerr);
    return kUsage;
  }
  const Args args = parse(argc, argv, 2, spec_for(command));
  if (!args.error.empty()) {
    std::cerr << args.error << "\n";
    return kUsage;
  }

  int code = kUsage;
  std::string run = args.get("--run");
  if (command == "scan") code = cmd_scan(args, &run);
  else if (command == "info") code = cmd_info(args);
  else if (command == "ls") code = cmd_ls(args);
  else if (command == "extract") code = cmd_extract(args);
  else if (command == "recover") code = cmd_recover(args);
  else if (command == "hash") code = cmd_hash(args);
  else if (command == "audit") code = cmd_audit(args);
  else if (command == "diff") code = cmd_diff(args);
  else if (command == "seal") code = cmd_seal(args);
  else if (command == "keygen") code = cmd_keygen(args);
  else if (command == "batch") code = cmd_batch(args);
  else if (command == "verify") code = cmd_verify(args);
  else if (command == "status") code = cmd_status(args);
  else if (command == "report") code = cmd_report(args);
  else {
    std::cerr << "unknown command '" << command << "'\n";
    usage(std::cerr);
    return kUsage;
  }

  if (!run.empty() && command != "info" && command != "audit" && command != "batch" && command != "seal" && command != "keygen" && fs::is_directory(run)) {
    bfr::log_command(bfr::RunPaths(run), argc, argv, code);
  }
  return code;
}
