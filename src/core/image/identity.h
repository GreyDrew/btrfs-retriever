#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "core/image/image.h"

namespace bfr::image {

enum class HashMode { None, Quick, Full };

bool parse_hash_mode(const std::string& text, HashMode* mode);

// A cheap identity: SHA-256 over the window geometry and 64 KiB samples (the start,
// the superblock area, the mirror area, and 62 evenly spaced blocks). It detects a
// different or modified image almost always, but it is not a proof of integrity;
// only `full` is. Unreadable samples are mixed in as such, so the result is
// deterministic for a damaged image. Returned as "q1:<hex>".
bool quick_fingerprint(const Image& image, std::string* out, std::string* error);

// SHA-256 of the whole window. `progress(done,total)` returns false to cancel.
bool full_sha256(const Image& image, const std::function<bool(std::uint64_t, std::uint64_t)>& progress,
                 std::string* hex, bool* cancelled, std::string* error);

}  // namespace bfr::image
