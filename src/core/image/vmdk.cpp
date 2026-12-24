#include "core/image/vmdk.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <optional>
#include <system_error>

#ifdef BFR_HAVE_ZLIB
#include <zlib.h>
#endif

namespace bfr::image {

namespace {

namespace fs = std::filesystem;

constexpr std::uint32_t kSparseMagic = 0x564D444Bu;  // "KDMV"
constexpr std::size_t kHeaderBytes = 512;
constexpr std::uint64_t kSector = 512;
constexpr std::uint64_t kAtEnd = 0xFFFFFFFFFFFFFFFFull;
constexpr std::uint32_t kFlagNewline = 0x1, kFlagZeroed = 0x4, kFlagCompressed = 0x10000;
constexpr unsigned kMaxChain = 64;
constexpr std::size_t kMaxExtents = 8192;
constexpr std::size_t kMaxDescriptor = 1u << 20;
constexpr std::size_t kMaxHandles = 32;
constexpr std::size_t kMaxTables = 4096;
constexpr std::size_t kMaxGrains = 8;
constexpr std::uint64_t kMaxGrainSectors = 1u << 16;
constexpr std::uint64_t kMaxDirectory = 1u << 22;

std::uint32_t rd32(const std::uint8_t* p) {
    return static_cast<std::uint32_t>(p[0]) | static_cast<std::uint32_t>(p[1]) << 8 |
           static_cast<std::uint32_t>(p[2]) << 16 | static_cast<std::uint32_t>(p[3]) << 24;
}
std::uint64_t rd64(const std::uint8_t* p) {
    return static_cast<std::uint64_t>(rd32(p)) | static_cast<std::uint64_t>(rd32(p + 4)) << 32;
}

bool seek_to(std::FILE* f, std::uint64_t offset) {
#ifdef _WIN32
    return _fseeki64(f, static_cast<__int64>(offset), SEEK_SET) == 0;
#else
    return fseeko(f, static_cast<off_t>(offset), SEEK_SET) == 0;
#endif
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

std::string trim(const std::string& s) {
    std::size_t a = 0, b = s.size();
    while (a < b && std::isspace(static_cast<unsigned char>(s[a]))) ++a;
    while (b > a && std::isspace(static_cast<unsigned char>(s[b - 1]))) --b;
    return s.substr(a, b - a);
}

std::string unquote(const std::string& s) {
    if (s.size() >= 2 && s.front() == '"' && s.back() == '"') return s.substr(1, s.size() - 2);
    return s;
}

std::string hex32(std::uint32_t v) {
    static const char* digits = "0123456789abcdef";
    std::string out(8, '0');
    for (int i = 7; i >= 0; --i, v >>= 4) out[static_cast<std::size_t>(i)] = digits[v & 15];
    return out;
}

bool parse_hex32(const std::string& s, std::uint32_t* out) {
    if (s.empty() || s.size() > 8) return false;
    std::uint32_t v = 0;
    for (char c : s) {
        v <<= 4;
        if (c >= '0' && c <= '9') v |= static_cast<std::uint32_t>(c - '0');
        else if (c >= 'a' && c <= 'f') v |= static_cast<std::uint32_t>(c - 'a' + 10);
        else if (c >= 'A' && c <= 'F') v |= static_cast<std::uint32_t>(c - 'A' + 10);
        else return false;
    }
    *out = v;
    return true;
}

bool parse_u64(const std::string& s, std::uint64_t* out) {
    if (s.empty() || s.size() > 20) return false;
    std::uint64_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        const std::uint64_t d = static_cast<std::uint64_t>(c - '0');
        if (v > (0xFFFFFFFFFFFFFFFFull - d) / 10) return false;
        v = v * 10 + d;
    }
    *out = v;
    return true;
}

// ---- descriptor ----------------------------------------------------------------------

struct ExtentLine {
    std::string access, type, file;
    std::uint64_t sectors = 0;
    std::uint64_t offset = 0;
};

struct Descriptor {
    std::map<std::string, std::string> keys;  // lower-cased key -> value
    std::vector<ExtentLine> extents;
    bool bad_extent = false;
};

bool extent_access(const std::string& word) {
    const std::string w = lower(word);
    return w == "rw" || w == "rdonly" || w == "noaccess";
}

Descriptor parse_descriptor(const std::string& text) {
    Descriptor d;
    std::size_t pos = 0;
    while (pos <= text.size()) {
        std::size_t end = text.find('\n', pos);
        if (end == std::string::npos) end = text.size();
        std::string line = trim(text.substr(pos, end - pos));
        pos = end + 1;
        if (line.empty() || line[0] == '#') continue;
        // Extent line: access sectors type ["file" [offset]]
        std::size_t sp = line.find_first_of(" \t");
        if (sp != std::string::npos && extent_access(line.substr(0, sp)) && line.find('=') == std::string::npos) {
            ExtentLine e;
            e.access = lower(line.substr(0, sp));
            std::string rest = trim(line.substr(sp));
            const auto take = [&rest]() {
                const std::size_t cut = rest.find_first_of(" \t");
                std::string word = rest.substr(0, cut);
                rest = cut == std::string::npos ? std::string() : trim(rest.substr(cut));
                return word;
            };
            const std::string sectors = take();
            e.type = lower(take());
            if (!parse_u64(sectors, &e.sectors) || e.type.empty()) {
                d.bad_extent = true;
                continue;
            }
            if (!rest.empty() && rest[0] == '"') {
                const std::size_t close = rest.find('"', 1);
                if (close == std::string::npos) {
                    d.bad_extent = true;
                    continue;
                }
                e.file = rest.substr(1, close - 1);
                rest = trim(rest.substr(close + 1));
            }
            if (!rest.empty() && !parse_u64(rest, &e.offset)) {
                d.bad_extent = true;
                continue;
            }
            d.extents.push_back(std::move(e));
            continue;
        }
        const std::size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        d.keys[lower(trim(line.substr(0, eq)))] = unquote(trim(line.substr(eq + 1)));
    }
    return d;
}

// ---- files ---------------------------------------------------------------------------

bool read_whole(const std::string& path, std::size_t limit, std::string* out) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    out->clear();
    char buffer[4096];
    std::size_t got;
    while ((got = std::fread(buffer, 1, sizeof buffer, f)) > 0) {
        out->append(buffer, got);
        if (out->size() > limit) {
            std::fclose(f);
            return false;
        }
    }
    std::fclose(f);
    return true;
}

struct SparseHeader {
    std::uint32_t version = 0, flags = 0, gtes = 0;
    std::uint64_t capacity = 0, grain = 0, desc_sector = 0, desc_sectors = 0, directory = 0;
    std::uint16_t compression = 0;
};

// Parses a sparse extent header; for a stream-optimized file whose directory is "at end"
// the header copy in the footer is used instead.
bool read_sparse_header(std::FILE* f, std::uint64_t file_size, const std::string& name, SparseHeader* h,
                        std::string* error) {
    std::uint8_t b[kHeaderBytes];
    const auto load = [&](std::uint64_t at) {
        return seek_to(f, at) && std::fread(b, 1, sizeof b, f) == sizeof b && rd32(b) == kSparseMagic;
    };
    if (file_size < kHeaderBytes || !load(0)) {
        *error = name + " is not a VMDK sparse extent (bad signature)";
        return false;
    }
    if (rd64(b + 56) == kAtEnd) {
        if (file_size < 1024 + kHeaderBytes || !load(file_size - 1024) || rd64(b + 56) == kAtEnd) {
            *error = name + " keeps its grain directory at the end of the file, but the footer header is missing";
            return false;
        }
    }
    h->version = rd32(b + 4);
    h->flags = rd32(b + 8);
    h->capacity = rd64(b + 12);
    h->grain = rd64(b + 20);
    h->desc_sector = rd64(b + 28);
    h->desc_sectors = rd64(b + 36);
    h->gtes = rd32(b + 44);
    h->directory = rd64(b + 56);
    h->compression = static_cast<std::uint16_t>(b[77] | b[78] << 8);
    if (h->version < 1 || h->version > 3) {
        *error = name + " is VMDK sparse version " + std::to_string(h->version) + ", which this build does not read";
        return false;
    }
    if ((h->flags & kFlagNewline) && !(b[73] == '\n' && b[74] == ' ' && b[75] == '\r' && b[76] == '\n')) {
        *error = name + " fails VMDK's newline check; it was probably copied in text mode and is damaged";
        return false;
    }
    if (h->capacity == 0 || h->grain <= 8 || h->grain > kMaxGrainSectors || (h->grain & (h->grain - 1)) != 0 ||
        h->gtes == 0 || h->gtes > (1u << 16)) {
        *error = name + " has VMDK sparse geometry this build does not read (grain size or table size)";
        return false;
    }
    if ((h->flags & kFlagCompressed) && h->compression > 1) {
        *error = name + " uses a VMDK compression method this build does not read (" +
                 std::to_string(h->compression) + ")";
        return false;
    }
    return true;
}

std::optional<std::uint32_t> cid_of(const Descriptor& d) {
    const auto it = d.keys.find("cid");
    std::uint32_t v;
    if (it == d.keys.end() || !parse_hex32(it->second, &v)) return std::nullopt;
    return v;
}

// Descriptor text of a file that is either a descriptor or a sparse extent with one embedded.
bool descriptor_text(const std::string& path, std::string* text, bool* is_sparse) {
    std::FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return false;
    std::uint8_t head[kHeaderBytes] = {};
    const std::size_t got = std::fread(head, 1, sizeof head, f);
    std::fclose(f);
    if (got < 22) return false;
    const auto kind = VmdkReader::detect(head, got);
    *is_sparse = kind == VmdkReader::Kind::Sparse;
    if (kind == VmdkReader::Kind::Descriptor) return read_whole(path, kMaxDescriptor, text);
    if (kind != VmdkReader::Kind::Sparse || got < kHeaderBytes) return false;
    const std::uint64_t sector = rd64(head + 28), sectors = rd64(head + 36);
    if (sector == 0 || sectors == 0 || sectors * kSector > kMaxDescriptor) return false;
    std::FILE* g = std::fopen(path.c_str(), "rb");
    if (!g) return false;
    std::string buf(static_cast<std::size_t>(sectors * kSector), '\0');
    const bool ok = seek_to(g, sector * kSector) && std::fread(buf.data(), 1, buf.size(), g) == buf.size();
    std::fclose(g);
    if (!ok) return false;
    buf.resize(std::strlen(buf.c_str()));
    *text = std::move(buf);
    return true;
}

std::optional<std::uint32_t> peek_cid(const fs::path& file) {
    std::string text;
    bool sparse = false;
    if (!descriptor_text(file.string(), &text, &sparse)) return std::nullopt;
    return cid_of(parse_descriptor(text));
}

// An extent file must sit beside its descriptor (or below it): no absolute names, no "..".
bool safe_name(const std::string& name) {
    if (name.empty()) return false;
    const fs::path p(name);
    if (p.is_absolute() || p.has_root_name() || p.has_root_directory()) return false;
    for (const auto& part : p) {
        if (part == "..") return false;
    }
    return true;
}

std::string base_name(const std::string& hint) {
    const std::size_t cut = hint.find_last_of("/\\");
    return cut == std::string::npos ? hint : hint.substr(cut + 1);
}

// Finds the disk whose CID equals `want` beside the child (the hint's file name first).
bool find_parent(const std::string& child_path, const std::string& hint, std::uint32_t want, std::string* found,
                 std::string* how) {
    std::error_code ec;
    const fs::path child = fs::absolute(child_path, ec);
    const fs::path dir = child.parent_path();
    std::vector<fs::path> dirs = {dir, dir.parent_path()};
    for (std::size_t i = 0; i < dirs.size(); ++i) {
        if (i == 1 && fs::equivalent(dirs[0], dirs[1], ec)) continue;
        if (!fs::is_directory(dirs[i], ec)) continue;
        if (!hint.empty()) {
            const fs::path candidate = dirs[i] / base_name(hint);
            if (fs::is_regular_file(candidate, ec) && !fs::equivalent(candidate, child, ec)) {
                const auto cid = peek_cid(candidate);
                if (cid && *cid == want) {
                    *found = candidate.string();
                    *how = "parentFileNameHint and CID match";
                    return true;
                }
            }
        }
        std::vector<fs::path> files;
        for (fs::directory_iterator it(dirs[i], ec), end; !ec && it != end; it.increment(ec)) {
            if (lower(it->path().extension().string()) == ".vmdk" && it->is_regular_file(ec) &&
                !fs::equivalent(it->path(), child, ec)) {
                files.push_back(it->path());
            }
            if (files.size() > 4096) break;
        }
        std::sort(files.begin(), files.end());
        for (const auto& file : files) {
            const auto cid = peek_cid(file);
            if (cid && *cid == want) {
                *found = file.string();
                *how = "parentCID = parent CID";
                return true;
            }
        }
    }
    return false;
}

#ifdef BFR_HAVE_ZLIB
// Inflates a grain that may or may not carry a zlib wrapper.
bool inflate_grain(const std::uint8_t* in, std::size_t in_len, std::uint8_t* out, std::size_t out_len,
                   std::size_t* produced) {
    const bool wrapped = in_len >= 2 && (in[0] & 0x0F) == 8 && ((static_cast<unsigned>(in[0]) << 8) | in[1]) % 31 == 0;
    z_stream s;
    std::memset(&s, 0, sizeof s);
    if (inflateInit2(&s, wrapped ? 15 : -15) != Z_OK) return false;
    s.next_in = const_cast<Bytef*>(in);
    s.avail_in = static_cast<uInt>(in_len);
    s.next_out = out;
    s.avail_out = static_cast<uInt>(out_len);
    const int rc = inflate(&s, Z_FINISH);
    *produced = static_cast<std::size_t>(s.total_out);
    inflateEnd(&s);
    return rc == Z_STREAM_END;
}
#endif

}  // namespace

VmdkReader::VmdkReader() = default;

VmdkReader::~VmdkReader() {
    for (auto& entry : handles_) {
        if (entry.second.file) std::fclose(entry.second.file);
    }
}

VmdkReader::Kind VmdkReader::detect(const std::uint8_t* header, std::size_t size) {
    if (size >= 4 && rd32(header) == kSparseMagic) return Kind::Sparse;
    if (size >= 4 && std::memcmp(header, "COWD", 4) == 0) return Kind::Cowd;
    static const char kText[] = "# disk descriptorfile";
    if (size >= sizeof kText - 1) {
        bool match = true;
        for (std::size_t i = 0; i + 1 < sizeof kText; ++i) {
            if (std::tolower(header[i]) != kText[i]) match = false;
        }
        if (match) return Kind::Descriptor;
    }
    return Kind::None;
}

VmdkOpen VmdkReader::open(const std::string& path, std::string* error, const VmdkOptions& options) {
    path_ = path;
    std::error_code ec;
    std::uint8_t head[kHeaderBytes] = {};
    {
        std::FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) {
            *error = "cannot open " + path;
            return VmdkOpen::Failed;
        }
        const std::size_t got = std::fread(head, 1, sizeof head, f);
        std::fclose(f);
        const Kind kind = detect(head, got);
        if (kind == Kind::Cowd) {
            *error = path + " is an ESX 3 sparse disk (COWD), which this build does not read; convert it to raw first";
            return VmdkOpen::Failed;
        }
        if (kind == Kind::None) {
            *error = path + " is not a VMDK disk (no sparse signature and no descriptor)";
            return VmdkOpen::Failed;
        }
    }

    Descriptor desc;
    std::string text;
    bool sparse_file = false;
    if (!descriptor_text(path, &text, &sparse_file)) {
        if (!sparse_file) {
            *error = "cannot read the descriptor of " + path;
            return VmdkOpen::Failed;
        }
        if (rd64(head + 28) != 0) {
            *error = "cannot read the descriptor embedded in " + path;
            return VmdkOpen::Failed;
        }
        text.clear();  // a bare sparse extent file: no descriptor
    }
    desc = parse_descriptor(text);
    if (desc.bad_extent) {
        *error = path + " has an extent line this build cannot parse";
        return VmdkOpen::Failed;
    }

    const fs::path base_dir = fs::absolute(path, ec).parent_path();
    std::vector<ExtentLine> lines = desc.extents;
    if (lines.empty()) {
        if (!sparse_file) {
            *error = path + " lists no extents";
            return VmdkOpen::Failed;
        }
        // A bare sparse extent file: treat it as one sparse extent covering its own capacity.
        std::FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) {
            *error = "cannot open " + path;
            return VmdkOpen::Failed;
        }
        const std::uint64_t size = fs::file_size(path, ec);
        SparseHeader h;
        const bool ok = read_sparse_header(f, ec ? 0 : size, path, &h, error);
        std::fclose(f);
        if (!ok) return VmdkOpen::Failed;
        ExtentLine only;
        only.access = "rw";
        only.type = "sparse";
        only.file = fs::path(path).filename().string();
        only.sectors = h.capacity;
        lines.push_back(std::move(only));
    }
    if (lines.size() > kMaxExtents) {
        *error = path + " has more than " + std::to_string(kMaxExtents) + " extents";
        return VmdkOpen::Failed;
    }

    const auto key = [&desc](const char* k) {
        const auto it = desc.keys.find(k);
        return it == desc.keys.end() ? std::string() : it->second;
    };
    create_type_ = key("createtype");
    if (const auto cid = cid_of(desc)) {
        cid_ = *cid;
        has_cid_ = true;
    }
    if (!key("parentcid").empty() && !parse_hex32(key("parentcid"), &parent_cid_)) {
        *error = path + " has an unreadable parentCID";
        return VmdkOpen::Failed;
    }

    std::uint64_t position = 0;
    for (const ExtentLine& line : lines) {
        Extent e;
        e.start = position;
        if (line.sectors == 0 || line.sectors > (0xFFFFFFFFFFFFFFFFull / kSector) - position / kSector) {
            *error = path + " has an extent with an impossible size";
            return VmdkOpen::Failed;
        }
        e.bytes = line.sectors * kSector;
        if (line.type == "zero") {
            e.type = ExtentType::Zero;
        } else if (line.type == "flat" || line.type == "sparse") {
            if (!safe_name(line.file)) {
                *error = path + " names an extent file this build will not follow: \"" + line.file + "\"";
                return VmdkOpen::Failed;
            }
            e.file = (base_dir / line.file).string();
            const std::uint64_t size = fs::file_size(e.file, ec);
            if (ec) {
                *error = "extent file " + e.file + " (named by " + path + ") is missing";
                return VmdkOpen::Failed;
            }
            e.file_size = size;
            if (line.type == "flat") {
                if (line.offset != 0) {
                    *error = path + " has a FLAT extent with a non-zero offset; the unit of that offset is not "
                                    "confirmed in the format sources checked, so it is refused";
                    return VmdkOpen::Failed;
                }
                if (e.file_size < e.bytes) {
                    *error = e.file + " is shorter than the extent size listed in " + path;
                    return VmdkOpen::Failed;
                }
                e.type = ExtentType::Flat;
            } else {
                e.type = ExtentType::Sparse;
                std::FILE* f = std::fopen(e.file.c_str(), "rb");
                if (!f) {
                    *error = "cannot open " + e.file;
                    return VmdkOpen::Failed;
                }
                SparseHeader h;
                const bool ok = read_sparse_header(f, size, e.file, &h, error);
                if (!ok) {
                    std::fclose(f);
                    return VmdkOpen::Failed;
                }
                if (h.capacity < line.sectors) {
                    *error = e.file + " is smaller than the extent size listed in " + path;
                    std::fclose(f);
                    return VmdkOpen::Failed;
                }
                e.grain_sectors = h.grain;
                e.gtes = h.gtes;
                e.compressed = (h.flags & kFlagCompressed) != 0 && h.compression == 1;
                e.zeroed_entries = (h.flags & kFlagZeroed) != 0;
#ifndef BFR_HAVE_ZLIB
                if (e.compressed) {
                    *error = e.file + " holds compressed grains, and this build has no zlib";
                    std::fclose(f);
                    return VmdkOpen::Failed;
                }
#endif
                const std::uint64_t span = h.grain * h.gtes;
                const std::uint64_t entries = (line.sectors + span - 1) / span;
                if (entries > kMaxDirectory || h.directory > size / kSector || h.directory * kSector + entries * 4 > size) {
                    *error = e.file + " has a grain directory outside the file";
                    std::fclose(f);
                    return VmdkOpen::Failed;
                }
                std::vector<std::uint8_t> raw(static_cast<std::size_t>(entries * 4));
                const bool read_ok = seek_to(f, h.directory * kSector) && std::fread(raw.data(), 1, raw.size(), f) == raw.size();
                std::fclose(f);
                if (!read_ok) {
                    *error = "cannot read the grain directory of " + e.file;
                    return VmdkOpen::Failed;
                }
                e.directory.resize(static_cast<std::size_t>(entries));
                for (std::size_t i = 0; i < e.directory.size(); ++i) e.directory[i] = rd32(raw.data() + i * 4);
            }
        } else {
            *error = path + " has a \"" + line.type + "\" extent, which this build does not read "
                            "(only FLAT, SPARSE and ZERO); convert the disk to raw first";
            return VmdkOpen::Failed;
        }
        position += e.bytes;
        extents_.push_back(std::move(e));
    }
    media_size_ = position;

    if (parent_cid_ != 0xFFFFFFFFu) {
        if (options.depth >= kMaxChain) {
            *error = path + ": the snapshot chain is deeper than " + std::to_string(kMaxChain) + " layers";
            return VmdkOpen::Failed;
        }
        const std::string want = hex32(parent_cid_);
        std::string parent_file = options.parent_path;
        if (parent_file.empty()) {
            if (!find_parent(path, key("parentfilenamehint"), parent_cid_, &parent_file, &match_note_)) {
                *error = path + " is a snapshot (delta) disk and needs its parent disk, CID " + want +
                         ". Give it with --parent FILE, or place it beside this file.";
                return VmdkOpen::NeedsParent;
            }
        } else {
            const auto cid = peek_cid(parent_file);
            if (!cid) {
                *error = parent_file + " is not a VMDK disk with a CID";
                return VmdkOpen::Failed;
            }
            if (*cid != parent_cid_) {
                *error = parent_file + " is not the parent of " + path + " (its CID " + hex32(*cid) + ", wanted " +
                         want + ")";
                return VmdkOpen::Failed;
            }
            match_note_ = "parentCID = parent CID";
        }
        auto parent = std::make_shared<VmdkReader>();
        VmdkOptions inner;
        inner.depth = options.depth + 1;
        const VmdkOpen r = parent->open(parent_file, error, inner);
        if (r != VmdkOpen::Ok) return r == VmdkOpen::NeedsParent ? VmdkOpen::NeedsParent : VmdkOpen::Failed;
        parent_ = std::move(parent);
    }
    return VmdkOpen::Ok;
}

std::vector<std::string> VmdkReader::chain() const {
    std::vector<std::string> out;
    for (const VmdkReader* r = this; r; r = r->parent_.get()) {
        out.push_back(fs::path(r->path_).filename().string() + " [" +
                      (r->create_type_.empty() ? std::string("vmdk") : r->create_type_) + "] CID " +
                      (r->has_cid_ ? hex32(r->cid_) : std::string("unknown")));
    }
    return out;
}

bool VmdkReader::read_file(const std::string& file, std::uint64_t offset, void* out, std::size_t len,
                           std::string* error) const {
    auto it = handles_.find(file);
    if (it == handles_.end()) {
        if (handles_.size() >= kMaxHandles) {
            auto oldest = handles_.begin();
            for (auto h = handles_.begin(); h != handles_.end(); ++h) {
                if (h->second.tick < oldest->second.tick) oldest = h;
            }
            if (oldest->second.file) std::fclose(oldest->second.file);
            handles_.erase(oldest);
        }
        std::FILE* f = std::fopen(file.c_str(), "rb");
        if (!f) {
            *error = "cannot open " + file;
            return false;
        }
        it = handles_.emplace(file, Handle{f, 0}).first;
    }
    it->second.tick = ++tick_;
    if (!seek_to(it->second.file, offset) || std::fread(out, 1, len, it->second.file) != len) {
        *error = "short read in " + file + " at " + std::to_string(offset);
        return false;
    }
    return true;
}

bool VmdkReader::load_table(const Extent& extent, std::size_t extent_index, std::uint32_t slot,
                            const std::vector<std::uint32_t>** table, std::string* error) const {
    const auto id = std::make_pair(extent_index, slot);
    auto it = tables_.find(id);
    if (it == tables_.end()) {
        const std::uint64_t at = static_cast<std::uint64_t>(extent.directory[slot]) * kSector;
        const std::uint64_t bytes = static_cast<std::uint64_t>(extent.gtes) * 4;
        if (at + bytes > extent.file_size) {
            *error = "a grain table of " + extent.file + " points past the end of the file";
            return false;
        }
        std::vector<std::uint8_t> raw(static_cast<std::size_t>(bytes));
        if (!read_file(extent.file, at, raw.data(), raw.size(), error)) return false;
        if (tables_.size() >= kMaxTables) tables_.clear();
        std::vector<std::uint32_t> entries(extent.gtes);
        for (std::size_t i = 0; i < entries.size(); ++i) entries[i] = rd32(raw.data() + i * 4);
        it = tables_.emplace(id, std::move(entries)).first;
    }
    *table = &it->second;
    return true;
}

bool VmdkReader::load_grain(const Extent& extent, std::size_t extent_index, std::uint64_t grain,
                            std::uint32_t entry, const std::vector<std::uint8_t>** data, std::string* error) const {
    for (auto& g : grains_) {
        if (g.extent == extent_index && g.index == grain) {
            g.tick = ++tick_;
            *data = &g.data;
            return true;
        }
    }
    const std::uint64_t grain_bytes = extent.grain_sectors * kSector;
    const std::uint64_t at = static_cast<std::uint64_t>(entry) * kSector;
    std::vector<std::uint8_t> bytes(static_cast<std::size_t>(grain_bytes), 0);
    if (!extent.compressed) {
        if (at + grain_bytes > extent.file_size) {
            // The last grain of a file may be cut short by the extent's own capacity.
            if (at >= extent.file_size) {
                *error = "a grain of " + extent.file + " lies past the end of the file";
                return false;
            }
            const std::size_t have = static_cast<std::size_t>(extent.file_size - at);
            if (!read_file(extent.file, at, bytes.data(), have, error)) return false;
        } else if (!read_file(extent.file, at, bytes.data(), bytes.size(), error)) {
            return false;
        }
    } else {
#ifdef BFR_HAVE_ZLIB
        std::uint8_t marker[12];
        if (at + sizeof marker > extent.file_size) {
            *error = "a compressed grain of " + extent.file + " lies past the end of the file";
            return false;
        }
        if (!read_file(extent.file, at, marker, sizeof marker, error)) return false;
        const std::uint64_t first = rd64(marker);
        const std::uint32_t size = rd32(marker + 8);
        if (first != grain * extent.grain_sectors) {
            *error = "a compressed grain of " + extent.file + " names the wrong sector (" + std::to_string(first) + ")";
            return false;
        }
        if (size == 0 || size > grain_bytes * 2 + 1024 || at + sizeof marker + size > extent.file_size) {
            *error = "a compressed grain of " + extent.file + " has an impossible size";
            return false;
        }
        std::vector<std::uint8_t> packed(size);
        if (!read_file(extent.file, at + sizeof marker, packed.data(), packed.size(), error)) return false;
        std::size_t produced = 0;
        if (!inflate_grain(packed.data(), packed.size(), bytes.data(), bytes.size(), &produced)) {
            *error = "a compressed grain of " + extent.file + " does not decompress";
            return false;
        }
        // A short result is accepted only for the last grain of the extent.
        const std::uint64_t grain_start = grain * grain_bytes;
        const std::uint64_t needed = std::min<std::uint64_t>(grain_bytes, extent.bytes - grain_start);
        if (produced < needed) {
            *error = "a compressed grain of " + extent.file + " is shorter than the grain size";
            return false;
        }
#else
        *error = "this build has no zlib, so compressed VMDK grains cannot be read";
        return false;
#endif
    }
    CachedGrain slot;
    slot.extent = extent_index;
    slot.index = grain;
    slot.tick = ++tick_;
    slot.data = std::move(bytes);
    if (grains_.size() < kMaxGrains) {
        grains_.push_back(std::move(slot));
        *data = &grains_.back().data;
    } else {
        auto oldest = grains_.begin();
        for (auto g = grains_.begin(); g != grains_.end(); ++g) {
            if (g->tick < oldest->tick) oldest = g;
        }
        *oldest = std::move(slot);
        *data = &oldest->data;
    }
    return true;
}

bool VmdkReader::read_extent(std::size_t index, std::uint64_t offset, std::uint8_t* out, std::size_t len,
                             std::string* error) const {
    const Extent& e = extents_[index];
    if (e.type == ExtentType::Zero) {
        std::memset(out, 0, len);
        return true;
    }
    if (e.type == ExtentType::Flat) return read_file(e.file, offset, out, len, error);

    const std::uint64_t grain_bytes = e.grain_sectors * kSector;
    std::size_t done = 0;
    while (done < len) {
        const std::uint64_t position = offset + done;
        const std::uint64_t grain = position / grain_bytes;
        const std::uint64_t inside = position % grain_bytes;
        const std::size_t take = static_cast<std::size_t>(std::min<std::uint64_t>(len - done, grain_bytes - inside));
        const std::uint64_t slot = grain / e.gtes;
        std::uint32_t entry = 0;
        if (slot < e.directory.size() && e.directory[slot] != 0) {
            const std::vector<std::uint32_t>* table = nullptr;
            if (!load_table(e, index, static_cast<std::uint32_t>(slot), &table, error)) return false;
            entry = (*table)[static_cast<std::size_t>(grain % e.gtes)];
        }
        if (entry == 0) {
            // Not stored here: the parent holds it, or nothing does and it reads as zeros.
            const std::uint64_t at = e.start + position;
            if (parent_ && at < parent_->media_size()) {
                const std::size_t from_parent = static_cast<std::size_t>(std::min<std::uint64_t>(take, parent_->media_size() - at));
                if (!parent_->read(at, out + done, from_parent, error)) return false;
                if (from_parent < take) std::memset(out + done + from_parent, 0, take - from_parent);
            } else {
                std::memset(out + done, 0, take);
            }
        } else if (entry == 1 && e.zeroed_entries) {
            std::memset(out + done, 0, take);
        } else {
            const std::vector<std::uint8_t>* data = nullptr;
            if (!load_grain(e, index, grain, entry, &data, error)) return false;
            std::memcpy(out + done, data->data() + inside, take);
        }
        done += take;
    }
    return true;
}

bool VmdkReader::read(std::uint64_t offset, void* out, std::size_t len, std::string* error) const {
    if (offset > media_size_ || len > media_size_ - offset) {
        *error = "read outside the VMDK disk";
        return false;
    }
    auto* cursor = static_cast<std::uint8_t*>(out);
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t done = 0;
    while (done < len) {
        const std::uint64_t position = offset + done;
        // Extents are in order and contiguous: find the last one that starts at or before position.
        std::size_t lo = 0, hi = extents_.size();
        while (hi - lo > 1) {
            const std::size_t mid = lo + (hi - lo) / 2;
            if (extents_[mid].start <= position) lo = mid;
            else hi = mid;
        }
        const Extent& e = extents_[lo];
        const std::uint64_t inside = position - e.start;
        const std::size_t take = static_cast<std::size_t>(std::min<std::uint64_t>(len - done, e.bytes - inside));
        if (!read_extent(lo, inside, cursor + done, take, error)) return false;
        done += take;
    }
    return true;
}

}  // namespace bfr::image
