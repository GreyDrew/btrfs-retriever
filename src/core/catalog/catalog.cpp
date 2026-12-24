#include "core/catalog/catalog.h"

#include <sqlite3.h>

#include <memory>

namespace bfr::catalog {
namespace {

struct StmtDeleter {
    void operator()(sqlite3_stmt* s) const { sqlite3_finalize(s); }
};
using Stmt = std::unique_ptr<sqlite3_stmt, StmtDeleter>;

Stmt prepare(Store& store, const char* sql, std::string* error) {
    sqlite3_stmt* raw = nullptr;
    if (sqlite3_prepare_v2(store.handle(), sql, -1, &raw, nullptr) != SQLITE_OK) {
        if (error) *error = sqlite3_errmsg(store.handle());
        return nullptr;
    }
    return Stmt(raw);
}

void text(sqlite3_stmt* s, int i, const std::string& v) {
    sqlite3_bind_text(s, i, v.c_str(), static_cast<int>(v.size()), SQLITE_TRANSIENT);
}

bool done(Store& store, sqlite3_stmt* s, std::string* error) {
    if (sqlite3_step(s) != SQLITE_DONE) {
        if (error) *error = sqlite3_errmsg(store.handle());
        return false;
    }
    return true;
}

std::string column_text(sqlite3_stmt* s, int i) {
    const unsigned char* t = sqlite3_column_text(s, i);
    return t != nullptr ? reinterpret_cast<const char*>(t) : std::string();
}

}  // namespace

bool Repo::begin_run(const std::string& image_path, std::uint64_t image_size,
                     const std::string& started_utc, std::int64_t* run_id, std::string* error) {
    Stmt s = prepare(store_, "INSERT INTO runs(image_path, image_size, started_utc) VALUES(?,?,?);", error);
    if (!s) return false;
    text(s.get(), 1, image_path);
    sqlite3_bind_int64(s.get(), 2, static_cast<sqlite3_int64>(image_size));
    text(s.get(), 3, started_utc);
    if (!done(store_, s.get(), error)) return false;
    *run_id = sqlite3_last_insert_rowid(store_.handle());
    return true;
}

bool Repo::finish_run(std::int64_t run_id, const std::string& status, const std::string& finished_utc,
                      const std::string& notes, std::string* error) {
    Stmt s = prepare(store_, "UPDATE runs SET status=?, finished_utc=?, notes=? WHERE id=?;", error);
    if (!s) return false;
    text(s.get(), 1, status);
    text(s.get(), 2, finished_utc);
    text(s.get(), 3, notes);
    sqlite3_bind_int64(s.get(), 4, run_id);
    if (!done(store_, s.get(), error)) return false;
    if (sqlite3_changes(store_.handle()) != 1) {
        if (error) *error = "no such run";
        return false;
    }
    return true;
}

bool Repo::insert_root(const RootRow& r, std::int64_t* row_id, std::string* error) {
    Stmt s = prepare(store_,
                     "INSERT INTO roots(run_id, root_id, generation, block_offset, block_logical, "
                     "source, state, created_utc) VALUES(?,?,?,?,?,?,?,?);",
                     error);
    if (!s) return false;
    sqlite3_bind_int64(s.get(), 1, r.run_id);
    sqlite3_bind_int64(s.get(), 2, static_cast<sqlite3_int64>(r.root_id));
    sqlite3_bind_int64(s.get(), 3, static_cast<sqlite3_int64>(r.generation));
    sqlite3_bind_int64(s.get(), 4, static_cast<sqlite3_int64>(r.block_offset));
    sqlite3_bind_int64(s.get(), 5, static_cast<sqlite3_int64>(r.block_logical));
    text(s.get(), 6, r.source);
    text(s.get(), 7, r.state);
    text(s.get(), 8, r.created_utc);
    if (!done(store_, s.get(), error)) return false;
    if (row_id != nullptr) *row_id = sqlite3_last_insert_rowid(store_.handle());
    return true;
}

bool Repo::insert_file(const FileRow& r, std::string* error) {
    Stmt s = prepare(store_,
                     "INSERT INTO files(root_id, path, size, mode, uid, gid, missing) VALUES(?,?,?,?,?,?,?);",
                     error);
    if (!s) return false;
    sqlite3_bind_int64(s.get(), 1, r.root_row);
    text(s.get(), 2, r.path);
    sqlite3_bind_int64(s.get(), 3, static_cast<sqlite3_int64>(r.size));
    sqlite3_bind_int64(s.get(), 4, r.mode);
    sqlite3_bind_int64(s.get(), 5, r.uid);
    sqlite3_bind_int64(s.get(), 6, r.gid);
    sqlite3_bind_int(s.get(), 7, r.missing ? 1 : 0);
    return done(store_, s.get(), error);
}

bool Repo::insert_files(const std::vector<FileRow>& rows, std::string* error) {
    if (rows.empty()) return true;
    Stmt s = prepare(store_,
                     "INSERT INTO files(root_id, path, size, mode, uid, gid, missing) VALUES(?,?,?,?,?,?,?);",
                     error);
    if (!s) return false;
    for (const FileRow& r : rows) {
        sqlite3_bind_int64(s.get(), 1, r.root_row);
        text(s.get(), 2, r.path);
        sqlite3_bind_int64(s.get(), 3, static_cast<sqlite3_int64>(r.size));
        sqlite3_bind_int64(s.get(), 4, r.mode);
        sqlite3_bind_int64(s.get(), 5, r.uid);
        sqlite3_bind_int64(s.get(), 6, r.gid);
        sqlite3_bind_int(s.get(), 7, r.missing ? 1 : 0);
        if (!done(store_, s.get(), error)) return false;
        sqlite3_reset(s.get());
        sqlite3_clear_bindings(s.get());
    }
    return true;
}

bool Repo::insert_conflict(const ConflictRow& r, std::string* error) {
    Stmt s = prepare(store_,
                     "INSERT INTO conflicts(run_id, kind, path, detail, created_utc) VALUES(?,?,?,?,?);",
                     error);
    if (!s) return false;
    sqlite3_bind_int64(s.get(), 1, r.run_id);
    text(s.get(), 2, r.kind);
    text(s.get(), 3, r.path);
    text(s.get(), 4, r.detail);
    text(s.get(), 5, r.created_utc);
    return done(store_, s.get(), error);
}

bool Repo::insert_conflicts(const std::vector<ConflictRow>& rows, std::string* error) {
    if (rows.empty()) return true;
    Stmt s = prepare(store_,
                     "INSERT INTO conflicts(run_id, kind, path, detail, created_utc) VALUES(?,?,?,?,?);",
                     error);
    if (!s) return false;
    for (const ConflictRow& r : rows) {
        sqlite3_bind_int64(s.get(), 1, r.run_id);
        text(s.get(), 2, r.kind);
        text(s.get(), 3, r.path);
        text(s.get(), 4, r.detail);
        text(s.get(), 5, r.created_utc);
        if (!done(store_, s.get(), error)) return false;
        sqlite3_reset(s.get());
        sqlite3_clear_bindings(s.get());
    }
    return true;
}

bool Repo::list_runs(std::vector<RunSummary>* out, std::string* error) {
    out->clear();
    Stmt s = prepare(store_,
                     "SELECT id, image_path, image_size, started_utc, finished_utc, status, notes "
                     "FROM runs ORDER BY id;",
                     error);
    if (!s) return false;
    int rc;
    while ((rc = sqlite3_step(s.get())) == SQLITE_ROW) {
        RunSummary r;
        r.id = sqlite3_column_int64(s.get(), 0);
        r.image_path = column_text(s.get(), 1);
        r.image_size = static_cast<std::uint64_t>(sqlite3_column_int64(s.get(), 2));
        r.started_utc = column_text(s.get(), 3);
        r.finished_utc = column_text(s.get(), 4);
        r.status = column_text(s.get(), 5);
        r.notes = column_text(s.get(), 6);
        out->push_back(std::move(r));
    }
    if (rc != SQLITE_DONE) {
        if (error) *error = sqlite3_errmsg(store_.handle());
        return false;
    }
    return true;
}

bool Repo::count(const std::string& table, std::int64_t run_id, std::uint64_t* out, std::string* error) {
    // Table names cannot be bound, so only fixed names are accepted.
    const char* sql = nullptr;
    if (table == "roots") sql = "SELECT COUNT(*) FROM roots WHERE run_id=?;";
    else if (table == "conflicts") sql = "SELECT COUNT(*) FROM conflicts WHERE run_id=?;";
    else if (table == "files")
        sql = "SELECT COUNT(*) FROM files WHERE root_id IN (SELECT id FROM roots WHERE run_id=?);";
    else {
        if (error) *error = "unknown table";
        return false;
    }
    Stmt s = prepare(store_, sql, error);
    if (!s) return false;
    sqlite3_bind_int64(s.get(), 1, run_id);
    if (sqlite3_step(s.get()) != SQLITE_ROW) {
        if (error) *error = sqlite3_errmsg(store_.handle());
        return false;
    }
    *out = static_cast<std::uint64_t>(sqlite3_column_int64(s.get(), 0));
    return true;
}

}  // namespace bfr::catalog
