#pragma once

#if defined(_WIN32)

#include <overlay/cef_runtime.h>
#include <overlay/cef_scene_state.h>
#include <overlay/control_plane.h>
#include <overlay/direct_composition_output.h>
#include <overlay/input_coordinator.h>
#include <overlay/render_core.h>
#include <overlay/surface_window.h>

#include <Windows.h>

#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

namespace overlay {

class NativeOutputManager final {
public:
    NativeOutputManager(ControlPlane& control_plane, CefRuntime& cef, InputCoordinator& input, RenderCore& renderer,
                        std::unordered_map<ovl_id, DomSnapshot>& dom_regions,
                        std::mutex& dom_regions_mutex,
                        std::unordered_map<ovl_id, ovl_id>& page_views,
                        std::unordered_map<ovl_id, ovl_id>& view_pages,
                        std::unordered_map<ovl_id, ovl_id>& surface_pages,
                        std::unordered_map<ovl_id, std::pair<uint32_t, uint32_t>>& page_sizes,
                        std::unordered_map<ovl_id, PopupSurface>& popup_surfaces,
                        std::mutex& ime_ranges_mutex,
                        std::unordered_map<ovl_id, RECT>& ime_ranges,
                        bool capture_protected = false);
    ~NativeOutputManager();

    NativeOutputManager(const NativeOutputManager&) = delete;
    NativeOutputManager& operator=(const NativeOutputManager&) = delete;

    void register_commands();
    void collect_closed();
    bool render(const SceneSnapshot& snapshot);
    bool set_capture_protection(bool enabled, std::string* error = nullptr);
    bool output_visible(ovl_id output) const;
    // Resolve the native window under a screen point and convert to client pixels.
    ovl_id output_at(POINT& point, void* desktop_window) const;

private:
    struct NativeOutput {
        ovl_id output{};
        uint64_t presented_surface_revision{};
        uint64_t presented_layout_revision{};
        float presented_opacity{1};
        ovl_id camera_node{};
        ovl_id camera{};
        uint32_t width{};
        uint32_t height{};
        bool resize_in_progress{};
        uint32_t pending_width{};
        uint32_t pending_height{};
        bool closed{};
        std::string hovered_action;
        POINT hovered_point{};
        bool hovered_action_valid{};
        bool suppress_mouse_up{};
        int click_count{1};
        ovl_id hovered_page{};
        int hovered_x{};
        int hovered_y{};
        struct PointerCapture {
            ovl_id page{};
            ovl_id view{};
            int x{};
            int y{};
            int client_x{};
            int client_y{};
            int button{};
            int click_count{1};
        } pointer_capture;
        std::optional<InputTarget> input_target;
        platform::SurfaceWindow window;
        platform::DirectCompositionOutput composition;
    };

    bool destroy(ovl_id id);
    void create_callbacks(NativeOutput& item, ovl_id id);
    void resize_output(NativeOutput& output, uint32_t width, uint32_t height);
    void resize_output_pages(const NativeOutput& output, uint32_t old_width, uint32_t old_height,
                             uint32_t new_width, uint32_t new_height);
    std::string window_action_at(const NativeOutput& output, int client_x, int client_y) const;
    std::optional<ovl_id> page_for_view_locked(ovl_id view) const;
    intptr_t hit_test(NativeOutput& output, int screen_x, int screen_y);
    void handle_mouse(NativeOutput& output, uint32_t message, uintptr_t wparam, intptr_t lparam);
    void handle_keyboard(NativeOutput& output, uint32_t message, uintptr_t wparam, intptr_t lparam);
    std::optional<RECT> ime_rect(const InputTarget& target, const NativeOutput& output) const;

    ControlPlane& control_plane_;
    CefRuntime& cef_;
    InputCoordinator& input_;
    RenderCore& renderer_;
    std::unordered_map<ovl_id, DomSnapshot>& dom_regions_;
    std::mutex& dom_regions_mutex_;
    std::unordered_map<ovl_id, ovl_id>& page_views_;
    std::unordered_map<ovl_id, ovl_id>& view_pages_;
    std::unordered_map<ovl_id, ovl_id>& surface_pages_;
    std::unordered_map<ovl_id, std::pair<uint32_t, uint32_t>>& page_sizes_;
    std::unordered_map<ovl_id, PopupSurface>& popup_surfaces_;
    std::mutex& ime_ranges_mutex_;
    std::unordered_map<ovl_id, RECT>& ime_ranges_;
    bool capture_protected_{};
    std::unordered_map<ovl_id, std::unique_ptr<NativeOutput>> outputs_;
    ovl_id focused_output_{};
};

} // namespace overlay

#endif
