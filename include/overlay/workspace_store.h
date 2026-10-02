#pragma once

#include <cstdint>
#include <array>
#include <chrono>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <vector>
#include <overlay/sqlite_store.h>

namespace overlay {

struct WorkspaceRecord {
    uint64_t id{};
    std::string name;
    uint32_t order{};
    uint64_t active_tab{};
};

struct TabRecord {
    uint64_t id{};
    uint64_t workspace{};
    std::string url;
    std::string title;
    uint32_t order{};
    bool pinned{};
    bool archived{};
    int64_t last_used{};
    std::array<float, 16> transform{1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1};
    std::string home_url;
};

// Browser organization is a host-owned model, separate from PluginCatalog and
// Scene. Persisted tab records describe user state; a running CEF Page is an
// ephemeral renderer associated by the host at startup.
class WorkspaceStore final {
public:
    void set_path(std::filesystem::path path);
    bool load(std::string* error = nullptr);
    bool save(std::string* error = nullptr) const;
    bool flush(std::string* error = nullptr) const;
    uint64_t active_workspace() const;
    bool select_workspace(uint64_t id, std::string* error = nullptr);
    WorkspaceRecord create_workspace(std::string name);
    std::optional<WorkspaceRecord> create_workspace(std::string name, std::string* error);
    bool rename_workspace(uint64_t id, std::string name, std::string* error = nullptr);
    bool remove_workspace(uint64_t id, std::vector<TabRecord>* removed = nullptr, std::string* error = nullptr);
    std::optional<WorkspaceRecord> workspace(uint64_t id) const;
    std::vector<WorkspaceRecord> workspaces() const;
    TabRecord create_tab(uint64_t workspace, std::string url, std::string title = {});
    std::optional<TabRecord> create_tab(uint64_t workspace, std::string url, std::string title,
                                        std::string* error);
    bool update_tab(uint64_t id, std::string url, std::string title = {}, bool defer_save = false);
    bool update_tab_placement(uint64_t id, bool pinned, const std::array<float, 16>& transform,
                              std::string* error = nullptr);
    bool archive_tab(uint64_t id, bool archived, std::string* error = nullptr);
    bool update_tab_last_used(uint64_t id, int64_t last_used, std::string* error = nullptr);
    bool remove_tab(uint64_t id, TabRecord* removed = nullptr);
    bool move_tab(uint64_t id, uint64_t workspace, uint32_t order);
    bool select_tab(uint64_t workspace, uint64_t tab);
    std::optional<TabRecord> tab(uint64_t id) const;
    std::vector<TabRecord> tabs(uint64_t workspace) const;
    std::vector<TabRecord> archived_tabs(size_t limit = 200, size_t offset = 0) const;

private:
    mutable std::mutex mutex_;
    std::filesystem::path path_;
    mutable SqliteStore db_;
    bool load_failed_{};
};

} // namespace overlay
