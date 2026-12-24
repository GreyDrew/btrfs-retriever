#pragma once

// Text escaping shared by the manifest and index file formats. Both formats
// are line-based and tab-separated, and a btrfs file name may contain any byte
// except '/' and NUL, so tab, newline and backslash must survive a round trip.

#include <string>
#include <string_view>
#include <filesystem>
#include <system_error>

namespace bfr::detail {

inline bool publish_replacing(const std::filesystem::path& temporary,
                              const std::filesystem::path& destination,
                              std::error_code* error) {
  std::error_code ec;
  std::filesystem::rename(temporary, destination, ec);
  if (!ec) return true;

  // Windows does not replace an existing regular file with rename().
  ec.clear();
  std::filesystem::remove(destination, ec);
  if (ec) {
    if (error) *error = ec;
    return false;
  }
  std::filesystem::rename(temporary, destination, ec);
  if (ec) {
    if (error) *error = ec;
    return false;
  }
  return true;
}

inline std::string escape(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char c : text) {
    switch (c) {
      case '\\': out += "\\\\"; break;
      case '\t': out += "\\t"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      default: out += c;
    }
  }
  return out;
}

// Inverse of escape(). Returns false on a dangling or unknown escape.
inline bool unescape(std::string_view text, std::string* out) {
  out->clear();
  out->reserve(text.size());
  for (std::size_t i = 0; i < text.size(); ++i) {
    if (text[i] != '\\') {
      *out += text[i];
      continue;
    }
    if (++i >= text.size()) return false;
    switch (text[i]) {
      case '\\': *out += '\\'; break;
      case 't': *out += '\t'; break;
      case 'n': *out += '\n'; break;
      case 'r': *out += '\r'; break;
      default: return false;
    }
  }
  return true;
}

}  // namespace bfr::detail
