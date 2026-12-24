// Containers, partitions and identity: MBR/GPT discovery, probing, E01 reading,
// the hash modes, and reopening a run's image.
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include <array>
#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <string>

#include "core/image/ewf.h"
#include "core/image/identity.h"
#include "core/image/image.h"
#include "core/image/source.h"
#include "core/scan/scan.h"
#include "support/disk_wrap.h"
#include "support/recovery_image.h"

namespace fs = std::filesystem;
using namespace bfr;
using namespace bfr::testing;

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

static void write_file(const std::string& path, const DiskBytes& b) {
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char*>(b.data()), static_cast<std::streamsize>(b.size()));
}

static bool same_bytes(const image::Image& image, const DiskBytes& want) {
    std::string error;
    DiskBytes got(want.size());
    // Read in uneven pieces to cross chunk boundaries.
    std::size_t at = 0;
    std::size_t step = 4093;
    while (at < want.size()) {
        const std::size_t n = std::min(step, want.size() - at);
        if (!image.read_at(at, got.data() + at, n, error)) return false;
        at += n;
        step = step * 3 + 1;
        if (step > 200000) step = 4093;
    }
    return got == want;
}

int main() {
    const fs::path base = fs::temp_directory_path() / ("bfr_src_" + std::to_string(bfr_getpid()));
    fs::remove_all(base);
    fs::create_directories(base);

    RecoveryImage fsimg;   // 32 MiB btrfs, superblock at 64 KiB
    const std::uint64_t mib = 1ULL << 20;

    // ---- MBR: one btrfs partition at 1 MiB, with a second, non-btrfs, partition -------------
    DiskBytes other(4 * mib, 0x5A);
    DiskBytes mbr = blank_disk(1 * mib + fsimg.bytes().size() + other.size() + mib);
    place(mbr, fsimg.bytes(), 1 * mib);
    place(mbr, other, 1 * mib + fsimg.bytes().size());
    write_mbr(mbr, {{&fsimg.bytes(), 2048}, {&other, (1 * mib + fsimg.bytes().size()) / 512}});
    write_file((base / "mbr.img").string(), mbr);
    {
        image::Image img;
        image::SelectResult sel;
        check(image::open_source((base / "mbr.img").string(), {}, img, sel) == image::OpenError::None, "open mbr disk");
        check(sel.outcome == image::SelectOutcome::Ok, "mbr: one btrfs volume is picked automatically");
        check(sel.layout.table == "mbr" && sel.layout.partitions.size() == 2, "mbr: two regions listed");
        check(sel.chosen.offset == 1 * mib && img.window_offset() == 1 * mib, "mbr: window starts at 1 MiB");
        check(img.size_bytes() == fsimg.bytes().size(), "mbr: window length is the partition");
        scan::ScanOptions opt;
        opt.enumerate_files = true;
        const auto r = scan::scan_image(img, opt);
        check(r.outcome == scan::ScanOutcome::Ok, "mbr: the scan reads the filesystem through the window");
        check(!r.files.files.empty(), "mbr: files are listed");
        check(!sel.layout.partitions[1].btrfs, "mbr: the other partition is not btrfs");
    }
    {   // explicit choice and bad choices
        image::Image img;
        image::SelectResult sel;
        image::SourceSelection want;
        want.partition = 5;
        image::open_source((base / "mbr.img").string(), want, img, sel);
        check(sel.outcome == image::SelectOutcome::NoSuchPartition, "mbr: partition 5 does not exist");
        want.partition = std::nullopt;
        want.offset = 1 * mib;
        image::Image img2;
        image::open_source((base / "mbr.img").string(), want, img2, sel);
        check(sel.outcome == image::SelectOutcome::Ok && img2.window_offset() == 1 * mib, "mbr: --offset is honoured");
        want.length = 1ULL << 50;
        image::Image img3;
        image::open_source((base / "mbr.img").string(), want, img3, sel);
        check(sel.outcome == image::SelectOutcome::BadRange, "mbr: a length past the end is refused");
    }

    // ---- GPT with two btrfs volumes: ambiguous until chosen -----------------------------------
    {
        RecoveryImage second;
        DiskBytes disk = blank_disk(1 * mib + 2 * fsimg.bytes().size() + 2 * mib);
        place(disk, fsimg.bytes(), 1 * mib);
        place(disk, second.bytes(), 1 * mib + fsimg.bytes().size());
        write_gpt(disk, {{&fsimg.bytes(), 2048}, {&second.bytes(), (1 * mib + fsimg.bytes().size()) / 512}});
        write_file((base / "gpt.img").string(), disk);
        image::Image img;
        image::SelectResult sel;
        image::open_source((base / "gpt.img").string(), {}, img, sel);
        check(sel.layout.table == "gpt" && sel.layout.partitions.size() == 2, "gpt: two partitions listed");
        check(sel.outcome == image::SelectOutcome::Ambiguous, "gpt: two btrfs volumes need a choice");
        check(sel.layout.partitions.size() == 2 && sel.layout.partitions[0].name == "vol", "gpt: names are read");
        image::SourceSelection want;
        want.partition = 2;
        image::Image img2;
        image::open_source((base / "gpt.img").string(), want, img2, sel);
        check(sel.outcome == image::SelectOutcome::Ok && img2.window_offset() == 1 * mib + fsimg.bytes().size(),
              "gpt: --partition 2 selects the second volume");

        // Primary GPT destroyed: the backup at the end of the disk is used.
        DiskBytes damaged = disk;
        std::fill(damaged.begin() + 512, damaged.begin() + 512 + 92, 0);
        write_file((base / "gpt_damaged.img").string(), damaged);
        image::Image img3;
        image::SelectResult sel3;
        image::open_source((base / "gpt_damaged.img").string(), {}, img3, sel3);
        check(sel3.layout.partitions.size() == 2, "gpt: the backup table is used when the primary is gone");
    }

    // ---- No table at all: found by probing --------------------------------------------------------
    {
        DiskBytes disk = blank_disk(3 * mib + fsimg.bytes().size() + mib);
        place(disk, fsimg.bytes(), 3 * mib);
        write_file((base / "notable.img").string(), disk);
        image::Image img;
        image::SelectResult sel;
        image::open_source((base / "notable.img").string(), {}, img, sel);
        check(sel.outcome == image::SelectOutcome::Ok && img.window_offset() == 3 * mib,
              "probe: a volume without a partition table is found");
        check(!sel.layout.partitions.empty() && sel.layout.partitions[0].scheme == "scan", "probe: reported as found by scan");
    }

    // ---- Whole-disk filesystem: unchanged behaviour ----------------------------------------------
    {
        write_file((base / "whole.img").string(), fsimg.bytes());
        image::Image img;
        image::SelectResult sel;
        image::open_source((base / "whole.img").string(), {}, img, sel);
        check(sel.outcome == image::SelectOutcome::Ok && !sel.window_set && img.window_offset() == 0,
              "whole: no window when the filesystem starts at 0");
    }

    // ---- No btrfs anywhere: the whole medium stays, the scan explains ----------------------------
    {
        write_file((base / "junk.img").string(), DiskBytes(2 * mib, 0x11));
        image::Image img;
        image::SelectResult sel;
        image::open_source((base / "junk.img").string(), {}, img, sel);
        check(sel.outcome == image::SelectOutcome::Ok && !sel.window_set, "junk: falls back to the whole medium");
        const auto r = scan::scan_image(img, scan::ScanOptions{});
        check(r.outcome != scan::ScanOutcome::Ok, "junk: the scan refuses it");
    }

    // ---- E01 -------------------------------------------------------------------------------------------
    {
        const std::string e01 = write_e01(mbr, (base / "disk").string(), 1);
        image::Image img;
        std::string error;
        check(image::Image::open_readonly(e01, img, error) == image::OpenError::None, "e01: opens (" + error + ")");
        check(img.container() == "e01" && img.media_size() == mbr.size(), "e01: container and media size");
        check(same_bytes(img, mbr), "e01: every byte reads back identically");

        image::Image img2;
        image::SelectResult sel;
        image::open_source(e01, {}, img2, sel);
        check(sel.outcome == image::SelectOutcome::Ok && img2.window_offset() == 1 * mib, "e01: partition found inside the E01");
        const auto r = scan::scan_image(img2, scan::ScanOptions{});
        check(r.outcome == scan::ScanOutcome::Ok && !r.files.files.empty(), "e01: the scan works through the E01");
    }
    // ---- VDI -------------------------------------------------------------------------------------------
    {
        // 3.5 MiB: a data block, a zero (unallocated) block, a zero block marked discarded
        // after enough skips, and a short final block.
        DiskBytes media(3 * mib + mib / 2, 0);
        for (std::size_t i = 0; i < mib; ++i) media[i] = static_cast<std::uint8_t>((i * 7) ^ (i >> 5));
        for (std::size_t i = 3 * mib; i < media.size(); ++i) media[i] = static_cast<std::uint8_t>(i ^ 0x5a);
        for (const bool fixed : {false, true}) {
            const std::string name = fixed ? "fixed" : "dynamic";
            const std::string vdi = write_vdi(media, (base / (name + ".vdi")).string(), VdiOptions{fixed});
            image::Image img;
            std::string error;
            check(image::Image::open_readonly(vdi, img, error) == image::OpenError::None, "vdi " + name + ": opens (" + error + ")");
            check(img.container() == "vdi" && img.media_size() == media.size(), "vdi " + name + ": container and size");
            check(same_bytes(img, media), "vdi " + name + ": every byte reads back identically");
            DiskBytes span(2 * mib);
            check(img.read_at(mib / 2, span.data(), span.size(), error) &&
                      std::equal(span.begin(), span.end(), media.begin() + static_cast<std::ptrdiff_t>(mib / 2)),
                  "vdi " + name + ": a read spanning several blocks is correct");
        }
        {   // a differencing image whose parent is not around asks for it
            const std::string vdi = write_vdi(media, (base / "diff.vdi").string(), VdiOptions{false, true});
            image::Image img;
            std::string error;
            check(image::Image::open_readonly(vdi, img, error) == image::OpenError::NeedsParent,
                  "vdi: differencing image without its parent asks for it: " + error);
            check(error.find("--parent") != std::string::npos, "vdi: the message names --parent: " + error);
        }
        {   // chains: base A(0x10) <- B(0x11) <- C(0x12)
            const fs::path cd = base / "chain";
            fs::create_directories(cd / "other");
            const auto fill = [](std::uint8_t v) { return DiskBytes(1u << 20, v); };
            VdiLayer a;
            a.id = 0x10;
            for (std::uint32_t i = 0; i < 4; ++i) a.blocks[i] = fill(static_cast<std::uint8_t>(0xA0 + i));
            VdiLayer b;
            b.id = 0x11;
            b.parent_id = 0x10;
            b.blocks[1] = fill(0xB1);
            b.discarded.insert(2);
            VdiLayer c;
            c.id = 0x12;
            c.parent_id = 0x11;
            c.via_link = true;
            c.blocks[0] = fill(0xC0);
            check(!write_vdi_layer(a, (cd / "a.vdi").string()).empty() && !write_vdi_layer(b, (cd / "b.vdi").string()).empty() &&
                      !write_vdi_layer(c, (cd / "c.vdi").string()).empty(), "vdi chain: layers written");
            const auto expect = [&](const image::Image& img, const std::array<int, 4>& want, const std::string& what) {
                std::string error;
                for (std::uint32_t i = 0; i < 4; ++i) {
                    DiskBytes got(1u << 20);
                    const bool ok = img.read_at(static_cast<std::uint64_t>(i) << 20, got.data(), got.size(), error);
                    const bool good = ok && std::all_of(got.begin(), got.end(),
                                                        [&](std::uint8_t v) { return v == static_cast<std::uint8_t>(want[i]); });
                    check(good, what + ": block " + std::to_string(i));
                }
            };
            {
                image::Image img;
                std::string error;
                check(image::Image::open_readonly((cd / "c.vdi").string(), img, error) == image::OpenError::None,
                      "vdi chain: auto-finds parents (" + error + ")");
                check(img.chain().size() == 3 && img.layer() == 0, "vdi chain: three layers listed");
                expect(img, {0xC0, 0xB1, 0x00, 0xA3}, "vdi chain layer 0");
            }
            for (unsigned layer = 1; layer <= 2; ++layer) {
                image::Image img;
                std::string error;
                image::OpenOptions oo;
                oo.layer = layer;
                check(image::Image::open_readonly((cd / "c.vdi").string(), img, error, oo) == image::OpenError::None,
                      "vdi chain: layer opens");
                if (layer == 1) expect(img, {0xA0, 0xB1, 0x00, 0xA3}, "vdi chain layer 1");
                else expect(img, {0xA0, 0xA1, 0xA2, 0xA3}, "vdi chain layer 2");
            }
            {
                image::Image img;
                std::string error;
                image::OpenOptions oo;
                oo.layer = 3;
                check(image::Image::open_readonly((cd / "c.vdi").string(), img, error, oo) != image::OpenError::None,
                      "vdi chain: a layer beyond the chain is refused");
            }
            {   // explicit parent in another folder; the others hidden from the search
                fs::rename(cd / "b.vdi", cd / "other" / "b.vdi");
                image::Image img;
                std::string error;
                check(image::Image::open_readonly((cd / "c.vdi").string(), img, error) == image::OpenError::NeedsParent,
                      "vdi chain: parent moved away is asked for");
                image::OpenOptions oo;
                oo.parent = (cd / "other" / "b.vdi").string();
                check(image::Image::open_readonly((cd / "c.vdi").string(), img, error, oo) == image::OpenError::None,
                      "vdi chain: explicit parent accepted (" + error + ")");
                oo.parent = (cd / "a.vdi").string();
                check(image::Image::open_readonly((cd / "c.vdi").string(), img, error, oo) != image::OpenError::None,
                      "vdi chain: the wrong parent is refused");
            }
            {   // a layer naming itself as parent must not loop
                VdiLayer loop;
                loop.id = 0x20;
                loop.parent_id = 0x20;
                check(!write_vdi_layer(loop, (cd / "loop.vdi").string()).empty(), "vdi chain: loop written");
                image::Image img;
                std::string error;
                check(image::Image::open_readonly((cd / "loop.vdi").string(), img, error) != image::OpenError::None,
                      "vdi chain: a cycle is refused");
            }
        }
        {   // block extra data is not read
            VdiOptions odd;
            odd.block_extra = 16;
            const std::string vdi = write_vdi(media, (base / "extra.vdi").string(), odd);
            image::Image img;
            std::string error;
            check(image::Image::open_readonly(vdi, img, error) != image::OpenError::None, "vdi: block extra data refused");
        }
        {   // a truncated file is reported, not zero-filled
            const std::string vdi = write_vdi(media, (base / "cut.vdi").string(), VdiOptions{true});
            fs::resize_file(vdi, fs::file_size(vdi) - mib);
            image::Image img;
            std::string error;
            const auto opened = image::Image::open_readonly(vdi, img, error);
            DiskBytes tail(16);
            check(opened != image::OpenError::None || !img.read_at(media.size() - 16, tail.data(), 16, error),
                  "vdi: a truncated file fails the read");
        }
        {   // a partitioned disk inside a VDI is found like in any other container
            const std::string vdi = write_vdi(mbr, (base / "disk.vdi").string());
            image::Image img;
            image::SelectResult sel;
            image::open_source(vdi, {}, img, sel);
            check(sel.outcome == image::SelectOutcome::Ok && img.window_offset() == 1 * mib, "vdi: partition found inside the VDI");
            const auto r = scan::scan_image(img, scan::ScanOptions{});
            check(r.outcome == scan::ScanOutcome::Ok && !r.files.files.empty(), "vdi: the scan works through the VDI");
        }
    }
    {   // several segments, and a media size that is not a whole number of chunks
        DiskBytes odd(5 * 32768 + 5 * 512, 0);
        for (std::size_t i = 0; i < odd.size(); ++i) odd[i] = static_cast<std::uint8_t>((i * 131) ^ (i >> 7));
        const std::string e01 = write_e01(odd, (base / "odd").string(), 3);
        image::Image img;
        std::string error;
        check(image::Image::open_readonly(e01, img, error) == image::OpenError::None, "e01 segments: opens (" + error + ")");
        check(img.media_size() == odd.size(), "e01 segments: partial last chunk gives the right size");
        check(same_bytes(img, odd), "e01 segments: three segments read back identically");
        DiskBytes tail(16);
        check(img.read_at(odd.size() - 16, tail.data(), 16, error), "e01: the last bytes are readable");
        check(!img.read_at(odd.size() - 8, tail.data(), 16, error), "e01: a read past the end fails");
    }
    {   // a missing segment is reported, not zero-filled
        DiskBytes data(6 * 32768, 7);
        const std::string e01 = write_e01(data, (base / "gap").string(), 3);
        fs::remove(base / "gap.E02");
        image::Image img;
        std::string error;
        check(image::Image::open_readonly(e01, img, error) != image::OpenError::None, "e01: a missing segment is refused");
        check(error.find("segment") != std::string::npos || error.find("chunk") != std::string::npos,
              "e01: the message names the problem: " + error);
    }
    {   // a damaged chunk fails the read, and only that read
        DiskBytes data(4 * 32768, 3);
        for (std::size_t i = 0; i < data.size(); ++i) data[i] = static_cast<std::uint8_t>(i * 7);
        const std::string e01 = write_e01(data, (base / "bad").string(), 1);
        std::fstream f(e01, std::ios::in | std::ios::out | std::ios::binary);
        // chunk 0 is stored raw (even index); flip a byte inside it
        f.seekp(13 + 76 + 7 + 76 + 1052 + 76 + 100);
        char c = 0x55;
        f.write(&c, 1);
        f.close();
        image::Image img;
        std::string error;
        check(image::Image::open_readonly(e01, img, error) == image::OpenError::None, "e01 damaged: still opens");
        DiskBytes buf(100);
        check(!img.read_at(0, buf.data(), buf.size(), error), "e01 damaged: chunk 0 fails its checksum");
        check(img.read_at(32768, buf.data(), buf.size(), error), "e01 damaged: chunk 1 is still readable");
    }
    {   // EWF2 and L01 are named and refused
        DiskBytes v2(64, 0);
        const std::uint8_t sig2[8] = {'E', 'V', 'F', '2', 0x0d, 0x0a, 0x81, 0x00};
        std::memcpy(v2.data(), sig2, 8);
        write_file((base / "v2.Ex01").string(), v2);
        image::Image img;
        std::string error;
        check(image::Image::open_readonly((base / "v2.Ex01").string(), img, error) == image::OpenError::Unsupported,
              "ewf2 is refused as unsupported");
        check(error.find("EWF2") != std::string::npos, "ewf2 message names the format");
    }

    // ---- hash modes ------------------------------------------------------------------------------------
    {
        image::Image a;
        std::string error;
        check(image::Image::open_readonly((base / "whole.img").string(), a, error) == image::OpenError::None, "open whole");
        std::string q1, q2, full1, full2;
        check(image::quick_fingerprint(a, &q1, &error) && image::quick_fingerprint(a, &q2, &error) && q1 == q2 &&
                  q1.rfind("q1:", 0) == 0,
              "quick fingerprint is deterministic");
        bool cancelled = false;
        check(image::full_sha256(a, nullptr, &full1, &cancelled, &error) && full1.size() == 64, "full hash works");

        DiskBytes changed = fsimg.bytes();
        changed[64 * 1024 + 500] ^= 1;   // inside the superblock sample
        write_file((base / "changed.img").string(), changed);
        image::Image b;
        check(image::Image::open_readonly((base / "changed.img").string(), b, error) == image::OpenError::None, "open changed");
        std::string q3;
        image::quick_fingerprint(b, &q3, &error);
        check(q3 != q1, "quick fingerprint notices a changed superblock");
        image::full_sha256(b, nullptr, &full2, &cancelled, &error);
        check(full2 != full1, "full hash notices it too");

        image::HashMode m;
        check(image::parse_hash_mode("none", &m) && m == image::HashMode::None, "parse none");
        check(image::parse_hash_mode("quick", &m) && image::parse_hash_mode("full", &m), "parse quick/full");
        check(!image::parse_hash_mode("md5", &m), "reject unknown mode");

        // cancellation
        bool c2 = false;
        std::string h;
        check(!image::full_sha256(a, [](std::uint64_t, std::uint64_t) { return false; }, &h, &c2, &error) && c2,
              "full hash can be cancelled");
    }

    // ---- reopening a recorded region ---------------------------------------------------------------------
    {
        image::Image img;
        std::string error;
        check(image::reopen_recorded((base / "mbr.img").string(), mbr.size(), 1 * mib, fsimg.bytes().size(), img, error) ==
                  image::OpenError::None && img.window_offset() == 1 * mib, "reopen: recorded window is restored");
        image::Image img2;
        check(image::reopen_recorded((base / "mbr.img").string(), mbr.size() + 1, 1 * mib, 0, img2, error) !=
                  image::OpenError::None, "reopen: a changed medium size is refused");
    }

    fs::remove_all(base);
    if (failures == 0) std::printf("all image source tests passed\n");
    return failures == 0 ? 0 : 1;
}
