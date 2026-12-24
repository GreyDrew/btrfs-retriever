// Test helpers: put a filesystem image inside an MBR or GPT disk, and write E01 files.
// The E01 writer follows the same format description as the reader, so it proves
// internal consistency, not compatibility with EnCase/FTK output.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "core/image/ewf.h"
#ifdef BFR_HAVE_ZLIB
#include <zlib.h>
#endif

namespace bfr::testing {

using DiskBytes = std::vector<std::uint8_t>;

inline void le32(std::uint8_t* p, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) p[i] = static_cast<std::uint8_t>(v >> (8 * i));
}
inline void le64(std::uint8_t* p, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) p[i] = static_cast<std::uint8_t>(v >> (8 * i));
}

struct Placed {
    const DiskBytes* data;
    std::uint64_t start_lba;
};

inline DiskBytes blank_disk(std::uint64_t size) { return DiskBytes(size, 0); }

inline void place(DiskBytes& disk, const DiskBytes& data, std::uint64_t byte_offset) {
    std::memcpy(disk.data() + byte_offset, data.data(), data.size());
}

// One MBR entry per placed region (type 0x83), signature 55 AA.
inline void write_mbr(DiskBytes& disk, const std::vector<Placed>& parts) {
    for (std::size_t i = 0; i < parts.size() && i < 4; ++i) {
        std::uint8_t* e = disk.data() + 446 + i * 16;
        e[4] = 0x83;
        le32(e + 8, static_cast<std::uint32_t>(parts[i].start_lba));
        le32(e + 12, static_cast<std::uint32_t>(parts[i].data->size() / 512));
    }
    disk[510] = 0x55;
    disk[511] = 0xAA;
}

inline void write_gpt_header(DiskBytes& disk, std::uint64_t header_lba, std::uint64_t entries_lba,
                             const std::vector<Placed>& parts) {
    static const std::uint8_t linux_fs[16] = {0xAF, 0x3D, 0xC6, 0x0F, 0x83, 0x84, 0x72, 0x47,
                                              0x8E, 0x79, 0x3D, 0x69, 0xD8, 0x47, 0x7D, 0xE4};
    for (std::size_t i = 0; i < parts.size(); ++i) {
        std::uint8_t* e = disk.data() + entries_lba * 512 + i * 128;
        std::memcpy(e, linux_fs, 16);
        e[16] = static_cast<std::uint8_t>(i + 1);
        le64(e + 32, parts[i].start_lba);
        le64(e + 40, parts[i].start_lba + parts[i].data->size() / 512 - 1);
        const char name[] = "vol";
        for (int k = 0; name[k]; ++k) e[56 + k * 2] = static_cast<std::uint8_t>(name[k]);
    }
    std::uint8_t* h = disk.data() + header_lba * 512;
    std::memcpy(h, "EFI PART", 8);
    le32(h + 8, 0x00010000);
    le32(h + 12, 92);
    le64(h + 24, header_lba);
    le64(h + 72, entries_lba);
    le32(h + 80, 128);
    le32(h + 84, 128);
}

// Protective MBR + primary GPT (+ backup GPT at the end unless `primary_damaged`).
inline void write_gpt(DiskBytes& disk, const std::vector<Placed>& parts, bool primary_damaged = false) {
    disk[446 + 4] = 0xEE;
    le32(disk.data() + 446 + 8, 1);
    le32(disk.data() + 446 + 12, static_cast<std::uint32_t>(disk.size() / 512 - 1));
    disk[510] = 0x55;
    disk[511] = 0xAA;
    if (!primary_damaged) write_gpt_header(disk, 1, 2, parts);
    const std::uint64_t last = disk.size() / 512 - 1;
    write_gpt_header(disk, last, last - 33, parts);
}

inline std::uint32_t test_adler(const std::uint8_t* d, std::size_t n) { return bfr::image::adler32(d, n); }

struct Section {
    std::string type;
    DiskBytes data;
};

// Writes `media` as an E01 set. `segments` > 1 splits the chunks. Every second chunk is
// stored compressed (when zlib is available); the rest are stored raw with an adler32.
// `media_bytes` may be smaller than media.size() rounded to chunks: the volume section
// then says so. Returns the first segment's path.
inline std::string write_e01(const DiskBytes& media, const std::string& stem, int segments = 1,
                             std::uint32_t sectors_per_chunk = 64) {
    const std::uint32_t chunk = sectors_per_chunk * 512u;
    const std::uint64_t chunk_count = (media.size() + chunk - 1) / chunk;
    std::vector<std::string> paths;
    std::uint64_t next_chunk = 0;
    const std::uint64_t per_segment = (chunk_count + static_cast<std::uint64_t>(segments) - 1) / static_cast<std::uint64_t>(segments);

    for (int seg = 0; seg < segments; ++seg) {
        char ext[16];
        std::snprintf(ext, sizeof ext, ".E%02d", (seg + 1) % 100);
        const std::string path = stem + ext;
        paths.push_back(path);

        DiskBytes file(13, 0);
        static const std::uint8_t sig[8] = {'E', 'V', 'F', 0x09, 0x0d, 0x0a, 0xff, 0x00};
        std::memcpy(file.data(), sig, 8);
        file[8] = 1;
        file[9] = static_cast<std::uint8_t>(seg + 1);

        auto append_section = [&](const std::string& type, const DiskBytes& data, bool last) {
            const std::uint64_t at = file.size();
            const std::uint64_t size = 76 + data.size();
            DiskBytes d(76, 0);
            std::memcpy(d.data(), type.data(), type.size());
            le64(d.data() + 16, last ? at : at + size);
            le64(d.data() + 24, last ? 76 : size);
            le32(d.data() + 72, test_adler(d.data(), 72));
            file.insert(file.end(), d.begin(), d.end());
            file.insert(file.end(), data.begin(), data.end());
        };

        if (seg == 0) {
            append_section("header", DiskBytes{'1', '\n', 'm', 'a', 'i', 'n', '\n'}, false);
            DiskBytes vol(1052, 0);
            vol[0] = 1;
            le32(vol.data() + 4, static_cast<std::uint32_t>(chunk_count));
            le32(vol.data() + 8, sectors_per_chunk);
            le32(vol.data() + 12, 512);
            le64(vol.data() + 16, media.size() / 512);
            le32(vol.data() + 1048, test_adler(vol.data(), 1048));
            append_section("volume", vol, false);
        } else {
            append_section("data", DiskBytes(94, 0), false);
        }

        // Chunks of this segment.
        const std::uint64_t first = next_chunk;
        const std::uint64_t count = std::min<std::uint64_t>(per_segment, chunk_count - first);
        next_chunk += count;
        DiskBytes sectors;
        std::vector<std::uint32_t> entries;
        const std::uint64_t sectors_at = file.size();
        const std::uint64_t data_start = sectors_at + 76;
        for (std::uint64_t c = 0; c < count; ++c) {
            const std::uint64_t global = first + c;
            const std::uint64_t from = global * chunk;
            const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(chunk, media.size() - from));
            DiskBytes stored;
            bool compressed = false;
#ifdef BFR_HAVE_ZLIB
            if (global % 2 == 1) {
                uLongf out_len = compressBound(static_cast<uLong>(n));
                stored.resize(out_len);
                compress2(stored.data(), &out_len, media.data() + from, static_cast<uLong>(n), 6);
                stored.resize(out_len);
                compressed = true;
            }
#endif
            if (!compressed) {
                stored.assign(media.begin() + static_cast<std::ptrdiff_t>(from),
                              media.begin() + static_cast<std::ptrdiff_t>(from + n));
                std::uint8_t sum[4];
                le32(sum, test_adler(stored.data(), stored.size()));
                stored.insert(stored.end(), sum, sum + 4);
            }
            const std::uint32_t off = static_cast<std::uint32_t>(data_start + sectors.size());
            entries.push_back(off | (compressed ? 0x80000000u : 0u));
            sectors.insert(sectors.end(), stored.begin(), stored.end());
        }
        append_section("sectors", sectors, false);

        DiskBytes table(24 + entries.size() * 4 + 4, 0);
        le32(table.data(), static_cast<std::uint32_t>(entries.size()));
        le32(table.data() + 20, test_adler(table.data(), 20));
        for (std::size_t i = 0; i < entries.size(); ++i) le32(table.data() + 24 + i * 4, entries[i]);
        le32(table.data() + 24 + entries.size() * 4,
             test_adler(table.data() + 24, entries.size() * 4));
        append_section("table", table, false);
        append_section("table2", table, false);
        append_section(seg + 1 == segments ? "done" : "next", DiskBytes{}, true);

        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    }
    return paths.front();
}

// Writes `media` as a VirtualBox VDI 1.1 image with the offsets from the format description
// (not by calling the reader). Dynamic images leave all-zero blocks unallocated and mark
// every fourth of those "discarded"; fixed images store every block in order.
struct VdiOptions {
    bool fixed = false;
    bool differencing = false;   // sets the parent UUID
    std::uint32_t block_extra = 0;
};

inline std::string write_vdi(const DiskBytes& media, const std::string& path, const VdiOptions& options = {}) {
    constexpr std::uint32_t kBlock = 1u << 20;
    const std::uint32_t blocks = static_cast<std::uint32_t>((media.size() + kBlock - 1) / kBlock);
    const std::uint32_t map_offset = 512;
    const std::uint32_t map_bytes = (blocks * 4 + 511) / 512 * 512;
    const std::uint32_t data_offset = map_offset + map_bytes;

    DiskBytes head(data_offset, 0);
    const char text[] = "<<< Oracle VM VirtualBox Disk Image >>>\n";
    std::memcpy(head.data(), text, sizeof text - 1);
    le32(head.data() + 64, 0xBEDA107F);
    le32(head.data() + 68, 0x00010001);
    le32(head.data() + 72, 400);
    le32(head.data() + 76, options.differencing ? 4 : (options.fixed ? 2 : 1));
    le32(head.data() + 340, map_offset);
    le32(head.data() + 344, data_offset);
    le32(head.data() + 360, 512);
    le64(head.data() + 368, media.size());
    le32(head.data() + 376, kBlock);
    le32(head.data() + 380, options.block_extra);
    le32(head.data() + 384, blocks);
    if (options.differencing) head[440] = 0x42;

    DiskBytes body;
    std::uint32_t stored = 0, skipped = 0;
    for (std::uint32_t b = 0; b < blocks; ++b) {
        const std::size_t from = static_cast<std::size_t>(b) * kBlock;
        DiskBytes block(kBlock, 0);
        const std::size_t n = std::min<std::size_t>(kBlock, media.size() - from);
        std::copy_n(media.begin() + static_cast<std::ptrdiff_t>(from), n, block.begin());
        const bool zero = std::all_of(block.begin(), block.end(), [](std::uint8_t v) { return v == 0; });
        if (zero && !options.fixed) {
            le32(head.data() + map_offset + b * 4, (skipped++ % 4 == 3) ? 0xFFFFFFFEu : 0xFFFFFFFFu);
        } else {
            le32(head.data() + map_offset + b * 4, stored++);
            body.insert(body.end(), block.begin(), block.end());
        }
    }
    le32(head.data() + 388, stored);
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(head.data()), static_cast<std::streamsize>(head.size()));
    out.write(reinterpret_cast<const char*>(body.data()), static_cast<std::streamsize>(body.size()));
    return out ? path : std::string();
}

// One VDI layer, written from the format description. `blocks` maps a block index to its
// 1 MiB of data; `discarded` blocks are marked 0xFFFFFFFE; every other block is unallocated.
// parent_id != 0 makes a differencing image whose parent UUID (or link UUID when via_link)
// is that id; the image UUID is `id` in the first byte.
struct VdiLayer {
    std::uint32_t block_count = 4;
    std::map<std::uint32_t, DiskBytes> blocks;
    std::set<std::uint32_t> discarded;
    std::uint8_t id = 1;
    std::uint8_t parent_id = 0;
    bool via_link = false;
};

inline std::string write_vdi_layer(const VdiLayer& layer, const std::string& path) {
    constexpr std::uint32_t kBlock = 1u << 20;
    const std::uint32_t map_offset = 512;
    const std::uint32_t map_bytes = (layer.block_count * 4 + 511) / 512 * 512;
    const std::uint32_t data_offset = map_offset + map_bytes;
    DiskBytes head(data_offset, 0);
    const char text[] = "<<< Oracle VM VirtualBox Disk Image >>>\n";
    std::memcpy(head.data(), text, sizeof text - 1);
    le32(head.data() + 64, 0xBEDA107F);
    le32(head.data() + 68, 0x00010001);
    le32(head.data() + 72, 400);
    le32(head.data() + 76, layer.parent_id ? 4 : 1);
    le32(head.data() + 340, map_offset);
    le32(head.data() + 344, data_offset);
    le32(head.data() + 360, 512);
    le64(head.data() + 368, static_cast<std::uint64_t>(layer.block_count) * kBlock);
    le32(head.data() + 376, kBlock);
    le32(head.data() + 384, layer.block_count);
    head[392] = layer.id;
    if (layer.parent_id) head[layer.via_link ? 424 : 440] = layer.parent_id;
    DiskBytes body;
    std::uint32_t stored = 0;
    for (std::uint32_t b = 0; b < layer.block_count; ++b) {
        const auto it = layer.blocks.find(b);
        if (it != layer.blocks.end()) {
            le32(head.data() + map_offset + b * 4, stored++);
            DiskBytes block = it->second;
            block.resize(kBlock, 0);
            body.insert(body.end(), block.begin(), block.end());
        } else {
            le32(head.data() + map_offset + b * 4, layer.discarded.count(b) ? 0xFFFFFFFEu : 0xFFFFFFFFu);
        }
    }
    le32(head.data() + 388, stored);
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(head.data()), static_cast<std::streamsize>(head.size()));
    out.write(reinterpret_cast<const char*>(body.data()), static_cast<std::streamsize>(body.size()));
    return out ? path : std::string();
}

// ---- VMware VMDK ----------------------------------------------------------------------
// The writers follow the same format description as the reader (libyal libvmdk + Kaitai), so
// they show internal consistency, not compatibility with files VMware wrote.
inline std::string vmdk_descriptor(std::uint32_t cid, std::uint32_t parent_cid, const std::string& create_type,
                                   const std::vector<std::string>& extent_lines, const std::string& parent_hint = {}) {
    const auto hex = [](std::uint32_t v) {
        char b[16];
        std::snprintf(b, sizeof b, "%08x", v);
        return std::string(b);
    };
    std::string t = "# Disk DescriptorFile\nversion=1\nencoding=\"UTF-8\"\nCID=" + hex(cid) + "\nparentCID=" + hex(parent_cid) +
                    "\ncreateType=\"" + create_type + "\"\n";
    if (!parent_hint.empty()) t += "parentFileNameHint=\"" + parent_hint + "\"\n";
    t += "\n# Extent description\n";
    for (const auto& l : extent_lines) t += l + "\n";
    t += "\n# The Disk Data Base\n#DDB\n\nddb.virtualHWVersion = \"4\"\n";
    return t;
}

struct VmdkSparse {
    std::uint64_t capacity_sectors = 4096;
    std::uint32_t grain_sectors = 128;
    std::uint32_t gtes = 512;
    std::map<std::uint64_t, DiskBytes> grains;  // grain index -> grain bytes
    std::set<std::uint64_t> zero_grains;        // table entry 1 (with the zeroed flag)
    std::string descriptor;                     // embedded descriptor; empty = none
    bool stream = false;                        // stream optimized: compressed grains, footer header
    bool zlib_wrapper = true;                   // stream only: zlib-wrapped or raw deflate
    bool zeroed_flag = false;
    bool break_newline_check = false;
};

inline bool vmdk_pack(const DiskBytes& in, bool wrapper, DiskBytes* out) {
#ifdef BFR_HAVE_ZLIB
    z_stream z;
    std::memset(&z, 0, sizeof z);
    if (deflateInit2(&z, 6, Z_DEFLATED, wrapper ? 15 : -15, 8, Z_DEFAULT_STRATEGY) != Z_OK) return false;
    out->assign(deflateBound(&z, static_cast<uLong>(in.size())) + 64, 0);
    z.next_in = const_cast<Bytef*>(in.data());
    z.avail_in = static_cast<uInt>(in.size());
    z.next_out = out->data();
    z.avail_out = static_cast<uInt>(out->size());
    const int rc = deflate(&z, Z_FINISH);
    out->resize(z.total_out);
    deflateEnd(&z);
    return rc == Z_STREAM_END;
#else
    (void)in; (void)wrapper; (void)out;
    return false;
#endif
}

inline bool write_vmdk_sparse(const std::string& path, const VmdkSparse& v) {
    const std::uint64_t grain_bytes = static_cast<std::uint64_t>(v.grain_sectors) * 512;
    const std::uint64_t span = static_cast<std::uint64_t>(v.grain_sectors) * v.gtes;
    const std::uint64_t gd_entries = (v.capacity_sectors + span - 1) / span;
    DiskBytes file(512, 0);
    const auto pad = [&file]() { while (file.size() % 512) file.push_back(0); };
    std::uint64_t desc_sector = 0, desc_sectors = 0;
    if (!v.descriptor.empty()) {
        desc_sector = 1;
        file.insert(file.end(), v.descriptor.begin(), v.descriptor.end());
        pad();
        desc_sectors = file.size() / 512 - 1;
    }
    std::map<std::uint64_t, std::uint32_t> entry;
    for (const auto& g : v.grains) {
        DiskBytes data = g.second;
        data.resize(static_cast<std::size_t>(grain_bytes), 0);
        entry[g.first] = static_cast<std::uint32_t>(file.size() / 512);
        if (v.stream) {
            DiskBytes packed;
            if (!vmdk_pack(data, v.zlib_wrapper, &packed)) return false;
            std::uint8_t marker[12];
            le64(marker, g.first * v.grain_sectors);
            le32(marker + 8, static_cast<std::uint32_t>(packed.size()));
            file.insert(file.end(), marker, marker + 12);
            file.insert(file.end(), packed.begin(), packed.end());
        } else {
            file.insert(file.end(), data.begin(), data.end());
        }
        pad();
    }
    for (std::uint64_t z : v.zero_grains) entry[z] = 1;
    const auto marker_sector = [&](std::uint32_t type) {
        DiskBytes m(512, 0);
        le32(m.data() + 12, type);
        file.insert(file.end(), m.begin(), m.end());
    };
    std::vector<std::uint32_t> directory(static_cast<std::size_t>(gd_entries), 0);
    for (std::uint64_t d = 0; d < gd_entries; ++d) {
        bool any = false;
        for (const auto& e : entry) any = any || e.first / v.gtes == d;
        if (!any) continue;
        if (v.stream) marker_sector(1);
        directory[static_cast<std::size_t>(d)] = static_cast<std::uint32_t>(file.size() / 512);
        DiskBytes table(static_cast<std::size_t>(v.gtes) * 4, 0);
        for (const auto& e : entry) {
            if (e.first / v.gtes == d) le32(table.data() + (e.first % v.gtes) * 4, e.second);
        }
        file.insert(file.end(), table.begin(), table.end());
        pad();
    }
    if (v.stream) marker_sector(2);
    const std::uint64_t gd_sector = file.size() / 512;
    for (std::uint32_t d : directory) {
        std::uint8_t b[4];
        le32(b, d);
        file.insert(file.end(), b, b + 4);
    }
    pad();
    const auto header = [&](std::uint64_t gd) {
        DiskBytes h(512, 0);
        le32(h.data(), 0x564D444B);
        le32(h.data() + 4, v.zeroed_flag ? 2 : 1);
        std::uint32_t flags = 1;
        if (v.zeroed_flag) flags |= 4;
        if (v.stream) flags |= 0x10000 | 0x20000;
        le32(h.data() + 8, flags);
        le64(h.data() + 12, v.capacity_sectors);
        le64(h.data() + 20, v.grain_sectors);
        le64(h.data() + 28, desc_sector);
        le64(h.data() + 36, desc_sectors);
        le32(h.data() + 44, v.gtes);
        le64(h.data() + 56, gd);
        h[73] = '\n';
        h[74] = ' ';
        h[75] = '\r';
        h[76] = v.break_newline_check ? '\r' : '\n';
        h[77] = v.stream ? 1 : 0;
        return h;
    };
    if (v.stream) {
        marker_sector(3);
        const DiskBytes footer = header(gd_sector);
        file.insert(file.end(), footer.begin(), footer.end());
        marker_sector(0);  // end of stream
        const DiskBytes first = header(0xFFFFFFFFFFFFFFFFull);
        std::copy(first.begin(), first.end(), file.begin());
    } else {
        const DiskBytes first = header(gd_sector);
        std::copy(first.begin(), first.end(), file.begin());
    }
    std::ofstream out(path, std::ios::binary);
    out.write(reinterpret_cast<const char*>(file.data()), static_cast<std::streamsize>(file.size()));
    return static_cast<bool>(out);
}

// A whole disk image as a monolithic sparse VMDK (all-zero grains are left unallocated).
inline bool write_vmdk_of(const DiskBytes& disk, const std::string& path, std::uint32_t cid) {
    VmdkSparse v;
    v.capacity_sectors = (disk.size() + 511) / 512;
    const std::uint64_t grain_bytes = static_cast<std::uint64_t>(v.grain_sectors) * 512;
    for (std::uint64_t g = 0; g * grain_bytes < disk.size(); ++g) {
        const std::size_t from = static_cast<std::size_t>(g * grain_bytes);
        const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(grain_bytes, disk.size() - from));
        if (std::all_of(disk.begin() + static_cast<std::ptrdiff_t>(from), disk.begin() + static_cast<std::ptrdiff_t>(from + n),
                        [](std::uint8_t b) { return b == 0; })) continue;
        v.grains[g] = DiskBytes(disk.begin() + static_cast<std::ptrdiff_t>(from), disk.begin() + static_cast<std::ptrdiff_t>(from + n));
    }
    const std::string name = path.substr(path.find_last_of("/\\") == std::string::npos ? 0 : path.find_last_of("/\\") + 1);
    v.descriptor = vmdk_descriptor(cid, 0xFFFFFFFFu, "monolithicSparse",
                                   {"RW " + std::to_string(v.capacity_sectors) + " SPARSE \"" + name + "\""});
    return write_vmdk_sparse(path, v);
}

}  // namespace bfr::testing
