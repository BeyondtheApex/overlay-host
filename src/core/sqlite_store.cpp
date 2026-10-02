#include <overlay/sqlite_store.h>

#include <sqlite3.h>

namespace overlay {

SqliteStore::~SqliteStore() { close(); }

void SqliteStore::close() {
    if (db_) sqlite3_close(db_);
    db_ = nullptr;
}

bool SqliteStore::open(const std::filesystem::path& path, std::string* error) {
    close();
    if (path.empty()) { if (error) *error = "SQLite path is empty"; return false; }
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    if (ec) { if (error) *error = ec.message(); return false; }
#if defined(_WIN32)
    const int result = sqlite3_open16(path.c_str(), &db_);
#else
    const int result = sqlite3_open(path.string().c_str(), &db_);
#endif
    if (result != SQLITE_OK) { if (error) *error = this->error(); close(); return false; }
    sqlite3_busy_timeout(db_, 5000);
    if (!exec("PRAGMA journal_mode=WAL; PRAGMA foreign_keys=ON; PRAGMA synchronous=NORMAL;", error)) {
        close(); return false;
    }
    sqlite3_stmt* version_stmt = nullptr;
    if (sqlite3_prepare_v2(db_, "PRAGMA user_version", -1, &version_stmt, nullptr) != SQLITE_OK) {
        if (error) *error = this->error(); close(); return false;
    }
    const int version = sqlite3_step(version_stmt) == SQLITE_ROW ? sqlite3_column_int(version_stmt, 0) : -1;
    sqlite3_finalize(version_stmt);
    if (version < 0 || version > 2) { if (error) *error = "unsupported browser database schema version"; close(); return false; }
    if (!exec("CREATE TABLE IF NOT EXISTS app_state (key TEXT PRIMARY KEY, value INTEGER NOT NULL);"
             "CREATE TABLE IF NOT EXISTS workspaces (id INTEGER PRIMARY KEY, name TEXT NOT NULL, sort_order INTEGER NOT NULL, active_tab INTEGER NOT NULL DEFAULT 0);"
             "CREATE TABLE IF NOT EXISTS tabs (id INTEGER PRIMARY KEY, workspace INTEGER NOT NULL REFERENCES workspaces(id) ON DELETE CASCADE, url TEXT NOT NULL, title TEXT NOT NULL, sort_order INTEGER NOT NULL, pinned INTEGER NOT NULL DEFAULT 0, archived INTEGER NOT NULL DEFAULT 0, last_used INTEGER NOT NULL DEFAULT 0, transform BLOB NOT NULL);"
             "CREATE INDEX IF NOT EXISTS tabs_workspace_order ON tabs(workspace, archived, sort_order);"
             "CREATE INDEX IF NOT EXISTS tabs_archive_time ON tabs(archived, last_used DESC, id DESC);"
             "CREATE TABLE IF NOT EXISTS history (id INTEGER PRIMARY KEY, url TEXT NOT NULL, title TEXT NOT NULL, visited_at INTEGER NOT NULL);"
             "CREATE INDEX IF NOT EXISTS history_time ON history(visited_at DESC, id DESC);"
             "CREATE INDEX IF NOT EXISTS history_url ON history(url);"
             "CREATE TABLE IF NOT EXISTS downloads (record_id INTEGER PRIMARY KEY, cef_id INTEGER NOT NULL, page INTEGER NOT NULL, url TEXT NOT NULL, path TEXT NOT NULL, state TEXT NOT NULL, percent INTEGER NOT NULL);"
             "CREATE INDEX IF NOT EXISTS downloads_recent ON downloads(record_id DESC);"
             "CREATE INDEX IF NOT EXISTS downloads_active ON downloads(state,page);", error)) {
        close(); return false;
    }
    // Existing tabs no longer retain their original URL; use their saved URL
    // once during migration. Later navigation never changes home_url.
    if (version < 2 && !exec("BEGIN IMMEDIATE;"
        "ALTER TABLE tabs ADD COLUMN home_url TEXT NOT NULL DEFAULT '';"
        "UPDATE tabs SET home_url=url;"
        "PRAGMA user_version=2; COMMIT;", error)) { close(); return false; }
    return true;
}

bool SqliteStore::exec(std::string_view sql, std::string* error) const {
    if (!db_) { if (error) *error = "SQLite is not open"; return false; }
    char* message = nullptr;
    const int result = sqlite3_exec(db_, std::string(sql).c_str(), nullptr, nullptr, &message);
    if (result == SQLITE_OK) return true;
    if (error) *error = message ? message : sqlite3_errmsg(db_);
    sqlite3_free(message);
    return false;
}

std::string SqliteStore::error() const { return db_ ? sqlite3_errmsg(db_) : "SQLite is not open"; }

SqliteStatement::SqliteStatement(sqlite3* db, const char* sql) {
    if (db) sqlite3_prepare_v2(db, sql, -1, &stmt_, nullptr);
}
SqliteStatement::~SqliteStatement() { if (stmt_) sqlite3_finalize(stmt_); }

}
