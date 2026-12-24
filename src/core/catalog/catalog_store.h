#pragma once

#include <string>

struct sqlite3;

namespace bfr::catalog {

// Owns one SQLite connection to the run's catalog database. The connection is
// opened with foreign keys on and WAL journaling, and the schema from
// schema.sql is applied on open. The catalog records conclusions; the evidence
// stays in the block index and the manifest.
class Store {
  public:
    Store() = default;
    ~Store();
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;

    bool open(const std::string& path, std::string* error);
    bool is_open() const { return db_ != nullptr; }
    void close();

    // Runs one or more statements that return no rows.
    bool exec(const std::string& sql, std::string* error);

    sqlite3* handle() const { return db_; }

  private:
    sqlite3* db_ = nullptr;
};

// RAII transaction: rolls back unless commit() succeeded.
class Transaction {
  public:
    explicit Transaction(Store& store);
    ~Transaction();
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;

    bool commit(std::string* error);

  private:
    Store& store_;
    bool active_ = false;
};

}  // namespace bfr::catalog
