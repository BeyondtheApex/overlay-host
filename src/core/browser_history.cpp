#include <overlay/browser_history.h>

#include <sqlite3.h>

#include <algorithm>

namespace overlay {

void BrowserHistory::set_path(std::filesystem::path path) {
    std::lock_guard lock(mutex_); db_.close(); path_ = std::move(path);
}

bool BrowserHistory::load(std::string* error) {
    std::lock_guard lock(mutex_); return db_.open(path_, error);
}

bool BrowserHistory::record(std::string url, std::string title, int64_t visited_at, std::string* error) {
    if (url.empty() || url == "about:blank" || url.starts_with("devtools://") || url.starts_with("chrome://")) return true;
    std::lock_guard lock(mutex_);
    sqlite3_stmt* latest = nullptr;
    if (sqlite3_prepare_v2(db_.get(), "SELECT id,url FROM history ORDER BY id DESC LIMIT 1", -1, &latest, nullptr) != SQLITE_OK) {
        if (error) *error = db_.error(); return false;
    }
    int64_t latest_id = 0;
    bool same_url = false;
    if (sqlite3_step(latest) == SQLITE_ROW) {
        latest_id = sqlite3_column_int64(latest, 0);
        const auto* latest_url = sqlite3_column_text(latest, 1);
        same_url = latest_url && url == reinterpret_cast<const char*>(latest_url);
    }
    sqlite3_finalize(latest);
    sqlite3_stmt* write = nullptr;
    const char* sql = same_url ? "UPDATE history SET title=?,visited_at=? WHERE id=?" :
                                 "INSERT INTO history(url,title,visited_at) VALUES(?,?,?)";
    if (sqlite3_prepare_v2(db_.get(), sql, -1, &write, nullptr) != SQLITE_OK) { if (error) *error = db_.error(); return false; }
    if (same_url) {
        sqlite3_bind_text(write, 1, title.c_str(), static_cast<int>(title.size()), SQLITE_TRANSIENT);
        sqlite3_bind_int64(write, 2, visited_at); sqlite3_bind_int64(write, 3, latest_id);
    } else {
        sqlite3_bind_text(write, 1, url.c_str(), static_cast<int>(url.size()), SQLITE_TRANSIENT);
        sqlite3_bind_text(write, 2, title.c_str(), static_cast<int>(title.size()), SQLITE_TRANSIENT);
        sqlite3_bind_int64(write, 3, visited_at);
    }
    const bool ok = sqlite3_step(write) == SQLITE_DONE;
    if (!ok && error) *error = db_.error();
    sqlite3_finalize(write);
    return ok;
}

bool BrowserHistory::clear(std::string* error) {
    std::lock_guard lock(mutex_);
    if (sqlite3_exec(db_.get(), "DELETE FROM history", nullptr, nullptr, nullptr) == SQLITE_OK) return true;
    if (error) *error = db_.error(); return false;
}

std::vector<HistoryEntry> BrowserHistory::recent(size_t limit) const {
    std::lock_guard lock(mutex_); std::vector<HistoryEntry> result;
    sqlite3_stmt* stmt = nullptr;
    if (sqlite3_prepare_v2(db_.get(), "SELECT id,url,title,visited_at FROM history ORDER BY visited_at DESC,id DESC LIMIT ?", -1, &stmt, nullptr) != SQLITE_OK) return result;
    sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(std::min<size_t>(limit, static_cast<size_t>(INT64_MAX))));
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const auto* url = sqlite3_column_text(stmt, 1); const auto* title = sqlite3_column_text(stmt, 2);
        result.push_back({static_cast<uint64_t>(sqlite3_column_int64(stmt, 0)),
            url ? reinterpret_cast<const char*>(url) : "", title ? reinterpret_cast<const char*>(title) : "",
            sqlite3_column_int64(stmt, 3)});
    }
    sqlite3_finalize(stmt); return result;
}

} // namespace overlay
