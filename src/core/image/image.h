#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace bfr::image {

class EwfReader;
class VdiReader;
class VmdkReader;

enum class OpenError {
    None = 0,
    NotFound,
    NotAnImage,     // directories, fifos, sockets, character devices: images are
                    // regular files or block devices only
    Unreadable,
    Mounted,        // a block device that is mounted is a live source
    Unsupported,    // a recognised container this build cannot read (EWF2, L01, VDI undo)
    NeedsParent,    // a VDI or VMDK snapshot disk whose parent was not found; pass OpenOptions::parent
};

// VDI and VMDK chain choices. `parent`: explicit parent file for a snapshot disk (empty = search
// nearby). `layer`: 0 = the file opened (newest state); k = its k-th ancestor, i.e. the
// state before the newest k snapshots.
struct OpenOptions {
    std::string parent;
    unsigned layer = 0;
};

// Read-only handle to one Btrfs image: a regular file, or a block device that is
// not mounted.
//
// The class offers reads and no writes. The read-only invariant in
// docs/scope-and-non-goals.md is structural: the file is opened O_RDONLY, there
// is no write path to remove later, and no member can create one.
class Image {
public:
    Image() = default;
    ~Image();

    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;
    Image(Image&& other) noexcept;
    Image& operator=(Image&& other) noexcept;

    // Opens `path` read-only. On failure `out` is left invalid and `error`
    // receives a human-readable reason. The caller must not treat a failed open
    // as an empty image.
    [[nodiscard]] static OpenError open_readonly(const std::string& path, Image& out,
                                                std::string& error);

    [[nodiscard]] static OpenError open_readonly(const std::string& path, Image& out,
                                                std::string& error, const OpenOptions& options);

    // VDI and VMDK: layers of the chain, newest first (empty for other containers), and the
    // layer this handle reads.
    [[nodiscard]] const std::vector<std::string>& chain() const noexcept { return chain_; }
    [[nodiscard]] unsigned layer() const noexcept { return layer_; }

    [[nodiscard]] bool valid() const noexcept { return fd_ >= 0 || ewf_ != nullptr || vdi_ != nullptr || vmdk_ != nullptr; }
    [[nodiscard]] const std::string& path() const noexcept { return path_; }

    // The image as the filesystem code sees it: the selected window (a partition),
    // or the whole medium when no window is set. Reads are relative to the window.
    [[nodiscard]] std::uint64_t size_bytes() const noexcept { return size_bytes_; }

    // The whole medium (a raw file, a block device, or the logical size of an E01).
    [[nodiscard]] std::uint64_t media_size() const noexcept { return media_size_; }
    [[nodiscard]] std::uint64_t window_offset() const noexcept { return window_offset_; }
    // "raw", "block", "e01", "vdi" or "vmdk".
    [[nodiscard]] const std::string& container() const noexcept { return container_; }

    // Restricts later reads to [offset, offset+length) of the medium. Fails when the
    // range is empty or outside the medium. clear_window() restores the whole medium.
    [[nodiscard]] bool set_window(std::uint64_t offset, std::uint64_t length, std::string& error);
    void clear_window() noexcept;

    // Reads `len` bytes from absolute `offset`. Returns false on an
    // out-of-range request or a short read; the image is never modified.
    [[nodiscard]] bool read_at(std::uint64_t offset, void* out, std::size_t len,
                              std::string& error) const;

private:
    void close() noexcept;

    int fd_ = -1;
    std::shared_ptr<EwfReader> ewf_;
    std::shared_ptr<VdiReader> vdi_;
    std::shared_ptr<VmdkReader> vmdk_;
    std::vector<std::string> chain_;
    unsigned layer_ = 0;
    std::string path_;
    std::string container_ = "raw";
    std::uint64_t media_size_ = 0;
    std::uint64_t window_offset_ = 0;
    std::uint64_t size_bytes_ = 0;   // window length
};

// True when a /proc/self/mountinfo style text lists a filesystem backed by the
// device numbered major:minor. Exposed for testing.
[[nodiscard]] bool mountinfo_lists_device(std::string_view mountinfo, unsigned major_number,
                                          unsigned minor_number);

}  // namespace bfr::image
