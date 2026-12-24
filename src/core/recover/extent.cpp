#include "core/recover/extent.h"

#include <algorithm>
#include <cstring>

#include "core/metadata/ondisk.h"
#include "core/util/endian.h"

#ifdef BFR_HAVE_ZLIB
#include <zlib.h>
#endif
#ifdef BFR_HAVE_ZSTD
#include <zstd.h>
#endif
#ifdef BFR_HAVE_LZO
#include <lzo/lzo1x.h>
#endif

namespace bfr::recover {

using util::le32;
using util::le64;
namespace ex = ondisk::extent;

bool operator==(const FileExtent& a, const FileExtent& b) {
    return a.file_offset == b.file_offset && a.ram_bytes == b.ram_bytes &&
           a.compression == b.compression && a.type == b.type && a.disk_bytenr == b.disk_bytenr &&
           a.disk_num_bytes == b.disk_num_bytes && a.offset == b.offset &&
           a.num_bytes == b.num_bytes && a.inline_data == b.inline_data;
}

namespace {
constexpr std::uint64_t kMaxRamBytes = 128ULL << 20;  // sanity bound for one extent
}

bool decode_file_extent(std::uint64_t file_offset, const std::uint8_t* data, std::size_t size,
                        FileExtent* out, std::string* detail) {
    auto fail = [&](const char* why) {
        if (detail != nullptr) *detail = why;
        return false;
    };
    if (size < ex::inline_data) return fail("file extent item shorter than its fixed header");
    FileExtent e;
    e.file_offset = file_offset;
    e.generation = le64(data + ex::generation);
    e.ram_bytes = le64(data + ex::ram_bytes);
    e.compression = data[ex::compression];
    e.type = data[ex::type];
    if (data[ex::encryption] != 0 || (data[ex::other_encoding] | data[ex::other_encoding + 1]) != 0) {
        return fail("encrypted or other-encoded extent");
    }
    if (e.compression > ondisk::kCompressZstd) return fail("unknown compression type");
    if (e.ram_bytes > kMaxRamBytes && e.type == ondisk::kExtentInline) return fail("implausible inline size");

    if (e.type == ondisk::kExtentInline) {
        e.inline_data.assign(data + ex::inline_data, data + size);
        e.num_bytes = e.ram_bytes;
        e.disk_num_bytes = e.inline_data.size();
    } else if (e.type == ondisk::kExtentRegular || e.type == ondisk::kExtentPrealloc) {
        if (size < ondisk::kFileExtentRegularSize) return fail("regular extent item is short");
        e.disk_bytenr = le64(data + ex::disk_bytenr);
        e.disk_num_bytes = le64(data + ex::disk_num_bytes);
        e.offset = le64(data + ex::offset);
        e.num_bytes = le64(data + ex::num_bytes);
        if (e.num_bytes > kMaxRamBytes * 64) return fail("implausible extent length");
        if (e.compression != 0 && e.ram_bytes > kMaxRamBytes) return fail("implausible decompressed size");
        if (e.offset > e.ram_bytes && e.compression != 0) return fail("extent offset beyond its data");
        if (e.compression == 0 && e.disk_bytenr != 0 && e.offset + e.num_bytes > e.disk_num_bytes) {
            return fail("extent range beyond its disk allocation");
        }
    } else {
        return fail("unknown extent type");
    }
    *out = std::move(e);
    return true;
}

const char* compression_name(std::uint8_t compression) {
    switch (compression) {
        case ondisk::kCompressNone: return "none";
        case ondisk::kCompressZlib: return "zlib";
        case ondisk::kCompressLzo: return "lzo";
        case ondisk::kCompressZstd: return "zstd";
    }
    return "unknown";
}

bool compression_supported(std::uint8_t compression) {
    switch (compression) {
        case ondisk::kCompressNone: return true;
#ifdef BFR_HAVE_ZLIB
        case ondisk::kCompressZlib: return true;
#endif
#ifdef BFR_HAVE_ZSTD
        case ondisk::kCompressZstd: return true;
#endif
#ifdef BFR_HAVE_LZO
        case ondisk::kCompressLzo: return true;
#endif
        default: return false;
    }
}

#ifdef BFR_HAVE_LZO
namespace {
// btrfs LZO: u32 total length (header included), then segments of
// [u32 length][lzo1x data -> at most one sector]. A segment header never
// straddles a sector boundary, so a header that would is preceded by padding.
bool lzo_decode(const std::uint8_t* in, std::size_t in_len, std::size_t out_len,
                std::uint32_t sectorsize, std::vector<std::uint8_t>* out, std::string* error) {
    if (in_len < 4) { *error = "lzo stream shorter than its header"; return false; }
    if (lzo_init() != LZO_E_OK) { *error = "lzo_init failed"; return false; }
    const std::uint32_t total = le32(in);
    if (total > in_len || total < 4) { *error = "lzo total length is inconsistent"; return false; }
    std::size_t at = 4;
    out->clear();
    out->reserve(out_len);
    while (at < total && out->size() < out_len) {
        const std::size_t sector_left = sectorsize - (at % sectorsize);
        if (sector_left < 4) at += sector_left;
        if (at + 4 > total) break;
        const std::uint32_t seg = le32(in + at);
        at += 4;
        if (seg == 0 || at + seg > total) { *error = "lzo segment length is inconsistent"; return false; }
        std::vector<std::uint8_t> chunk(sectorsize);
        lzo_uint produced = chunk.size();
        if (lzo1x_decompress_safe(in + at, seg, chunk.data(), &produced, nullptr) != LZO_E_OK) {
            *error = "lzo segment failed to decompress";
            return false;
        }
        out->insert(out->end(), chunk.begin(), chunk.begin() + static_cast<std::ptrdiff_t>(produced));
        at += seg;
    }
    if (out->size() < out_len) { *error = "lzo stream ended before the extent was complete"; return false; }
    out->resize(out_len);
    return true;
}
}  // namespace
#endif

bool decompress(std::uint8_t compression, const std::uint8_t* in, std::size_t in_len,
                std::size_t out_len, std::uint32_t sectorsize, std::vector<std::uint8_t>* out,
                std::string* error) {
    (void)sectorsize;
    if (compression == ondisk::kCompressNone) {
        out->assign(in, in + std::min(in_len, out_len));
        if (out->size() != out_len) { *error = "stored extent shorter than expected"; return false; }
        return true;
    }
    if (!compression_supported(compression)) {
        *error = std::string(compression_name(compression)) +
                 " support was not compiled into this build";
        return false;
    }
    out->assign(out_len, 0);
#ifdef BFR_HAVE_ZLIB
    if (compression == ondisk::kCompressZlib) {
        uLongf produced = static_cast<uLongf>(out_len);
        const int rc = uncompress(out->data(), &produced, in, static_cast<uLong>(in_len));
        if (rc != Z_OK) { *error = "zlib: extent failed to decompress"; return false; }
        if (produced != out_len) { *error = "zlib: extent decompressed to the wrong size"; return false; }
        return true;
    }
#endif
#ifdef BFR_HAVE_ZSTD
    if (compression == ondisk::kCompressZstd) {
        const std::size_t produced = ZSTD_decompress(out->data(), out_len, in, in_len);
        if (ZSTD_isError(produced)) { *error = "zstd: extent failed to decompress"; return false; }
        if (produced != out_len) { *error = "zstd: extent decompressed to the wrong size"; return false; }
        return true;
    }
#endif
#ifdef BFR_HAVE_LZO
    if (compression == ondisk::kCompressLzo) return lzo_decode(in, in_len, out_len, sectorsize, out, error);
#endif
    *error = "unsupported compression";
    return false;
}

}  // namespace bfr::recover
