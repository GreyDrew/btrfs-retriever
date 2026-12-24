#include "core/recover/filter.h"

namespace bfr::recover {

namespace {

std::string strip_slashes(const std::string& text) {
    std::size_t begin = 0;
    while (begin < text.size() && text[begin] == '/') ++begin;
    std::size_t end = text.size();
    while (end > begin && text[end - 1] == '/') --end;
    return text.substr(begin, end - begin);
}

bool wildcard(const std::string& pattern, const std::string& text) {
    std::size_t p = 0, t = 0, star = std::string::npos, mark = 0;
    while (t < text.size()) {
        if (p < pattern.size() && (pattern[p] == '?' || pattern[p] == text[t])) {
            ++p;
            ++t;
        } else if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            mark = t;
        } else if (star != std::string::npos) {
            p = star + 1;
            t = ++mark;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') ++p;
    return p == pattern.size();
}

}  // namespace

bool path_matches(const std::string& raw_pattern, const std::string& raw_path) {
    const std::string pattern = strip_slashes(raw_pattern);
    const std::string path = strip_slashes(raw_path);
    if (pattern.empty()) return true;
    if (path == pattern) return true;
    if (path.size() > pattern.size() && path.compare(0, pattern.size(), pattern) == 0 &&
        path[pattern.size()] == '/') {
        return true;
    }
    return wildcard(pattern, path);
}

bool filter_keeps(const CandidateFilter& filter, const std::string& path, const std::string& kind) {
    if (kind == "deleted" ? !filter.deleted : !filter.previous) return false;
    if (!filter.include.empty()) {
        bool any = false;
        for (const std::string& pattern : filter.include) any = any || path_matches(pattern, path);
        if (!any) return false;
    }
    for (const std::string& pattern : filter.exclude) {
        if (path_matches(pattern, path)) return false;
    }
    return true;
}

bool parse_kind_filter(const std::string& text, CandidateFilter* filter) {
    if (text == "deleted") { filter->deleted = true; filter->previous = false; }
    else if (text == "previous") { filter->deleted = false; filter->previous = true; }
    else if (text == "all") { filter->deleted = true; filter->previous = true; }
    else return false;
    return true;
}

std::string describe(const CandidateFilter& filter) {
    std::string out = std::string("kind=") + (filter.deleted && filter.previous ? "all"
                                              : filter.previous ? "previous" : "deleted");
    for (const std::string& p : filter.include) out += " path=" + p;
    for (const std::string& p : filter.exclude) out += " exclude=" + p;
    return out;
}

}  // namespace bfr::recover
