#include <bfr/status.hpp>

#include <cstddef>
#include <string_view>

namespace bfr {
namespace {

bool equal_ci(std::string_view lhs, std::string_view rhs) {
  if (lhs.size() != rhs.size()) return false;
  for (std::size_t i = 0; i < lhs.size(); ++i) {
    const auto lower = [](char c) {
      return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
    };
    if (lower(lhs[i]) != lower(rhs[i])) return false;
  }
  return true;
}

}  // namespace

const char* to_string(Status status) {
  switch (status) {
    case Status::kUnknown: return "unknown";
    case Status::kPartial: return "partial";
    case Status::kWritten: return "written";
    case Status::kVerified: return "verified";
    case Status::kConflict: return "conflict";
    case Status::kUnrecoverable: return "unrecoverable";
  }
  return "unknown";
}

bool parse_status(const std::string& text, Status* out) {
  if (out == nullptr) return false;
  const std::string_view view(text);
  if (equal_ci(view, "unknown")) { *out = Status::kUnknown; return true; }
  if (equal_ci(view, "partial")) { *out = Status::kPartial; return true; }
  if (equal_ci(view, "written")) { *out = Status::kWritten; return true; }
  if (equal_ci(view, "verified")) { *out = Status::kVerified; return true; }
  if (equal_ci(view, "conflict")) { *out = Status::kConflict; return true; }
  if (equal_ci(view, "unrecoverable")) { *out = Status::kUnrecoverable; return true; }
  return false;
}

int ladder_rank(Status status) {
  switch (status) {
    case Status::kUnknown: return 0;
    case Status::kPartial: return 1;
    case Status::kWritten: return 2;
    case Status::kVerified: return 3;
    case Status::kConflict:
    case Status::kUnrecoverable:
      return -1;
  }
  return -1;
}

bool is_terminal(Status status) { return ladder_rank(status) < 0; }

bool allows_promotion(Status from, Status to) {
  if (from == to) return true;
  if (is_terminal(from) || is_terminal(to)) return false;
  return ladder_rank(to) > ladder_rank(from);
}

}  // namespace bfr
