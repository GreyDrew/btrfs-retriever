#include "core/recover/recovery_record.h"

#include <cstdio>
#include <filesystem>
#include <fstream>

#include "lib/escape.hpp"

namespace bfr::recover {
namespace fs = std::filesystem;

RecordRow make_row(const Candidate& c, const std::string& output) {
    RecordRow r;
    r.path = c.path;
    r.kind = kind_name(c.kind);
    r.tier = tier_name(c.tier);
    r.source = source_name(c.evidence.source);
    r.generation = c.generation;
    r.inode = c.inode;
    r.size = c.size;
    r.data_state = data_state_name(c.state);
    r.bytes_readable = c.bytes_readable;
    r.output = output;
    r.notes = c.notes;
    r.mtime = c.mtime;
    r.ctime = c.ctime;
    return r;
}

std::string format_utc(std::uint64_t seconds) {
    if (seconds == 0) return "-";
    const std::int64_t days = static_cast<std::int64_t>(seconds / 86400);
    const std::uint64_t rest = seconds % 86400;
    // Civil date from a day count (Howard Hinnant's algorithm).
    const std::int64_t z = days + 719468;
    const std::int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const std::int64_t doe = z - era * 146097;
    const std::int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const std::int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const std::int64_t mp = (5 * doy + 2) / 153;
    const std::int64_t day = doy - (153 * mp + 2) / 5 + 1;
    const std::int64_t month = mp < 10 ? mp + 3 : mp - 9;
    const std::int64_t year = yoe + era * 400 + (month <= 2 ? 1 : 0);
    char buf[64];
    std::snprintf(buf, sizeof buf, "%04lld-%02lld-%02lldT%02u:%02u:%02uZ", static_cast<long long>(year),
                  static_cast<long long>(month % 100), static_cast<long long>(day % 100), static_cast<unsigned>(rest / 3600),
                  static_cast<unsigned>(rest % 3600 / 60), static_cast<unsigned>(rest % 60));
    return buf;
}

namespace {
bool parse_u64(const std::string& s, std::uint64_t* out) {
    if (s.empty() || s.size() > 20) return false;
    std::uint64_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        const std::uint64_t d = static_cast<std::uint64_t>(c - '0');
        if (v > (~0ULL - d) / 10) return false;
        v = v * 10 + d;
    }
    *out = v;
    return true;
}
std::vector<std::string> split_tabs(const std::string& line) {
    std::vector<std::string> out;
    std::size_t start = 0;
    while (true) {
        const std::size_t t = line.find('\t', start);
        out.push_back(line.substr(start, t == std::string::npos ? std::string::npos : t - start));
        if (t == std::string::npos) break;
        start = t + 1;
    }
    return out;
}
}  // namespace

bool save_record(const RecoveryRecord& r, const std::string& path, std::string* error) {
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out(tmp, std::ios::binary | std::ios::trunc);
        if (!out) {
            *error = "cannot write " + tmp;
            return false;
        }
        out << "bfr-recovery\t" << r.format_version << '\n'
            << "note\tTiers describe the evidence found, not a probability of correctness.\n"
            << "run_id\t" << bfr::detail::escape(r.run_id) << '\n'
            << "created_utc\t" << r.created_utc << '\n'
            << "options\t" << bfr::detail::escape(r.options) << '\n';
        for (const RecordRow& row : r.rows) {
            out << "row\t" << row.tier << '\t' << row.kind << '\t' << row.source << '\t' << row.generation << '\t'
                << row.inode << '\t' << row.size << '\t' << row.data_state << '\t' << row.bytes_readable << '\t'
                << bfr::detail::escape(row.output) << '\t' << bfr::detail::escape(row.path) << '\t'
                << bfr::detail::escape(row.notes) << '\t' << row.mtime << '\t' << row.ctime << '\n';
        }
        out.flush();
        if (!out) {
            *error = "write failed for " + tmp;
            return false;
        }
    }
    std::error_code ec;
    fs::rename(tmp, path, ec);
    if (ec) {
        fs::remove(path, ec);
        fs::rename(tmp, path, ec);
        if (ec) {
            *error = "cannot move " + tmp + " into place: " + ec.message();
            return false;
        }
    }
    return true;
}

bool load_record(const std::string& path, RecoveryRecord* out, std::string* error) {
    std::ifstream in(path, std::ios::binary);
    if (!in) {
        *error = "cannot read " + path;
        return false;
    }
    RecoveryRecord r;
    std::string line;
    if (!std::getline(in, line) || line.rfind("bfr-recovery\t", 0) != 0) {
        *error = path + " is not a recovery record";
        return false;
    }
    if (line != "bfr-recovery\t1" && line != "bfr-recovery\t2") {
        *error = "unsupported recovery record version";
        return false;
    }
    while (std::getline(in, line)) {
        if (line.empty()) continue;
        const std::vector<std::string> f = split_tabs(line);
        if (f[0] == "note") continue;
        if (f[0] == "run_id" && f.size() == 2) {
            if (!bfr::detail::unescape(f[1], &r.run_id)) { *error = "bad run_id"; return false; }
        } else if (f[0] == "created_utc" && f.size() == 2) {
            r.created_utc = f[1];
        } else if (f[0] == "options" && f.size() == 2) {
            if (!bfr::detail::unescape(f[1], &r.options)) { *error = "bad options"; return false; }
        } else if (f[0] == "row" && (f.size() == 12 || f.size() == 14)) {
            RecordRow row;
            row.tier = f[1];
            row.kind = f[2];
            row.source = f[3];
            Tier t;
            if (!parse_tier(row.tier, &t) || !parse_u64(f[4], &row.generation) || !parse_u64(f[5], &row.inode) ||
                !parse_u64(f[6], &row.size) || !parse_u64(f[8], &row.bytes_readable) ||
                !bfr::detail::unescape(f[9], &row.output) || !bfr::detail::unescape(f[10], &row.path) ||
                !bfr::detail::unescape(f[11], &row.notes)) {
                *error = "malformed row in " + path;
                return false;
            }
            row.data_state = f[7];
            if (f.size() == 14 && (!parse_u64(f[12], &row.mtime) || !parse_u64(f[13], &row.ctime))) {
                *error = "malformed row times in " + path;
                return false;
            }
            r.rows.push_back(std::move(row));
        } else {
            *error = "unrecognised line in " + path;
            return false;
        }
    }
    *out = std::move(r);
    return true;
}

std::string output_relative_path(const Candidate& c) {
    std::string out;
    std::string component;
    auto flush = [&]() {
        while (!component.empty() && (component.back() == '.' || component.back() == ' ')) component.pop_back();
        if (component.empty()) component = "_";
        if (!out.empty()) out += '/';
        out += component;
        component.clear();
    };
    for (char ch : c.path) {
        if (ch == '/') {
            flush();
            continue;
        }
        const unsigned char u = static_cast<unsigned char>(ch);
        if (u < 0x20 || u == 0x7f || ch == '<' || ch == '>' || ch == ':' || ch == '"' || ch == '\\' ||
            ch == '|' || ch == '?' || ch == '*') {
            component += '_';
        } else {
            component += ch;
        }
    }
    flush();
    return out;
}

}  // namespace bfr::recover
