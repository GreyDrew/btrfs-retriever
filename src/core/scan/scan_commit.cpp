#include "core/scan/scan_commit.h"

#include <algorithm>
#include <filesystem>

#include <bfr/digest.hpp>

#include "core/catalog/catalog.h"
#include "core/metadata/root_tree.h"

namespace bfr::scan {
namespace fs = std::filesystem;

bool load_run_manifest(const RunPaths& paths, const CommitInput& input, Manifest* manifest,
                       bool* existed, std::string* error) {
    std::error_code ec;
    *existed = fs::exists(paths.manifest(), ec);
    if (!*existed) return true;
    if (!load_manifest(paths.manifest(), manifest, error)) {
        *error = "manifest: " + *error;
        return false;
    }
    const auto& src = manifest->source;
    const bool different =
        src.size != input.image_size || src.offset != input.window_offset ||
        (src.length != 0 ? src.length : src.size) != input.window_length || src.container != input.container ||
        src.vdi_layer != input.vdi_layer ||
        (!src.sha256.empty() && !input.image_sha256.empty() && src.sha256 != input.image_sha256) ||
        (!src.fingerprint.empty() && !input.image_fingerprint.empty() &&
         src.fingerprint != input.image_fingerprint);
    if (different) {
        *error = "this run directory was built from a different image or partition; use a new directory";
        return false;
    }
    return true;
}

namespace {

void write_catalog(const ScanResult& result, const CommitInput& input, const Manifest& manifest,
                   const RunPaths& paths, const std::string& note, std::string* catalog_error) {
    std::string error;
    catalog::Store store;
    if (!store.open(paths.catalog(), &error)) {
        *catalog_error = error;
        return;
    }
    catalog::Repo repo(store);
    catalog::Transaction transaction(store);
    std::int64_t run_id = 0;
    std::int64_t fs_root_row = 0;
    const std::uint64_t files_root_id =
        result.files_root_id != 0 ? result.files_root_id : input.fs_root_id;
    bool ok = repo.begin_run(manifest.source.path, manifest.source.size, input.started_utc,
                             &run_id, &error);
    for (const auto& state : result.roots.states) {
        if (!ok) break;
        if (state.items.empty()) continue;
        const auto& item = state.items.front();
        catalog::RootRow row;
        row.run_id = run_id;
        row.root_id = state.root_id;
        row.generation = std::max<std::uint64_t>(item.generation, 1);
        row.block_logical = item.bytenr;
        const auto* block = result.blocks.find_logical(item.bytenr);
        row.block_offset = block != nullptr ? block->file_offset : 0;
        row.source = "primary";
        row.state = metadata::ToString(state.status);
        row.created_utc = utc_now();
        std::int64_t row_id = 0;
        ok = repo.insert_root(row, &row_id, &error);
        if (state.root_id == files_root_id) fs_root_row = row_id;
    }
    if (ok && result.files_enumerated && fs_root_row != 0) {
        std::vector<catalog::FileRow> rows;
        rows.reserve(result.files.files.size());
        for (const auto& file : result.files.files) {
            catalog::FileRow row;
            row.root_row = fs_root_row;
            row.path = file.path;
            row.size = file.size;
            row.mode = file.mode;
            row.uid = file.uid;
            row.gid = file.gid;
            row.missing = !file.has_inode;
            rows.push_back(std::move(row));
        }
        ok = repo.insert_files(rows, &error);
    }
    if (ok && !result.findings.empty()) {
        std::vector<catalog::ConflictRow> rows;
        rows.reserve(result.findings.size());
        const std::string now = utc_now();
        for (const auto& finding : result.findings) {
            rows.push_back({run_id, finding.kind, finding.path, finding.detail, now});
        }
        ok = repo.insert_conflicts(rows, &error);
    }
    if (ok) {
        ok = repo.finish_run(run_id, result.complete ? "complete" : "incomplete", utc_now(), note,
                             &error);
    }
    if (ok) ok = transaction.commit(&error);
    if (!ok) *catalog_error = error;
}

}  // namespace

bool commit_scan(const ScanResult& result, const CommitInput& input, const RunPaths& paths,
                 Manifest manifest, bool existed, CommitOutput* out, std::string* error) {
    if (!existed) {
        manifest.tool_version = input.tool_version;
        manifest.created_utc = input.started_utc;
        const std::string identity =
            !input.image_sha256.empty() ? input.image_sha256 : input.image_fingerprint;
        manifest.run_id = sha256_hex(identity + input.image_path + input.started_utc).substr(0, 16);
        manifest.source.path = input.image_path;
        manifest.source.size = input.image_size;
        manifest.source.container = input.container;
        manifest.source.offset = input.window_offset;
        manifest.source.length = input.window_length;
        manifest.source.vdi_parent = input.vdi_parent;
        manifest.source.vdi_layer = input.vdi_layer;
    }
    // A hash or fingerprint computed now fills in one the run did not have yet.
    if (manifest.source.sha256.empty()) manifest.source.sha256 = input.image_sha256;
    if (manifest.source.fingerprint.empty()) manifest.source.fingerprint = input.image_fingerprint;

    constexpr std::uint64_t kScanEvidence = 1;
    std::uint64_t added = 0;
    for (const auto& file : result.files.files) {
        if (manifest.find(file.path) != nullptr) continue;
        const Status status = file.conflict    ? Status::kConflict
                              : file.has_inode ? Status::kPartial
                                               : Status::kUnknown;
        if (status == Status::kUnknown) {
            Entry entry;
            entry.relative_path = file.path;
            entry.status = status;
            entry.size = file.size;
            manifest.entries.emplace(file.path, entry);
        } else if (manifest.record_status(file.path, status, kScanEvidence)) {
            manifest.find(file.path)->size = file.size;
        }
        ++added;
    }
    if (!existed) manifest.phase = "scanned";

    const std::uint64_t files_root_id =
        result.files_root_id != 0 ? result.files_root_id : input.fs_root_id;
    const std::string note = "scan root=" + std::to_string(files_root_id) +
                             " files=" + std::to_string(result.files.files.size()) +
                             " complete=" + (result.complete ? "yes" : "no");
    if (!commit_manifest(&manifest, paths, note, error)) return false;
    if (!result.blocks.save(paths.blocks_dir() + "/" + manifest.index_revision + ".idx", error)) {
        *error = "block index: " + *error;
        return false;
    }

    out->catalog_error.clear();
    write_catalog(result, input, manifest, paths, note, &out->catalog_error);
    out->added = added;
    out->manifest = std::move(manifest);
    return true;
}

}  // namespace bfr::scan
