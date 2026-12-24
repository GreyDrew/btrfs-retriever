#include <bfr/manifest.hpp>

#include "lib/escape.hpp"

#include <cstdint>
#include <cstdio>
#include <fstream>
#include <string_view>
#include <utility>

namespace bfr {
namespace {

using detail::escape;
using detail::unescape;

bool split_first(std::string_view line, char delimiter, std::string_view* key,
                 std::string_view* value) {
  const std::size_t pos = line.find(delimiter);
  if (pos == std::string_view::npos) return false;
  *key = line.substr(0, pos);
  *value = line.substr(pos + 1);
  return true;
}

bool is_blank(std::string_view line) {
  return line.find_first_not_of(" \t\r\n") == std::string_view::npos;
}

bool parse_uint(std::string_view text, std::uint64_t* out) {
  if (text.empty()) return false;
  std::uint64_t value = 0;
  for (char c : text) {
    if (c < '0' || c > '9') return false;
    const std::uint64_t digit = static_cast<std::uint64_t>(c - '0');
    if (value > (UINT64_MAX - digit) / 10) return false;  // would overflow
    value = value * 10 + digit;
  }
  *out = value;
  return true;
}

bool split_evidence(std::string_view field, std::vector<std::uint64_t>* out) {
  if (field.empty()) return true;
  std::size_t start = 0;
  while (true) {
    const std::size_t comma = field.find(',', start);
    const std::string_view piece =
        field.substr(start, comma == std::string_view::npos ? std::string_view::npos
                                                            : comma - start);
    std::uint64_t id = 0;
    if (!parse_uint(piece, &id)) return false;
    out->push_back(id);
    if (comma == std::string_view::npos) break;
    start = comma + 1;
  }
  return true;
}

std::string join_evidence(const std::vector<std::uint64_t>& evidence) {
  std::string out;
  for (std::size_t i = 0; i < evidence.size(); ++i) {
    if (i != 0) out += ',';
    out += std::to_string(evidence[i]);
  }
  return out;
}

}  // namespace

Entry* Manifest::find(const std::string& relative_path) {
  const auto it = entries.find(relative_path);
  return it == entries.end() ? nullptr : &it->second;
}

const Entry* Manifest::find(const std::string& relative_path) const {
  const auto it = entries.find(relative_path);
  return it == entries.end() ? nullptr : &it->second;
}

bool Manifest::record_status(const std::string& relative_path, Status observed,
                             std::uint64_t evidence_id) {
  if (relative_path.empty() || evidence_id == 0) return false;

  auto it = entries.find(relative_path);
  if (it == entries.end()) {
    Entry entry;
    entry.relative_path = relative_path;
    entry.status = observed;
    entry.evidence.push_back(evidence_id);
    entries.emplace(relative_path, std::move(entry));
    return true;
  }

  if (!allows_promotion(it->second.status, observed)) return false;
  it->second.status = observed;
  it->second.evidence.push_back(evidence_id);
  return true;
}

bool save_manifest(const Manifest& manifest, const std::string& path,
                   std::string* error) {
  std::string scratch;
  if (error == nullptr) error = &scratch;

  const std::string temporary = path + ".tmp";
  std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
  if (!out) {
    *error = "cannot open " + temporary + " for writing";
    return false;
  }

  out << "bfr-manifest " << manifest.format_version << "\n";
  out << "tool_version " << escape(manifest.tool_version) << "\n";
  out << "run_id " << escape(manifest.run_id) << "\n";
  out << "created_utc " << escape(manifest.created_utc) << "\n";
  out << "index_revision " << escape(manifest.index_revision) << "\n";
  out << "phase " << escape(manifest.phase) << "\n";
  out << "source_path " << escape(manifest.source.path) << "\n";
  out << "source_size " << manifest.source.size << "\n";
  out << "source_sha256 " << escape(manifest.source.sha256) << "\n";
  out << "source_fingerprint " << escape(manifest.source.fingerprint) << "\n";
  out << "source_container " << escape(manifest.source.container) << "\n";
  out << "source_offset " << manifest.source.offset << "\n";
  out << "source_length " << manifest.source.length << "\n";
  if (!manifest.source.vdi_parent.empty()) out << "source_vdi_parent " << escape(manifest.source.vdi_parent) << "\n";
  if (manifest.source.vdi_layer != 0) out << "source_vdi_layer " << manifest.source.vdi_layer << "\n";
  out << "---\n";

  for (const auto& [relative_path, entry] : manifest.entries) {
    out << escape(relative_path) << '\t' << to_string(entry.status) << '\t' << entry.size
        << '\t' << join_evidence(entry.evidence) << '\t'
        << (entry.conflict_with_existing_output ? 1 : 0) << '\n';
  }

  out.flush();
  if (!out) {
    *error = "failed while writing " + temporary;
    std::remove(temporary.c_str());
    return false;
  }
  out.close();

  std::error_code publish_error;
  if (!detail::publish_replacing(temporary, path, &publish_error)) {
    *error = "failed to replace " + path + ": " + publish_error.message();
    std::remove(temporary.c_str());
    return false;
  }
  return true;
}

bool load_manifest(const std::string& path, Manifest* out, std::string* error) {
  std::string scratch;
  if (error == nullptr) error = &scratch;
  if (out == nullptr) {
    *error = "no destination manifest";
    return false;
  }

  std::ifstream in(path, std::ios::binary);
  if (!in) {
    *error = "cannot open " + path;
    return false;
  }

  Manifest manifest;
  std::string line;
  bool in_entries = false;
  std::size_t line_number = 0;

  auto fail = [&](const std::string& what) {
    *error = path + ":" + std::to_string(line_number) + ": " + what;
    return false;
  };

  while (std::getline(in, line)) {
    ++line_number;
    if (!line.empty() && line.back() == '\r' && !in_entries) line.pop_back();
    if (is_blank(line)) continue;

    if (!in_entries) {
      if (line == "---") {
        in_entries = true;
        continue;
      }
      std::string_view key;
      std::string_view raw_value;
      if (!split_first(line, ' ', &key, &raw_value)) return fail("expected 'key value'");
      std::string value;
      if (!unescape(raw_value, &value)) return fail("bad escape sequence");

      if (key == "bfr-manifest") {
        std::uint64_t version = 0;
        if (!parse_uint(value, &version)) return fail("bad format version");
        manifest.format_version = static_cast<int>(version);
      } else if (key == "tool_version") {
        manifest.tool_version = value;
      } else if (key == "run_id") {
        manifest.run_id = value;
      } else if (key == "created_utc") {
        manifest.created_utc = value;
      } else if (key == "index_revision") {
        manifest.index_revision = value;
      } else if (key == "phase") {
        manifest.phase = value;
      } else if (key == "source_path") {
        manifest.source.path = value;
      } else if (key == "source_size") {
        if (!parse_uint(value, &manifest.source.size)) return fail("bad source_size");
      } else if (key == "source_sha256") {
        manifest.source.sha256 = value;
      } else if (key == "source_fingerprint") {
        manifest.source.fingerprint = value;
      } else if (key == "source_container") {
        manifest.source.container = value.empty() ? "raw" : value;
      } else if (key == "source_offset") {
        if (!parse_uint(value, &manifest.source.offset)) return fail("bad source_offset");
      } else if (key == "source_length") {
        if (!parse_uint(value, &manifest.source.length)) return fail("bad source_length");
      } else if (key == "source_vdi_parent") {
        manifest.source.vdi_parent = value;
      } else if (key == "source_vdi_layer") {
        std::uint64_t layer = 0;
        if (!parse_uint(value, &layer) || layer > 64) return fail("bad source_vdi_layer");
        manifest.source.vdi_layer = static_cast<unsigned>(layer);
      } else {
        return fail("unknown header '" + std::string(key) + "'");
      }
      continue;
    }

    // Entry line. Paths are escaped, so the first four tabs are always field
    // separators and leading or trailing spaces in a name are preserved.
    std::string_view view(line);
    std::size_t tabs[4];
    std::size_t from = 0;
    for (std::size_t& tab : tabs) {
      tab = view.find('\t', from);
      if (tab == std::string_view::npos) return fail("malformed entry line");
      from = tab + 1;
    }
    if (view.find('\t', from) != std::string_view::npos) return fail("malformed entry line");

    std::string relative_path;
    if (!unescape(view.substr(0, tabs[0]), &relative_path)) return fail("bad escape sequence");
    if (relative_path.empty()) return fail("empty relative path");

    Status status = Status::kUnknown;
    if (!parse_status(std::string(view.substr(tabs[0] + 1, tabs[1] - tabs[0] - 1)), &status)) {
      return fail("unknown status");
    }

    std::uint64_t size = 0;
    if (!parse_uint(view.substr(tabs[1] + 1, tabs[2] - tabs[1] - 1), &size)) {
      return fail("bad entry size");
    }

    std::vector<std::uint64_t> evidence;
    if (!split_evidence(view.substr(tabs[2] + 1, tabs[3] - tabs[2] - 1), &evidence)) {
      return fail("bad evidence list");
    }

    const std::string_view conflict_text = view.substr(tabs[3] + 1);
    if (conflict_text != "0" && conflict_text != "1") return fail("bad conflict flag");

    Entry entry;
    entry.relative_path = relative_path;
    entry.status = status;
    entry.size = size;
    entry.evidence = std::move(evidence);
    entry.conflict_with_existing_output = conflict_text == "1";

    if (!manifest.entries.emplace(relative_path, std::move(entry)).second) {
      return fail("duplicate relative path");
    }
  }

  if (!in_entries) {
    *error = path + ": missing entry separator";
    return false;
  }
  if (manifest.format_version != 1) {
    *error = path + ": unsupported manifest version " +
             std::to_string(manifest.format_version);
    return false;
  }

  *out = std::move(manifest);
  return true;
}

}  // namespace bfr
