#include "core/scan/audit.h"

#include <algorithm>
#include <set>
#include <string>

namespace bfr::scan {

const char* ToString(AuditSeverity severity) {
    switch (severity) {
        case AuditSeverity::Info: return "info";
        case AuditSeverity::Notice: return "notice";
        case AuditSeverity::Warning: return "warning";
    }
    return "info";
}

namespace {

void add(std::vector<AuditFinding>* out, AuditSeverity s, const char* code, std::string text) {
    out->push_back({s, code, std::move(text)});
}

}  // namespace

std::vector<AuditFinding> audit_scan(const ScanResult& scan) {
    std::vector<AuditFinding> out;
    const auto& sel = scan.superblocks;

    // Superblock copies.
    for (const auto& copy : sel.copies) {
        if (!copy.valid) {
            add(&out, AuditSeverity::Notice, "superblock_rejected",
                "copy at " + std::to_string(copy.offset) + " rejected: " + metadata::reason_name(copy.reason) +
                    (copy.detail.empty() ? "" : " (" + copy.detail + ")"));
        }
    }
    for (std::uint64_t off : sel.stale_offsets) {
        add(&out, AuditSeverity::Warning, "superblock_stale",
            "copy at " + std::to_string(off) + " has an older generation than the selected copy");
    }
    for (std::uint64_t off : sel.conflicting_offsets) {
        add(&out, AuditSeverity::Warning, "superblock_fsid",
            "copy at " + std::to_string(off) + " carries a different fsid");
    }
    if (!sel.has_selection) return out;

    const auto& sb = sel.selected;

    // Backup roots: the superblock keeps up to four older root pointers.
    std::uint64_t newest = 0, oldest = 0;
    bool first = true;
    for (const auto& b : sb.backup_roots) {
        if (b.tree_root_gen > sb.generation) {
            add(&out, AuditSeverity::Warning, "backup_root_ahead",
                "backup root at generation " + std::to_string(b.tree_root_gen) +
                    " is newer than the superblock generation " + std::to_string(sb.generation));
        }
        if (first) { newest = oldest = b.tree_root_gen; first = false; }
        newest = std::max(newest, b.tree_root_gen);
        oldest = std::min(oldest, b.tree_root_gen);
    }
    if (sb.backup_roots.empty()) {
        add(&out, AuditSeverity::Info, "backup_roots_none", "the superblock holds no backup roots");
    } else {
        add(&out, AuditSeverity::Info, "backup_roots",
            std::to_string(sb.backup_roots.size()) + " backup roots, generations " + std::to_string(oldest) + ".." +
                std::to_string(newest) + "; superblock generation " + std::to_string(sb.generation));
        if (sb.generation > newest && sb.generation - newest > 4) {
            add(&out, AuditSeverity::Notice, "backup_roots_old",
                "newest backup root is " + std::to_string(sb.generation - newest) +
                    " generations behind the superblock; older states may already be overwritten");
        }
        std::set<std::uint64_t> gens;
        for (const auto& b : sb.backup_roots) {
            if (!gens.insert(b.tree_root_gen).second) {
                add(&out, AuditSeverity::Notice, "backup_root_duplicate",
                    "two backup slots share generation " + std::to_string(b.tree_root_gen));
            }
        }
    }

    // Root tree states.
    for (const auto& state : scan.roots.states) {
        using S = metadata::RootStatus;
        const std::string id = std::to_string(state.root_id);
        if (state.status == S::Conflict)
            add(&out, AuditSeverity::Warning, "root_conflict", "tree " + id + " has two different roots at its newest generation");
        else if (state.status == S::Orphan)
            add(&out, AuditSeverity::Notice, "root_orphan", "tree " + id + " is unreferenced and nothing is being dropped");
        else if (state.status == S::DropInProgress)
            add(&out, AuditSeverity::Notice, "root_drop", "tree " + id + " was being deleted (drop in progress)");
        else if (state.status == S::Unresolved)
            add(&out, AuditSeverity::Warning, "root_unresolved", "tree " + id + " has no usable root position");
    }
    for (const auto& r : scan.roots.rejected) add(&out, AuditSeverity::Warning, "root_item_rejected", r);
    for (const auto& d : scan.roots.damaged_nodes) add(&out, AuditSeverity::Warning, "root_node_damaged", d);

    if (scan.files_enumerated && scan.files.orphan_inodes > 0) {
        add(&out, AuditSeverity::Notice, "orphan_inodes",
            std::to_string(scan.files.orphan_inodes) +
                " inode(s) with no links (deleted, awaiting cleanup) in tree " + std::to_string(scan.files_root_id));
    }
    for (const auto& f : scan.findings) add(&out, AuditSeverity::Warning, "scan_finding", f.kind + " " + f.path + ": " + f.detail);
    for (const auto& w : scan.warnings) add(&out, AuditSeverity::Notice, "scan_warning", w);

    if (out.empty() || std::none_of(out.begin(), out.end(), [](const AuditFinding& f) { return f.severity != AuditSeverity::Info; })) {
        add(&out, AuditSeverity::Info, "clean", "no inconsistencies found in superblocks, backup roots or the root tree");
    }
    return out;
}

}  // namespace bfr::scan
