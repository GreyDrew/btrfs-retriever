/**
 * @file gui_api.cpp
 * @brief Adapter implementation of the GUI API over the existing bfr libraries.
 *
 * NOTE: The attached "new files" version targeted hypothetical types
 * (ImageHandle/ScanOrchestrator/Manifest class methods/etc.). This adapter keeps
 * the public GuiApi surface but implements it using the actual code in this
 * repository (bfr::image::Image, bfr::scan::scan_image, bfr::Manifest,
 * bfr::catalog, bfr::extract_entries, bfr::verify_entries).
 */

#include "bfr/gui_api.hpp"

#include <bfr/extraction.hpp>
#include <bfr/index.hpp>
#include <bfr/manifest.hpp>
#include <bfr/process_runner.hpp>
#include <bfr/run.hpp>
#include <bfr/verify.hpp>

#include "core/catalog/catalog.h"
#include "core/recover/filter.h"
#include "core/recover/recover.h"
#include "core/image/identity.h"
#include "core/image/image.h"
#include "core/image/source.h"
#include "core/scan/audit.h"
#include "core/scan/scan.h"
#include "core/scan/scan_commit.h"
#include "core/recover/recover_run.h"
#include "core/recover/run_tools.h"

#include <algorithm>
#include <cctype>
#include <bfr/digest.hpp>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <set>
#include <system_error>

namespace fs = std::filesystem;

namespace bfr::gui {
namespace {

// Plain-language names for the usual Linux layouts (Ubuntu, Fedora, openSUSE, Snapper).
// These are conventions; the real name is always shown next to the label.
std::string root_label(const BtrfsRootInfo& r) {
  if (r.root_id == 5) return "Whole filesystem";
  std::string base;
  if (r.name == "@" || r.name == "root") base = "System";
  else if (r.name == "@home" || r.name == "home") base = "Home folders";
  else if (r.name == "@var" || r.name == "var") base = "Variable data (/var)";
  else if (r.name == ".snapshots" || r.name == "@snapshots") base = "Snapshot storage";
  else if (!r.name.empty()) base = r.name;
  else base = "Subvolume " + std::to_string(r.root_id);
  return r.is_snapshot ? "Snapshot: " + base : base;
}


GuiError err(ErrorSeverity sev, int code, std::string msg, std::string details = {}, std::string ctx = {}) {
  return GuiError{sev, code, std::move(msg), std::move(details), std::move(ctx)};
}

EntryStatus to_gui_status(bfr::Status s) {
  switch (s) {
    case bfr::Status::kUnknown: return EntryStatus::Unknown;
    case bfr::Status::kPartial: return EntryStatus::Partial;
    case bfr::Status::kWritten: return EntryStatus::Unverified;
    case bfr::Status::kVerified: return EntryStatus::Verified;
    case bfr::Status::kConflict: return EntryStatus::Conflict;
    case bfr::Status::kUnrecoverable: return EntryStatus::Missing;
  }
  return EntryStatus::Unknown;
}

std::string to_lower(std::string s) {
  for (char& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
  return s;
}

bool contains_ci(const std::string& haystack, const std::string& needle) {
  if (needle.empty()) return true;
  const std::string h = to_lower(haystack);
  const std::string n = to_lower(needle);
  return h.find(n) != std::string::npos;
}

std::chrono::system_clock::time_point now_sys() { return std::chrono::system_clock::now(); }

std::string path_join(const std::string& a, const std::string& b) {
  return (fs::path(a) / fs::path(b)).lexically_normal().string();
}

}  // namespace

struct GuiApi::Impl {
  std::unique_ptr<bfr::image::Image> image;
  std::string image_path;
  std::string vdi_parent;   // explicit parent used by the open image, recorded in the run
  std::unique_ptr<bfr::CommandRunner> command_runner = bfr::CommandRunner::create_default();
};

GuiApi::GuiApi() : pimpl_(std::make_unique<Impl>()) {}
GuiApi::~GuiApi() = default;
GuiApi::GuiApi(GuiApi&&) noexcept = default;
GuiApi& GuiApi::operator=(GuiApi&&) noexcept = default;

GuiResult<ImageLayoutInfo> GuiApi::inspect_image(const std::string& image_path,
                                                 const std::string& vdi_parent, unsigned vdi_layer) {
  if (image_path.empty()) return err(ErrorSeverity::Error, 1001, "Image path cannot be empty", {}, "inspect_image");
  bfr::image::Image img;
  std::string open_error;
  bfr::image::OpenOptions options;
  options.parent = vdi_parent;
  options.layer = vdi_layer;
  const auto opened = bfr::image::Image::open_readonly(image_path, img, open_error, options);
  if (opened == bfr::image::OpenError::NeedsParent) {
    return err(ErrorSeverity::Error, 1006, "This snapshot disk needs its parent image", open_error, "inspect_image");
  }
  if (opened != bfr::image::OpenError::None) {
    return err(ErrorSeverity::Fatal, 1003, "Failed to open image in read-only mode", open_error, "inspect_image");
  }
  const bfr::image::Layout layout = bfr::image::discover_layout(img);
  ImageLayoutInfo out;
  out.container = img.container();
  out.media_size = img.media_size();
  out.table = layout.table;
  out.notes = layout.notes;
  for (const auto& p : layout.partitions) {
    PartitionEntry e;
    e.index = p.index;
    e.scheme = p.scheme;
    e.offset = p.offset;
    e.length = p.length;
    e.type = p.type;
    e.name = p.name;
    e.btrfs = p.btrfs;
    e.btrfs_label = p.btrfs_label;
    out.partitions.push_back(std::move(e));
  }
  return out;
}

GuiResult<ImageInfo> GuiApi::open_image(const std::string& image_path, const ImageSelection& selection) {
  if (image_path.empty()) return err(ErrorSeverity::Error, 1001, "Image path cannot be empty", {}, "open_image");
  std::error_code ec;
  if (!fs::exists(image_path, ec)) {
    return err(ErrorSeverity::Error, 1002, "Image path does not exist or is not accessible", image_path, "open_image");
  }

  auto img = std::make_unique<bfr::image::Image>();
  bfr::image::SourceSelection wanted;
  wanted.partition = selection.partition;
  wanted.offset = selection.offset;
  wanted.length = selection.length;
  wanted.vdi_parent = selection.vdi_parent;
  wanted.vdi_layer = selection.vdi_layer;
  bfr::image::SelectResult selected;
  const auto opened = bfr::image::open_source(image_path, wanted, *img, selected);
  if (opened == bfr::image::OpenError::NeedsParent) {
    return err(ErrorSeverity::Error, 1006, "This snapshot disk needs its parent image", selected.error, "open_image");
  }
  if (opened != bfr::image::OpenError::None) {
    return err(ErrorSeverity::Fatal, 1003, "Failed to open image in read-only mode", selected.error, "open_image");
  }
  if (selected.outcome == bfr::image::SelectOutcome::Ambiguous) {
    return err(ErrorSeverity::Error, 1004, "The image holds several btrfs volumes; choose one", selected.error, "open_image");
  }
  if (selected.outcome != bfr::image::SelectOutcome::Ok) {
    return err(ErrorSeverity::Error, 1005, "Cannot use the requested region", selected.error, "open_image");
  }

  ImageInfo info;
  info.path = image_path;
  info.size_bytes = img->size_bytes();
  info.container = img->container();
  info.media_size = img->media_size();
  info.region_offset = img->window_offset();
  info.layers = img->chain();
  info.layer = img->layer();
  info.format = img->container();
  info.is_device = img->container() == "block";
  info.is_readable = true;

  // Best-effort superblock read for metadata.
  try {
    bfr::scan::ScanOptions options;
    options.build_block_inventory = false;
    options.enumerate_files = false;
    const auto scan = bfr::scan::scan_image(*img, options);
    if (scan.superblocks.has_selection) {
      const auto& sb = scan.superblocks.selected;
      info.generation = sb.generation;
      info.label = std::string(sb.label);
      info.nodesize = sb.nodesize;
      info.sectorsize = sb.sectorsize;
      // fsid/checksum type are not directly surfaced in current engine structs; leave unset.
    }
  } catch (...) {
    // ignore metadata extraction failure; image is still open
  }

  pimpl_->image = std::move(img);
  pimpl_->vdi_parent = selection.vdi_parent;
  pimpl_->image_path = image_path;
  return info;
}

void GuiApi::close_image() {
  pimpl_->image.reset();
  pimpl_->vdi_parent.clear();
  pimpl_->image_path.clear();
}

bool GuiApi::has_open_image() const { return pimpl_->image != nullptr; }

// ============================================================================
// Subvolume & Root Discovery
// ============================================================================

GuiResult<std::vector<BtrfsRootInfo>> GuiApi::get_available_roots() {
    if (!has_open_image()) {
        return err(ErrorSeverity::Error, 9001, "No image is currently open", {}, "get_available_roots");
    }
    const bfr::image::Image* img = pimpl_->image.get();

    // Metadata only: no file enumeration or block inventory.
    try {
        bfr::scan::ScanOptions options;
        options.enumerate_files = false;
        options.build_block_inventory = false;
        options.max_files = 1;  // minimal work
        
        bfr::scan::ScanResult scan = bfr::scan::scan_image(*img, options);
        
        if (scan.outcome != bfr::scan::ScanOutcome::Ok) {
            return err(ErrorSeverity::Error, 9005, "Scan failed while reading root tree", 
                       scan.error, "get_available_roots");
        }
        
        std::vector<BtrfsRootInfo> roots;
        
        // Extract information from each root state
        for (const auto& state : scan.roots.states) {
            // Trees 1-4 and 6-255 (extent, chunk, device, csum, ...) hold no files.
            if (state.root_id != 5 && state.root_id < 256) continue;
            BtrfsRootInfo info;
            info.root_id = state.root_id;
            
            // Get the latest generation (items are sorted newest-first)
            if (!state.items.empty()) {
                info.latest_generation = state.items.front().generation;
                
                // Collect all unique generations
                std::set<uint64_t> gens;
                for (const auto& item : state.items) {
                    gens.insert(item.generation);
                }
                info.available_generations.assign(gens.begin(), gens.end());
                // Sort newest-first for UI display
                std::sort(info.available_generations.begin(), info.available_generations.end(), 
                          std::greater<uint64_t>());
            }
            
            info.status = bfr::metadata::ToString(state.status);
            if (!state.items.empty()) {
                const auto& item = state.items.front();
                for (std::uint8_t byte : item.parent_uuid) {
                    if (byte != 0) { info.is_snapshot = item.has_uuids; break; }
                }
            }
            
            // Tree 5 has a fixed name; every other name is the leaf name recorded in the
            // filesystem's own ROOT_BACKREF item, and is left empty when none was found.
            if (info.root_id == 5) {
                info.name = "<FS_TREE>";
            } else if (const auto* named = scan.roots.name_of(info.root_id)) {
                info.name = named->name;
                info.parent_id = named->parent_id;
            }

            info.label = root_label(info);
            roots.push_back(std::move(info));
        }
        // Most likely to hold the user's files first: current, ordinary subvolumes by
        // newest change; then the top level; then snapshots; then anything not current.
        const auto group = [](const BtrfsRootInfo& r) {
            if (r.status != "current") return 3;
            if (r.is_snapshot) return 2;
            return r.root_id == 5 ? 1 : 0;
        };
        std::stable_sort(roots.begin(), roots.end(), [&](const BtrfsRootInfo& a, const BtrfsRootInfo& b) {
            if (group(a) != group(b)) return group(a) < group(b);
            if (a.latest_generation != b.latest_generation) return a.latest_generation > b.latest_generation;
            return a.root_id < b.root_id;
        });

        return roots;
        
    } catch (const std::exception& e) {
        return err(ErrorSeverity::Fatal, 9099, "Exception during root enumeration", 
                   e.what(), "get_available_roots");
    }
}

// ============================================================================
// Scan Operations
// ============================================================================

GuiResult<ScanResultSummary> GuiApi::scan_image(const std::string& run_directory,
                                                ProgressCallback progress_cb,
                                                LogCallback log_cb) {
  ScanRequest request;
  request.run_directory = run_directory;
  return scan_image(request, std::move(progress_cb), std::move(log_cb));
}

GuiResult<ScanResultSummary> GuiApi::scan_image(const ScanRequest& request,
                                                ProgressCallback progress_cb,
                                                LogCallback log_cb) {
  const std::string& run_directory = request.run_directory;
  if (!has_open_image()) return err(ErrorSeverity::Error, 2001, "No image is currently open", "Call open_image() first", "scan_image");
  if (run_directory.empty()) return err(ErrorSeverity::Error, 2002, "Run directory cannot be empty", {}, "scan_image");

  ScanResultSummary summary;
  summary.run_id = ""; 
  summary.start_time = now_sys();
  bool cancelled = false;

  auto log = [&](const std::string& level, const std::string& msg) {
    if (log_cb) log_cb(now_sys(), level, msg);
  };
  auto progress = [&](uint64_t cur, uint64_t total, const std::string& msg) {
    if (progress_cb) progress_cb(cur, total, msg, cancelled);
  };

  try {
    progress(0, 100, "Preparing run directory...");
    const bfr::RunPaths paths(run_directory);
    std::string error;
    if (!bfr::create_run_layout(paths, &error)) {
      return err(ErrorSeverity::Fatal, 2003, "Failed to create run directory/layout", error, "scan_image");
    }

    bfr::image::HashMode hash_mode = bfr::image::HashMode::Quick;
    if (!bfr::image::parse_hash_mode(request.hash_mode, &hash_mode)) {
      return err(ErrorSeverity::Error, 2010, "Unknown hash mode", request.hash_mode, "scan_image");
    }
    const std::uint64_t total = pimpl_->image->size_bytes();
    bfr::scan::CommitInput input;
    input.image_size = pimpl_->image->media_size();
    input.container = pimpl_->image->container();
    input.window_offset = pimpl_->image->window_offset();
    input.window_length = total;
    input.vdi_parent = pimpl_->vdi_parent;
    input.vdi_layer = pimpl_->image->layer();
    if (hash_mode != bfr::image::HashMode::None) {
      log("INFO", "Computing a quick identity fingerprint...");
      if (!bfr::image::quick_fingerprint(*pimpl_->image, &input.image_fingerprint, &error)) {
        return err(ErrorSeverity::Fatal, 2004, "Failed reading the image for its fingerprint", error, "scan_image");
      }
    }
    if (hash_mode == bfr::image::HashMode::Full) {
      log("INFO", "Hashing the volume (SHA-256)...");
      bool was_cancelled = false;
      const auto step = [&](std::uint64_t done, std::uint64_t all) {
        progress(done, all, "Hashing image...");
        return !cancelled;
      };
      if (!bfr::image::full_sha256(*pimpl_->image, step, &input.image_sha256, &was_cancelled, &error)) {
        if (was_cancelled) {
          summary.cancelled = true;
          summary.completed = false;
          summary.end_time = now_sys();
          summary.duration = std::chrono::duration_cast<std::chrono::milliseconds>(summary.end_time - summary.start_time);
          summary.error = err(ErrorSeverity::Warning, 2009, "Scan cancelled", {}, "scan_image");
          return summary;
        }
        return err(ErrorSeverity::Fatal, 2004, "Failed reading image during hash", error, "scan_image");
      }
    }
    input.image_path = fs::absolute(pimpl_->image_path).lexically_normal().string();

    bfr::Manifest manifest;
    bool existing = false;
    if (!bfr::scan::load_run_manifest(paths, input, &manifest, &existing, &error)) {
      return err(ErrorSeverity::Error, 2005, "Run directory cannot be used", error, "scan_image");
    }

    progress(total, total, "Scanning filesystem metadata...");
    log("INFO", "Scanning filesystem metadata...");
    bfr::scan::ScanOptions options;
    options.fs_root_id = request.fs_root_id;
    options.enumerate_files = request.enumerate_files;
    options.build_block_inventory = request.build_block_inventory;
    if (request.max_files != 0) options.max_files = request.max_files;
    options.superblock_offsets = request.superblock_offsets;
    const std::string started = bfr::utc_now();
    bfr::scan::ScanResult scan = bfr::scan::scan_image(*pimpl_->image, options);
    for (const auto& w : scan.warnings) log("WARN", w);
    if (scan.outcome != bfr::scan::ScanOutcome::Ok) {
      return err(ErrorSeverity::Error, 2007, "Scan failed", scan.error, "scan_image");
    }

    input.tool_version = "gui";
    input.started_utc = started;
    input.fs_root_id = options.fs_root_id;
    bfr::scan::CommitOutput committed;
    if (!bfr::scan::commit_scan(scan, input, paths, std::move(manifest), existing, &committed, &error)) {
      return err(ErrorSeverity::Fatal, 2008, "Failed to save the scan", error, "scan_image");
    }
    if (!committed.catalog_error.empty()) {
      log("WARN", std::string("Catalog update failed: ") + committed.catalog_error);
    }
    const std::uint64_t added = committed.added;
    manifest = std::move(committed.manifest);

    summary.run_id = manifest.run_id;
    summary.end_time = now_sys();
    summary.duration = std::chrono::duration_cast<std::chrono::milliseconds>(summary.end_time - summary.start_time);
    summary.completed = true;
    summary.cancelled = false;
    summary.files_indexed = static_cast<uint64_t>(scan.files.files.size());
    summary.roots_found = static_cast<uint64_t>(scan.roots.summary.distinct_ids);
    summary.warnings = scan.warnings;
    summary.unsupported_features = scan.unsupported;
    for (const auto& f : scan.findings) {
      ScanConflict c;
      if (f.kind == "superblock_fsid") c.type = ScanConflict::Type::SuperblockMismatch;
      else if (f.kind == "root_conflict") c.type = ScanConflict::Type::RootTreeConflict;
      else if (f.kind == "path_conflict") c.type = ScanConflict::Type::FileConflict;
      else c.type = ScanConflict::Type::MetadataCorruption;
      c.description = f.detail.empty() ? f.kind : (f.kind + ": " + f.detail);
      c.affected_path = f.path;
      summary.conflicts.push_back(std::move(c));
    }
    for (const auto& c : scan.superblocks.copies) {
      SuperblockCopy copy;
      copy.bytenr = c.offset;
      copy.generation = c.superblock.generation;
      copy.valid = c.valid;
      copy.validation_errors = c.valid ? "" : c.detail;
      summary.superblock_copies.push_back(copy);
    }
    if (scan.superblocks.has_selection) summary.selected_superblock = scan.superblocks.selected_offset;
    summary.manifest_path = paths.manifest();
    summary.catalog_path = paths.catalog();
    summary.index_dir = paths.index_dir();
    summary.blocks_dir = paths.blocks_dir();
    log("INFO", "Scan complete. New entries: " + std::to_string(added));
    return summary;
  } catch (const std::exception& e) {
    return err(ErrorSeverity::Fatal, 2099, "Unhandled exception during scan", e.what(), "scan_image");
  }
}

namespace {

RecoverySummary summarize_record(const bfr::recover::RecoveryRecord& record) {
  RecoverySummary out;
  for (const auto& row : record.rows) {
    RecoveredFile f;
    f.path = row.path; f.kind = row.kind; f.tier = row.tier; f.source = row.source;
    f.generation = row.generation; f.inode = row.inode; f.size = row.size;
    f.data_state = row.data_state; f.bytes_readable = row.bytes_readable;
    f.output = row.output; f.notes = row.notes;
    f.mtime = row.mtime; f.ctime = row.ctime;
    bfr::recover::Tier t;
    if (bfr::recover::parse_tier(row.tier, &t)) ++out.tier_counts[static_cast<int>(t) - 1];
    if (!row.output.empty()) ++out.extracted;
    out.files.push_back(std::move(f));
  }
  return out;
}

}  // namespace

GuiResult<RecoverySummary> GuiApi::recover_deleted(const RecoverRequest& request,
                                                   ProgressCallback progress_cb,
                                                   LogCallback log_cb) {
  if (request.run_directory.empty()) return err(ErrorSeverity::Error, 5001, "Run directory cannot be empty", {}, "recover_deleted");
  bfr::recover::Tier min_tier;
  if (!bfr::recover::parse_tier(request.min_confidence, &min_tier)) {
    return err(ErrorSeverity::Error, 5002, "min_confidence must be T1..T5", request.min_confidence, "recover_deleted");
  }
  if (request.generation && request.all_generations) {
    return err(ErrorSeverity::Error, 5003, "generation and all_generations exclude each other", {}, "recover_deleted");
  }
  {
    // A run directory with no manifest has not been scanned yet: scan it first, with the
    // image that is open, so one job does both.
    const bfr::RunPaths run_paths(request.run_directory);
    std::error_code exists_ec;
    if (!fs::exists(run_paths.manifest(), exists_ec)) {
      if (!has_open_image()) {
        return err(ErrorSeverity::Error, 5012, "This run directory has not been scanned and no image is open",
                   request.run_directory, "recover_deleted");
      }
      if (log_cb) log_cb(now_sys(), "INFO", "No scan in this run directory yet; scanning first");
      ScanRequest first_scan;
      first_scan.run_directory = request.run_directory;
      first_scan.fs_root_id = request.fs_root_id;
      first_scan.build_block_inventory = false;
      auto scanned = scan_image(first_scan, progress_cb, log_cb);
      if (!is_success(scanned)) return std::get<GuiError>(scanned);
      if (get_value(scanned).cancelled) {
        return err(ErrorSeverity::Warning, 5009, "Recovery cancelled", {}, "recover_deleted");
      }
    }
  }
  bool cancelled = false;
  bfr::recover::RunRecoverRequest rr;
  rr.run_directory = request.run_directory;
  rr.options.fs_root_id = request.fs_root_id;
  rr.options.all_generations = request.all_generations;
  rr.options.only_generation = request.generation;
  rr.options.find_deleted = request.find_deleted;
  rr.options.include_snapshots = request.include_snapshots;
  rr.options.max_scan_bytes = request.max_scan_bytes;
  rr.min_tier = min_tier;
  if (!bfr::recover::parse_kind_filter(request.kind, &rr.filter)) {
    return err(ErrorSeverity::Error, 5011, "kind must be deleted, previous or all", request.kind, "recover_deleted");
  }
  rr.filter.include = request.include_paths;
  rr.filter.exclude = request.exclude_paths;
  rr.extract = request.extract;
  rr.allow_overwrite = request.allow_overwrite;
  rr.output_directory = request.output_directory;
  rr.stage = [&](const std::string& text) {
    if (log_cb) log_cb(now_sys(), "INFO", text);
    if (progress_cb) progress_cb(0, 0, text, cancelled);
  };
  rr.cancelled = [&]() { return cancelled; };
  try {
    const bfr::recover::RunRecoverResult r = bfr::recover::run_recover(rr);
    using O = bfr::recover::RunRecoverOutcome;
    switch (r.outcome) {
      case O::Ok: break;
      case O::Cancelled: return err(ErrorSeverity::Warning, 5009, "Recovery cancelled", {}, "recover_deleted");
      case O::BadRun: return err(ErrorSeverity::Error, 5004, "Run directory cannot be used", r.error, "recover_deleted");
      case O::ImageProblem: return err(ErrorSeverity::Error, 5005, "Image cannot be used", r.error, "recover_deleted");
      case O::Unsupported: return err(ErrorSeverity::Error, 5006, "Image uses unsupported features", r.error, "recover_deleted");
      case O::NoSuchRoot: return err(ErrorSeverity::Error, 5007, "No such backup root", r.error, "recover_deleted");
      case O::Internal: return err(ErrorSeverity::Fatal, 5008, "Recovery failed", r.error, "recover_deleted");
    }
    RecoverySummary out = summarize_record(r.record);
    out.skipped = r.skipped;
    out.failed = r.failed;
    out.complete = r.complete;
    out.filtered_out = r.filtered_out;
    out.root_id = r.root_id;
    out.warnings = r.warnings;
    for (const auto& p : r.problems) out.warnings.push_back(p);
    for (const auto& s : r.sources) {
      out.sources.push_back(s.kind + " gen " + std::to_string(s.generation) + ": " +
                            (s.ok ? (s.complete ? "ok" : "damaged") : "unreadable") + ", " +
                            std::to_string(s.files) + " files");
    }
    out.record_path = request.run_directory + "/recovery.txt";
    out.output_directory = r.output_directory;
    return out;
  } catch (const std::exception& e) {
    return err(ErrorSeverity::Fatal, 5099, "Unhandled exception during recovery", e.what(), "recover_deleted");
  }
}

GuiResult<RecoverySummary> GuiApi::load_recovery(const std::string& run_directory) {
  bfr::recover::RecoveryRecord record;
  std::string error;
  if (!bfr::recover::load_run_record(run_directory, &record, &error)) {
    return err(ErrorSeverity::Error, 5010, "No usable recovery record", error, "load_recovery");
  }
  RecoverySummary out = summarize_record(record);
  out.complete = true;
  out.record_path = run_directory + "/recovery.txt";
  return out;
}

GuiResult<std::vector<AuditEntry>> GuiApi::audit_image() {
  if (!has_open_image()) return err(ErrorSeverity::Error, 9101, "No image is currently open", {}, "audit_image");
  bfr::scan::ScanOptions options;
  options.enumerate_files = true;   // needed to count unlinked (orphan) inodes
  options.build_block_inventory = false;
  const bfr::scan::ScanResult scan = bfr::scan::scan_image(*pimpl_->image, options);
  if (!scan.superblocks.has_selection) {
    return err(ErrorSeverity::Error, 9102, "No usable superblock", scan.error, "audit_image");
  }
  std::vector<AuditEntry> out;
  for (const auto& f : bfr::scan::audit_scan(scan)) {
    out.push_back({bfr::scan::ToString(f.severity), f.code, f.text});
  }
  return out;
}

GuiResult<bool> GuiApi::generate_signing_key(const std::string& private_pem, const std::string& public_pem) {
  std::string error;
  if (!bfr::recover::generate_signing_key(private_pem, public_pem, &error)) {
    return err(ErrorSeverity::Error, 5104, "Could not create the key pair", error, "generate_signing_key");
  }
  return true;
}

GuiResult<SealInfo> GuiApi::seal_run(const std::string& run_directory, const std::string& private_key_pem) {
  std::string key_id;
  const auto r = bfr::recover::seal_run(run_directory, private_key_pem, &key_id);
  if (!r.ok) return err(ErrorSeverity::Error, 5101, "Could not seal the run", r.error, "seal_run");
  SealInfo info;
  info.state = SealState::Intact;
  info.files = r.files;
  info.digest = r.digest;
  info.key_id = key_id;
  info.signature = key_id.empty() ? SealSignatureState::Unsigned : SealSignatureState::Valid;
  return info;
}

GuiResult<SealInfo> GuiApi::verify_seal(const std::string& run_directory, const std::string& public_key_pem) {
  const auto r = bfr::recover::verify_seal(run_directory, public_key_pem);
  using S = bfr::recover::SealCheck;
  if (r.state == S::Error) return err(ErrorSeverity::Error, 5102, "Could not check the seal", r.error, "verify_seal");
  SealInfo info;
  info.files = r.files;
  info.state = r.state == S::Intact ? SealState::Intact : r.state == S::Broken ? SealState::Broken : SealState::NoSeal;
  info.key_id = r.key_id;
  using G = bfr::recover::SealSignature;
  info.signature = r.signature == G::Valid ? SealSignatureState::Valid : r.signature == G::Invalid ? SealSignatureState::Invalid
                 : r.signature == G::NoKey ? SealSignatureState::NoKey : SealSignatureState::Unsigned;
  return info;
}

GuiResult<std::vector<RunDiffEntry>> GuiApi::compare_runs(const std::string& run_a, const std::string& run_b) {
  std::vector<bfr::recover::RunDiffRow> rows;
  std::string error;
  if (!bfr::recover::compare_runs(run_a, run_b, &rows, &error)) {
    return err(ErrorSeverity::Error, 5103, "Could not compare the runs", error, "compare_runs");
  }
  std::vector<RunDiffEntry> out;
  for (const auto& r : rows) {
    using K = bfr::recover::DiffKind;
    out.push_back({r.kind == K::Added ? "added" : r.kind == K::Removed ? "removed" : "changed",
                   r.path, r.tier_a, r.tier_b, r.size_a, r.size_b});
  }
  return out;
}

GuiResult<std::string> GuiApi::hash_image(const std::string& run_directory,
                                          ProgressCallback progress_cb,
                                          LogCallback log_cb) {
  const bfr::RunPaths paths(run_directory);
  bfr::Manifest manifest;
  std::string error;
  if (!bfr::load_manifest(paths.manifest(), &manifest, &error)) {
    return err(ErrorSeverity::Error, 2101, "Failed to load manifest", error, "hash_image");
  }
  bfr::image::Image image;
  bfr::image::OpenOptions reopen_options;
  reopen_options.parent = manifest.source.vdi_parent;
  reopen_options.layer = manifest.source.vdi_layer;
  const auto opened = bfr::image::reopen_recorded(manifest.source.path, manifest.source.size,
                                                  manifest.source.offset, manifest.source.length, image, error, reopen_options);
  if (opened != bfr::image::OpenError::None) {
    return err(ErrorSeverity::Error, 2102, "Cannot reopen the image of this run", error, "hash_image");
  }
  if (log_cb) log_cb(now_sys(), "INFO", "Hashing the volume (SHA-256)...");
  bool cancelled = false;
  bool was_cancelled = false;
  std::string hex;
  const auto step = [&](std::uint64_t done, std::uint64_t all) {
    if (progress_cb) progress_cb(done, all, "Hashing image...", cancelled);
    return !cancelled;
  };
  if (!bfr::image::full_sha256(image, step, &hex, &was_cancelled, &error)) {
    if (was_cancelled) return err(ErrorSeverity::Warning, 2103, "Hashing cancelled", {}, "hash_image");
    return err(ErrorSeverity::Fatal, 2104, "Failed reading the image", error, "hash_image");
  }
  if (!manifest.source.sha256.empty() && manifest.source.sha256 != hex) {
    return err(ErrorSeverity::Error, 2105, "The image has changed since the run recorded its hash",
               "recorded " + manifest.source.sha256 + ", now " + hex, "hash_image");
  }
  manifest.source.sha256 = hex;
  if (!bfr::save_manifest(manifest, paths.manifest(), &error)) {
    return err(ErrorSeverity::Fatal, 2106, "Failed to save the manifest", error, "hash_image");
  }
  return hex;
}

GuiResult<ScanResultSummary> GuiApi::load_scan(const std::string& run_directory) {
  const bfr::RunPaths paths(run_directory);
  bfr::Manifest manifest;
  std::string error;
  if (!bfr::load_manifest(paths.manifest(), &manifest, &error)) {
    return err(ErrorSeverity::Error, 3001, "Failed to load manifest", error, "load_scan");
  }
  ScanResultSummary summary;
  summary.run_id = manifest.run_id;
  summary.completed = true;
  summary.cancelled = false;
  summary.files_indexed = static_cast<uint64_t>(manifest.entries.size());
  summary.manifest_path = paths.manifest();
  summary.catalog_path = paths.catalog();
  summary.index_dir = paths.index_dir();
  summary.blocks_dir = paths.blocks_dir();
  // Best-effort conflict count from catalog.
  bfr::catalog::Store store;
  if (store.open(paths.catalog(), &error)) {
    bfr::catalog::Repo repo(store);
    std::vector<bfr::catalog::RunSummary> runs;
    if (repo.list_runs(&runs, &error) && !runs.empty()) {
      std::uint64_t conflicts = 0;
      std::uint64_t roots = 0;
      repo.count("conflicts", runs.back().id, &conflicts, &error);
      repo.count("roots", runs.back().id, &roots, &error);
      summary.roots_found = roots;
      // no detailed conflict rows API; leave list empty
      (void)conflicts;
    }
  }
  return summary;
}

GuiResult<ManifestQueryResult> GuiApi::query_manifest(const std::string& run_directory,
                                                      const ManifestFilter& filter) {
  const bfr::RunPaths paths(run_directory);
  bfr::Manifest manifest;
  std::string error;
  if (!bfr::load_manifest(paths.manifest(), &manifest, &error)) {
    return err(ErrorSeverity::Error, 4001, "Failed to load manifest", error, "query_manifest");
  }

  std::vector<ManifestEntry> out;
  out.reserve(manifest.entries.size());
  for (const auto& [path, entry] : manifest.entries) {
    if (filter.path_prefix && path.rfind(*filter.path_prefix, 0) != 0) continue;
    const EntryStatus st = to_gui_status(entry.status);
    if (filter.status && st != *filter.status) continue;
    if (filter.is_directory && *filter.is_directory != false) continue; // manifest stores files
    if (filter.min_size && entry.size < *filter.min_size) continue;
    if (filter.max_size && entry.size > *filter.max_size) continue;
    if (filter.search_text && !contains_ci(path, *filter.search_text)) continue;
    if (filter.show_conflicts_only && entry.status != bfr::Status::kConflict) continue;
    if (filter.show_unverified_only && !(entry.status == bfr::Status::kUnknown || entry.status == bfr::Status::kPartial || entry.status == bfr::Status::kWritten)) continue;

    ManifestEntry e;
    e.path = path;
    e.is_directory = false;
    e.size = entry.size;
    e.status = st;
    e.conflict_count = entry.status == bfr::Status::kConflict ? std::optional<uint32_t>(1) : std::nullopt;
    e.extracted = (entry.status == bfr::Status::kWritten || entry.status == bfr::Status::kVerified);
    if (e.extracted) e.extracted_path = path_join(paths.extracted(), path);
    out.push_back(std::move(e));
  }

  const uint64_t total = static_cast<uint64_t>(out.size());
  const uint32_t offset = filter.offset;
  if (offset >= out.size()) out.clear();
  else if (offset > 0) out.erase(out.begin(), out.begin() + offset);
  if (filter.limit > 0 && out.size() > filter.limit) out.resize(filter.limit);

  ManifestQueryResult result;
  result.entries = std::move(out);
  result.total_count = total;
  result.returned_count = static_cast<uint32_t>(result.entries.size());
  return result;
}

GuiResult<ManifestEntry> GuiApi::get_entry_details(const std::string& run_directory,
                                                   const std::string& entry_path) {
  const bfr::RunPaths paths(run_directory);
  bfr::Manifest manifest;
  std::string error;
  if (!bfr::load_manifest(paths.manifest(), &manifest, &error)) {
    return err(ErrorSeverity::Error, 5001, "Failed to load manifest", error, "get_entry_details");
  }
  const auto* e = manifest.find(entry_path);
  if (!e) return err(ErrorSeverity::Error, 5002, "Entry not found", entry_path, "get_entry_details");
  ManifestEntry out;
  out.path = e->relative_path;
  out.is_directory = false;
  out.size = e->size;
  out.status = to_gui_status(e->status);
  out.extracted = (e->status == bfr::Status::kWritten || e->status == bfr::Status::kVerified);
  if (out.extracted) out.extracted_path = path_join(paths.extracted(), e->relative_path);
  return out;
}

namespace {

// Extraction with the built-in engine, for sources `btrfs restore` cannot open: E01, VDI
// and VMDK containers, and partitions inside a larger image.
GuiResult<ExtractionResult> extract_with_engine(bfr::Manifest& manifest, const bfr::RunPaths& paths,
                                                const ExtractionPolicy& policy,
                                                const std::vector<std::string>& targets,
                                                const ProgressCallback& progress_cb,
                                                const LogCallback& log_cb) {
  ExtractionResult result;
  result.run_id = manifest.run_id;
  result.start_time = now_sys();
  result.total_files_requested = static_cast<uint64_t>(targets.size());
  bool cancelled = false;
  std::string error;

  // The subvolume the file list came from, as the scan recorded it.
  std::uint64_t root_id = 5;
  bfr::Index index(paths.index_dir());
  if (!index.load(&error)) return err(ErrorSeverity::Error, 6006, "Failed to read the run history", error, "extract_files");
  const std::string prefix = "scan root=";
  for (const auto& record : index.records()) {
    if (record.note.rfind(prefix, 0) == 0) root_id = std::strtoull(record.note.c_str() + prefix.size(), nullptr, 10);
  }

  bfr::image::Image image;
  bfr::image::OpenOptions reopen;
  reopen.parent = manifest.source.vdi_parent;
  reopen.layer = manifest.source.vdi_layer;
  if (bfr::image::reopen_recorded(manifest.source.path, manifest.source.size, manifest.source.offset,
                                  manifest.source.length, image, error, reopen) != bfr::image::OpenError::None) {
    return err(ErrorSeverity::Error, 6007, "Cannot reopen the image", error, "extract_files");
  }
  bfr::scan::ScanOptions scan_options;
  scan_options.enumerate_files = false;
  scan_options.build_block_inventory = false;
  scan_options.fs_root_id = root_id;
  const bfr::scan::ScanResult base = bfr::scan::scan_image(image, scan_options);
  if (base.outcome != bfr::scan::ScanOutcome::Ok) {
    return err(ErrorSeverity::Error, 6008, "Cannot read the filesystem", base.error, "extract_files");
  }

  bfr::recover::RecoverOptions options;
  options.fs_root_id = root_id;
  bfr::recover::Recoverer recoverer(image, base.chunks.map, base.superblocks.selected, options);
  if (progress_cb) progress_cb(0, targets.size(), "Reading files from the image...", cancelled);
  const std::set<std::string> wanted(targets.begin(), targets.end());
  if (!recoverer.find_live(wanted, &error) || !recoverer.analyze(&error)) {
    return err(ErrorSeverity::Error, 6009, "Extraction failed", error, "extract_files");
  }
  std::map<std::string, const bfr::recover::Candidate*> found;
  for (const auto& candidate : recoverer.candidates()) found[candidate.path] = &candidate;

  const std::string out_dir = policy.destination_dir.empty() ? paths.extracted() : policy.destination_dir;
  for (std::size_t i = 0; i < targets.size() && !cancelled; ++i) {
    const std::string& target = targets[i];
    if (progress_cb) progress_cb(i, targets.size(), "Extracting: " + target, cancelled);
    ExtractionFileResult file;
    file.source_path = target;
    file.destination_path = path_join(out_dir, target);
    bfr::Entry* entry = manifest.find(target);
    const auto it = found.find(target);
    if (entry == nullptr || it == found.end()) {
      file.error_message = "Not found in the current filesystem tree";
    } else {
      const auto& c = *it->second;
      if (!c.evidence.inode_present || !c.evidence.metadata_complete || c.evidence.extents_unreadable != 0 ||
          c.evidence.sectors_mismatched != 0) {
        file.error_message = "Data could not be read intact, so nothing was written. Try Recover.";
      } else {
        const auto outcome = recoverer.extract(c, file.destination_path, policy.overwrite_existing);
        file.success = outcome.status == bfr::recover::ExtractStatus::Written;
        file.bytes_extracted = outcome.bytes_written;
        if (!file.success) file.error_message = outcome.detail;
        if (file.success && bfr::allows_promotion(entry->status, bfr::Status::kWritten)) {
          entry->status = bfr::Status::kWritten;
        }
      }
    }
    if (file.success) {
      result.files_succeeded++;
    } else {
      result.files_failed++;
      if (log_cb) log_cb(now_sys(), "WARN", target + ": " + file.error_message.value_or("failed"));
    }
    result.file_results.push_back(std::move(file));
  }

  manifest.phase = "extracted";
  if (!bfr::commit_manifest(&manifest, paths, "extract(gui, built-in)", &error)) {
    return err(ErrorSeverity::Error, 6005, "Extraction finished but manifest commit failed", error, "extract_files");
  }
  result.completed = !cancelled;
  result.end_time = now_sys();
  result.duration = std::chrono::duration_cast<std::chrono::milliseconds>(result.end_time - result.start_time);
  return result;
}

}  // namespace

GuiResult<ExtractionResult> GuiApi::extract_files(const std::string& run_directory,
                                                  const ExtractionPolicy& policy,
                                                  const std::vector<std::string>& paths_to_extract,
                                                  ProgressCallback progress_cb,
                                                  LogCallback log_cb) {
  const bfr::RunPaths paths(run_directory);
  bfr::Manifest manifest;
  std::string error;
  if (!bfr::load_manifest(paths.manifest(), &manifest, &error)) {
    return err(ErrorSeverity::Error, 6001, "Failed to load manifest", error, "extract_files");
  }
  if (manifest.source.path.empty()) return err(ErrorSeverity::Error, 6002, "Manifest has no source image path", {}, "extract_files");
  const bool in_container = manifest.source.container != "raw" && manifest.source.container != "block";
  const bool needs_engine = in_container || manifest.source.offset != 0 ||
      (manifest.source.length != 0 && manifest.source.length != manifest.source.size);

  ExtractionResult result;
  result.run_id = manifest.run_id;
  result.start_time = now_sys();
  bool cancelled = false;
  auto log = [&](const std::string& level, const std::string& msg) { if (log_cb) log_cb(now_sys(), level, msg); };
  auto progress = [&](uint64_t cur, uint64_t total, const std::string& msg) { if (progress_cb) progress_cb(cur, total, msg, cancelled); };

  std::vector<std::string> targets = paths_to_extract;
  if (targets.empty()) {
    for (const auto& [p, e] : manifest.entries) {
      if (e.status == bfr::Status::kPartial || e.status == bfr::Status::kWritten) targets.push_back(p);
    }
  }
  result.total_files_requested = static_cast<uint64_t>(targets.size());
  if (policy.dry_run) {
    for (size_t i = 0; i < targets.size(); ++i) {
      progress(static_cast<uint64_t>(i), static_cast<uint64_t>(targets.size()), "Dry run: " + targets[i]);
      ExtractionFileResult fr; fr.source_path = targets[i]; fr.destination_path = path_join(policy.destination_dir.empty() ? paths.extracted() : policy.destination_dir, targets[i]); fr.success = true; fr.command_used = "(dry run)";
      result.file_results.push_back(std::move(fr));
      result.files_skipped++;
    }
    result.completed = true;
    result.end_time = now_sys();
    result.duration = std::chrono::duration_cast<std::chrono::milliseconds>(result.end_time - result.start_time);
    return result;
  }

  if (needs_engine) return extract_with_engine(manifest, paths, policy, targets, progress_cb, log_cb);

  bfr::ExtractionPolicy bfr_policy;
  bfr_policy.external_tool = policy.btrfs_restore_path.empty() ? "btrfs" : policy.btrfs_restore_path;
  bfr_policy.argument_template = {"restore", "--path-regex", "{{entry_regex}}", "-i", "{{source}}", "{{output_dir}}"};
  bfr_policy.output_directory = policy.destination_dir.empty() ? paths.extracted() : policy.destination_dir;
  bfr_policy.allow_overwrite = policy.overwrite_existing;

  std::error_code ec;
  fs::create_directories(bfr_policy.output_directory, ec);
  if (ec) return err(ErrorSeverity::Fatal, 6003, "Failed to create destination directory", ec.message(), "extract_files");

  manifest.phase = "extracting";
  if (!bfr::save_manifest(manifest, paths.manifest(), &error)) {
    return err(ErrorSeverity::Fatal, 6004, "Failed to update manifest phase", error, "extract_files");
  }

  // Delegate to the core extractor: one implementation of the per-entry
  // extraction rules, with the GUI's scope, progress and cancellation layered on.
  bfr::ExtractionOptions options;
  options.only_paths = targets;
  options.cancelled = [&]() { return cancelled; };
  options.progress = [&](std::uint64_t handled, std::uint64_t total, const std::string& path) {
    progress(handled, total, path.empty() ? std::string("Extraction finished") : "Extracting: " + path);
    if (!path.empty()) log("INFO", "Extracting " + path);
  };

  bfr::SystemProcessRunner runner;
  const bfr::ExtractionResult core = bfr::extract_entries(&manifest, bfr_policy, &runner, options);
  if (!core.ok()) {
    return err(ErrorSeverity::Error, 6005, "Extraction failed", core.error, "extract_files");
  }

  const auto contains = [](const std::vector<std::string>& v, const std::string& p) {
    return std::find(v.begin(), v.end(), p) != v.end();
  };

  for (const std::string& p : targets) {
    ExtractionFileResult fr;
    fr.source_path = p;
    fr.destination_path = path_join(bfr_policy.output_directory, p);
    std::error_code size_ec;
    if (fs::exists(fr.destination_path, size_ec) && !size_ec) {
      fr.bytes_extracted = static_cast<uint64_t>(fs::file_size(fr.destination_path, size_ec));
    }

    if (contains(core.extracted, p)) {
      fr.success = true;
      result.files_succeeded++;
    } else if (contains(core.conflicts, p)) {
      fr.success = false;
      fr.error_message = "Output file already existed and was left untouched";
      result.files_failed++;
    } else if (contains(core.failures, p)) {
      fr.success = false;
      fr.error_message = "Extraction failed (tool error or no output produced)";
      result.files_failed++;
    } else {
      // skipped, or a path that was in the request but not extractable
      fr.success = true;
      fr.error_message = "Skipped (not extractable or not present in the source)";
      result.files_skipped++;
    }
    result.file_results.push_back(std::move(fr));
  }

  manifest.phase = "extracted";
  if (!bfr::commit_manifest(&manifest, paths, "extract(gui)", &error)) {
    return err(ErrorSeverity::Error, 6005, "Extraction finished but manifest commit failed", error, "extract_files");
  }

  result.completed = !core.cancelled;
  result.cancelled = core.cancelled;
  result.end_time = now_sys();
  result.duration = std::chrono::duration_cast<std::chrono::milliseconds>(result.end_time - result.start_time);
  return result;
}

GuiResult<ExtractionResult> GuiApi::preview_extraction(const std::string& run_directory,
                                                       const ExtractionPolicy& policy,
                                                       const std::vector<std::string>& paths_to_extract) {
  ExtractionPolicy p = policy;
  p.dry_run = true;
  return extract_files(run_directory, p, paths_to_extract, nullptr, nullptr);
}

GuiResult<VerificationResult> GuiApi::verify_extraction(const std::string& run_directory,
                                                        const std::vector<std::string>& paths_to_verify,
                                                        ProgressCallback progress_cb,
                                                        LogCallback log_cb) {
  const bfr::RunPaths paths(run_directory);
  bfr::Manifest manifest;
  std::string error;
  if (!bfr::load_manifest(paths.manifest(), &manifest, &error)) {
    return err(ErrorSeverity::Error, 7001, "Failed to load manifest", error, "verify_extraction");
  }

  VerificationResult result;
  result.run_id = manifest.run_id;
  result.start_time = now_sys();
  bool cancelled = false;

  const std::uint64_t scope_total = paths_to_verify.empty()
      ? static_cast<std::uint64_t>(manifest.entries.size())
      : static_cast<std::uint64_t>(paths_to_verify.size());
  auto progress = [&](uint64_t cur, uint64_t total, const std::string& msg) {
    if (progress_cb) progress_cb(cur, total, msg, cancelled);
  };
  auto log = [&](const std::string& level, const std::string& msg) {
    if (log_cb) log_cb(now_sys(), level, msg);
  };

  progress(0, scope_total, "Verifying...");
  log("INFO", paths_to_verify.empty() ? "Verifying every extractable entry"
                                      : "Verifying " + std::to_string(paths_to_verify.size()) +
                                            " selected entr" +
                                            (paths_to_verify.size() == 1 ? "y" : "ies"));

  bfr::VerificationPolicy policy;
  policy.output_directory = paths.extracted();
  policy.only_paths = paths_to_verify;

  // The core verifier is synchronous. Give it a cancellation hook that also
  // pumps the GUI progress callback, which is where the job runner's cancel
  // request is read.
  std::uint64_t examined = 0;
  policy.cancelled = [&]() {
    ++examined;
    progress(examined, scope_total, "Verifying...");
    return cancelled;
  };

  const auto vr = bfr::verify_entries(&manifest, policy, bfr::next_evidence_id(manifest));
  if (!vr.ok()) return err(ErrorSeverity::Error, 7002, "Verification failed", vr.error, "verify_extraction");

  // A run is only "verified" once nothing verifiable is left, even when this
  // pass covered just a selection.
  bool remaining = false;
  for (const auto& [p, e] : manifest.entries) {
    (void)p;
    if (e.status == bfr::Status::kPartial || e.status == bfr::Status::kWritten) {
      remaining = true;
      break;
    }
  }
  if (!vr.cancelled && !remaining) manifest.phase = "verified";

  if (!bfr::commit_manifest(&manifest, paths, "verify(gui)", &error)) {
    return err(ErrorSeverity::Error, 7003, "Verification finished but manifest commit failed", error, "verify_extraction");
  }

  const std::filesystem::path output(paths.extracted());
  auto record = [&](const std::string& p, bool valid, bool exists, const std::string& why) {
    VerificationFileResult fr;
    fr.path = p;
    fr.checksum_valid = valid;
    fr.exists_on_disk = exists;
    if (!why.empty()) fr.error_message = why;
    result.file_results.push_back(std::move(fr));
  };

  for (const auto& p : vr.verified) record(p, true, true, {});

  std::uint64_t invalid = 0;
  std::uint64_t missing = 0;
  for (const auto& p : vr.unverifiable) {
    std::error_code ec;
    const bool exists = std::filesystem::exists(output / p, ec) && !ec;
    if (exists) {
      ++invalid;
      record(p, false, true, "size or file type does not match the manifest");
    } else {
      ++missing;
      record(p, false, false, "extracted file is absent");
    }
  }

  result.total_files_checked =
      static_cast<std::uint64_t>(vr.verified.size() + vr.unverifiable.size() +
                                 vr.already_terminal.size());
  result.files_valid = static_cast<std::uint64_t>(vr.verified.size());
  result.files_invalid = invalid;
  result.files_missing = missing;
  result.completed = !vr.cancelled;
  result.cancelled = vr.cancelled;
  result.end_time = now_sys();
  result.duration = std::chrono::duration_cast<std::chrono::milliseconds>(result.end_time - result.start_time);

  log("INFO", "Verified " + std::to_string(result.files_valid) + " of " +
                  std::to_string(result.total_files_checked) + " entr" +
                  (result.total_files_checked == 1 ? "y" : "ies") +
                  (result.files_invalid + result.files_missing > 0 ? "; some did not match" : ""));
  progress(result.total_files_checked, scope_total, "Verification finished");
  return result;
}

GuiResult<RunMetadata> GuiApi::get_run_metadata(const std::string& run_directory) {
  const bfr::RunPaths paths(run_directory);
  bfr::Manifest manifest;
  std::string error;
  if (!bfr::load_manifest(paths.manifest(), &manifest, &error)) {
    return err(ErrorSeverity::Error, 8001, "Failed to load manifest", error, "get_run_metadata");
  }
  RunMetadata m;
  m.run_id = manifest.run_id;
  m.source_image_path = manifest.source.path;
  m.source_image_size = manifest.source.size;
  m.source_image_hash = manifest.source.sha256;
  m.created_at = std::chrono::system_clock::time_point{};
  m.last_modified = std::chrono::system_clock::time_point{};
  m.phase = manifest.phase;
  m.revision = 0;
  m.manifest_valid = true;
  m.catalog_valid = fs::exists(paths.catalog());
  m.index_chain_healthy = fs::exists(paths.index_dir());
  m.total_entries = manifest.entries.size();
  m.extracted_count = 0;
  m.verified_count = 0;
  for (const auto& [p, e] : manifest.entries) {
    if (e.status == bfr::Status::kWritten || e.status == bfr::Status::kVerified) m.extracted_count++;
    if (e.status == bfr::Status::kVerified) m.verified_count++;
  }
  m.run_directory = run_directory;
  return m;
}

GuiResult<bool> GuiApi::detect_image_change(const std::string& run_directory) {
  auto meta = get_run_metadata(run_directory);
  if (!is_success(meta)) return std::get<GuiError>(meta);
  const auto& m = get_value(meta);
  std::error_code ec;
  if (!fs::exists(m.source_image_path, ec)) return true;
  const auto sz = static_cast<uint64_t>(fs::file_size(m.source_image_path, ec));
  if (ec) return err(ErrorSeverity::Error, 8101, "Cannot stat source image", ec.message(), "detect_image_change");
  return sz != m.source_image_size;
}

std::string GuiApi::find_btrfs_restore() const {
  if (!pimpl_->command_runner) return {};
  // btrfs restore is provided by the btrfs command.
  auto p = pimpl_->command_runner->find_executable("btrfs");
  if (!p.empty()) return p;
  return pimpl_->command_runner->find_executable("btrfs.exe");
}

#ifdef BTRFS_RETRIEVER_CLI_VERSION
std::string GuiApi::get_version() const { return BTRFS_RETRIEVER_CLI_VERSION; }
#else
std::string GuiApi::get_version() const { return "0.1.0"; }
#endif

GuiResult<bool> GuiApi::generate_report(const std::string& run_directory,
                                        const std::string& format,
                                        const std::string& output_path) {
  const bfr::RunPaths paths(run_directory);
  bfr::Manifest manifest;
  std::string error;
  if (!bfr::load_manifest(paths.manifest(), &manifest, &error)) {
    return err(ErrorSeverity::Error, 8201, "Failed to load manifest", error, "generate_report");
  }
  std::ofstream out(output_path, std::ios::binary | std::ios::trunc);
  if (!out) return err(ErrorSeverity::Error, 8202, "Cannot write report", output_path, "generate_report");
  const std::string fmt = to_lower(format);
  if (fmt == "csv") {
    out << "path,status,size\n";
    for (const auto& [p, e] : manifest.entries) out << '"' << p << '"' << ',' << bfr::to_string(e.status) << ',' << e.size << "\n";
    return true;
  }
  // json
  out << "{\n  \"run_id\": \"" << manifest.run_id << "\",\n  \"entries\": [\n";
  bool first = true;
  for (const auto& [p, e] : manifest.entries) {
    if (!first) out << ",\n";
    first = false;
    out << "    {\"path\": \"" << p << "\", \"status\": \"" << bfr::to_string(e.status) << "\", \"size\": " << e.size << "}";
  }
  out << "\n  ]\n}\n";
  return true;
}

}  // namespace bfr::gui
