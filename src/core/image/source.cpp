#include "core/image/source.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

namespace bfr::image {

namespace {

constexpr std::uint64_t kBtrfsMagicAt = 0x10000 + 0x40;   // superblock at 64 KiB, magic at +0x40
constexpr std::uint8_t kMagic[8] = {'_', 'B', 'H', 'R', 'f', 'S', '_', 'M'};
constexpr std::size_t kLabelAt = 0x12b;
constexpr std::size_t kTotalBytesAt = 0x70;

std::uint32_t le32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | static_cast<std::uint32_t>(p[1]) << 8 |
           static_cast<std::uint32_t>(p[2]) << 16 | static_cast<std::uint32_t>(p[3]) << 24;
}
std::uint64_t le64(const std::uint8_t* p) {
    return le32(p) | static_cast<std::uint64_t>(le32(p + 4)) << 32;
}

bool probe_btrfs(const Image& image, std::uint64_t offset, std::string* label,
                 std::uint64_t* total_bytes) {
    std::uint8_t magic[8];
    std::string error;
    if (offset > image.media_size() || image.media_size() - offset < kBtrfsMagicAt + 8) return false;
    if (!image.read_at(offset + kBtrfsMagicAt, magic, sizeof magic, error)) return false;
    if (std::memcmp(magic, kMagic, 8) != 0) return false;
    if (label || total_bytes) {
        std::uint8_t sb[0x230];
        const std::uint64_t at = offset + 0x10000;
        if (image.media_size() - at >= sizeof sb && image.read_at(at, sb, sizeof sb, error)) {
            if (label) {
                const char* l = reinterpret_cast<const char*>(sb + kLabelAt);
                std::size_t n = 0;
                while (n < 256 && l[n] != 0) ++n;
                label->assign(l, n);
                for (auto& ch : *label) {
                    if (static_cast<unsigned char>(ch) < 32 || static_cast<unsigned char>(ch) > 126) ch = '?';
                }
            }
            if (total_bytes) *total_bytes = le64(sb + kTotalBytesAt);
        }
    }
    return true;
}

struct Raw {
    std::string scheme;
    std::uint64_t offset;
    std::uint64_t length;
    std::string type;
    std::string name;
};

std::string hex_byte(unsigned v) {
    char buf[8];
    std::snprintf(buf, sizeof buf, "0x%02x", v);
    return buf;
}

std::string guid_text(const std::uint8_t* g) {
    char buf[40];
    std::snprintf(buf, sizeof buf, "%08x-%04x-%04x-%02x%02x-%02x%02x%02x%02x%02x%02x", le32(g),
                  g[4] | g[5] << 8, g[6] | g[7] << 8, g[8], g[9], g[10], g[11], g[12], g[13],
                  g[14], g[15]);
    return buf;
}

std::string gpt_type_name(const std::string& g) {
    if (g == "0fc63daf-8483-4772-8e79-3d69d8477de4") return "Linux filesystem";
    if (g == "e3c9e316-0b5c-4db8-817d-f92df00215ae") return "Microsoft reserved";
    if (g == "ebd0a0a2-b9e5-4433-87c0-68b6b72699c7") return "Microsoft basic data";
    if (g == "c12a7328-f81f-11d2-ba4b-00a0c93ec93b") return "EFI system";
    if (g == "21686148-6449-6e6f-744e-656564454649") return "BIOS boot";
    if (g == "0657fd6d-a4ab-43c4-84e5-0933c84b4f4f") return "Linux swap";
    if (g == "e6d6d379-f507-44c2-a23c-238f2a3df928") return "Linux LVM";
    if (g == "a19d880f-05fc-4d3b-a006-743f0f84911e") return "Linux RAID";
    return g;
}

std::string utf16_name(const std::uint8_t* p, std::size_t units) {
    std::string out;
    for (std::size_t i = 0; i < units; ++i) {
        const unsigned c = p[i * 2] | p[i * 2 + 1] << 8;
        if (c == 0) break;
        out += (c >= 32 && c < 127) ? static_cast<char>(c) : '?';
    }
    return out;
}

bool read_gpt(const Image& image, std::uint64_t header_offset, std::uint32_t sector,
              std::vector<Raw>* out, std::string* note) {
    std::uint8_t h[92];
    std::string error;
    if (!image.read_at(header_offset, h, sizeof h, error)) return false;
    if (std::memcmp(h, "EFI PART", 8) != 0) return false;
    const std::uint64_t entries_lba = le64(h + 72);
    const std::uint32_t count = le32(h + 80);
    const std::uint32_t size = le32(h + 84);
    if (size < 128 || size > 4096 || count == 0 || count > 4096) {
        *note = "GPT header at " + std::to_string(header_offset) + " has implausible entry geometry";
        return false;
    }
    std::vector<std::uint8_t> table(static_cast<std::size_t>(count) * size);
    if (!image.read_at(entries_lba * sector, table.data(), table.size(), error)) {
        *note = "GPT entry array unreadable: " + error;
        return false;
    }
    for (std::uint32_t i = 0; i < count; ++i) {
        const std::uint8_t* e = table.data() + static_cast<std::size_t>(i) * size;
        bool zero = true;
        for (int k = 0; k < 16; ++k) zero = zero && e[k] == 0;
        if (zero) continue;
        const std::uint64_t first = le64(e + 32);
        const std::uint64_t last = le64(e + 40);
        if (last < first) continue;
        Raw r;
        r.scheme = "gpt";
        r.offset = first * sector;
        r.length = (last - first + 1) * sector;
        r.type = gpt_type_name(guid_text(e));
        r.name = utf16_name(e + 56, 36);
        out->push_back(r);
    }
    return true;
}

void read_mbr(const Image& image, std::vector<Raw>* out, bool* protective, std::string* note) {
    std::uint8_t s[512];
    std::string error;
    if (!image.read_at(0, s, sizeof s, error)) return;
    if (s[510] != 0x55 || s[511] != 0xAA) return;

    std::uint64_t extended_base = 0;
    bool any = false;
    for (int i = 0; i < 4; ++i) {
        const std::uint8_t* e = s + 446 + i * 16;
        const unsigned type = e[4];
        const std::uint64_t start = le32(e + 8);
        const std::uint64_t count = le32(e + 12);
        if (type == 0 || count == 0) continue;
        if (type == 0xEE) {
            *protective = true;
            continue;
        }
        any = true;
        if (type == 0x05 || type == 0x0F || type == 0x85) {
            if (extended_base == 0) extended_base = start;
            continue;
        }
        out->push_back(Raw{"mbr", start * 512, count * 512, hex_byte(type), ""});
    }
    if (!any && !*protective) return;

    // Logical partitions: a chain of EBRs, each link relative to the extended base.
    std::uint64_t ebr = extended_base;
    for (int hops = 0; extended_base != 0 && hops < 128; ++hops) {
        std::uint8_t b[512];
        if (!image.read_at(ebr * 512, b, sizeof b, error) || b[510] != 0x55 || b[511] != 0xAA) {
            *note = "extended partition chain stops at sector " + std::to_string(ebr);
            break;
        }
        const std::uint8_t* e1 = b + 446;
        const std::uint8_t* e2 = b + 446 + 16;
        const std::uint64_t start = le32(e1 + 8);
        const std::uint64_t count = le32(e1 + 12);
        if (e1[4] != 0 && count != 0) {
            out->push_back(Raw{"mbr", (ebr + start) * 512, count * 512, hex_byte(e1[4]), ""});
        }
        const std::uint64_t next = le32(e2 + 8);
        if (e2[4] == 0 || next == 0) break;
        ebr = extended_base + next;
    }
}

}  // namespace

Layout discover_layout(const Image& image, bool (*cancelled)(void*), void* cookie) {
    Layout layout;
    layout.table = "none";
    std::vector<Raw> raw;
    bool protective = false;
    std::string note;

    // The table is read from the medium, whatever window the caller had.
    read_mbr(image, &raw, &protective, &note);
    const bool mbr_found = !raw.empty();
    if (!note.empty()) layout.notes.push_back(note);

    std::vector<Raw> gpt;
    bool gpt_found = false;
    for (std::uint32_t sector : {512u, 4096u}) {
        std::string gpt_note;
        if (read_gpt(image, sector, sector, &gpt, &gpt_note)) {
            gpt_found = true;
            break;
        }
        if (!gpt_note.empty()) layout.notes.push_back(gpt_note);
    }
    if (!gpt_found && image.media_size() > 8192) {
        for (std::uint32_t sector : {512u, 4096u}) {
            std::string gpt_note;
            if (read_gpt(image, image.media_size() - sector, sector, &gpt, &gpt_note)) {
                gpt_found = true;
                layout.notes.push_back("primary GPT unreadable; using the backup GPT at the end of the medium");
                break;
            }
        }
    }
    if (gpt_found) {
        // A protective MBR describes the same space; list the GPT entries only.
        if (protective || !mbr_found) raw.clear();
        for (auto& g : gpt) raw.push_back(g);
        layout.table = mbr_found && !protective ? "gpt+mbr" : "gpt";
    } else if (mbr_found) {
        layout.table = "mbr";
    } else if (protective) {
        layout.notes.push_back("protective MBR present but no readable GPT");
    }
    if (layout.table == "none") layout.notes.push_back("no partition table found");

    std::sort(raw.begin(), raw.end(), [](const Raw& a, const Raw& b) { return a.offset < b.offset; });

    auto add = [&](const Raw& r) {
        PartitionInfo p;
        p.index = static_cast<int>(layout.partitions.size()) + 1;
        p.scheme = r.scheme;
        p.offset = r.offset;
        p.length = r.length;
        p.type = r.type;
        p.name = r.name;
        std::uint64_t total = 0;
        p.btrfs = probe_btrfs(image, r.offset, &p.btrfs_label, &total);
        layout.partitions.push_back(std::move(p));
    };
    for (const auto& r : raw) {
        if (r.offset >= image.media_size()) {
            layout.notes.push_back("a table entry at " + std::to_string(r.offset) +
                                   " lies beyond the end of the medium (truncated image?)");
            continue;
        }
        Raw clipped = r;
        if (clipped.offset + clipped.length > image.media_size()) {
            clipped.length = image.media_size() - clipped.offset;
            layout.notes.push_back("the partition at " + std::to_string(r.offset) +
                                   " extends past the end of the medium; clipped");
        }
        add(clipped);
    }

    bool any_btrfs = std::any_of(layout.partitions.begin(), layout.partitions.end(),
                                 [](const PartitionInfo& p) { return p.btrfs; });
    if (any_btrfs) return layout;

    // Nothing in the tables (or no table at all): probe the medium directly.
    layout.notes.push_back("no btrfs volume named by a table; probing the medium for one");
    auto known = [&](std::uint64_t at) {
        for (const auto& p : layout.partitions) {
            if (p.offset == at) return true;
        }
        return false;
    };
    auto try_offset = [&](std::uint64_t at) {
        if (known(at)) return;
        std::string label;
        std::uint64_t total = 0;
        if (!probe_btrfs(image, at, &label, &total)) return;
        PartitionInfo p;
        p.index = static_cast<int>(layout.partitions.size()) + 1;
        p.scheme = at == 0 ? "whole" : "scan";
        p.offset = at;
        p.length = total != 0 && at + total <= image.media_size() ? total : image.media_size() - at;
        p.length_estimated = true;
        p.type = "btrfs (found by probing)";
        p.btrfs = true;
        p.btrfs_label = label;
        layout.partitions.push_back(std::move(p));
    };
    try_offset(0);
    for (std::uint64_t at = 512; at < (2u << 20); at += 512) try_offset(at);
    for (std::uint64_t at = 2u << 20; at < image.media_size(); at += (1u << 20)) {
        if (cancelled && (at & ((1ull << 30) - 1)) == 0 && cancelled(cookie)) {
            layout.notes.push_back("probe cancelled");
            break;
        }
        try_offset(at);
    }
    std::sort(layout.partitions.begin(), layout.partitions.end(),
              [](const PartitionInfo& a, const PartitionInfo& b) { return a.offset < b.offset; });
    for (std::size_t i = 0; i < layout.partitions.size(); ++i) layout.partitions[i].index = static_cast<int>(i) + 1;
    return layout;
}

OpenError reopen_recorded(const std::string& path, std::uint64_t media_size, std::uint64_t offset,
                          std::uint64_t length, Image& image, std::string& error,
                          const OpenOptions& options) {
    const OpenError opened = Image::open_readonly(path, image, error, options);
    if (opened != OpenError::None) return opened;
    if (media_size != 0 && image.media_size() != media_size) {
        error = "the image no longer has the size recorded at scan time";
        return OpenError::Unreadable;
    }
    const std::uint64_t len = length != 0 ? length : image.media_size() - std::min(offset, image.media_size());
    if (offset != 0 || len != image.media_size()) {
        if (!image.set_window(offset, len, error)) return OpenError::Unreadable;
    }
    return OpenError::None;
}

OpenError open_source(const std::string& path, const SourceSelection& selection, Image& image,
                      SelectResult& result) {
    result = SelectResult{};
    OpenOptions oo;
    oo.parent = selection.vdi_parent;
    oo.layer = selection.vdi_layer;
    const OpenError opened = Image::open_readonly(path, image, result.error, oo);
    if (opened != OpenError::None) {
        result.outcome = SelectOutcome::OpenFailed;
        return opened;
    }

    if (selection.offset) {
        const std::uint64_t off = *selection.offset;
        const std::uint64_t len = selection.length ? *selection.length
                                                   : (off <= image.media_size() ? image.media_size() - off : 0);
        if (!image.set_window(off, len, result.error)) {
            result.outcome = SelectOutcome::BadRange;
            return OpenError::None;
        }
        result.window_set = off != 0 || len != image.media_size();
        result.chosen.offset = off;
        result.chosen.length = len;
        result.chosen.scheme = "manual";
        return OpenError::None;
    }

    result.layout = discover_layout(image);
    const auto& parts = result.layout.partitions;

    const PartitionInfo* pick = nullptr;
    if (selection.partition) {
        const int n = *selection.partition;
        if (n < 1 || n > static_cast<int>(parts.size())) {
            result.outcome = SelectOutcome::NoSuchPartition;
            result.error = "there is no partition " + std::to_string(n) + " (the image has " +
                           std::to_string(parts.size()) + " listed region(s))";
            return OpenError::None;
        }
        pick = &parts[static_cast<std::size_t>(n - 1)];
    } else {
        int btrfs_count = 0;
        for (const auto& p : parts) {
            if (p.btrfs) {
                ++btrfs_count;
                pick = &p;
            }
        }
        if (btrfs_count > 1) {
            result.outcome = SelectOutcome::Ambiguous;
            result.error = "the image holds " + std::to_string(btrfs_count) +
                           " btrfs volumes; choose one with --partition N (see `info`)";
            return OpenError::None;
        }
        if (btrfs_count == 0) pick = nullptr;
    }

    if (pick == nullptr) {
        // Nothing found: leave the whole medium as the window and let the scan say why.
        result.chosen.offset = 0;
        result.chosen.length = image.media_size();
        result.chosen.scheme = "whole";
        return OpenError::None;
    }
    if (!image.set_window(pick->offset, pick->length, result.error)) {
        result.outcome = SelectOutcome::BadRange;
        return OpenError::None;
    }
    result.chosen = *pick;
    result.window_set = pick->offset != 0 || pick->length != image.media_size();
    return OpenError::None;
}

}  // namespace bfr::image
