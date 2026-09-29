#pragma once

#include <cstdint>
#include <cstddef>
#include <filesystem>
#include <mutex>
#include <string>
#include <vector>
#include <overlay/sqlite_store.h>

namespace overlay {

struct HistoryEntry {
    uint64_t id{};
    std::string url;
    std::string title;
    int64_t visited_at{};
};

class BrowserHistory final {
public:
    void set_path(std::filesystem::path path);
    bool load(std::string* error = nullptr);
    bool record(std::string url, std::string title, int64_t visited_at, std::string* error = nullptr);
    bool clear(std::string* error = nullptr);
    std::vector<HistoryEntry> recent(size_t limit = 200) const;

private:
    mutable std::mutex mutex_;
    std::filesystem::path path_;
    mutable SqliteStore db_;
};

} // namespace overlay
