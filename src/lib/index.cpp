#include <bfr/index.hpp>

#include <bfr/digest.hpp>

#include "lib/escape.hpp"

#include <algorithm>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <map>
#include <sstream>
#include <system_error>
#include <utility>
#include <vector>

namespace bfr {
namespace {

constexpr char kRecordExtension[] = ".rec";
constexpr std::size_t kRevisionLength = 32;  // hex characters kept from the SHA-256

std::string flatten(std::string text) {
  std::replace(text.begin(), text.end(), '\n', ' ');
  std::replace(text.begin(), text.end(), '\r', ' ');
  return text;
}

// Everything that identifies one record except its own id. The parent id is
// included, so the chain cannot be permuted without changing every later id.
std::string canonical(const IndexRecord& record) {
  std::string text = record.parent_revision + "\n" + record.created_utc + "\n" +
                     record.source_sha256 + "\n" + record.note + "\n";
  for (const auto& [relative_path, status] : record.statuses) {
    text += detail::escape(relative_path) + "\t" + to_string(status) + "\n";
  }
  return text;
}

std::string revision_of(const IndexRecord& record) {
  return sha256_hex(canonical(record)).substr(0, kRevisionLength);
}

bool read_text(const std::filesystem::path& file, std::string* out, std::string* error) {
  std::ifstream in(file, std::ios::binary);
  if (!in) {
    *error = "cannot read " + file.string();
    return false;
  }
  std::ostringstream buffer;
  buffer << in.rdbuf();
  if (!in.good() && !in.eof()) {
    *error = "failed reading " + file.string();
    return false;
  }
  *out = buffer.str();
  return true;
}

bool parse_record(const std::string& file_name, const std::string& text, IndexRecord* out,
                  std::string* error) {
  std::istringstream in(text);
  std::string line;
  auto next = [&](std::string* target) -> bool {
    if (!std::getline(in, *target)) {
      *error = file_name + ": truncated index record";
      return false;
    }
    return true;
  };

  if (!next(&out->revision) || !next(&out->parent_revision) || !next(&out->created_utc) ||
      !next(&out->source_sha256) || !next(&out->note)) {
    return false;
  }

  out->statuses.clear();
  while (std::getline(in, line)) {
    if (line.empty()) continue;
    const std::size_t tab = line.rfind('\t');
    if (tab == std::string::npos) {
      *error = file_name + ": malformed status line";
      return false;
    }
    Status status = Status::kUnknown;
    if (!parse_status(line.substr(tab + 1), &status)) {
      *error = file_name + ": unknown status in index record";
      return false;
    }
    std::string path;
    if (!detail::unescape(line.substr(0, tab), &path)) {
      *error = file_name + ": bad escape in index record";
      return false;
    }
    out->statuses[path] = status;
  }
  return true;
}

}  // namespace

Index::Index(std::string directory) : directory_(std::move(directory)) {}

bool Index::load(std::string* error) {
  std::string scratch;
  if (error == nullptr) error = &scratch;
  records_.clear();

  std::error_code ec;
  if (!std::filesystem::exists(directory_, ec)) return true;  // missing means empty
  if (!std::filesystem::is_directory(directory_, ec)) {
    *error = directory_ + " exists but is not a directory";
    return false;
  }

  std::vector<IndexRecord> parsed;
  for (std::filesystem::directory_iterator it(directory_, ec), end; !ec && it != end;
       it.increment(ec)) {
    std::error_code file_ec;
    if (!it->is_regular_file(file_ec) || it->path().extension() != kRecordExtension) continue;

    std::string text;
    if (!read_text(it->path(), &text, error)) return false;
    IndexRecord record;
    if (!parse_record(it->path().filename().string(), text, &record, error)) return false;

    if (record.revision != it->path().stem().string()) {
      *error = it->path().filename().string() + ": file name does not match the record's revision";
      return false;
    }
    if (revision_of(record) != record.revision) {
      *error = it->path().filename().string() + ": record content does not match its revision id";
      return false;
    }
    parsed.push_back(std::move(record));
  }
  if (ec) {
    *error = "failed listing " + directory_ + ": " + ec.message();
    return false;
  }
  if (parsed.empty()) return true;

  // Put the records in chain order. Exactly one record has no parent, and each
  // revision has at most one child.
  std::map<std::string, std::size_t> by_parent;
  std::map<std::string, std::size_t> by_revision;
  for (std::size_t i = 0; i < parsed.size(); ++i) {
    by_revision[parsed[i].revision] = i;
    if (!by_parent.emplace(parsed[i].parent_revision, i).second) {
      *error = "index forks: more than one record follows '" +
               (parsed[i].parent_revision.empty() ? std::string("(start)")
                                                  : parsed[i].parent_revision) + "'";
      return false;
    }
  }
  const auto root = by_parent.find("");
  if (root == by_parent.end()) {
    *error = "index has no first record";
    return false;
  }

  std::vector<IndexRecord> ordered;
  ordered.reserve(parsed.size());
  std::size_t cursor = root->second;
  while (ordered.size() <= parsed.size()) {   // bounded: a cycle must end the walk, not grow it
    ordered.push_back(parsed[cursor]);
    const auto child = by_parent.find(parsed[cursor].revision);
    if (child == by_parent.end()) break;
    cursor = child->second;
  }
  if (ordered.size() != parsed.size()) {
    *error = "index chain is broken: " + std::to_string(parsed.size() - ordered.size()) +
             " record(s) are not reachable from the first record";
    return false;
  }

  records_ = std::move(ordered);
  return true;
}

bool Index::append(const IndexRecord& record, std::string* error) {
  std::string scratch;
  if (error == nullptr) error = &scratch;

  if (!load(error)) return false;  // never extend a chain that does not verify

  std::error_code ec;
  std::filesystem::create_directories(directory_, ec);
  if (ec) {
    *error = "cannot create index directory " + directory_ + ": " + ec.message();
    return false;
  }

  IndexRecord next = record;
  next.parent_revision = records_.empty() ? std::string() : records_.back().revision;
  next.note = flatten(next.note);
  next.created_utc = flatten(next.created_utc);
  next.revision = revision_of(next);

  const std::filesystem::path file =
      std::filesystem::path(directory_) / (next.revision + kRecordExtension);
  if (std::filesystem::exists(file, ec)) {
    *error = "revision " + next.revision + " already exists";
    return false;
  }

  const std::filesystem::path temporary = file.string() + ".tmp";
  {
    std::ofstream out(temporary, std::ios::binary | std::ios::trunc);
    if (!out) {
      *error = "cannot open " + temporary.string() + " for writing";
      return false;
    }
    out << next.revision << "\n" << next.parent_revision << "\n" << next.created_utc << "\n"
        << next.source_sha256 << "\n" << next.note << "\n";
    for (const auto& [relative_path, status] : next.statuses) {
      out << detail::escape(relative_path) << '\t' << to_string(status) << '\n';
    }
    out.flush();
    if (!out) {
      *error = "failed writing " + temporary.string();
      std::remove(temporary.string().c_str());
      return false;
    }
  }
  if (!detail::publish_replacing(temporary, file, &ec)) {
    *error = "cannot publish " + file.string() + ": " + ec.message();
    std::remove(temporary.string().c_str());
    return false;
  }

  records_.push_back(std::move(next));
  return true;
}

bool Index::latest(IndexRecord* out, std::string* error) const {
  if (out == nullptr) return false;
  if (records_.empty()) {
    if (error != nullptr) *error = "index is empty";
    return false;
  }
  *out = records_.back();
  return true;
}

}  // namespace bfr
