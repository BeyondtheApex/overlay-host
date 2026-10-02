#pragma once
#include <overlay/control_plane.h>
#include <overlay/overlay_window.h>
#include <overlay/clipboard_history.h>
#include <overlay/runtime_settings.h>
#include <overlay/plugin_pages.h>
#include <overlay/native_output_manager.h>
#include <overlay/keyboard_capture_hook.h>
#include <overlay/desktop_input_bridge.h>
#include <overlay/browser_workspace_controller.h>
#include <overlay/view_frames.h>
#include <overlay/host_catalog.h>
namespace overlay {
// Main-thread scheduling boundary: input and commands wake independently of rendering.
struct HostLoop {
    ControlPlane& control_plane;
    platform::OverlayWindow& window;
    ClipboardHistory& clipboard_history;
    RuntimeSettings& runtime_settings;
    PluginPages& plugin_pages;
    NativeOutputManager& native_output_manager;
    platform::KeyboardCaptureHook& keyboard_capture;
    InputCoordinator& input_coordinator;
    DesktopInputBridge& desktop_input;
    CefRuntime& cef;
    BrowserWorkspaceController& browser_workspaces;
    RenderCore& renderer;
    platform::DirectCompositionOutput& output;
    ViewFrames& view_frames;
    bool& desktop_enabled;
    HostCatalog& catalog;
    ovl_id camera_id;
    ovl_id desktop_output_id;
    const std::unordered_map<ovl_id, ovl_id>& page_surfaces;
    const std::unordered_map<ovl_id, ovl_id>& surface_pages;
    void run();
    void validate_focus();
    void refresh_scene();
    void dispatch_input();
    void service_pages();
    SceneSnapshot frame_snapshot;
    uint64_t visibility_generation{};
    std::vector<ovl_id> visible_outputs;
    std::unordered_set<ovl_id> consuming_pages;
    bool visibility_desktop_enabled{};
};
}
