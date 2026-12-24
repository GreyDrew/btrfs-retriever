#include "core/image/image.h"

#include "core/image/ewf.h"
#include "core/image/vdi.h"
#include "core/image/vmdk.h"

#include <cerrno>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <utility>

#include <fcntl.h>
#include <sys/stat.h>
#include <sys/types.h>

#ifdef _WIN32
#include <io.h>
#include <BaseTsd.h>
#ifndef S_ISREG
#define S_ISREG(m) (((m) & _S_IFMT) == _S_IFREG)
#endif
#ifndef S_ISBLK
#define S_ISBLK(m) (false)
#endif
using ssize_t = SSIZE_T;
#ifndef O_RDONLY
#define O_RDONLY _O_RDONLY
#endif
#ifndef O_BINARY
#define O_BINARY _O_BINARY
#endif
#ifndef O_SEQUENTIAL
#define O_SEQUENTIAL _O_SEQUENTIAL
#endif
#else
#include <sys/sysmacros.h>
#include <unistd.h>
#endif

namespace bfr::image {

namespace {

int open_readonly_fd(const char* path) {
#ifdef _WIN32
    int fd = -1;
    // _sopen_s opens in binary mode with read sharing.
    if (_sopen_s(&fd, path, _O_RDONLY | _O_BINARY | _O_SEQUENTIAL, _SH_DENYWR, 0) != 0) return -1;
    return fd;
#else
    return ::open(path, O_RDONLY | O_CLOEXEC | O_NOCTTY);
#endif
}

int close_fd(int fd) {
#ifdef _WIN32
    return ::_close(fd);
#else
    return ::close(fd);
#endif
}

std::int64_t seek_end(int fd) {
#ifdef _WIN32
    return ::_lseeki64(fd, 0, SEEK_END);
#else
    return static_cast<std::int64_t>(::lseek(fd, 0, SEEK_END));
#endif
}

ssize_t read_at_fd(int fd, void* buf, std::size_t len, std::uint64_t offset) {
#ifdef _WIN32
    if (::_lseeki64(fd, static_cast<__int64>(offset), SEEK_SET) < 0) return -1;
    const int got = ::_read(fd, buf, static_cast<unsigned int>(len > 0x7fffffff ? 0x7fffffff : len));
    return static_cast<ssize_t>(got);
#else
    return ::pread(fd, buf, len, static_cast<off_t>(offset));
#endif
}


} // namespace

Image::~Image() { close(); }

Image::Image(Image&& other) noexcept
    : fd_(std::exchange(other.fd_, -1)),
      ewf_(std::move(other.ewf_)),
      vdi_(std::move(other.vdi_)),
      vmdk_(std::move(other.vmdk_)),
      chain_(std::move(other.chain_)),
      layer_(std::exchange(other.layer_, 0)),
      path_(std::move(other.path_)),
      container_(std::move(other.container_)),
      media_size_(std::exchange(other.media_size_, 0)),
      window_offset_(std::exchange(other.window_offset_, 0)),
      size_bytes_(std::exchange(other.size_bytes_, 0)) {}

Image& Image::operator=(Image&& other) noexcept {
    if (this != &other) {
        close();
        fd_ = std::exchange(other.fd_, -1);
        ewf_ = std::move(other.ewf_);
        vdi_ = std::move(other.vdi_);
        vmdk_ = std::move(other.vmdk_);
        chain_ = std::move(other.chain_);
        layer_ = std::exchange(other.layer_, 0);
        path_ = std::move(other.path_);
        container_ = std::move(other.container_);
        media_size_ = std::exchange(other.media_size_, 0);
        window_offset_ = std::exchange(other.window_offset_, 0);
        size_bytes_ = std::exchange(other.size_bytes_, 0);
    }
    return *this;
}

void Image::close() noexcept {
    if (fd_ >= 0) close_fd(fd_);
    fd_ = -1;
    ewf_.reset();
    vdi_.reset();
    vmdk_.reset();
    chain_.clear();
    layer_ = 0;
    container_ = "raw";
    media_size_ = 0;
    window_offset_ = 0;
    size_bytes_ = 0;
}

bool Image::set_window(std::uint64_t offset, std::uint64_t length, std::string& error) {
    if (!valid()) {
        error = "image is not open";
        return false;
    }
    if (length == 0 || offset > media_size_ || length > media_size_ - offset) {
        error = "window " + std::to_string(offset) + "+" + std::to_string(length) +
                " is outside the image (" + std::to_string(media_size_) + " bytes)";
        return false;
    }
    window_offset_ = offset;
    size_bytes_ = length;
    return true;
}

void Image::clear_window() noexcept {
    window_offset_ = 0;
    size_bytes_ = media_size_;
}

bool mountinfo_lists_device(std::string_view mountinfo, unsigned major_number,
                            unsigned minor_number) {
    const std::string wanted = std::to_string(major_number) + ":" + std::to_string(minor_number);
    std::istringstream lines{std::string(mountinfo)};
    std::string line;
    while (std::getline(lines, line)) {
        // Fields: mount id, parent id, major:minor, root, mount point, ...
        std::istringstream fields(line);
        std::string field;
        for (int i = 0; i < 3 && fields >> field; ++i) {}
        if (field == wanted) return true;
    }
    return false;
}

OpenError Image::open_readonly(const std::string& path, Image& out, std::string& error) {
    return open_readonly(path, out, error, OpenOptions{});
}

OpenError Image::open_readonly(const std::string& path, Image& out, std::string& error,
                               const OpenOptions& options) {
    out.close();
    out.chain_.clear();
    out.layer_ = 0;
    out.path_.clear();

    std::error_code ec;
    const auto st = std::filesystem::symlink_status(path, ec);
    if (!ec && std::filesystem::is_directory(st)) {
        error = path + " is a directory, not an image file";
        return OpenError::NotAnImage;
    }

    const int fd = open_readonly_fd(path.c_str());
    if (fd < 0) {
        const int code = errno;
        error = "cannot open " + path + ": " + std::strerror(code);
        return code == ENOENT || code == ENOTDIR ? OpenError::NotFound : OpenError::Unreadable;
    }

#ifdef _WIN32
    struct _stat64 info {};
    if (::_fstat64(fd, &info) != 0) {
        error = "cannot stat " + path + ": " + std::strerror(errno);
        close_fd(fd);
        return OpenError::Unreadable;
    }
#else
    struct stat info {};
    if (::fstat(fd, &info) != 0) {
        error = "cannot stat " + path + ": " + std::strerror(errno);
        close_fd(fd);
        return OpenError::Unreadable;
    }
#endif

    std::uint64_t size = 0;
#ifdef _WIN32
    if ((info.st_mode & _S_IFMT) == _S_IFREG) {
        size = static_cast<std::uint64_t>(info.st_size);
    } else if ((info.st_mode & _S_IFMT) == _S_IFDIR) {
        error = path + " is a directory, not an image file";
        close_fd(fd);
        return OpenError::NotAnImage;
    } else {
        // Best-effort: try to size by seeking to end (works for some device handles).
        const auto end = seek_end(fd);
        if (end < 0) {
            error = path + " is not a readable regular image file on Windows";
            close_fd(fd);
            return OpenError::NotAnImage;
        }
        size = static_cast<std::uint64_t>(end);
    }
#else
    if (S_ISREG(info.st_mode)) {
        size = static_cast<std::uint64_t>(info.st_size);
    } else if (S_ISBLK(info.st_mode)) {
        std::ifstream mounts("/proc/self/mountinfo");
        std::ostringstream text;
        text << mounts.rdbuf();
        if (mountinfo_lists_device(text.str(), major(info.st_rdev), minor(info.st_rdev))) {
            error = path + " is mounted; a live source is not a supported input";
            close_fd(fd);
            return OpenError::Mounted;
        }
        const std::int64_t end = seek_end(fd);
        if (end < 0) {
            error = "cannot size " + path + ": " + std::strerror(errno);
            close_fd(fd);
            return OpenError::Unreadable;
        }
        size = static_cast<std::uint64_t>(end);
    } else {
        error = path + " is not a regular file or a block device";
        close_fd(fd);
        return OpenError::NotAnImage;
    }
#endif

    // A regular file that starts with an EWF signature is an Expert Witness image.
    if (S_ISREG(info.st_mode)) {
        std::uint8_t head[8] = {};
        std::string head_error;
        std::string kind;
        if (read_at_fd(fd, head, sizeof head, 0) == static_cast<ssize_t>(sizeof head) &&
            EwfReader::has_signature(head, sizeof head, &kind)) {
            close_fd(fd);
            if (kind != "ewf1") {
                error = path + (kind == "ewf2"
                                    ? " is an EWF2 (Ex01) image; this build reads E01 (EWF1) only. "
                                      "Convert it with ewfexport -f raw or export an E01 again."
                                    : " is an EWF logical evidence file (L01), not a disk image");
                return OpenError::Unsupported;
            }
            auto reader = std::make_shared<EwfReader>();
            if (!reader->open(path, &head_error)) {
                error = head_error;
                return OpenError::Unreadable;
            }
            out.ewf_ = std::move(reader);
            out.path_ = path;
            out.container_ = "e01";
            out.media_size_ = out.ewf_->media_size();
            out.size_bytes_ = out.media_size_;
            return OpenError::None;
        }
    }

    // A regular file with the VirtualBox VDI signature is read through the block map.
    if (S_ISREG(info.st_mode)) {
        std::uint8_t head[72] = {};
        if (read_at_fd(fd, head, sizeof head, 0) == static_cast<ssize_t>(sizeof head) &&
            VdiReader::has_signature(head, sizeof head)) {
            close_fd(fd);
            auto reader = std::make_shared<VdiReader>();
            std::string vdi_error;
            VdiOptions vopts;
            vopts.parent_path = options.parent;
            const VdiOpen vr = reader->open(path, &vdi_error, vopts);
            if (vr != VdiOpen::Ok) {
                error = vdi_error;
                return vr == VdiOpen::NeedsParent ? OpenError::NeedsParent : OpenError::Unsupported;
            }
            out.chain_ = reader->chain();
            std::shared_ptr<VdiReader> chosen = reader;
            for (unsigned k = 0; k < options.layer; ++k) {
                chosen = chosen->parent();
                if (!chosen) {
                    error = "layer " + std::to_string(options.layer) + " does not exist; the chain has " +
                            std::to_string(out.chain_.size()) + " layer(s), numbered from 0";
                    out.chain_.clear();
                    return OpenError::Unsupported;
                }
            }
            out.layer_ = options.layer;
            out.vdi_ = std::move(chosen);
            out.path_ = path;
            out.container_ = "vdi";
            out.media_size_ = out.vdi_->media_size();
            out.size_bytes_ = out.media_size_;
            return OpenError::None;
        }
    }

    // A regular file that is a VMDK descriptor or a VMware sparse extent is read through its extents.
    if (S_ISREG(info.st_mode)) {
        std::uint8_t head[32] = {};
        const ssize_t got = read_at_fd(fd, head, sizeof head, 0);
        const auto kind = got > 0 ? VmdkReader::detect(head, static_cast<std::size_t>(got)) : VmdkReader::Kind::None;
        if (kind != VmdkReader::Kind::None) {
            close_fd(fd);
            auto reader = std::make_shared<VmdkReader>();
            std::string vmdk_error;
            VmdkOptions vopts;
            vopts.parent_path = options.parent;
            const VmdkOpen vr = reader->open(path, &vmdk_error, vopts);
            if (vr != VmdkOpen::Ok) {
                error = vmdk_error;
                return vr == VmdkOpen::NeedsParent ? OpenError::NeedsParent : OpenError::Unsupported;
            }
            out.chain_ = reader->chain();
            std::shared_ptr<VmdkReader> chosen = reader;
            for (unsigned k = 0; k < options.layer; ++k) {
                chosen = chosen->parent();
                if (!chosen) {
                    error = "layer " + std::to_string(options.layer) + " does not exist; the chain has " +
                            std::to_string(out.chain_.size()) + " layer(s), numbered from 0";
                    out.chain_.clear();
                    return OpenError::Unsupported;
                }
            }
            out.layer_ = options.layer;
            out.vmdk_ = std::move(chosen);
            out.path_ = path;
            out.container_ = "vmdk";
            out.media_size_ = out.vmdk_->media_size();
            out.size_bytes_ = out.media_size_;
            return OpenError::None;
        }
    }

    out.fd_ = fd;
    out.path_ = path;
    out.container_ = S_ISBLK(info.st_mode) ? "block" : "raw";
    out.media_size_ = size;
    out.size_bytes_ = size;
    return OpenError::None;
}

bool Image::read_at(std::uint64_t offset, void* out, std::size_t len, std::string& error) const {
    if (!valid()) {
        error = "image is not open";
        return false;
    }
    if (offset > size_bytes_ || len > size_bytes_ - offset) {
        error = "read of " + std::to_string(len) + " bytes at offset " + std::to_string(offset) +
                " is outside the image (" + std::to_string(size_bytes_) + " bytes)";
        return false;
    }

    offset += window_offset_;
    if (ewf_) return ewf_->read(offset, out, len, &error);
    if (vdi_) return vdi_->read(offset, out, len, &error);
    if (vmdk_) return vmdk_->read(offset, out, len, &error);

    auto* cursor = static_cast<std::uint8_t*>(out);
    std::size_t done = 0;
    while (done < len) {
        const ssize_t got = read_at_fd(fd_, cursor + done, len - done, offset + done);
        if (got < 0) {
            if (errno == EINTR) continue;
            error = "read error at offset " + std::to_string(offset + done) + ": " +
                    std::strerror(errno);
            return false;
        }
        if (got == 0) {
            error = "short read at offset " + std::to_string(offset + done) +
                    " (the image ended early)";
            return false;
        }
        done += static_cast<std::size_t>(got);
    }
    return true;
}

}  // namespace bfr::image