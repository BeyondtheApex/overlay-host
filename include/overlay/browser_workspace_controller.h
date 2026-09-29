#pragma once

#include <overlay/cef_runtime.h>
#include <overlay/control_plane.h>
#include <overlay/browser_history.h>
#include <overlay/runtime_settings.h>

#include <cstdint>
#include <chrono>
#include <mutex>
#include <unordered_map>
#include <unordered_set>

namespace overlay {

class BrowserWorkspaceController final {
public:
    BrowserWorkspaceController(ControlPlane& control_plane, CefRuntime& cef, BrowserHistory& history,
                               RuntimeSettings& settings,
                               std::unordered_map<uint64_t, ovl_id>& tab_pages,
                               std::unordered_map<ovl_id, std::string>& page_owners);

    void restore_pages();
    void tick(const std::unordered_set<uint64_t>& observed_pages, std::chrono::system_clock::time_point now);
    void register_commands();

private:
    std::string workspace_json() const;
    ovl_id ensure_page(uint64_t tab, uint32_t width, uint32_t height, std::string* error);
    std::string resolve_address(const std::string& input) const;

    ControlPlane& control_plane_;
    CefRuntime& cef_;
    BrowserHistory& history_;
    RuntimeSettings& settings_;
    std::unordered_map<uint64_t, ovl_id>& tab_pages_;
    std::unordered_map<ovl_id, std::string>& page_owners_;
    std::unordered_map<std::string, std::chrono::system_clock::time_point> plugin_idle_since_;
    mutable std::mutex tab_pages_mutex_;
    std::chrono::system_clock::time_point next_lifecycle_check_{};
};

} // namespace overlay
