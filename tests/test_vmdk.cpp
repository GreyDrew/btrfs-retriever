// VMware VMDK reading: sparse, flat, split and stream-optimized extents, snapshot chains,
// and the refusals. The writers in support/disk_wrap.h follow the same format description as
// the reader, so this shows internal consistency, not compatibility with VMware's own files.
#ifdef _WIN32
#include <process.h>
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>

#include "core/image/image.h"
#include "support/disk_wrap.h"
#include "support/recovery_image.h"

namespace fs = std::filesystem;
using namespace bfr;
using namespace bfr::testing;

static int failures = 0;
static void check(bool ok, const std::string& what) {
    if (!ok) {
        std::printf("FAIL: %s\n", what.c_str());
        ++failures;
    }
}

static int pid() {
#ifdef _WIN32
    return _getpid();
#else
    return ::getpid();
#endif
}

static void write_text(const fs::path& p, const std::string& t) {
    std::ofstream out(p, std::ios::binary);
    out << t;
}

static DiskBytes grain_of(std::uint8_t v, std::size_t n = 128 * 512) { return DiskBytes(n, v); }

// Reads `len` bytes at `offset`; returns them or an empty vector on failure.
static DiskBytes read_bytes(const image::Image& img, std::uint64_t offset, std::size_t len) {
    DiskBytes out(len);
    std::string error;
    if (!img.read_at(offset, out.data(), out.size(), error)) return {};
    return out;
}

static bool all_equal(const DiskBytes& b, std::uint8_t v) {
    return !b.empty() && std::all_of(b.begin(), b.end(), [v](std::uint8_t x) { return x == v; });
}

static image::OpenError open_with(const fs::path& p, image::Image& img, std::string& error, const std::string& parent = {},
                                  unsigned layer = 0) {
    image::OpenOptions oo;
    oo.parent = parent;
    oo.layer = layer;
    return image::Image::open_readonly(p.string(), img, error, oo);
}

int main() {
    const fs::path base = fs::temp_directory_path() / ("bfr_vmdk_" + std::to_string(pid()));
    fs::remove_all(base);
    fs::create_directories(base);
    const auto extent_line = [](std::uint64_t sectors, const char* type, const std::string& name) {
        return "RW " + std::to_string(sectors) + " " + type + " \"" + name + "\"";
    };

    {   // monolithic sparse, embedded descriptor; unallocated grains read as zeros
        VmdkSparse v;
        v.capacity_sectors = 128 * 10 + 40;  // the last grain is partial
        v.grains[0] = grain_of(0xA0);
        v.grains[3] = grain_of(0xA3);
        v.grains[10] = grain_of(0xAA, 40 * 512);
        v.descriptor = vmdk_descriptor(0x1111, 0xFFFFFFFFu, "monolithicSparse", {extent_line(v.capacity_sectors, "SPARSE", "mono.vmdk")});
        check(write_vmdk_sparse((base / "mono.vmdk").string(), v), "sparse writer");
        image::Image img;
        std::string error;
        check(open_with(base / "mono.vmdk", img, error) == image::OpenError::None, "monolithic sparse opens: " + error);
        check(img.container() == "vmdk" && img.media_size() == v.capacity_sectors * 512, "container and size");
        check(all_equal(read_bytes(img, 0, 65536), 0xA0), "grain 0");
        check(all_equal(read_bytes(img, 128 * 512, 65536), 0), "unallocated grain 1 is zeros");
        check(all_equal(read_bytes(img, 3 * 65536, 65536), 0xA3), "grain 3");
        const DiskBytes across = read_bytes(img, 3 * 65536 - 16, 32);
        check(across.size() == 32 && across[15] == 0 && across[16] == 0xA3, "a read across a grain boundary");
        check(all_equal(read_bytes(img, 10 * 65536, 40 * 512), 0xAA), "partial last grain");
        DiskBytes tail(1);
        check(!img.read_at(img.media_size(), tail.data(), 1, error), "a read past the end fails");
    }

    {   // flat
        const DiskBytes data = grain_of(0x5C, 2048 * 512);
        {
            std::ofstream f(base / "flat-flat.vmdk", std::ios::binary);
            f.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        }
        write_text(base / "flat.vmdk", vmdk_descriptor(0x2222, 0xFFFFFFFFu, "monolithicFlat", {extent_line(2048, "FLAT", "flat-flat.vmdk") + " 0"}));
        image::Image img;
        std::string error;
        check(open_with(base / "flat.vmdk", img, error) == image::OpenError::None, "flat opens: " + error);
        check(all_equal(read_bytes(img, 100000, 5000), 0x5C), "flat data");
        write_text(base / "flatoff.vmdk", vmdk_descriptor(0x2223, 0xFFFFFFFFu, "monolithicFlat", {extent_line(1024, "FLAT", "flat-flat.vmdk") + " 1024"}));
        image::Image off;
        check(open_with(base / "flatoff.vmdk", off, error) == image::OpenError::Unsupported &&
                  error.find("offset") != std::string::npos, "a non-zero FLAT offset is refused");
    }

    {   // split: two sparse extents and a zero extent
        VmdkSparse a, b;
        a.capacity_sectors = 1280;
        a.grains[9] = grain_of(0xE1);
        b.capacity_sectors = 1280;
        b.grains[0] = grain_of(0xE2);
        check(write_vmdk_sparse((base / "split-s001.vmdk").string(), a) && write_vmdk_sparse((base / "split-s002.vmdk").string(), b), "split extents");
        write_text(base / "split.vmdk",
                   vmdk_descriptor(0x3333, 0xFFFFFFFFu, "twoGbMaxExtentSparse",
                                   {extent_line(1280, "SPARSE", "split-s001.vmdk"), extent_line(1280, "SPARSE", "split-s002.vmdk"),
                                    "RW 256 ZERO"}));
        image::Image img;
        std::string error;
        check(open_with(base / "split.vmdk", img, error) == image::OpenError::None, "split opens: " + error);
        check(img.media_size() == (1280 + 1280 + 256) * 512, "split size");
        check(all_equal(read_bytes(img, 9 * 65536, 65536), 0xE1), "last grain of extent 1");
        check(all_equal(read_bytes(img, 1280 * 512, 65536), 0xE2), "first grain of extent 2");
        const DiskBytes cross = read_bytes(img, 1280 * 512 - 8, 16);
        check(cross.size() == 16 && cross[7] == 0xE1 && cross[8] == 0xE2, "a read across two extents");
        check(all_equal(read_bytes(img, 2560 * 512, 256 * 512), 0), "ZERO extent");
        // opening one extent file alone reads it as a single sparse disk
        image::Image one;
        check(open_with(base / "split-s002.vmdk", one, error) == image::OpenError::None && all_equal(read_bytes(one, 0, 65536), 0xE2),
              "a bare sparse extent opens by itself");
    }

    {   // stream optimized, zlib and raw deflate, footer header, zeroed grains
#ifdef BFR_HAVE_ZLIB
        for (const bool wrapped : {true, false}) {
            VmdkSparse v;
            v.stream = true;
            v.zlib_wrapper = wrapped;
            v.zeroed_flag = true;
            v.capacity_sectors = 128 * 6;
            v.grains[0] = grain_of(0xC0);
            v.grains[4] = DiskBytes(128 * 512);
            for (std::size_t i = 0; i < v.grains[4].size(); ++i) v.grains[4][i] = static_cast<std::uint8_t>(i * 7);
            v.zero_grains.insert(2);
            const std::string name = wrapped ? "stream-z.vmdk" : "stream-raw.vmdk";
            v.descriptor = vmdk_descriptor(0x4444, 0xFFFFFFFFu, "streamOptimized", {extent_line(v.capacity_sectors, "SPARSE", name)});
            check(write_vmdk_sparse((base / name).string(), v), "stream writer");
            image::Image img;
            std::string error;
            check(open_with(base / name, img, error) == image::OpenError::None, name + " opens: " + error);
            check(all_equal(read_bytes(img, 0, 65536), 0xC0), name + ": compressed grain");
            check(all_equal(read_bytes(img, 2 * 65536, 65536), 0), name + ": zeroed entry");
            const DiskBytes g4 = read_bytes(img, 4 * 65536, 65536);
            check(g4.size() == 65536 && g4[1] == 7 && g4[100] == static_cast<std::uint8_t>(700), name + ": patterned grain");
        }
#endif
    }

    {   // snapshot chain: base <- delta1 <- delta2; the hint is a path from another machine
        VmdkSparse root;
        root.capacity_sectors = 128 * 4;
        for (std::uint64_t g = 0; g < 4; ++g) root.grains[g] = grain_of(static_cast<std::uint8_t>(0x10 + g));
        root.descriptor = vmdk_descriptor(0xA001, 0xFFFFFFFFu, "monolithicSparse", {extent_line(root.capacity_sectors, "SPARSE", "vm.vmdk")});
        VmdkSparse d1;
        d1.capacity_sectors = root.capacity_sectors;
        d1.grains[1] = grain_of(0x21);
        d1.descriptor = vmdk_descriptor(0xA002, 0xA001, "monolithicSparse", {extent_line(d1.capacity_sectors, "SPARSE", "vm-000001.vmdk")},
                                        "C:\\Users\\someone\\VMs\\vm.vmdk");
        VmdkSparse d2;
        d2.capacity_sectors = root.capacity_sectors;
        d2.grains[0] = grain_of(0x32);
        d2.descriptor = vmdk_descriptor(0xA003, 0xA002, "monolithicSparse", {extent_line(d2.capacity_sectors, "SPARSE", "vm-000002.vmdk")},
                                        "/vmfs/volumes/store/vm-000001.vmdk");
        const fs::path cd = base / "chain";
        fs::create_directories(cd / "away");
        check(write_vmdk_sparse((cd / "away" / "vm.vmdk").string(), root) && write_vmdk_sparse((cd / "vm-000001.vmdk").string(), d1) &&
                  write_vmdk_sparse((cd / "vm-000002.vmdk").string(), d2), "chain written");
        std::string error;
        {
            image::Image img;
            check(open_with(cd / "vm-000002.vmdk", img, error) == image::OpenError::NeedsParent, "a delta without its parent asks for it");
        }
        // put the base beside the deltas and let the reader find the whole chain
        fs::copy_file(cd / "away" / "vm.vmdk", cd / "vm.vmdk");
        {
            image::Image img;
            check(open_with(cd / "vm-000002.vmdk", img, error) == image::OpenError::None, "chain found by CID: " + error);
            check(img.chain().size() == 3 && img.layer() == 0, "three layers listed");
            check(all_equal(read_bytes(img, 0, 65536), 0x32), "newest layer wins");
            check(all_equal(read_bytes(img, 65536, 65536), 0x21), "middle layer");
            check(all_equal(read_bytes(img, 2 * 65536, 65536), 0x12), "base layer");
        }
        {
            image::Image img;
            check(open_with(cd / "vm-000002.vmdk", img, error, {}, 1) == image::OpenError::None, "layer 1 opens");
            check(all_equal(read_bytes(img, 0, 65536), 0x10) && all_equal(read_bytes(img, 65536, 65536), 0x21), "layer 1 is the state before the newest snapshot");
            image::Image deep;
            check(open_with(cd / "vm-000002.vmdk", deep, error, {}, 5) == image::OpenError::Unsupported, "a layer past the chain is refused");
        }
        // explicit parents: the right one and a wrong one
        fs::remove(cd / "vm.vmdk");
        {
            image::Image img;
            check(open_with(cd / "vm-000001.vmdk", img, error, (cd / "away" / "vm.vmdk").string()) == image::OpenError::None &&
                      all_equal(read_bytes(img, 0, 65536), 0x10), "explicit parent");
            image::Image wrong;
            check(open_with(cd / "vm-000001.vmdk", wrong, error, (cd / "vm-000002.vmdk").string()) == image::OpenError::Unsupported &&
                      error.find("not the parent") != std::string::npos, "the wrong parent is refused");
        }
    }

    {   // refusals
        std::string error;
        VmdkSparse v;
        v.capacity_sectors = 256;
        v.grains[0] = grain_of(1);
        check(write_vmdk_sparse((base / "ok.vmdk").string(), v), "plain sparse");
        write_text(base / "sesparse.vmdk", vmdk_descriptor(0x1, 0xFFFFFFFFu, "seSparse", {extent_line(256, "SESPARSE", "ok.vmdk")}));
        write_text(base / "vmfs.vmdk", vmdk_descriptor(0x1, 0xFFFFFFFFu, "vmfs", {extent_line(256, "VMFS", "ok.vmdk")}));
        write_text(base / "up.vmdk", vmdk_descriptor(0x1, 0xFFFFFFFFu, "monolithicFlat", {extent_line(256, "FLAT", "../ok.vmdk") + " 0"}));
        write_text(base / "abs.vmdk", vmdk_descriptor(0x1, 0xFFFFFFFFu, "monolithicFlat", {extent_line(256, "FLAT", "/etc/hostname") + " 0"}));
        write_text(base / "missing.vmdk", vmdk_descriptor(0x1, 0xFFFFFFFFu, "monolithicSparse", {extent_line(256, "SPARSE", "nowhere.vmdk")}));
        for (const char* n : {"sesparse.vmdk", "vmfs.vmdk", "up.vmdk", "abs.vmdk", "missing.vmdk"}) {
            image::Image img;
            check(open_with(base / n, img, error) == image::OpenError::Unsupported && !error.empty(), std::string("refused: ") + n);
        }
        VmdkSparse broken = v;
        broken.break_newline_check = true;
        check(write_vmdk_sparse((base / "text.vmdk").string(), broken), "damaged header written");
        image::Image img;
        check(open_with(base / "text.vmdk", img, error) == image::OpenError::Unsupported && error.find("newline") != std::string::npos,
              "a text-mode-damaged file is refused");
        DiskBytes cowd(2048, 0);
        std::memcpy(cowd.data(), "COWD", 4);
        std::ofstream(base / "cowd.vmdk", std::ios::binary).write(reinterpret_cast<const char*>(cowd.data()), static_cast<std::streamsize>(cowd.size()));
        image::Image c;
        check(open_with(base / "cowd.vmdk", c, error) == image::OpenError::Unsupported && error.find("COWD") != std::string::npos,
              "ESX 3 sparse is refused by name");
        // a truncated sparse file must fail on read, not return garbage
        fs::copy_file(base / "ok.vmdk", base / "cut.vmdk");
        fs::resize_file(base / "cut.vmdk", fs::file_size(base / "cut.vmdk") - 1024);
        image::Image t;
        const bool opened = open_with(base / "cut.vmdk", t, error) == image::OpenError::None;
        check(!opened, "a truncated sparse file is refused");
    }

    {   // a real filesystem image through a VMDK reads back byte for byte
        RecoveryImage fs_image;
        const DiskBytes& bytes = fs_image.bytes();
        check(write_vmdk_of(bytes, (base / "btrfs.vmdk").string(), 0xBEEF), "filesystem VMDK written");
        image::Image img;
        std::string error;
        check(open_with(base / "btrfs.vmdk", img, error) == image::OpenError::None, "filesystem VMDK opens: " + error);
        DiskBytes all(bytes.size());
        check(img.read_at(0, all.data(), all.size(), error) && all == bytes, "the whole filesystem reads back identically");
    }

    fs::remove_all(base);
    if (failures == 0) std::printf("test_vmdk ok\n");
    return failures == 0 ? 0 : 1;
}
