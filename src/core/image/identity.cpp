#include "core/image/identity.h"

#include <algorithm>
#include <vector>

#include <bfr/digest.hpp>

namespace bfr::image {

bool parse_hash_mode(const std::string& text, HashMode* mode) {
    if (text == "none") *mode = HashMode::None;
    else if (text == "quick") *mode = HashMode::Quick;
    else if (text == "full") *mode = HashMode::Full;
    else return false;
    return true;
}

bool quick_fingerprint(const Image& image, std::string* out, std::string* error) {
    constexpr std::uint64_t kSample = 64 * 1024;
    const std::uint64_t size = image.size_bytes();
    if (size == 0) {
        *error = "the image is empty";
        return false;
    }
    Sha256 hash;
    const std::string geometry = "bfr-quick-1 " + std::to_string(image.media_size()) + " " +
                                 std::to_string(image.window_offset()) + " " + std::to_string(size) + "\n";
    hash.update(geometry.data(), geometry.size());

    std::vector<std::uint64_t> at = {0, 64 * 1024, 64ull * 1024 * 1024};
    for (int i = 1; i <= 62; ++i) at.push_back(size / 63 * static_cast<std::uint64_t>(i));
    if (size > kSample) at.push_back(size - kSample);
    std::sort(at.begin(), at.end());
    at.erase(std::unique(at.begin(), at.end()), at.end());

    std::vector<std::uint8_t> buf(kSample);
    for (std::uint64_t pos : at) {
        if (pos >= size) continue;
        const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(kSample, size - pos));
        std::string read_error;
        const std::string tag = "@" + std::to_string(pos) + ":";
        hash.update(tag.data(), tag.size());
        if (image.read_at(pos, buf.data(), n, read_error)) {
            hash.update(buf.data(), n);
        } else {
            hash.update("unreadable", 10);
        }
    }
    *out = "q1:" + hash.finish_hex();
    return true;
}

bool full_sha256(const Image& image, const std::function<bool(std::uint64_t, std::uint64_t)>& progress,
                 std::string* hex, bool* cancelled, std::string* error) {
    *cancelled = false;
    Sha256 hash;
    std::vector<std::uint8_t> buffer(1 << 20);
    const std::uint64_t total = image.size_bytes();
    for (std::uint64_t at = 0; at < total;) {
        const std::size_t n = static_cast<std::size_t>(std::min<std::uint64_t>(buffer.size(), total - at));
        if (!image.read_at(at, buffer.data(), n, *error)) return false;
        hash.update(buffer.data(), n);
        at += n;
        if (progress && !progress(at, total)) {
            *cancelled = true;
            return false;
        }
    }
    *hex = hash.finish_hex();
    return true;
}

}  // namespace bfr::image
