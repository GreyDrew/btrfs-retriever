#pragma once

#include <bfr/status.hpp>

#include <cstdint>
#include <map>
#include <string>
#include <vector>

namespace bfr {

// One record in the run's index. Records are never rewritten: a re-scan or a
// re-verification appends a new record that cites the revision it builds on.
struct IndexRecord {
  std::string revision;          // chain id for this record, set by Index::append
  std::string parent_revision;   // empty for the first record, set by Index::append
  std::string created_utc;
  std::string source_sha256;
  std::string note;              // one line; newlines are flattened on append
  std::map<std::string, Status> statuses;
};

// Append-only log: one file per revision, named by the revision id, in a
// directory. The revision id is a SHA-256 over the record and its parent id, so
// reordering, editing or dropping a record breaks the chain. load() checks every
// id and the whole chain, and returns the records in chain order (oldest first),
// not in file-name order.
class Index {
 public:
  explicit Index(std::string directory);

  // A missing directory is an empty index. Fails on an unreadable, edited,
  // forked or broken chain.
  bool load(std::string* error);

  // Appends a record after the current latest one and fills in its revision and
  // parent. The record file is written aside and renamed into place.
  bool append(const IndexRecord& record, std::string* error);

  bool latest(IndexRecord* out, std::string* error) const;

  std::size_t size() const { return records_.size(); }
  const std::vector<IndexRecord>& records() const { return records_; }

 private:
  std::string directory_;
  std::vector<IndexRecord> records_;
};

}  // namespace bfr
