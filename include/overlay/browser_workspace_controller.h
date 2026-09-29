#pragma once

#include <overlay/cef_runtime.h>
#include <overlay/control_plane.h>

#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace overlay {

class BrowserWorkspaceController final {
public:
    BrowserWorkspaceController(ControlPlane& control_plane, CefRuntime& cef,
                               std::unordered_map<uint64_t, ovl_id>& tab_pages);

    void restore_pages();
    void register_commands();

private:
    std::string workspace_json() const;
    ovl_id ensure_page(uint64_t tab, uint32_t width, uint32_t height, std::string* error);

    ControlPlane& control_plane_;
    CefRuntime& cef_;
    std::unordered_map<uint64_t, ovl_id>& tab_pages_;
    mutable std::mutex tab_pages_mutex_;
};

} // namespace overlay
