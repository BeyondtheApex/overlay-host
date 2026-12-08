#pragma once

#if defined(_WIN32)

#include <overlay/cef_runtime.h>
#include <overlay/cef_scene_state.h>
#include <overlay/control_plane.h>
#include <overlay/input_coordinator.h>
#include <overlay/overlay_window.h>

#include <Windows.h>

#include <mutex>
#include <unordered_map>

namespace overlay {

class DesktopInputBridge final {
public:
    DesktopInputBridge(ControlPlane& control_plane, CefRuntime& cef, InputCoordinator& input, platform::OverlayWindow& window,
                       ovl_id camera, ovl_id output, int origin_x, int origin_y,
                       uint32_t width, uint32_t height,
                       std::unordered_map<ovl_id, DomSnapshot>& dom_regions,
                       std::mutex& dom_regions_mutex,
                       std::unordered_map<ovl_id, std::pair<uint32_t, uint32_t>>& page_sizes,
                       std::unordered_map<ovl_id, ovl_id>& view_pages,
                       std::unordered_map<ovl_id, ovl_id>& surface_pages,
                       std::unordered_map<ovl_id, PopupSurface>& popup_surfaces);

    void install();
    void set_enabled(bool enabled);
    void set_shared_mouse(bool enabled);
    bool shared_mouse() const { return shared_mouse_; }
    void raw_mouse(const platform::InputEvent& event);

private:
    struct PointerCapture {
        ovl_id page{};
        ovl_id view{};
        int page_x{};
        int page_y{};
        int screen_x{};
        int screen_y{};
        int button{};
        int click_count{1};
    };

    bool hit_test(int screen_x, int screen_y);
    std::optional<PickResult> pick_input(int x, int y);
    bool capture_is_live() const;
    bool page_has_browser(ovl_id page) const;
    bool view_has_frame(ovl_id view) const;
    std::optional<ovl_id> page_for_view_locked(ovl_id view) const;
    void mouse(uint32_t message, uintptr_t wparam, intptr_t lparam);
    void raw_mouse_button(uint32_t flags, int screen_x, int screen_y);
    void mouse_at(uint32_t message, uintptr_t wparam, int screen_x, int screen_y, uint64_t timestamp = 0);
    void leave_hover();
    void reset_pointer();

    ControlPlane& control_plane_;
    CefRuntime& cef_;
    InputCoordinator& input_;
    platform::OverlayWindow& window_;
    ovl_id camera_{};
    ovl_id output_{};
    int origin_x_{};
    int origin_y_{};
    uint32_t width_{};
    uint32_t height_{};
    std::unordered_map<ovl_id, DomSnapshot>& dom_regions_;
    std::mutex& dom_regions_mutex_;
    std::unordered_map<ovl_id, std::pair<uint32_t, uint32_t>>& page_sizes_;
    std::unordered_map<ovl_id, ovl_id>& view_pages_;
    std::unordered_map<ovl_id, ovl_id>& surface_pages_;
    std::unordered_map<ovl_id, PopupSurface>& popup_surfaces_;
    PointerCapture capture_{};
    PointerCapture last_click_{};
    uint64_t last_click_time_{};
    ovl_id hovered_page_{};
    bool enabled_{true};
    bool shared_mouse_{};
};

} // namespace overlay

#endif
