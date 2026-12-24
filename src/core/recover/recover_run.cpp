#include "core/recover/recover_run.h"

#include "core/image/source.h"

#include <filesystem>
#include <fstream>
#include <set>

#include <bfr/manifest.hpp>
#include <bfr/run.hpp>

#include "core/image/image.h"
#include "core/scan/root_resolve.h"
#include "core/scan/scan.h"
#include "lib/escape.hpp"

namespace bfr::recover {
namespace fs = std::filesystem;

namespace {
std::string hex(const std::string& bytes) {
    static const char* k = "0123456789abcdef";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (unsigned char ch : bytes) {
        out += k[ch >> 4];
        out += k[ch & 15];
    }
    return out;
}
}  // namespace

bool load_run_record(const std::string& run_directory, RecoveryRecord* record, std::string* error) {
    return load_record(run_directory + "/recovery.txt", record, error);
}

RunRecoverResult run_recover(const RunRecoverRequest& req) {
    RunRecoverResult out;
    auto stage = [&](const std::string& text) { if (req.stage) req.stage(text); };
    auto cancelled = [&]() { return req.cancelled && req.cancelled(); };
    auto fail = [&](RunRecoverOutcome outcome, std::string text) {
        out.outcome = outcome;
        out.error = std::move(text);
        return out;
    };

    const RunPaths paths(req.run_directory);
    Manifest manifest;
    std::string error;
    if (!load_manifest(paths.manifest(), &manifest, &error)) return fail(RunRecoverOutcome::BadRun, "manifest: " + error);

    image::Image image;
    image::OpenOptions reopen_options;
    reopen_options.parent = manifest.source.vdi_parent;
    reopen_options.layer = manifest.source.vdi_layer;
    const image::OpenError opened = image::reopen_recorded(manifest.source.path, manifest.source.size,
                                                           manifest.source.offset, manifest.source.length,
                                                           image, error, reopen_options);
    if (opened != image::OpenError::None) return fail(RunRecoverOutcome::ImageProblem, error);

    scan::ScanOptions scan_options;
    scan_options.enumerate_files = false;
    scan_options.build_block_inventory = false;
    scan_options.fs_root_id = req.options.fs_root_id;
    scan_options.superblock_offsets = req.superblock_offsets;
    const scan::ScanResult base = scan::scan_image(image, scan_options);
    if (base.outcome != scan::ScanOutcome::Ok) {
        out.unsupported = base.unsupported;
        return fail(base.outcome == scan::ScanOutcome::Unsupported ? RunRecoverOutcome::Unsupported
                                                                   : RunRecoverOutcome::ImageProblem,
                    base.error);
    }

    RecoverOptions options = req.options;
    {
        scan::ResolvedRoot resolved = scan::resolve_fs_root(image, base.chunks.map, base.superblocks.selected,
                                                            base.roots, options.fs_root_id);
        options.fs_root_id = resolved.root_id;
        for (std::string& warning : resolved.warnings) out.warnings.push_back(std::move(warning));
    }
    out.root_id = options.fs_root_id;

    Recoverer recoverer(image, base.chunks.map, base.superblocks.selected, options);
    stage(req.options.find_deleted ? "looking for older roots and sweeping metadata ..." : "looking for older roots ...");
    if (!recoverer.find(&error)) return fail(RunRecoverOutcome::NoSuchRoot, error);
    if (cancelled()) return fail(RunRecoverOutcome::Cancelled, "cancelled");
    out.filtered_out = recoverer.apply_filter(req.filter);
    stage("reading file data to rate it ...");
    if (!recoverer.analyze(&error)) return fail(RunRecoverOutcome::Internal, error);

    out.sources = recoverer.sources();
    out.sweep = recoverer.sweep();
    for (const std::string& warning : recoverer.warnings()) out.warnings.push_back(warning);
    out.candidates = recoverer.candidates();

    out.output_directory = req.output_directory.empty() ? paths.root + "/recovered" : req.output_directory;
    out.record.run_id = manifest.run_id;
    out.record.created_utc = utc_now();
    out.record.options = std::string("root=") + std::to_string(options.fs_root_id) +
                         " find_deleted=" + (req.options.find_deleted ? "1" : "0") +
                         " snapshots=" + (req.options.include_snapshots ? "1" : "0") +
                         " generations=" + (req.options.only_generation ? std::to_string(*req.options.only_generation)
                                            : req.options.all_generations ? "all" : "newest") +
                         " min_confidence=" + tier_name(req.min_tier) + " " + describe(req.filter);

    std::set<std::string> used;
    std::string xattr_lines;
    for (const Candidate& c : out.candidates) {
        if (cancelled()) return fail(RunRecoverOutcome::Cancelled, "cancelled");
        std::string output;
        if (req.extract && c.tier <= req.min_tier) {
            const std::string rel = std::string(tier_name(c.tier)) + "/" + output_relative_path(c) + (c.is_symlink ? ".symlink" : "");
            std::string name = rel;
            if (!used.insert(name).second) {
                name = rel + ".g" + std::to_string(c.generation);
                if (!used.insert(name).second) {
                    name = rel + ".i" + std::to_string(c.inode) + "." + std::to_string(used.size());
                    used.insert(name);
                }
            }
            const std::string dest = out.output_directory + "/" + name;
            stage("extracting " + c.path);
            const ExtractOutcome result = recoverer.extract(c, dest, req.allow_overwrite);
            if (result.status == ExtractStatus::Written) {
                ++out.written;
                std::error_code ec;
                const fs::path relative = fs::relative(dest, paths.root, ec);
                output = ec ? dest : relative.generic_string();
            } else if (result.status == ExtractStatus::SkippedExists) {
                ++out.skipped;
                out.problems.push_back("skipped (exists): " + dest);
            } else {
                ++out.failed;
                out.problems.push_back("failed: " + c.path + ": " + result.detail);
            }
        }
        out.record.rows.push_back(make_row(c, output));
        if (!output.empty() && !c.xattrs.empty()) {
            for (const auto& attr : c.xattrs) xattr_lines += bfr::detail::escape(output) + '\t' + bfr::detail::escape(attr.first) + '\t' + hex(attr.second) + '\n';
        }
    }
    if (req.write_record && !xattr_lines.empty()) {
        std::ofstream xf(paths.root + "/recovery_xattrs.txt", std::ios::binary | std::ios::trunc);
        xf << "# output\tattribute\tvalue (hex). Recorded, not applied to the recovered files.\n" << xattr_lines;
        if (!xf) out.warnings.push_back("could not write recovery_xattrs.txt");
    }

    if (req.write_record && !save_record(out.record, paths.root + "/recovery.txt", &error)) {
        return fail(RunRecoverOutcome::Internal, error);
    }
    out.complete = recoverer.complete() && out.failed == 0;
    return out;
}

}  // namespace bfr::recover
