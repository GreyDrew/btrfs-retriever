#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "core/catalog/catalog_store.h"

namespace bfr::catalog {

struct RootRow {
    std::int64_t run_id = 0;
    std::uint64_t root_id = 0;
    std::uint64_t generation = 0;
    std::uint64_t block_offset = 0;
    std::uint64_t block_logical = 0;
    std::string source;  // primary | backup | found
    std::string state;   // current | conflict | orphan | drop_in_progress | unresolved
    std::string created_utc;
};

struct FileRow {
    std::int64_t root_row = 0;  // roots.id
    std::string path;
    std::uint64_t size = 0;
    std::uint32_t mode = 0;
    std::uint32_t uid = 0;
    std::uint32_t gid = 0;
    bool missing = false;  // the directory entry exists but its inode item does not
};

struct ConflictRow {
    std::int64_t run_id = 0;
    std::string kind;
    std::string path;
    std::string detail;
    std::string created_utc;
};

struct RunSummary {
    std::int64_t id = 0;
    std::string image_path;
    std::uint64_t image_size = 0;
    std::string started_utc;
    std::string finished_utc;
    std::string status;
    std::string notes;
};

// Typed access to the catalog tables. Every insert checks its result; nothing is
// silently dropped.
class Repo {
  public:
    explicit Repo(Store& store) : store_(store) {}

    bool begin_run(const std::string& image_path, std::uint64_t image_size,
                   const std::string& started_utc, std::int64_t* run_id, std::string* error);
    bool finish_run(std::int64_t run_id, const std::string& status, const std::string& finished_utc,
                    const std::string& notes, std::string* error);
    bool insert_root(const RootRow& row, std::int64_t* row_id, std::string* error);
    bool insert_file(const FileRow& row, std::string* error);
    // Same statement, prepared once and reused for every row. Preferred for a
    // whole scan: per-row preparation inside a transaction is the dominant cost.
    bool insert_files(const std::vector<FileRow>& rows, std::string* error);
    bool insert_conflict(const ConflictRow& row, std::string* error);
    bool insert_conflicts(const std::vector<ConflictRow>& rows, std::string* error);

    bool list_runs(std::vector<RunSummary>* out, std::string* error);
    bool count(const std::string& table, std::int64_t run_id, std::uint64_t* out, std::string* error);

  private:
    Store& store_;
};

}  // namespace bfr::catalog
