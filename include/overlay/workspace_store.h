#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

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
    bool remove_tab(uint64_t id, TabRecord* removed = nullptr);
    bool move_tab(uint64_t id, uint64_t workspace, uint32_t order);
    bool select_tab(uint64_t workspace, uint64_t tab);
    std::optional<TabRecord> tab(uint64_t id) const;
    std::vector<TabRecord> tabs(uint64_t workspace) const;

private:
    bool save_locked(std::string* error) const;
    void normalize_workspace_tabs_locked(uint64_t workspace);
    mutable std::mutex mutex_;
    std::filesystem::path path_;
    uint64_t next_workspace_{1};
    uint64_t next_tab_{1};
    uint64_t active_workspace_{};
    std::vector<WorkspaceRecord> workspaces_;
    std::vector<TabRecord> tabs_;
    bool load_failed_{};
    mutable bool dirty_{};
};

} // namespace overlay
