#include <overlay/workspace_store.h>

#include <sqlite3.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>

namespace overlay {
namespace {

bool step_done(sqlite3* db, sqlite3_stmt* stmt, std::string* error) {
    if (sqlite3_step(stmt) == SQLITE_DONE) return true;
    if (error) *error = sqlite3_errmsg(db);
    return false;
}

void bind_text(sqlite3_stmt* stmt, int index, const std::string& value) {
    sqlite3_bind_text(stmt, index, value.c_str(), static_cast<int>(value.size()), SQLITE_TRANSIENT);
}

std::string column_text(sqlite3_stmt* stmt, int column) {
    const auto* value = sqlite3_column_text(stmt, column);
    return value ? reinterpret_cast<const char*>(value) : "";
}

TabRecord read_tab(sqlite3_stmt* stmt) {
    TabRecord tab;
    tab.id = static_cast<uint64_t>(sqlite3_column_int64(stmt, 0));
    tab.workspace = static_cast<uint64_t>(sqlite3_column_int64(stmt, 1));
    tab.url = column_text(stmt, 2);
    tab.title = column_text(stmt, 3);
    tab.order = static_cast<uint32_t>(sqlite3_column_int64(stmt, 4));
    tab.pinned = sqlite3_column_int(stmt, 5) != 0;
    tab.archived = sqlite3_column_int(stmt, 6) != 0;
    tab.last_used = sqlite3_column_int64(stmt, 7);
    tab.home_url = column_text(stmt, 9);
    const void* matrix = sqlite3_column_blob(stmt, 8);
    const int bytes = sqlite3_column_bytes(stmt, 8);
    if (matrix && bytes == static_cast<int>(sizeof(float) * tab.transform.size()))
        std::memcpy(tab.transform.data(), matrix, sizeof(float) * tab.transform.size());
    return tab;
}

constexpr const char* kTabColumns = "id, workspace, url, title, sort_order, pinned, archived, last_used, transform, home_url";

bool normalize_tabs(sqlite3* db, uint64_t workspace, std::string* error) {
    overlay::SqliteStatement query(db, "SELECT id FROM tabs WHERE workspace=? AND archived=0 ORDER BY sort_order, id");
    if (!query.valid()) { if (error) *error = sqlite3_errmsg(db); return false; }
    sqlite3_bind_int64(query.get(), 1, static_cast<sqlite3_int64>(workspace));
    std::vector<uint64_t> ids;
    int result;
    while ((result = sqlite3_step(query.get())) == SQLITE_ROW) ids.push_back(static_cast<uint64_t>(sqlite3_column_int64(query.get(), 0)));
    if (result != SQLITE_DONE) { if (error) *error = sqlite3_errmsg(db); return false; }
    overlay::SqliteStatement update(db, "UPDATE tabs SET sort_order=? WHERE id=?");
    if (!update.valid()) { if (error) *error = sqlite3_errmsg(db); return false; }
    for (size_t i = 0; i < ids.size(); ++i) {
        sqlite3_reset(update.get()); sqlite3_clear_bindings(update.get());
        sqlite3_bind_int64(update.get(), 1, static_cast<sqlite3_int64>(i));
        sqlite3_bind_int64(update.get(), 2, static_cast<sqlite3_int64>(ids[i]));
        if (!step_done(db, update.get(), error)) return false;
    }
    overlay::SqliteStatement active(db, "UPDATE workspaces SET active_tab=COALESCE((SELECT id FROM tabs WHERE workspace=? AND archived=0 ORDER BY sort_order, id LIMIT 1),0) WHERE id=? AND active_tab<>0 AND NOT EXISTS(SELECT 1 FROM tabs WHERE id=workspaces.active_tab AND workspace=workspaces.id AND archived=0)");
    if (!active.valid()) { if (error) *error = sqlite3_errmsg(db); return false; }
    sqlite3_bind_int64(active.get(), 1, static_cast<sqlite3_int64>(workspace));
    sqlite3_bind_int64(active.get(), 2, static_cast<sqlite3_int64>(workspace));
    return step_done(db, active.get(), error);
}

// Every exit path, including a failed statement or exception, releases the
// write transaction. Declare before statements so they finalize first.
class Transaction final {
public:
    Transaction(sqlite3* db, std::string* error) : db_(db) {
        active_ = sqlite3_exec(db_, "BEGIN IMMEDIATE", nullptr, nullptr, nullptr) == SQLITE_OK;
        if (!active_ && error) *error = sqlite3_errmsg(db_);
    }
    ~Transaction() { if (active_) sqlite3_exec(db_, "ROLLBACK", nullptr, nullptr, nullptr); }
    Transaction(const Transaction&) = delete;
    Transaction& operator=(const Transaction&) = delete;
    bool active() const { return active_; }
    bool commit(std::string* error) {
        if (sqlite3_exec(db_, "COMMIT", nullptr, nullptr, nullptr) != SQLITE_OK) {
            if (error) *error = sqlite3_errmsg(db_);
            return false;
        }
        active_ = false;
        return true;
    }
private:
    sqlite3* db_;
    bool active_{};
};

} // namespace

void WorkspaceStore::set_path(std::filesystem::path path) {
    std::lock_guard lock(mutex_);
    db_.close(); path_ = std::move(path); load_failed_ = false;
}

bool WorkspaceStore::load(std::string* error) {
    std::lock_guard lock(mutex_);
    load_failed_ = !db_.open(path_, error);
    if (load_failed_) return false;
    if (!db_.exec("CREATE TABLE IF NOT EXISTS app_state (key TEXT PRIMARY KEY, value INTEGER NOT NULL);", error)) {
        load_failed_ = true; return false;
    }
    return true;
}

bool WorkspaceStore::save(std::string* error) const { std::lock_guard lock(mutex_); if (load_failed_) { if (error) *error = "browser database is not open"; return false; } return true; }
bool WorkspaceStore::flush(std::string* error) const { return save(error); }

uint64_t WorkspaceStore::active_workspace() const {
    std::lock_guard lock(mutex_); SqliteStatement stmt(db_.get(), "SELECT value FROM app_state WHERE key='active_workspace'");
    return stmt.valid() && sqlite3_step(stmt.get()) == SQLITE_ROW ? static_cast<uint64_t>(sqlite3_column_int64(stmt.get(), 0)) : 0;
}

bool WorkspaceStore::select_workspace(uint64_t id, std::string* error) {
    std::lock_guard lock(mutex_); Transaction transaction(db_.get(), error); if (!transaction.active()) return false;
    SqliteStatement exists(db_.get(), "SELECT 1 FROM workspaces WHERE id=?");
    sqlite3_bind_int64(exists.get(), 1, static_cast<sqlite3_int64>(id));
    if (!exists.valid() || sqlite3_step(exists.get()) != SQLITE_ROW) { if (error) *error = "workspace was not found"; return false; }
    SqliteStatement stmt(db_.get(), "INSERT INTO app_state(key,value) VALUES('active_workspace',?) ON CONFLICT(key) DO UPDATE SET value=excluded.value");
    if (!stmt.valid()) { if (error) *error = sqlite3_errmsg(db_.get()); return false; }
    sqlite3_bind_int64(stmt.get(), 1, static_cast<sqlite3_int64>(id));
    return step_done(db_.get(), stmt.get(), error) && transaction.commit(error);
}

WorkspaceRecord WorkspaceStore::create_workspace(std::string name) { auto result = create_workspace(std::move(name), nullptr); return result.value_or(WorkspaceRecord{}); }

std::optional<WorkspaceRecord> WorkspaceStore::create_workspace(std::string name, std::string* error) {
    if (name.empty()) name = "Workspace";
    std::lock_guard lock(mutex_); Transaction transaction(db_.get(), error); if (!transaction.active()) return std::nullopt;
    SqliteStatement stmt(db_.get(), "INSERT INTO workspaces(name,sort_order,active_tab) VALUES(?,(SELECT COUNT(*) FROM workspaces),0)");
    if (!stmt.valid()) { if (error) *error = sqlite3_errmsg(db_.get()); return std::nullopt; }
    bind_text(stmt.get(), 1, name);
    if (!step_done(db_.get(), stmt.get(), error)) return std::nullopt;
    WorkspaceRecord result{static_cast<uint64_t>(sqlite3_last_insert_rowid(db_.get())), std::move(name), 0, 0};
    SqliteStatement active(db_.get(), "INSERT INTO app_state(key,value) VALUES('active_workspace',?) ON CONFLICT(key) DO UPDATE SET value=excluded.value");
    sqlite3_bind_int64(active.get(), 1, static_cast<sqlite3_int64>(result.id));
    if (!step_done(db_.get(), active.get(), error) || !transaction.commit(error)) return std::nullopt;
    return result;
}

bool WorkspaceStore::rename_workspace(uint64_t id, std::string name, std::string* error) {
    if (name.empty()) { if (error) *error = "workspace name is empty"; return false; }
    std::lock_guard lock(mutex_); SqliteStatement stmt(db_.get(), "UPDATE workspaces SET name=? WHERE id=?");
    bind_text(stmt.get(), 1, name); sqlite3_bind_int64(stmt.get(), 2, static_cast<sqlite3_int64>(id));
    if (!stmt.valid() || !step_done(db_.get(), stmt.get(), error)) return false;
    if (!sqlite3_changes(db_.get())) { if (error) *error = "workspace was not found"; return false; } return true;
}

bool WorkspaceStore::remove_workspace(uint64_t id, std::vector<TabRecord>* removed, std::string* error) {
    std::lock_guard lock(mutex_); Transaction transaction(db_.get(), error); if (!transaction.active()) return false;
    std::vector<TabRecord> removed_tabs;
    if (removed) {
        const std::string sql = std::string("SELECT ") + kTabColumns + " FROM tabs WHERE workspace=?";
        SqliteStatement query(db_.get(), sql.c_str()); sqlite3_bind_int64(query.get(), 1, static_cast<sqlite3_int64>(id));
        int result;
        while ((result = sqlite3_step(query.get())) == SQLITE_ROW) removed_tabs.push_back(read_tab(query.get()));
        if (result != SQLITE_DONE) { if (error) *error = db_.error(); return false; }
    }
    SqliteStatement erase(db_.get(), "DELETE FROM workspaces WHERE id=?"); sqlite3_bind_int64(erase.get(), 1, static_cast<sqlite3_int64>(id));
    if (!step_done(db_.get(), erase.get(), error)) return false;
    if (!sqlite3_changes(db_.get())) { if (error) *error = "workspace was not found"; return false; }
    if (!db_.exec("UPDATE workspaces SET sort_order=(SELECT COUNT(*) FROM workspaces earlier WHERE earlier.sort_order<workspaces.sort_order OR (earlier.sort_order=workspaces.sort_order AND earlier.id<workspaces.id));", error)) return false;
    SqliteStatement active(db_.get(), "UPDATE app_state SET value=COALESCE((SELECT id FROM workspaces ORDER BY sort_order,id LIMIT 1),0) WHERE key='active_workspace' AND value=?");
    sqlite3_bind_int64(active.get(), 1, static_cast<sqlite3_int64>(id));
    if (!step_done(db_.get(), active.get(), error) || !transaction.commit(error)) return false;
    if (removed) *removed = std::move(removed_tabs);
    return true;
}

std::optional<WorkspaceRecord> WorkspaceStore::workspace(uint64_t id) const {
    std::lock_guard lock(mutex_); SqliteStatement stmt(db_.get(), "SELECT id,name,sort_order,active_tab FROM workspaces WHERE id=?");
    sqlite3_bind_int64(stmt.get(), 1, static_cast<sqlite3_int64>(id)); if (!stmt.valid() || sqlite3_step(stmt.get()) != SQLITE_ROW) return std::nullopt;
    return WorkspaceRecord{static_cast<uint64_t>(sqlite3_column_int64(stmt.get(), 0)), column_text(stmt.get(), 1), static_cast<uint32_t>(sqlite3_column_int64(stmt.get(), 2)), static_cast<uint64_t>(sqlite3_column_int64(stmt.get(), 3))};
}

std::vector<WorkspaceRecord> WorkspaceStore::workspaces() const {
    std::lock_guard lock(mutex_); std::vector<WorkspaceRecord> result; SqliteStatement stmt(db_.get(), "SELECT id,name,sort_order,active_tab FROM workspaces ORDER BY sort_order,id");
    if (!stmt.valid()) return result; while (sqlite3_step(stmt.get()) == SQLITE_ROW) result.push_back({static_cast<uint64_t>(sqlite3_column_int64(stmt.get(), 0)), column_text(stmt.get(), 1), static_cast<uint32_t>(sqlite3_column_int64(stmt.get(), 2)), static_cast<uint64_t>(sqlite3_column_int64(stmt.get(), 3))}); return result;
}

TabRecord WorkspaceStore::create_tab(uint64_t workspace, std::string url, std::string title) { auto result = create_tab(workspace, std::move(url), std::move(title), nullptr); return result.value_or(TabRecord{}); }

std::optional<TabRecord> WorkspaceStore::create_tab(uint64_t workspace, std::string url, std::string title, std::string* error) {
    std::lock_guard lock(mutex_); Transaction transaction(db_.get(), error); if (!transaction.active()) return std::nullopt;
    SqliteStatement valid(db_.get(), "SELECT 1 FROM workspaces WHERE id=?"); sqlite3_bind_int64(valid.get(), 1, static_cast<sqlite3_int64>(workspace));
    if (!valid.valid() || sqlite3_step(valid.get()) != SQLITE_ROW) { if (error) *error = "workspace was not found"; return std::nullopt; }
    SqliteStatement stmt(db_.get(), "INSERT INTO tabs(workspace,url,title,sort_order,pinned,archived,last_used,transform,home_url) VALUES(?,?,?,(SELECT COALESCE(MAX(sort_order)+1,0) FROM tabs WHERE workspace=?),0,0,0,?,?)");
    const std::array<float,16> identity{1,0,0,0,0,1,0,0,0,0,1,0,0,0,0,1};
    sqlite3_bind_int64(stmt.get(), 1, static_cast<sqlite3_int64>(workspace)); bind_text(stmt.get(), 2, url); bind_text(stmt.get(), 3, title); sqlite3_bind_int64(stmt.get(), 4, static_cast<sqlite3_int64>(workspace)); sqlite3_bind_blob(stmt.get(), 5, identity.data(), sizeof(identity), SQLITE_TRANSIENT);
    bind_text(stmt.get(), 6, url);
    if (!step_done(db_.get(), stmt.get(), error)) return std::nullopt;
    const auto id = static_cast<uint64_t>(sqlite3_last_insert_rowid(db_.get()));
    SqliteStatement update(db_.get(), "UPDATE workspaces SET active_tab=? WHERE id=?"); sqlite3_bind_int64(update.get(), 1, static_cast<sqlite3_int64>(id)); sqlite3_bind_int64(update.get(), 2, static_cast<sqlite3_int64>(workspace));
    if (!step_done(db_.get(), update.get(), error) || !transaction.commit(error)) return std::nullopt;
    TabRecord result{id, workspace, url, std::move(title)};
    result.home_url = std::move(url);
    return result;
}

bool WorkspaceStore::update_tab(uint64_t id, std::string url, std::string title, bool) {
    std::lock_guard lock(mutex_); SqliteStatement stmt(db_.get(), "UPDATE tabs SET url=?,title=CASE WHEN ?='' THEN title ELSE ? END WHERE id=?");
    if (!stmt.valid()) return false; bind_text(stmt.get(), 1, url); bind_text(stmt.get(), 2, title); bind_text(stmt.get(), 3, title); sqlite3_bind_int64(stmt.get(), 4, static_cast<sqlite3_int64>(id)); return sqlite3_step(stmt.get()) == SQLITE_DONE && sqlite3_changes(db_.get()) != 0;
}

bool WorkspaceStore::update_tab_placement(uint64_t id, bool pinned, const std::array<float,16>& transform, std::string* error) {
    if (!std::all_of(transform.begin(), transform.end(), [](float value) { return std::isfinite(value); })) { if (error) *error = "tab transform contains a non-finite value"; return false; }
    std::lock_guard lock(mutex_); SqliteStatement stmt(db_.get(), "UPDATE tabs SET pinned=?,transform=? WHERE id=?"); if (!stmt.valid()) { if (error) *error = sqlite3_errmsg(db_.get()); return false; }
    sqlite3_bind_int(stmt.get(), 1, pinned); sqlite3_bind_blob(stmt.get(), 2, transform.data(), sizeof(transform), SQLITE_TRANSIENT); sqlite3_bind_int64(stmt.get(), 3, static_cast<sqlite3_int64>(id)); if (!step_done(db_.get(), stmt.get(), error)) return false; if (!sqlite3_changes(db_.get())) { if (error) *error = "tab was not found"; return false; } return true;
}

bool WorkspaceStore::archive_tab(uint64_t id, bool archived, std::string* error) {
    std::lock_guard lock(mutex_); Transaction transaction(db_.get(), error); if (!transaction.active()) return false;
    SqliteStatement stmt(db_.get(), "UPDATE tabs SET archived=?1,sort_order=CASE WHEN ?1=0 THEN (SELECT COALESCE(MAX(sort_order)+1,0) FROM tabs other WHERE other.workspace=tabs.workspace AND other.archived=0) ELSE sort_order END,last_used=CASE WHEN ?1=0 THEN ?2 ELSE last_used END WHERE id=?3");
    const auto now = std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    sqlite3_bind_int(stmt.get(), 1, archived); sqlite3_bind_int64(stmt.get(), 2, now); sqlite3_bind_int64(stmt.get(), 3, static_cast<sqlite3_int64>(id));
    if (!step_done(db_.get(), stmt.get(), error)) return false;
    if (!sqlite3_changes(db_.get())) { if (error) *error = "tab was not found"; return false; }
    SqliteStatement ws(db_.get(), "SELECT workspace FROM tabs WHERE id=?");
    sqlite3_bind_int64(ws.get(), 1, static_cast<sqlite3_int64>(id));
    if (sqlite3_step(ws.get()) != SQLITE_ROW) { if (error) *error = db_.error(); return false; }
    const auto workspace = static_cast<uint64_t>(sqlite3_column_int64(ws.get(), 0));
    const bool ok = normalize_tabs(db_.get(), workspace, error); return ok && transaction.commit(error);
}

bool WorkspaceStore::update_tab_last_used(uint64_t id, int64_t last_used, std::string* error) {
    std::lock_guard lock(mutex_); SqliteStatement stmt(db_.get(), "UPDATE tabs SET last_used=? WHERE id=?"); sqlite3_bind_int64(stmt.get(), 1, last_used); sqlite3_bind_int64(stmt.get(), 2, static_cast<sqlite3_int64>(id)); if (!step_done(db_.get(), stmt.get(), error)) return false; if (!sqlite3_changes(db_.get())) { if (error) *error = "tab was not found"; return false; } return true;
}

bool WorkspaceStore::remove_tab(uint64_t id, TabRecord* removed) {
    std::lock_guard lock(mutex_); Transaction transaction(db_.get(), nullptr); if (!transaction.active()) return false;
    SqliteStatement query(db_.get(), (std::string("SELECT ") + kTabColumns + " FROM tabs WHERE id=?").c_str()); sqlite3_bind_int64(query.get(), 1, static_cast<sqlite3_int64>(id));
    if (!query.valid() || sqlite3_step(query.get()) != SQLITE_ROW) return false;
    const auto record = read_tab(query.get()); SqliteStatement erase(db_.get(), "DELETE FROM tabs WHERE id=?"); sqlite3_bind_int64(erase.get(), 1, static_cast<sqlite3_int64>(id));
    if (sqlite3_step(erase.get()) != SQLITE_DONE || !normalize_tabs(db_.get(), record.workspace, nullptr) || !transaction.commit(nullptr)) return false;
    if (removed) *removed = record; return true;
}

bool WorkspaceStore::move_tab(uint64_t id, uint64_t workspace, uint32_t order) {
    std::lock_guard lock(mutex_); Transaction transaction(db_.get(), nullptr); if (!transaction.active()) return false;
    SqliteStatement old_query(db_.get(), "SELECT workspace FROM tabs WHERE id=?"); sqlite3_bind_int64(old_query.get(), 1, static_cast<sqlite3_int64>(id));
    if (sqlite3_step(old_query.get()) != SQLITE_ROW) return false;
    const auto old_workspace = static_cast<uint64_t>(sqlite3_column_int64(old_query.get(), 0));
    SqliteStatement stmt(db_.get(), "UPDATE tabs SET workspace=?,sort_order=?,archived=0 WHERE id=? AND EXISTS(SELECT 1 FROM workspaces WHERE id=?)"); sqlite3_bind_int64(stmt.get(), 1, static_cast<sqlite3_int64>(workspace)); sqlite3_bind_int64(stmt.get(), 2, order); sqlite3_bind_int64(stmt.get(), 3, static_cast<sqlite3_int64>(id)); sqlite3_bind_int64(stmt.get(), 4, static_cast<sqlite3_int64>(workspace));
    if (sqlite3_step(stmt.get()) != SQLITE_DONE || !sqlite3_changes(db_.get()) || !normalize_tabs(db_.get(), old_workspace, nullptr) || !normalize_tabs(db_.get(), workspace, nullptr) || !transaction.commit(nullptr)) return false; return true;
}

bool WorkspaceStore::select_tab(uint64_t workspace, uint64_t tab) {
    std::lock_guard lock(mutex_); Transaction transaction(db_.get(), nullptr); if (!transaction.active()) return false;
    SqliteStatement update(db_.get(), "UPDATE workspaces SET active_tab=? WHERE id=? AND EXISTS(SELECT 1 FROM tabs WHERE id=? AND workspace=? AND archived=0)"); sqlite3_bind_int64(update.get(), 1, static_cast<sqlite3_int64>(tab)); sqlite3_bind_int64(update.get(), 2, static_cast<sqlite3_int64>(workspace)); sqlite3_bind_int64(update.get(), 3, static_cast<sqlite3_int64>(tab)); sqlite3_bind_int64(update.get(), 4, static_cast<sqlite3_int64>(workspace));
    if (sqlite3_step(update.get()) != SQLITE_DONE || !sqlite3_changes(db_.get())) return false;
    SqliteStatement active(db_.get(), "INSERT INTO app_state(key,value) VALUES('active_workspace',?) ON CONFLICT(key) DO UPDATE SET value=excluded.value"); sqlite3_bind_int64(active.get(), 1, static_cast<sqlite3_int64>(workspace)); return step_done(db_.get(), active.get(), nullptr) && transaction.commit(nullptr);
}

std::optional<TabRecord> WorkspaceStore::tab(uint64_t id) const {
    std::lock_guard lock(mutex_); SqliteStatement stmt(db_.get(), (std::string("SELECT ") + kTabColumns + " FROM tabs WHERE id=?").c_str()); sqlite3_bind_int64(stmt.get(), 1, static_cast<sqlite3_int64>(id)); if (!stmt.valid() || sqlite3_step(stmt.get()) != SQLITE_ROW) return std::nullopt; return read_tab(stmt.get());
}

std::vector<TabRecord> WorkspaceStore::tabs(uint64_t workspace) const {
    std::lock_guard lock(mutex_); std::vector<TabRecord> result; SqliteStatement stmt(db_.get(), (std::string("SELECT ") + kTabColumns + " FROM tabs WHERE workspace=? AND archived=0 ORDER BY sort_order,id").c_str()); if (!stmt.valid()) return result; sqlite3_bind_int64(stmt.get(), 1, static_cast<sqlite3_int64>(workspace)); while (sqlite3_step(stmt.get()) == SQLITE_ROW) result.push_back(read_tab(stmt.get())); return result;
}

std::vector<TabRecord> WorkspaceStore::archived_tabs(size_t limit, size_t offset) const {
    std::lock_guard lock(mutex_); std::vector<TabRecord> result; SqliteStatement stmt(db_.get(), (std::string("SELECT ") + kTabColumns + " FROM tabs WHERE archived=1 ORDER BY last_used DESC,id DESC LIMIT ? OFFSET ?").c_str()); if (!stmt.valid()) return result; sqlite3_bind_int64(stmt.get(), 1, static_cast<sqlite3_int64>(limit)); sqlite3_bind_int64(stmt.get(), 2, static_cast<sqlite3_int64>(offset)); while (sqlite3_step(stmt.get()) == SQLITE_ROW) result.push_back(read_tab(stmt.get())); return result;
}

} // namespace overlay
