#include "core/image/vdi.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <filesystem>
#include <system_error>

namespace bfr::image {

namespace {

constexpr std::uint32_t kSignature = 0xBEDA107F;
constexpr std::uint32_t kVersion11 = 0x00010001;
constexpr std::uint32_t kUnallocated = 0xFFFFFFFFu;
constexpr std::uint32_t kDiscarded = 0xFFFFFFFEu;
constexpr std::uint32_t kBlockSize = 1u << 20;
constexpr std::uint32_t kMaxBlocks = 1u << 26;
constexpr std::size_t kHeaderBytes = 456;  // through the parent UUID

constexpr std::size_t kOffSignature = 64, kOffVersion = 68, kOffType = 76, kOffMap = 340,
                      kOffData = 344, kOffSector = 360, kOffDisk = 368, kOffBlock = 376,
                      kOffExtra = 380, kOffBlocks = 384, kOffImage = 392, kOffLink = 424, kOffParent = 440;
constexpr unsigned kMaxChain = 64;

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

bool all_zero(const std::uint8_t* p, std::size_t n) {
    return std::all_of(p, p + n, [](std::uint8_t b) { return b == 0; });
}

std::string uuid_text(const std::uint8_t* u) {
    static const char* hex = "0123456789abcdef";
    std::string out;
    for (int i = 0; i < 16; ++i) {
        out += hex[u[i] >> 4];
        out += hex[u[i] & 15];
        if (i == 3 || i == 5 || i == 7 || i == 9) out += '-';
    }
    return out;
}

// Reads just the identifying fields of a VDI file; false if it is not one.
struct Ids {
    std::uint32_t type = 0;
    std::uint8_t image[16] = {};
};
bool peek_ids(const std::filesystem::path& file, Ids* ids) {
    std::FILE* f = std::fopen(file.string().c_str(), "rb");
    if (!f) return false;
    std::vector<std::uint8_t> head(kHeaderBytes);
    const bool ok = seek_to(f, 0) && std::fread(head.data(), 1, head.size(), f) == head.size() &&
                    rd32(head.data() + kOffSignature) == kSignature;
    std::fclose(f);
    if (!ok) return false;
    ids->type = rd32(head.data() + kOffType);
    std::memcpy(ids->image, head.data() + kOffImage, 16);
    return true;
}

bool same_uuid(const std::uint8_t* a, const std::uint8_t* b) { return std::memcmp(a, b, 16) == 0; }

// Looks beside the child, one level up and in "Snapshots" folders for a VDI whose image UUID
// equals the child's link or parent UUID.
bool find_parent(const std::string& child_path, const std::uint8_t* link, const std::uint8_t* parent,
                 std::string* found, std::string* how) {
    namespace fs = std::filesystem;
    std::error_code ec;
    const fs::path child = fs::absolute(child_path, ec);
    const fs::path dir = child.parent_path();
    std::vector<fs::path> dirs = {dir, dir.parent_path(), dir / "Snapshots", dir.parent_path() / "Snapshots"};
    for (std::size_t i = 0; i < dirs.size(); ++i) {
        bool seen = false;
        for (std::size_t j = 0; j < i; ++j) {
            if (fs::equivalent(dirs[i], dirs[j], ec)) seen = true;
        }
        if (seen || !fs::is_directory(dirs[i], ec)) continue;
        std::vector<fs::path> files;
        for (fs::directory_iterator it(dirs[i], ec), end; !ec && it != end; it.increment(ec)) {
            std::string ext = it->path().extension().string();
            std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return std::tolower(c); });
            if (ext == ".vdi" && it->is_regular_file(ec) && !fs::equivalent(it->path(), child, ec)) files.push_back(it->path());
        }
        std::sort(files.begin(), files.end());
        for (const auto& file : files) {
            Ids ids;
            if (!peek_ids(file, &ids)) continue;
            if (!all_zero(link, 16) && same_uuid(ids.image, link)) {
                *found = file.string();
                *how = "child link UUID = parent image UUID";
                return true;
            }
            if (!all_zero(parent, 16) && same_uuid(ids.image, parent)) {
                *found = file.string();
                *how = "child parent UUID = parent image UUID";
                return true;
            }
        }
    }
    return false;
}

}  // namespace

VdiReader::VdiReader() = default;

VdiReader::~VdiReader() {
    if (file_) std::fclose(file_);
}

bool VdiReader::has_signature(const std::uint8_t* header, std::size_t size) {
    return size >= kOffSignature + 4 && rd32(header + kOffSignature) == kSignature;
}

VdiOpen VdiReader::open(const std::string& path, std::string* error, const VdiOptions& options) {
    path_ = path;
    file_ = std::fopen(path.c_str(), "rb");
    if (!file_) {
        *error = "cannot open " + path;
        return VdiOpen::Failed;
    }
    if (std::fseek(file_, 0, SEEK_END) != 0) {
        *error = "cannot size " + path;
        return VdiOpen::Failed;
    }
#ifdef _WIN32
    const long long end = _ftelli64(file_);
#else
    const long long end = ftello(file_);
#endif
    if (end < 0) {
        *error = "cannot size " + path;
        return VdiOpen::Failed;
    }
    file_size_ = static_cast<std::uint64_t>(end);

    std::vector<std::uint8_t> head(kHeaderBytes);
    if (!seek_to(file_, 0) || std::fread(head.data(), 1, head.size(), file_) != head.size()) {
        *error = path + " is too short to be a VDI image";
        return VdiOpen::Failed;
    }
    if (!has_signature(head.data(), head.size())) {
        *error = path + " does not have the VDI signature";
        return VdiOpen::Failed;
    }
    if (rd32(head.data() + kOffVersion) != kVersion11) {
        *error = path + " is a VDI version other than 1.1; convert it to raw first "
                        "(VBoxManage clonemedium disk SRC DST --format RAW)";
        return VdiOpen::Failed;
    }
    type_ = rd32(head.data() + kOffType);
    if (type_ != 1 && type_ != 2 && type_ != 4) {
        *error = path + " is a VDI undo image, which this build does not read. Clone it to raw first "
                        "(VBoxManage clonemedium disk SRC DST --format RAW)";
        return VdiOpen::Failed;
    }
    std::memcpy(uuid_image_, head.data() + kOffImage, 16);
    std::memcpy(uuid_link_, head.data() + kOffLink, 16);
    std::memcpy(uuid_parent_, head.data() + kOffParent, 16);
    const bool linked = !all_zero(uuid_link_, 16) || !all_zero(uuid_parent_, 16);
    if (type_ != 4 && linked) {
        *error = path + " is not a differencing image but names a parent; refusing to guess";
        return VdiOpen::Failed;
    }
    if (rd32(head.data() + kOffSector) != 512 || rd32(head.data() + kOffExtra) != 0 ||
        rd32(head.data() + kOffBlock) != kBlockSize) {
        *error = path + " uses a VDI geometry this build does not read (sector size, block size "
                        "or block extra data differ from 512 / 1 MiB / 0)";
        return VdiOpen::Failed;
    }

    block_size_ = kBlockSize;
    disk_size_ = rd64(head.data() + kOffDisk);
    const std::uint32_t blocks = rd32(head.data() + kOffBlocks);
    const std::uint64_t map_offset = rd32(head.data() + kOffMap);
    data_offset_ = rd32(head.data() + kOffData);

    if (disk_size_ == 0 || blocks == 0 || blocks > kMaxBlocks ||
        disk_size_ > static_cast<std::uint64_t>(blocks) * block_size_) {
        *error = path + " has an inconsistent VDI size (disk size and block count disagree)";
        return VdiOpen::Failed;
    }
    if (map_offset % 512 != 0 || data_offset_ % 512 != 0 ||
        map_offset + static_cast<std::uint64_t>(blocks) * 4 > file_size_ || data_offset_ > file_size_) {
        *error = path + " has VDI block map or data offsets outside the file";
        return VdiOpen::Failed;
    }

    std::vector<std::uint8_t> raw(static_cast<std::size_t>(blocks) * 4);
    if (!seek_to(file_, map_offset) || std::fread(raw.data(), 1, raw.size(), file_) != raw.size()) {
        *error = "cannot read the block map of " + path;
        return VdiOpen::Failed;
    }
    map_.resize(blocks);
    for (std::size_t i = 0; i < map_.size(); ++i) map_[i] = rd32(raw.data() + i * 4);

    if (type_ == 4) {
        if (options.depth >= kMaxChain) {
            *error = path + ": the snapshot chain is deeper than " + std::to_string(kMaxChain) + " layers";
            return VdiOpen::Failed;
        }
        const std::string want = !all_zero(uuid_link_, 16) ? uuid_text(uuid_link_) : uuid_text(uuid_parent_);
        std::string parent_file = options.parent_path;
        if (parent_file.empty()) {
            if (!find_parent(path, uuid_link_, uuid_parent_, &parent_file, &match_note_)) {
                *error = path + " is a snapshot (differencing) image and needs its parent disk, image UUID " +
                         want + ". Give it with --parent FILE, or place it beside this file.";
                return VdiOpen::NeedsParent;
            }
        } else {
            Ids ids;
            if (!peek_ids(parent_file, &ids)) {
                *error = parent_file + " is not a VDI image";
                return VdiOpen::Failed;
            }
            if (!all_zero(uuid_link_, 16) && same_uuid(ids.image, uuid_link_)) match_note_ = "child link UUID = parent image UUID";
            else if (!all_zero(uuid_parent_, 16) && same_uuid(ids.image, uuid_parent_)) match_note_ = "child parent UUID = parent image UUID";
            else {
                *error = parent_file + " is not the parent of " + path + " (its image UUID " + uuid_text(ids.image) +
                         ", wanted " + want + ")";
                return VdiOpen::Failed;
            }
        }
        auto parent = std::make_shared<VdiReader>();
        VdiOptions inner;
        inner.depth = options.depth + 1;
        const VdiOpen r = parent->open(parent_file, error, inner);
        if (r != VdiOpen::Ok) return r == VdiOpen::NeedsParent ? VdiOpen::NeedsParent : VdiOpen::Failed;
        parent_ = std::move(parent);
    }
    return VdiOpen::Ok;
}

std::vector<std::string> VdiReader::chain() const {
    std::vector<std::string> out;
    for (const VdiReader* r = this; r; r = r->parent_.get()) {
        const char* kind = r->type_ == 4 ? "differencing" : r->type_ == 2 ? "fixed" : "dynamic";
        out.push_back(std::filesystem::path(r->path_).filename().string() + " [" + kind + "] " + uuid_text(r->uuid_image_));
    }
    return out;
}

bool VdiReader::read(std::uint64_t offset, void* out, std::size_t len, std::string* error) const {
    if (offset > disk_size_ || len > disk_size_ - offset) {
        *error = "read outside the VDI disk";
        return false;
    }
    auto* cursor = static_cast<std::uint8_t*>(out);
    std::lock_guard<std::mutex> lock(mutex_);
    std::size_t done = 0;
    while (done < len) {
        const std::uint64_t position = offset + done;
        const std::uint64_t index = position / block_size_;
        const std::uint64_t inside = position % block_size_;
        const std::size_t take = static_cast<std::size_t>(
            std::min<std::uint64_t>(len - done, block_size_ - inside));
        const std::uint32_t entry = map_[static_cast<std::size_t>(index)];
        if (entry == kUnallocated && parent_) {
            // Not stored in this layer: the parent holds it (zeros beyond the parent's size).
            const std::uint64_t psize = parent_->media_size();
            const std::size_t inside_parent =
                position >= psize ? 0 : static_cast<std::size_t>(std::min<std::uint64_t>(take, psize - position));
            if (inside_parent > 0 && !parent_->read(position, cursor + done, inside_parent, error)) return false;
            if (inside_parent < take) std::memset(cursor + done + inside_parent, 0, take - inside_parent);
        } else if (entry == kUnallocated || entry == kDiscarded) {
            std::memset(cursor + done, 0, take);
        } else {
            const std::uint64_t file_offset =
                data_offset_ + static_cast<std::uint64_t>(entry) * block_size_ + inside;
            if (file_offset + take > file_size_) {
                *error = "VDI block " + std::to_string(index) + " points past the end of the file";
                return false;
            }
            if (!seek_to(file_, file_offset) || std::fread(cursor + done, 1, take, file_) != take) {
                *error = "short read in " + path_ + " at " + std::to_string(file_offset);
                return false;
            }
        }
        done += take;
    }
    return true;
}

}  // namespace bfr::image
