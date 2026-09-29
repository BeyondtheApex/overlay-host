#pragma once

#include <filesystem>
#include <string>
#include <string_view>

struct sqlite3;
struct sqlite3_stmt;

namespace overlay {

class SqliteStore final {
public:
    SqliteStore() = default;
    ~SqliteStore();
    SqliteStore(const SqliteStore&) = delete;
    SqliteStore& operator=(const SqliteStore&) = delete;
    bool open(const std::filesystem::path& path, std::string* error = nullptr);
    void close();
    bool exec(std::string_view sql, std::string* error = nullptr) const;
    sqlite3* get() const { return db_; }
    std::string error() const;
private:
    sqlite3* db_{};
};

class SqliteStatement final {
public:
    SqliteStatement(sqlite3* db, const char* sql);
    ~SqliteStatement();
    SqliteStatement(const SqliteStatement&) = delete;
    SqliteStatement& operator=(const SqliteStatement&) = delete;
    sqlite3_stmt* get() const { return stmt_; }
    bool valid() const { return stmt_ != nullptr; }
private:
    sqlite3_stmt* stmt_{};
};

}
