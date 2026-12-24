#include "core/image/ewf.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <filesystem>

#ifdef BFR_HAVE_ZLIB
#include <zlib.h>
#endif

namespace bfr::image {

namespace {

constexpr std::uint8_t kEvf[8] = {'E', 'V', 'F', 0x09, 0x0d, 0x0a, 0xff, 0x00};
constexpr std::uint8_t kLvf[8] = {'L', 'V', 'F', 0x09, 0x0d, 0x0a, 0xff, 0x00};
constexpr std::uint8_t kEvf2[8] = {'E', 'V', 'F', '2', 0x0d, 0x0a, 0x81, 0x00};
constexpr std::size_t kFileHeader = 13;
constexpr std::size_t kDescriptor = 76;
constexpr std::size_t kCacheChunks = 256;

std::uint32_t rd32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | static_cast<std::uint32_t>(p[1]) << 8 |
           static_cast<std::uint32_t>(p[2]) << 16 | static_cast<std::uint32_t>(p[3]) << 24;
}
std::uint64_t rd64(const std::uint8_t* p) {
    return static_cast<std::uint64_t>(rd32(p)) | static_cast<std::uint64_t>(rd32(p + 4)) << 32;
}

struct File {
    std::FILE* f = nullptr;
    explicit File(const std::string& path) { f = std::fopen(path.c_str(), "rb"); }
    ~File() {
        if (f) std::fclose(f);
    }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    bool read_at(std::uint64_t offset, void* out, std::size_t len) const {
        if (!f) return false;
#ifdef _WIN32
        if (_fseeki64(f, static_cast<__int64>(offset), SEEK_SET) != 0) return false;
#else
        if (fseeko(f, static_cast<off_t>(offset), SEEK_SET) != 0) return false;
#endif
        return std::fread(out, 1, len, f) == len;
    }
};

std::string trim_type(const std::uint8_t* p) {
    std::size_t n = 0;
    while (n < 16 && p[n] != 0) ++n;
    return std::string(reinterpret_cast<const char*>(p), n);
}

}  // namespace

std::uint32_t adler32(const std::uint8_t* data, std::size_t size, std::uint32_t seed) {
    std::uint32_t a = seed & 0xffff;
    std::uint32_t b = (seed >> 16) & 0xffff;
    while (size > 0) {
        const std::size_t n = std::min<std::size_t>(size, 5552);
        for (std::size_t i = 0; i < n; ++i) {
            a += data[i];
            b += a;
        }
        a %= 65521;
        b %= 65521;
        data += n;
        size -= n;
    }
    return (b << 16) | a;
}

EwfReader::EwfReader() = default;
EwfReader::~EwfReader() {
    for (auto& s : segments_) {
        if (s.handle) std::fclose(s.handle);
    }
}

bool EwfReader::has_signature(const std::uint8_t* h, std::size_t size, std::string* kind) {
    if (size < 8) return false;
    if (std::memcmp(h, kEvf, 8) == 0) {
        if (kind) *kind = "ewf1";
        return true;
    }
    if (std::memcmp(h, kEvf2, 8) == 0) {
        if (kind) *kind = "ewf2";
        return true;
    }
    if (std::memcmp(h, kLvf, 8) == 0) {
        if (kind) *kind = "lvf";
        return true;
    }
    return false;
}

std::vector<std::string> EwfReader::segment_paths(const std::string& first) {
    std::vector<std::string> out;
    out.push_back(first);
    const std::size_t dot = first.rfind('.');
    if (dot == std::string::npos || first.size() - dot != 4) return out;
    const std::string stem = first.substr(0, dot);
    const char lead = first[dot + 1];
    const bool upper = lead >= 'A' && lead <= 'Z';
    const char base = upper ? 'A' : 'a';
    // Segment 1 is ".E01"; 2..99 are ".E02".. ".E99"; then ".EAA", ".EAB" ... ".EZZ", ".FAA" ...
    char c0 = lead;
    int number = 2;
    std::error_code ec;
    for (; number < 14971; ++number) {  // 99 + 26*26*... bound, stops at the first missing file
        std::string ext;
        if (number <= 99) {
            char digits[3];
            std::snprintf(digits, sizeof digits, "%02d", number);
            ext = std::string(1, c0) + digits;
        } else {
            const int n = number - 100;  // 0 -> "AA"
            const int hi = n / 26;
            const int lo = n % 26;
            const int lead_shift = hi / 26;
            const char first_letter = static_cast<char>(c0 + lead_shift);
            if (first_letter > (upper ? 'Z' : 'z')) break;
            ext = std::string(1, first_letter) + static_cast<char>(base + (hi % 26)) +
                  static_cast<char>(base + lo);
        }
        const std::string path = stem + "." + ext;
        if (!std::filesystem::exists(path, ec)) break;
        out.push_back(path);
    }
    return out;
}

bool EwfReader::read_file(std::uint32_t segment, std::uint64_t offset, void* out, std::size_t len,
                          std::string* error) const {
    auto& seg = const_cast<Segment&>(segments_[segment]);
    if (!seg.handle) seg.handle = std::fopen(seg.path.c_str(), "rb");
    if (!seg.handle) {
        *error = "cannot open " + seg.path;
        return false;
    }
#ifdef _WIN32
    const bool seek_ok = _fseeki64(seg.handle, static_cast<__int64>(offset), SEEK_SET) == 0;
#else
    const bool seek_ok = fseeko(seg.handle, static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
    if (!seek_ok || std::fread(out, 1, len, seg.handle) != len) {
        *error = "short read in " + seg.path + " at " + std::to_string(offset);
        return false;
    }
    return true;
}

bool EwfReader::parse_segment(std::uint32_t index, std::string* error) {
    const std::string& path = segments_[index].path;
    File f(path);
    if (!f.f) {
        *error = "cannot open " + path;
        return false;
    }
    std::uint8_t header[kFileHeader];
    if (!f.read_at(0, header, sizeof header)) {
        *error = path + ": too short for an EWF header";
        return false;
    }
    std::string kind;
    if (!has_signature(header, 8, &kind) || kind != "ewf1") {
        *error = path + ": not an EWF v1 segment";
        return false;
    }

    std::error_code ec;
    const std::uint64_t file_size = std::filesystem::file_size(path, ec);
    if (ec) {
        *error = "cannot size " + path;
        return false;
    }

    std::uint64_t at = kFileHeader;
    std::uint64_t sectors_end = 0;   // end of the most recent "sectors" section
    std::uint64_t prev_offset = 0;
    bool overflow = false;
    std::size_t guard = 0;
    bool saw_table = false;
    while (at + kDescriptor <= file_size && ++guard < 10'000'000) {
        std::uint8_t d[kDescriptor];
        if (!f.read_at(at, d, sizeof d)) break;
        const std::uint32_t want = rd32(d + 72);
        if (adler32(d, 72) != want) {
            *error = path + ": section descriptor at " + std::to_string(at) + " fails its checksum";
            return false;
        }
        const std::string type = trim_type(d);
        const std::uint64_t next = rd64(d + 16);
        const std::uint64_t size = rd64(d + 24);
        const std::uint64_t data = at + kDescriptor;

        if (type == "volume" || type == "disk" || type == "data") {
            std::uint8_t v[24];
            if (f.read_at(data, v, sizeof v)) {
                const std::uint32_t spc = rd32(v + 8);
                const std::uint32_t bps = rd32(v + 12);
                std::uint64_t sectors = rd64(v + 16);
                if (size < kDescriptor + 94 || (sectors >> 32) != 0) {
                    // 32-bit sector count in the small layout; the high half is not a count.
                    sectors &= 0xffffffffull;
                }
                if (spc != 0 && bps != 0 && spc <= (1u << 20) && bps <= (1u << 16)) {
                    if (!have_volume_) {
                        chunk_size_ = spc * bps;
                        bytes_per_sector_ = bps;
                        volume_sectors_ = sectors;
                        have_volume_ = true;
                    } else if (chunk_size_ != spc * bps) {
                        *error = path + ": chunk size differs between segments";
                        return false;
                    }
                }
            }
        } else if (type == "sectors") {
            sectors_end = at + size;
        } else if (type == "table") {
            std::uint8_t th[24];
            if (!f.read_at(data, th, sizeof th)) {
                *error = path + ": table header unreadable";
                return false;
            }
            if (adler32(th, 20) != rd32(th + 20)) {
                *error = path + ": table header fails its checksum";
                return false;
            }
            const std::uint32_t count = rd32(th);
            const std::uint64_t base = rd64(th + 8);
            if (count > 0) {
                if (static_cast<std::uint64_t>(count) * 4 + 24 + 4 > size) {
                    *error = path + ": table is larger than its section";
                    return false;
                }
                std::vector<std::uint8_t> raw(static_cast<std::size_t>(count) * 4);
                if (!f.read_at(data + 24, raw.data(), raw.size())) {
                    *error = path + ": table entries unreadable";
                    return false;
                }
                std::uint8_t foot[4];
                if (!f.read_at(data + 24 + raw.size(), foot, 4) ||
                    adler32(raw.data(), raw.size()) != rd32(foot)) {
                    *error = path + ": table entries fail their checksum";
                    return false;
                }
                std::vector<Chunk> local(count);
                std::vector<std::uint64_t> starts(count);
                for (std::uint32_t i = 0; i < count; ++i) {
                    const std::uint32_t e = rd32(raw.data() + i * 4);
                    bool compressed = (e & 0x80000000u) != 0;
                    std::uint64_t off = base + (e & 0x7fffffffu);
                    // EnCase 6.7 writers wrap past 2 GiB: offsets then use all 32 bits and
                    // the chunks are stored uncompressed (as libewf treats them).
                    if (overflow || off < prev_offset) {
                        overflow = true;
                        off = base + e;
                        compressed = false;
                    }
                    prev_offset = off;
                    starts[i] = off;
                    local[i].segment = index;
                    local[i].offset = off;
                    local[i].compressed = compressed;
                }
                if (sectors_end == 0) {
                    *error = path + ": table without a sectors section before it";
                    return false;
                }
                for (std::uint32_t i = 0; i < count; ++i) {
                    const std::uint64_t end = (i + 1 < count) ? starts[i + 1] : sectors_end;
                    if (end <= starts[i] || end > file_size) {
                        *error = path + ": chunk " + std::to_string(i) + " has an impossible size";
                        return false;
                    }
                    local[i].stored = static_cast<std::uint32_t>(end - starts[i]);
                    chunks_.push_back(local[i]);
                }
                saw_table = true;
            }
        }
        if (type == "done" || next == at || next <= at) break;
        at = next;
    }
    (void)saw_table;
    return true;
}

bool EwfReader::open(const std::string& first_segment, std::string* error) {
    segments_.clear();
    chunks_.clear();
    have_volume_ = false;
    for (const auto& p : segment_paths(first_segment)) segments_.push_back(Segment{p, nullptr});
    for (std::uint32_t i = 0; i < segments_.size(); ++i) {
        if (!parse_segment(i, error)) return false;
    }
    if (!have_volume_ || chunk_size_ == 0) {
        *error = first_segment + ": no volume section; cannot tell the chunk size";
        return false;
    }
    if (chunks_.empty()) {
        *error = first_segment + ": no chunk table found (an incomplete segment set?)";
        return false;
    }
    const std::uint64_t from_chunks = static_cast<std::uint64_t>(chunks_.size()) * chunk_size_;
    const std::uint64_t from_volume = volume_sectors_ * bytes_per_sector_;
    media_size_ = (from_volume != 0 && from_volume <= from_chunks) ? from_volume : from_chunks;
    if (from_volume != 0 && from_volume > from_chunks) {
        *error = first_segment + ": the volume section describes " + std::to_string(from_volume) +
                 " bytes but the chunk tables cover only " + std::to_string(from_chunks) +
                 " (a segment is missing; keep all .E01, .E02, ... files together)";
        return false;
    }
    return true;
}

bool EwfReader::load_chunk(std::uint64_t index, std::vector<std::uint8_t>* out,
                           std::string* error) const {
    const Chunk& c = chunks_[index];
    std::vector<std::uint8_t> stored(c.stored);
    if (!read_file(c.segment, c.offset, stored.data(), stored.size(), error)) return false;
    const std::uint64_t remaining = media_size_ - index * static_cast<std::uint64_t>(chunk_size_);
    const std::size_t expect =
        static_cast<std::size_t>(std::min<std::uint64_t>(chunk_size_, remaining));
    if (c.compressed) {
#ifdef BFR_HAVE_ZLIB
        out->assign(chunk_size_, 0);
        uLongf got = static_cast<uLongf>(out->size());
        const int rc = ::uncompress(out->data(), &got, stored.data(), static_cast<uLong>(stored.size()));
        if (rc != Z_OK) {
            *error = "chunk " + std::to_string(index) + " does not decompress (zlib " +
                     std::to_string(rc) + ")";
            return false;
        }
        if (got < expect) {
            *error = "chunk " + std::to_string(index) + " is shorter than the chunk size";
            return false;
        }
        out->resize(got);
#else
        *error = "this build has no zlib, so compressed E01 chunks cannot be read";
        return false;
#endif
    } else {
        if (stored.size() < expect + 4) {
            *error = "chunk " + std::to_string(index) + " is shorter than the chunk size";
            return false;
        }
        const std::uint32_t want = rd32(stored.data() + expect);
        if (adler32(stored.data(), expect) != want) {
            *error = "chunk " + std::to_string(index) + " fails its checksum";
            return false;
        }
        stored.resize(expect);
        *out = std::move(stored);
    }
    return true;
}

bool EwfReader::read(std::uint64_t offset, void* out, std::size_t len, std::string* error) const {
    if (offset > media_size_ || len > media_size_ - offset) {
        *error = "read outside the E01 media";
        return false;
    }
    auto* dst = static_cast<std::uint8_t*>(out);
    std::lock_guard<std::mutex> lock(mutex_);
    while (len > 0) {
        const std::uint64_t index = offset / chunk_size_;
        const std::size_t within = static_cast<std::size_t>(offset % chunk_size_);
        const std::vector<std::uint8_t>* data = nullptr;
        auto hit = cache_.find(index);
        if (hit != cache_.end()) {
            lru_.splice(lru_.begin(), lru_, hit->second.first);
            data = &hit->second.second;
        } else {
            std::vector<std::uint8_t> fresh;
            if (!load_chunk(index, &fresh, error)) return false;
            lru_.push_front(index);
            auto ins = cache_.emplace(index, std::make_pair(lru_.begin(), std::move(fresh)));
            data = &ins.first->second.second;
            while (cache_.size() > kCacheChunks) {
                cache_.erase(lru_.back());
                lru_.pop_back();
            }
        }
        if (within >= data->size()) {
            *error = "chunk " + std::to_string(index) + " is shorter than expected";
            return false;
        }
        const std::size_t n = std::min(len, data->size() - within);
        std::memcpy(dst, data->data() + within, n);
        dst += n;
        offset += n;
        len -= n;
    }
    return true;
}

}  // namespace bfr::image
