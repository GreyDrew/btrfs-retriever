// Recovery engine: backup roots, old-root walk, stale-leaf sweep, checksums,
// compression, tiers, extraction and the record file.
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <map>

#include "core/image/image.h"
#include "core/metadata/chunk_tree.h"
#include "core/metadata/root_tree.h"
#include "core/metadata/superblock.h"
#include "core/recover/confidence.h"
#include "core/recover/extent.h"
#include "core/recover/filter.h"
#include "core/recover/recover.h"
#include "core/recover/recovery_record.h"
#include "support/recovery_image.h"

namespace fs = std::filesystem;
using namespace bfr;
using bfr::testing::Bytes;
using bfr::testing::RecoveryImage;

static int failures = 0;
static inline int bfr_getpid() {
#ifdef _WIN32
    return _getpid();
#else
    return ::getpid();
#endif
}
static void check(bool ok, const std::string& what) {
    if (!ok) { std::printf("FAIL: %s\n", what.c_str()); ++failures; }
}

struct Session {
    fs::path file;
    image::Image img;
    metadata::Selection sel;
    metadata::ChunkTreeResult chunks;
    explicit Session(RecoveryImage& ri, const std::string& tag) {
        file = fs::temp_directory_path() / ("bfr_rec_" + tag + "_" + std::to_string(bfr_getpid()));
        ri.write_to(file.string());
        std::string err;
        check(image::Image::open_readonly(file.string(), img, err) == image::OpenError::None, "open " + tag);
        sel = metadata::scan_superblocks(img);
        check(sel.has_selection, "superblock " + tag);
        check(metadata::read_chunk_tree(img, sel.selected, chunks, err), "chunk tree " + tag + " " + err);
    }
    ~Session() { std::error_code ec; fs::remove(file, ec); }
};

static std::map<std::string, const recover::Candidate*> by_path(const recover::Recoverer& r) {
    std::map<std::string, const recover::Candidate*> m;
    for (const auto& c : r.candidates()) m[c.path] = &c;
    return m;
}

static Bytes read_file(const fs::path& p) {
    std::ifstream in(p, std::ios::binary);
    return Bytes((std::istreambuf_iterator<char>(in)), {});
}

int main() {
    // ---- confidence rules ------------------------------------------------------------
    {
        using namespace recover;
        Evidence e;
        e.extents_total = 1; e.sectors_total = e.sectors_matched = 2;
        check(assign_tier(e, data_state(e, 8192)) == Tier::T1, "old root + checksums = T1");
        e.sectors_matched = 0; e.sectors_no_csum = 2;
        check(assign_tier(e, data_state(e, 8192)) == Tier::T2, "old root, no checksums = T2");
        e.source = MetaSource::StaleLeaves; e.sectors_matched = 2; e.sectors_no_csum = 0;
        check(assign_tier(e, data_state(e, 8192)) == Tier::T2, "stale + checksums = T2");
        e.sectors_matched = 0; e.sectors_no_csum = 2;
        check(assign_tier(e, data_state(e, 8192)) == Tier::T3, "stale, no checksums = T3");
        e.sectors_no_csum = 0; e.sectors_matched = 2; e.inode_present = false;
        check(assign_tier(e, data_state(e, 8192)) == Tier::T3, "no inode caps at T3");
        e.inode_present = true; e.sectors_mismatched = 1; e.sectors_matched = 1;
        check(assign_tier(e, data_state(e, 8192)) == Tier::T4, "a mismatch = T4");
        e.sectors_mismatched = 2; e.sectors_matched = 0;
        check(assign_tier(e, data_state(e, 0)) == Tier::T5, "all mismatched = T5");
        Tier t;
        check(parse_tier("T3", &t) && t == Tier::T3 && parse_tier("4", &t) && t == Tier::T4 && !parse_tier("T9", &t) && !parse_tier("", &t), "parse_tier");
    }

    // ---- extent decoding ---------------------------------------------------------------
    {
        recover::FileExtent e;
        std::string why;
        Bytes short_item(10, 0);
        check(!recover::decode_file_extent(0, short_item.data(), short_item.size(), &e, &why), "short extent rejected");
        Bytes enc(53, 0);
        enc[16] = 0; enc[17] = 1;  // encryption set
        enc[20] = 1;
        check(!recover::decode_file_extent(0, enc.data(), enc.size(), &e, &why), "encrypted extent rejected");
        Bytes bad_type(53, 0);
        bad_type[20] = 9;
        check(!recover::decode_file_extent(0, bad_type.data(), bad_type.size(), &e, &why), "unknown extent type rejected");
        check(recover::compression_supported(0), "no compression supported");
#ifdef BFR_HAVE_ZLIB
        check(recover::compression_supported(1), "zlib supported in this build");
#endif
    }

    // ---- superblock backup roots ----------------------------------------------------------
    {
        RecoveryImage ri;
        Session s(ri, "backup");
        const auto& br = s.sel.selected.backup_roots;
        check(br.size() == 2, "two backup roots parsed");
        check(br.size() == 2 && br[0].tree_root_gen == 17 && br[1].tree_root_gen == 15, "backup roots newest first");
        check(br.size() == 2 && br[1].tree_root == RecoveryImage::meta(3) && br[1].fs_root == RecoveryImage::meta(4), "backup root addresses");
    }

    // ---- snapshots as a source ------------------------------------------------------------------
    {
        bfr::testing::RecoveryImageOptions opt;
        opt.subvolume_layout = true;
        opt.snapshot_tree = true;
        RecoveryImage ri(opt);
        auto find_snap = [&](bool snapshots, std::vector<recover::Candidate>* out, const std::string& tag) {
            Session s(ri, tag);
            recover::RecoverOptions o;
            o.fs_root_id = 256;
            o.include_snapshots = snapshots;
            recover::Recoverer r(s.img, s.chunks.map, s.sel.selected, o);
            std::string e;
            check(r.find(&e), tag + ": find " + e);
            check(r.analyze(&e), tag + ": analyze " + e);
            *out = r.candidates();
        };
        std::vector<recover::Candidate> without, with;
        find_snap(false, &without, "snap_off");
        find_snap(true, &with, "snap_on");
        const auto has = [](const std::vector<recover::Candidate>& v) {
            return std::any_of(v.begin(), v.end(), [](const recover::Candidate& c) { return c.path == "snap.txt"; });
        };
        check(!has(without), "snapshots off: snap.txt is not reported");
        check(has(with), "snapshots on: snap.txt is found in the snapshot tree");
        for (const auto& c : with) {
            if (c.path != "snap.txt") continue;
            check(c.kind == recover::Kind::Deleted, "snap.txt is classed as deleted");
            check(c.origin == "snapshot 257" && c.notes.find("from snapshot 257") != std::string::npos,
                  "snap.txt names its snapshot");
            check(c.tier <= recover::Tier::T2, "snap.txt from a complete tree is rated T1 or T2: " + c.notes);
        }
    }

    // ---- subvolume names from ROOT_BACKREF -------------------------------------------------
    {
        RecoveryImage plain;
        Session ps(plain, "names_plain");
        metadata::RootTreeResult plain_roots;
        std::string err;
        check(metadata::read_root_tree(ps.img, ps.chunks.map, ps.sel.selected, plain_roots, err), "root tree (plain) " + err);
        check(plain_roots.names.empty() && plain_roots.name_of(256) == nullptr, "no names invented when no backref exists");

        bfr::testing::RecoveryImageOptions opt;
        opt.subvolume_layout = true;
        RecoveryImage ri(opt);
        Session s(ri, "names");
        metadata::RootTreeResult roots;
        check(metadata::read_root_tree(s.img, s.chunks.map, s.sel.selected, roots, err), "root tree " + err);
        const auto* named = roots.name_of(256);
        check(named != nullptr && named->name == "@" && named->parent_id == 5, "subvolume 256 is named @ inside tree 5");
        check(roots.name_of(5) == nullptr, "tree 5 has no backref name");
    }

    // ---- old roots only (no sweep) -----------------------------------------------------------
    {
        RecoveryImage ri;
        Session s(ri, "old");
        recover::RecoverOptions o;
        recover::Recoverer r(s.img, s.chunks.map, s.sel.selected, o);
        std::string err;
        check(r.find(&err), "find: " + err);
        check(r.analyze(&err), "analyze: " + err);
        auto m = by_path(r);
        check(m.count("keep.txt") == 0, "a file identical to the live one is not a candidate");
        check(m.count("gone.txt") == 1, "gone.txt found through the backup root");
        if (m.count("gone.txt")) {
            const auto& c = *m["gone.txt"];
            check(c.kind == recover::Kind::Deleted, "gone.txt is deleted");
            check(c.links.size() == 1 && c.links[0] == "gone-link.txt", "gone.txt lists its hard link");
            check(c.notes.find("also linked as gone-link.txt") != std::string::npos, "the notes mention the hard link");
            check(c.mtime == 1700000000 && c.ctime == 1700000000, "gone.txt carries its inode times");
            check(recover::format_utc(1700000000) == "2023-11-14T22:13:20Z", "times format as UTC");
            check(recover::format_utc(0) == "-" && recover::format_utc(951782400) == "2000-02-29T00:00:00Z",
                  "unknown time is '-' and a leap day formats correctly");
            check(c.tier == recover::Tier::T1, std::string("gone.txt is T1, got ") + recover::tier_name(c.tier) + " " + c.notes);
            check(c.size == 8192 && c.inode == 258 && c.has_inode, "gone.txt metadata");
            check(c.evidence.sectors_matched == 2, "gone.txt sectors matched");
        }
#ifdef BFR_HAVE_ZLIB
        check(m.count("comp.txt") == 1 && m["comp.txt"]->tier == recover::Tier::T1, "comp.txt (zlib) is T1");
#endif
        check(m.count("reused.bin") == 1 && m["reused.bin"]->tier == recover::Tier::T4 && m["reused.bin"]->evidence.data_reused,
              "reused.bin overlaps live data -> T4");
        check(m.count("stale.bin") == 0 && m.count("inline.txt") == 0, "stale-only files need the sweep");
        bool saw_unreadable = false;
        for (const auto& src : r.sources()) if (src.kind == "backup_root" && src.generation == 17 && !src.complete && src.damaged_nodes > 0) saw_unreadable = true;
        check(saw_unreadable, "the overwritten backup root is reported, not hidden");
        check(!r.complete(), "an unreadable backup root makes the run incomplete");

        // extraction
        const fs::path out = fs::temp_directory_path() / ("bfr_rec_out_" + std::to_string(bfr_getpid()));
        fs::remove_all(out);
        if (m.count("gone.txt")) {
            const auto res = r.extract(*m["gone.txt"], (out / "gone.txt").string(), false);
            check(res.status == recover::ExtractStatus::Written && res.bytes_written == 8192, "gone.txt written");
            check(read_file(out / "gone.txt") == RecoveryImage::gone_data(), "gone.txt content is exact");
            check(r.extract(*m["gone.txt"], (out / "gone.txt").string(), false).status == recover::ExtractStatus::SkippedExists,
                  "existing output is not overwritten");
            check(r.extract(*m["gone.txt"], (out / "gone.txt").string(), true).status == recover::ExtractStatus::Written,
                  "overwrite when allowed");
        }
#ifdef BFR_HAVE_ZLIB
        if (m.count("comp.txt")) {
            const auto res = r.extract(*m["comp.txt"], (out / "comp.txt").string(), false);
            check(res.status == recover::ExtractStatus::Written, "comp.txt written");
            check(read_file(out / "comp.txt") == RecoveryImage::comp_plain(), "comp.txt decompressed exactly");
        }
#endif
        check(!fs::exists(out / "gone.txt.partial"), "no partial files left behind");
        fs::remove_all(out);
    }

    // ---- sweep for stale leaves -----------------------------------------------------------------
    {
        RecoveryImage ri;
        Session s(ri, "sweep");
        recover::RecoverOptions o;
        o.find_deleted = true;
        recover::Recoverer r(s.img, s.chunks.map, s.sel.selected, o);
        std::string err;
        check(r.find(&err) && r.analyze(&err), "sweep find/analyze: " + err);
        check(r.sweep().ran && r.sweep().valid_leaves >= 8, "sweep saw the valid leaves");
        check(r.sweep().blocks_examined >= 9 && r.sweep().valid_blocks < r.sweep().blocks_examined, "garbage block rejected by the sweep");
        auto m = by_path(r);
        check(m.count("stale.bin") == 1, "stale.bin recovered from a stale leaf");
        if (m.count("stale.bin")) {
            const auto& c = *m["stale.bin"];
            check(c.evidence.source == recover::MetaSource::StaleLeaves, "stale.bin source");
            check(c.tier == recover::Tier::T2, std::string("stale.bin is T2, got ") + recover::tier_name(c.tier) + " " + c.notes);
            check(c.evidence.sectors_matched == 2, "stale.bin verified by the stale csum leaf");
        }
        check(m.count("inline.txt") == 1, "inline.txt recovered");
        if (m.count("inline.txt")) {
            const auto& c = *m["inline.txt"];
            check(!c.has_inode && c.evidence.size_inferred && c.size == 12, "inline.txt: no inode, size inferred");
            check(c.tier == recover::Tier::T3, std::string("inline.txt is T3, got ") + recover::tier_name(c.tier));
            const fs::path out = fs::temp_directory_path() / ("bfr_rec_inl_" + std::to_string(bfr_getpid()));
            fs::remove_all(out);
            check(r.extract(c, (out / "inline.txt").string(), false).status == recover::ExtractStatus::Written, "inline.txt written");
            const Bytes got = read_file(out / "inline.txt");
            check(std::string(got.begin(), got.end()) == RecoveryImage::inline_text(), "inline.txt content");
            fs::remove_all(out);
        }
        check(m.count("keep.txt") == 0, "live file is not reported even though the sweep saw its leaves");

        // budget
        recover::RecoverOptions o2 = o;
        o2.max_scan_bytes = 2 * RecoveryImage::kNode;
        recover::Recoverer r2(s.img, s.chunks.map, s.sel.selected, o2);
        check(r2.find(&err), "budgeted find");
        check(r2.sweep().truncated && r2.sweep().blocks_examined == 2 && !r2.complete(), "sweep budget stops and is reported");
    }

    // ---- damaged data: checksum mismatch ------------------------------------------------------------
    {
        RecoveryImage ri;
        ri.flip_data_byte(RecoveryImage::kData + 4096 + 100);  // inside gone.txt's first sector
        Session s(ri, "bitrot");
        recover::Recoverer r(s.img, s.chunks.map, s.sel.selected, {});
        std::string err;
        check(r.find(&err) && r.analyze(&err), "bitrot analyze");
        auto m = by_path(r);
        check(m.count("gone.txt") == 1 && m["gone.txt"]->evidence.sectors_mismatched == 1 && m["gone.txt"]->tier == recover::Tier::T4,
              "one bad sector -> T4, reported as mismatched");
    }

    // ---- damaged old root: partial walk -----------------------------------------------------------------
    {
        RecoveryImage ri;
        ri.flip_meta_byte(4, 5000);  // old fs leaf now fails its checksum
        Session s(ri, "oldleaf");
        recover::Recoverer r(s.img, s.chunks.map, s.sel.selected, {});
        std::string err;
        check(r.find(&err), "find with a damaged old fs tree");
        check(by_path(r).count("gone.txt") == 0, "nothing is invented from a damaged tree");
        bool reported = false;
        for (const auto& src : r.sources()) if (src.kind == "backup_root" && src.generation == 15 && (!src.ok || !src.complete)) reported = true;
        check(reported, "damaged backup root reported");
    }

    // ---- generation selection -------------------------------------------------------------------------------
    {
        RecoveryImage ri;
        Session s(ri, "gen");
        recover::RecoverOptions o;
        o.only_generation = 15;
        recover::Recoverer r(s.img, s.chunks.map, s.sel.selected, o);
        std::string err;
        check(r.find(&err), "only generation 15");
        int backups = 0;
        for (const auto& src : r.sources()) if (src.kind == "backup_root") ++backups;
        check(backups == 1, "exactly one backup root examined");
        recover::RecoverOptions bad;
        bad.only_generation = 99;
        recover::Recoverer r2(s.img, s.chunks.map, s.sel.selected, bad);
        check(!r2.find(&err) && err.find("99") != std::string::npos && err.find("15") != std::string::npos, "unknown generation names the available ones");
    }

    // ---- record file ------------------------------------------------------------------------------------------
    {
        recover::RecoveryRecord rec;
        rec.run_id = "abc";
        rec.created_utc = "2026-01-01T00:00:00Z";
        rec.options = "find_deleted=1";
        recover::RecordRow row;
        row.path = "we\tird\nname";
        row.kind = "deleted"; row.tier = "T2"; row.source = "old_root"; row.generation = 15; row.inode = 9;
        row.size = 3; row.data_state = "verified"; row.bytes_readable = 3; row.output = "recovered/T2/x"; row.notes = "n\tote";
        rec.rows.push_back(row);
        const fs::path p = fs::temp_directory_path() / ("bfr_rec_rec_" + std::to_string(bfr_getpid()));
        std::string err;
        check(recover::save_record(rec, p.string(), &err), "save record");
        recover::RecoveryRecord back;
        check(recover::load_record(p.string(), &back, &err), "load record: " + err);
        check(back.rows.size() == 1 && back.rows[0].path == row.path && back.rows[0].notes == row.notes && back.run_id == "abc", "record round trip");
        { std::ofstream(p, std::ios::app) << "garbage line\n"; }
        check(!recover::load_record(p.string(), &back, &err), "unknown line rejected");
        fs::remove(p);

        recover::Candidate c;
        c.path = "a/b:c?/d.";
        check(recover::output_relative_path(c) == "a/b_c_/d", "output path sanitised");
    }

    // A file truncated to 0 bytes, an extended attribute and a symbolic link, all in stale leaves.
    {
        RecoveryImage::Options opt;
        opt.truncated_file = true;
        RecoveryImage ri(opt);
        Session s(ri, "trunc");
        recover::RecoverOptions o;
        o.find_deleted = true;
        recover::Recoverer r(s.img, s.chunks.map, s.sel.selected, o);
        std::string err;
        check(r.find(&err) && r.analyze(&err), "truncated: find/analyze: " + err);
        const recover::Candidate* empty = nullptr;
        const recover::Candidate* earlier = nullptr;
        const recover::Candidate* link = nullptr;
        for (const auto& c : r.candidates()) {
            if (c.path == "shred.bin") (c.size == 0 ? empty : earlier) = &c;
            if (c.path == "link") link = &c;
        }
        check(empty != nullptr, "the 0-byte version is still reported");
        check(earlier != nullptr, "an earlier version with content is found");
        if (earlier != nullptr) {
            check(earlier->size == 8192 && earlier->evidence.earlier_version && earlier->generation == 13,
                  "earlier version: size 8192 from generation 13: " + earlier->notes);
            check(earlier->state == recover::DataState::Verified, "earlier version is verified by its checksums");
            check(earlier->tier == recover::Tier::T3, std::string("earlier version is capped at T3, got ") + recover::tier_name(earlier->tier));
            check(earlier->mtime == 1700000100, "earlier version keeps its own modified time");
            check(earlier->xattrs.size() == 1 && earlier->xattrs[0].first == "user.note" && earlier->xattrs[0].second == "kept",
                  "xattr read");
            const fs::path out = fs::temp_directory_path() / ("bfr_rec_trunc_" + std::to_string(bfr_getpid()));
            fs::remove_all(out);
            check(r.extract(*earlier, (out / "shred.bin").string(), false).status == recover::ExtractStatus::Written,
                  "earlier version written");
            check(read_file(out / "shred.bin") == RecoveryImage::shred_data(), "earlier version has the original bytes");
            fs::remove_all(out);
        }
        check(link != nullptr, "symlink found");
        if (link != nullptr) {
            check(link->is_symlink && link->symlink_target == "target", "symlink target read: " + link->symlink_target);
            const fs::path out = fs::temp_directory_path() / ("bfr_rec_link_" + std::to_string(bfr_getpid()));
            fs::remove_all(out);
            check(r.extract(*link, (out / "link.symlink").string(), false).status == recover::ExtractStatus::Written, "symlink written");
            check(!fs::is_symlink(out / "link.symlink") && read_file(out / "link.symlink") == Bytes({'t', 'a', 'r', 'g', 'e', 't', '\n'}),
                  "a symlink is written as a text file, never as a link");
            fs::remove_all(out);
        }
    }

    // Path filters.
    {
        using recover::path_matches;
        check(path_matches("usr", "usr/bin/ls"), "a directory prefix matches below it");
        check(path_matches("/usr/", "usr/bin/ls"), "leading and trailing slashes are ignored");
        check(!path_matches("us", "usr/bin/ls"), "a prefix must end at a path separator");
        check(path_matches("usr/bin/ls", "usr/bin/ls"), "an exact path matches");
        check(path_matches("*.txt", "a/b/c.txt"), "* crosses directories");
        check(!path_matches("*.txt", "a/b/c.txt.bak"), "wildcard must match the whole path");
        check(path_matches("a/?/c", "a/b/c"), "? matches one character");
        check(!path_matches("a/?/c", "a/bb/c"), "? does not match two");

        recover::CandidateFilter f;
        check(recover::filter_keeps(f, "x", "deleted") && !recover::filter_keeps(f, "x", "previous_version"),
              "default keeps deleted only");
        f.previous = true;
        f.include = {"home"};
        f.exclude = {"home/*/.cache"};
        check(recover::filter_keeps(f, "home/a/doc.txt", "previous_version"), "include + kind");
        check(!recover::filter_keeps(f, "etc/passwd", "deleted"), "outside the include list");
        check(!recover::filter_keeps(f, "home/a/.cache", "deleted"), "exclude wins over include");
        recover::CandidateFilter parsed;
        check(recover::parse_kind_filter("all", &parsed) && parsed.deleted && parsed.previous, "parse kind all");
        check(!recover::parse_kind_filter("old", &parsed), "reject unknown kind");
    }

    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::puts("test_recovery ok");
}
