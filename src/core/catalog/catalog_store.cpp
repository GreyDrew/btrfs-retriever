#include "core/catalog/catalog_store.h"

#include <sqlite3.h>

#include "generated/schema_embed.h"

namespace bfr::catalog {

Store::~Store() { close(); }

void Store::close() {
    if (db_ != nullptr) sqlite3_close(db_);
    db_ = nullptr;
}

bool Store::exec(const std::string& sql, std::string* error) {
    if (db_ == nullptr) {
        if (error) *error = "catalog is not open";
        return false;
    }
    char* message = nullptr;
    if (sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &message) != SQLITE_OK) {
        if (error) *error = message != nullptr ? message : "sqlite error";
        sqlite3_free(message);
        return false;
    }
    return true;
}

bool Store::open(const std::string& path, std::string* error) {
    close();
    if (sqlite3_open_v2(path.c_str(), &db_, SQLITE_OPEN_READWRITE | SQLITE_OPEN_CREATE, nullptr) !=
        SQLITE_OK) {
        if (error) *error = std::string("cannot open catalog: ") + (db_ ? sqlite3_errmsg(db_) : "out of memory");
        close();
        return false;
    }
    sqlite3_busy_timeout(db_, 5000);
    if (!exec("PRAGMA foreign_keys = ON;", error) || !exec("PRAGMA journal_mode = WAL;", error) ||
        !exec(schema_embed::kSchemaSql, error)) {
        close();
        return false;
    }
    return true;
}

Transaction::Transaction(Store& store) : store_(store) {
    active_ = store_.exec("BEGIN IMMEDIATE;", nullptr);
}

Transaction::~Transaction() {
    if (active_) store_.exec("ROLLBACK;", nullptr);
}

bool Transaction::commit(std::string* error) {
    if (!active_) {
        if (error) *error = "transaction did not start";
        return false;
    }
    if (!store_.exec("COMMIT;", error)) return false;
    active_ = false;
    return true;
}

}  // namespace bfr::catalog
