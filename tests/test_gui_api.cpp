// GuiApi and JobRunner without Qt: scan, recover, load, and the runner's
// callbacks (including one that calls back into the runner).
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>
#include <variant>

#include <bfr/gui_api.hpp>
#include <bfr/job_runner.hpp>

#include "support/disk_wrap.h"
#include "support/recovery_image.h"
#include "support/synthetic_image.h"

namespace fs = std::filesystem;
using namespace bfr::gui;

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

int main() {
    const fs::path base = fs::temp_directory_path() / ("bfr_gui_" + std::to_string(bfr_getpid()));
    fs::remove_all(base);
    fs::create_directories(base);

    bfr::testing::SyntheticImage basic;
    bfr::testing::RecoveryImage recovery;
    basic.write_to((base / "basic.img").string());
    recovery.write_to((base / "rec.img").string());

    {
        GuiApi api;
        check(!is_success(api.open_image((base / "missing.img").string())), "open of a missing image fails");
        check(is_success(api.open_image((base / "basic.img").string())), "open basic image");
        auto scanned = api.scan_image((base / "run1").string(), nullptr, nullptr);
        check(is_success(scanned) && get_value(scanned).files_indexed >= 3, "scan through the API indexes files");
        check(fs::exists(base / "run1/manifest.txt") && fs::exists(base / "run1/catalog.sqlite"), "scan wrote the run directory");
        auto again = api.scan_image((base / "run1").string(), nullptr, nullptr);
        check(is_success(again), "re-scan of the same image succeeds");
        auto loaded = api.load_scan((base / "run1").string());
        check(is_success(loaded), "load_scan");
        check(!is_success(api.scan_image("", nullptr, nullptr)), "empty run directory refused");
        api.close_image();
        check(!is_success(api.scan_image((base / "run2").string(), nullptr, nullptr)), "scan without an open image refused");
    }

    {
        GuiApi api;
        check(is_success(api.open_image((base / "rec.img").string())), "open recovery image");
        check(is_success(api.scan_image((base / "rrun").string(), nullptr, nullptr)), "scan recovery image");

        RecoverRequest bad;
        bad.run_directory = (base / "rrun").string();
        bad.min_confidence = "T9";
        check(!is_success(api.recover_deleted(bad, nullptr, nullptr)), "bad tier refused");

        RecoverRequest req;
        req.run_directory = (base / "rrun").string();
        req.all_generations = true;
        req.find_deleted = true;
        int stages = 0;
        auto progress = [&](uint64_t, uint64_t, const std::string&, bool&) { ++stages; };
        auto result = api.recover_deleted(req, progress, nullptr);
        check(is_success(result), "recover_deleted succeeds");
        if (is_success(result)) {
            const RecoverySummary& s = get_value(result);
            check(s.tier_counts[0] >= 1, "at least one T1 file");
            check(s.extracted >= 2, "gone.txt and stale.bin extracted");
            check(!s.complete, "an unreadable backup root makes the result incomplete");
            check(!s.sources.empty() && !s.warnings.empty(), "sources and warnings reported");
        }
        check(stages > 0, "progress callback was called");
        check(fs::exists(base / "rrun/recovered/T1/gone.txt"), "gone.txt on disk");
        auto reread = api.load_recovery((base / "rrun").string());
        check(is_success(reread) && get_value(reread).files.size() >= 3, "load_recovery");
        check(!is_success(api.load_recovery((base / "nowhere").string())), "load_recovery of nothing fails");

        // mtime survives into the summary (gone.txt carries a fixed inode time).
        bool any_mtime = false;
        if (is_success(reread)) for (const auto& f : get_value(reread).files) any_mtime = any_mtime || f.mtime != 0;
        check(any_mtime, "a recovered file carries its inode time");

        // audit, seal and compare
        auto audit = api.audit_image();
        check(is_success(audit) && !get_value(audit).empty(), "audit_image reports observations");
        bool saw_backups = false;
        if (is_success(audit)) for (const auto& a : get_value(audit)) saw_backups = saw_backups || a.code == "backup_roots";
        check(saw_backups, "audit lists the backup roots");

        const std::string rrun = (base / "rrun").string();
        check(is_success(api.seal_run(rrun)), "seal_run");
        auto v = api.verify_seal(rrun);
        check(is_success(v) && get_value(v).state == SealState::Intact, "fresh seal is intact");
        {
            std::ofstream touch(base / "rrun/manifest.txt", std::ios::app);
            touch << "tampered\n";
        }
        v = api.verify_seal(rrun);
        check(is_success(v) && get_value(v).state == SealState::Broken, "an edited run breaks the seal");
        {   // signed seal
            const std::string priv = (base / "k.key").string(), pub = (base / "k.pub").string();
            check(is_success(api.generate_signing_key(priv, pub)), "keygen");
            check(!is_success(api.generate_signing_key(priv, pub)), "keygen never overwrites");
            check(is_success(api.seal_run(rrun, priv)), "signed seal");
            v = api.verify_seal(rrun, pub);
            check(is_success(v) && get_value(v).signature == SealSignatureState::Valid && get_value(v).state == SealState::Intact,
                  "signature verifies with the public key");
            v = api.verify_seal(rrun);
            check(is_success(v) && get_value(v).signature == SealSignatureState::NoKey, "no key: reported unverified");
            const std::string pub2 = (base / "k2.pub").string();
            check(is_success(api.generate_signing_key((base / "k2.key").string(), pub2)), "second key");
            v = api.verify_seal(rrun, pub2);
            check(is_success(v) && get_value(v).signature == SealSignatureState::Invalid, "another key does not verify");
            {   // a swapped signature byte
                std::fstream f(base / "rrun/seal.sig", std::ios::in | std::ios::out | std::ios::binary);
                f.seekg(-3, std::ios::end);
                const char old = static_cast<char>(f.get());
                f.seekp(-3, std::ios::end);
                f.put(old == '0' ? '1' : '0');
            }
            v = api.verify_seal(rrun, pub);
            check(is_success(v) && get_value(v).signature == SealSignatureState::Invalid, "an altered signature is invalid");
            check(is_success(api.seal_run(rrun)), "resealing unsigned");
            v = api.verify_seal(rrun, pub);
            check(is_success(v) && get_value(v).signature == SealSignatureState::Unsigned, "a new unsigned seal drops the old signature");
        }
        auto none = api.verify_seal((base / "run2").string());
        check(!is_success(none) || get_value(none).state == SealState::NoSeal, "no seal is reported, not invented");
        auto same = api.compare_runs(rrun, rrun);
        check(is_success(same) && get_value(same).empty(), "a run compared with itself has no differences");
        check(!is_success(api.compare_runs(rrun, (base / "nowhere").string())), "compare with a missing run fails");

        RecoverRequest cancel = req;
        cancel.extract = false;
        auto cancel_cb = [&](uint64_t, uint64_t, const std::string&, bool& stop) { stop = true; };
        check(!is_success(api.recover_deleted(cancel, cancel_cb, nullptr)), "cancel stops recovery");
    }

    {
        // Subvolume list: friendly labels and a useful order.
        bfr::testing::RecoveryImageOptions opt;
        opt.subvolume_layout = true;
        opt.snapshot_tree = true;
        bfr::testing::RecoveryImage layered(opt);
        layered.write_to((base / "layered.img").string());
        GuiApi api;
        check(is_success(api.open_image((base / "layered.img").string())), "open layered image");
        auto roots = api.get_available_roots();
        check(is_success(roots), "get_available_roots");
        if (is_success(roots)) {
            const auto& list = get_value(roots);
            check(list.size() >= 3, "top level, subvolume and snapshot are listed");
            bool labels = true, snapshot_after_ordinary = true;
            int ordinary = -1, snap = -1, top = -1;
            for (std::size_t i = 0; i < list.size(); ++i) {
                labels = labels && !list[i].label.empty();
                if (list[i].root_id == 256) ordinary = static_cast<int>(i);
                if (list[i].root_id == 257) snap = static_cast<int>(i);
                if (list[i].root_id == 5) top = static_cast<int>(i);
            }
            snapshot_after_ordinary = ordinary >= 0 && snap > ordinary && top > ordinary;
            check(labels, "every subvolume has a label");
            check(snapshot_after_ordinary, "ordinary subvolume is listed before the top level and snapshots");
            check(snap >= 0 && list[static_cast<std::size_t>(snap)].is_snapshot, "snapshot is flagged");
            check(top >= 0 && list[static_cast<std::size_t>(top)].label == "Whole filesystem", "top level label");
        }
    }

    {
        // JobRunner: a state callback that calls back into the runner must not deadlock.
        GuiApi api;
        check(is_success(api.open_image((base / "basic.img").string())), "open for job");
        JobRunner runner;
        std::atomic<int> states{0};
        std::atomic<bool> reentered{false};
        runner.set_state_callback([&](JobState, const std::string&) {
            ++states;
            (void)runner.get_state();      // takes the runner's lock
            (void)runner.get_progress();
            reentered = true;
        });
        std::atomic<bool> completed{false};
        runner.set_completion_callback([&](const JobResult&) { completed = true; });
        check(runner.start_scan(api, (base / "jobrun").string()), "start_scan");
        check(runner.wait_for_completion(std::chrono::milliseconds(20000)), "job finished in time (no deadlock)");
        check(runner.get_state() == JobState::Completed, "job completed");
        check(states > 0 && reentered, "state callback ran and re-entered the runner");
        check(completed, "completion callback ran");
        auto res = runner.get_result();
        check(res && res->scan_result, "result carries the scan summary");
    }

    {
        // A second job on the same runner used to reuse a still-joinable thread
        // and terminate the process. Start again after completion and after a
        // cancel, and confirm both runs finish.
        GuiApi api;
        check(is_success(api.open_image((base / "basic.img").string())), "open for reuse");
        JobRunner runner;
        check(runner.start_scan(api, (base / "reuse1").string()), "first job starts");
        check(runner.wait_for_completion(std::chrono::milliseconds(20000)), "first job finishes");
        check(runner.get_state() == JobState::Completed, "first job completed");
        check(runner.start_scan(api, (base / "reuse2").string()), "second job after completion starts");
        check(runner.wait_for_completion(std::chrono::milliseconds(20000)), "second job finishes");
        check(runner.get_state() == JobState::Completed, "second job completed");

        check(runner.start_scan(api, (base / "reuse3").string()), "third job starts");
        runner.cancel();
        check(runner.wait_for_completion(std::chrono::milliseconds(20000)), "cancelled job settles");
        check(runner.start_scan(api, (base / "reuse4").string()), "job after cancel starts");
        check(runner.wait_for_completion(std::chrono::milliseconds(20000)), "job after cancel finishes");
        check(runner.get_state() == JobState::Completed, "job after cancel completed");
    }

    {
        // A VDI snapshot whose parent is elsewhere: the volume picker (inspect_image) and a
        // reopened run must both use the parent that was chosen.
        const fs::path cd = base / "vdichain";
        fs::create_directories(cd / "away");
        constexpr std::size_t kBlock = 1u << 20;
        const auto& raw = basic.bytes();
        bfr::testing::VdiLayer root;
        root.id = 0x30;
        root.block_count = static_cast<std::uint32_t>((raw.size() + kBlock - 1) / kBlock);
        for (std::uint32_t b = 0; b < root.block_count; ++b) {
            const std::size_t from = static_cast<std::size_t>(b) * kBlock;
            const std::size_t n = std::min(kBlock, raw.size() - from);
            root.blocks[b] = std::vector<std::uint8_t>(raw.begin() + static_cast<std::ptrdiff_t>(from),
                                                       raw.begin() + static_cast<std::ptrdiff_t>(from + n));
        }
        bfr::testing::VdiLayer snap;
        snap.id = 0x31;
        snap.parent_id = 0x30;
        snap.block_count = root.block_count;
        check(!bfr::testing::write_vdi_layer(root, (cd / "away" / "root.vdi").string()).empty() &&
                  !bfr::testing::write_vdi_layer(snap, (cd / "snap.vdi").string()).empty(), "vdi chain written for the API");
        const std::string snap_path = (cd / "snap.vdi").string();
        const std::string root_path = (cd / "away" / "root.vdi").string();

        GuiApi api;
        auto first = api.open_image(snap_path);
        check(!is_success(first) && std::get<GuiError>(first).code == 1006, "a snapshot without its parent asks for it");
        auto bare = api.inspect_image(snap_path);
        check(!is_success(bare) && std::get<GuiError>(bare).code == 1006, "inspect_image asks for the parent too");
        auto layout = api.inspect_image(snap_path, root_path);
        check(is_success(layout), "inspect_image reads the layout through the parent");

        ImageSelection sel;
        sel.vdi_parent = root_path;
        auto opened = api.open_image(snap_path, sel);
        check(is_success(opened) && get_value(opened).layers.size() == 2, "open through the chosen parent");
        check(is_success(api.scan_image((base / "vdirun").string(), nullptr, nullptr)), "scan of the chain");
        api.close_image();

        GuiApi later;   // a fresh session reopening the run must find the same chain
        auto hashed = later.hash_image((base / "vdirun").string(), nullptr, nullptr);
        check(is_success(hashed), "the run reopens its VDI chain from the manifest");
    }

    fs::remove_all(base);
    if (failures) { std::printf("%d failure(s)\n", failures); return 1; }
    std::puts("test_gui_api ok");
}
