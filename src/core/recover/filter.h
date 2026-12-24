#pragma once

#include <string>
#include <vector>

namespace bfr::recover {

// Narrows what recover reports and extracts. The default asks for files that are gone;
// older versions of files that still exist are opt-in, because on a system disk they
// are mostly package-update churn.
struct CandidateFilter {
    bool deleted = true;           // Kind::Deleted
    bool previous = false;         // Kind::PreviousVersion
    // A path matches a pattern when it equals it, lies below it (pattern "usr" matches
    // "usr/bin/ls"), or matches it as a wildcard ('*' any run of characters including
    // '/', '?' one character). A leading '/' in a pattern is ignored.
    std::vector<std::string> include;   // empty = everything
    std::vector<std::string> exclude;

    bool is_default() const { return deleted && !previous && include.empty() && exclude.empty(); }
};

bool path_matches(const std::string& pattern, const std::string& path);

// `kind` is "deleted" or "previous_version" (the names used in recovery.txt).
bool filter_keeps(const CandidateFilter& filter, const std::string& path, const std::string& kind);

// "deleted", "previous" or "all"; false for anything else.
bool parse_kind_filter(const std::string& text, CandidateFilter* filter);

std::string describe(const CandidateFilter& filter);

}  // namespace bfr::recover
