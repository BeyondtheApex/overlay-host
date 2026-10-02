#include <overlay/control_plane.h>
#include <overlay/browser_workspace_controller.h>
#include <overlay/cef_scene_state.h>
#include <overlay/control_server.h>
#include <overlay/cef_runtime.h>
#include <overlay/plugin_pages.h>
#include <overlay/runtime_inventory.h>
#include <overlay/desktop_input_bridge.h>
#include <overlay/input_coordinator.h>
#include <overlay/focus_commands.h>
#include <overlay/view_commands.h>
#include <overlay/view_state.h>
#include <overlay/view_frames.h>
#include <overlay/host_loop.h>
#include <overlay/page_backend.h>
#include <overlay/settings_commands.h>
#include <overlay/input_commands.h>
#include <overlay/host_catalog.h>
#include <overlay/builtin_plugins.h>
#include <overlay/native_output_manager.h>
#include <overlay/overlay_window.h>
#include <overlay/keyboard_capture_hook.h>
#include <overlay/runtime_settings.h>
#include <overlay/browser_profiles.h>
#include <overlay/clipboard_history.h>
#include <overlay/host_paths.h>
#if defined(_WIN32)
#include <overlay/render_core.h>
#endif
#include <overlay/single_instance.h>

#include <chrono>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <cstdint>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace {

#if defined(OVERLAY_WITH_CEF)
using overlay::DomSnapshot;
using overlay::PopupSurface;
#endif

#if defined(_WIN32)
struct DesktopBounds {
    int x{};
    int y{};
    uint32_t width{};
    uint32_t height{};
};

DesktopBounds virtual_desktop_bounds() {
    const int x = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int width = GetSystemMetrics(SM_CXVIRTUALSCREEN);
    const int height = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (width > 0 && height > 0) return {x, y, static_cast<uint32_t>(width), static_cast<uint32_t>(height)};
    return {0, 0, 1280, 720};
}

#endif

}

int overlay_main() {
#if defined(OVERLAY_WITH_CEF)
    const int subprocess_result = overlay::CefRuntime::execute_process(0, nullptr);
    if (subprocess_result >= 0) return subprocess_result;
#endif
    overlay::platform::SingleInstance instance(L"Local\\OverlayHost.Singleton");
    if (!instance.acquire()) {
        std::cerr << "overlay host is already running or mutex creation failed\n";
        return 2;
    }

    overlay::platform::HostPaths paths;
    std::string startup_error;
    if (!overlay::platform::resolve_host_paths(paths, &startup_error)) {
        std::cerr << "startup paths failed: " << startup_error << '\n';
        return 6;
    }
    overlay::BrowserProfiles profiles;
    if (!profiles.open(paths.data, paths.profile, &startup_error)) {
        std::cerr << "browser profile load failed: " << startup_error << '\n';
        return 6;
    }
    overlay::RuntimeSettings runtime_settings;
    runtime_settings.set_path(paths.data / "settings.json");
    std::string settings_error;
    if (!runtime_settings.load(&settings_error)) {
        std::cerr << "runtime settings load failed: " << settings_error << "\n";
        return 6;
    }

    overlay::ControlPlane control_plane;
    control_plane.bind_main_thread();
    control_plane.hotkeys().set_path(paths.data / "hotkeys.json");
    if (!control_plane.hotkeys().load(&startup_error)) {
        std::cerr << "hotkey configuration load failed: " << startup_error << '\n';
        return 6;
    }
    profiles.register_commands(control_plane.commands());
    control_plane.script_plugins().set_runner_path(paths.executable / "plugin_runner.mjs");
    control_plane.plugin_catalog().set_root(paths.data / "plugins");
    control_plane.plugin_catalog().set_profile_root(
        paths.data / "profiles" / ("profile-" + profiles.active()) / "plugins");
    control_plane.plugin_catalog().reserve_global_id("overlay_sample_plugin");
    control_plane.plugin_catalog().reserve_global_id("workspace-manager");
    control_plane.plugin_catalog().reserve_global_id("markdown-container");
    if (const auto catalog_error = control_plane.plugin_catalog().initialization_error(); !catalog_error.empty()) {
        std::cerr << "plugin registry load failed: " << catalog_error << "\n";
        return 6;
    }
    control_plane.workspaces().set_path(profiles.database_path());
    std::string workspace_error;
    if (!control_plane.workspaces().load(&workspace_error)) {
        std::cerr << "workspace state load failed: " << workspace_error << "\n";
        return 6;
    }
    overlay::BrowserHistory browser_history;
    browser_history.set_path(profiles.database_path());
    if (!browser_history.load(&workspace_error)) {
        std::cerr << "browser history load failed: " << workspace_error << "\n";
        return 6;
    }
    overlay::ClipboardHistory clipboard_history;
    clipboard_history.set_path(profiles.database_path());
    if (!clipboard_history.load(&workspace_error)) {
        std::cerr << "clipboard history load failed: " << workspace_error << "\n";
        return 6;
    }
    clipboard_history.register_commands(control_plane.commands());
    overlay::RenderCore renderer;
#if defined(_WIN32)
    const auto desktop = virtual_desktop_bounds();
#else
    const int desktop_x = 0;
    const int desktop_y = 0;
    const uint32_t desktop_width = 1280;
    const uint32_t desktop_height = 720;
#endif
#if defined(OVERLAY_WITH_CEF)
    std::unordered_map<uint64_t, ovl_id> tab_pages;
#endif
    const uint32_t scene_width =
#if defined(_WIN32)
        desktop.width;
#else
        desktop_width;
#endif
    const uint32_t scene_height =
#if defined(_WIN32)
        desktop.height;
#else
        desktop_height;
#endif
    const float scene_aspect = static_cast<float>(scene_width) / static_cast<float>(scene_height);
    const ovl_id camera_node = control_plane.scene().create_node(0, "desktop-camera");
    const ovl_id camera_id = control_plane.scene().create_camera(
        camera_node, overlay::ProjectionKind::Orthographic, scene_aspect);
    control_plane.scene().update_camera(camera_id, overlay::ProjectionKind::Orthographic,
        1.0471975512f, static_cast<float>(scene_height), scene_aspect, 0.01f, 10000.0f);
    const ovl_id desktop_output_id = control_plane.scene().create_output(
        "desktop.overlay", scene_width, scene_height, true, camera_id);
    control_plane.scene().set_output_clip(desktop_output_id, runtime_settings.snapshot().desktop_view_bounds);
    overlay::ControlServer server(control_plane);
    std::string error;
    if (!server.start(43127, &error)) {
        std::cerr << "control server failed: " << error << "\n";
        return 3;
    }
    std::cout << "overlay host listening on 127.0.0.1:" << server.port() << "\n";

#if defined(_WIN32)
    const bool capture_protected = runtime_settings.snapshot().exclude_from_capture;
#endif

#if defined(OVERLAY_WITH_CEF)
    overlay::CefRuntime cef;
    cef.set_windowless_frame_rate(runtime_settings.snapshot().max_frame_rate);
    if (!runtime_settings.snapshot().download_directory.empty())
        cef.set_download_directory(std::filesystem::u8path(runtime_settings.snapshot().download_directory));
    if (!cef.set_capture_protection(capture_protected, &error)) {
        std::cerr << "CEF capture protection initialization failed: " << error << "\n";
        return 5;
    }
    std::mutex dom_regions_mutex;
    std::unordered_map<ovl_id, DomSnapshot> dom_regions;
    std::unordered_map<ovl_id, ovl_id> page_views;
    std::unordered_map<ovl_id, ovl_id> page_nodes;
    std::unordered_map<ovl_id, ovl_id> page_surfaces;
    std::unordered_map<ovl_id, std::pair<uint32_t, uint32_t>> page_sizes;
    std::unordered_map<ovl_id, ovl_id> view_pages;
    std::unordered_map<ovl_id, ovl_id> surface_pages;
    std::unordered_map<ovl_id, std::string> page_owners;
    std::unordered_map<ovl_id, PopupSurface> popup_surfaces;
    std::mutex ime_ranges_mutex;
    std::unordered_map<ovl_id, RECT> ime_ranges;
#endif

#if defined(_WIN32)
    overlay::platform::OverlayWindow window;
    if (!window.create(L"Overlay Host", desktop.x, desktop.y, scene_width, scene_height)) {
        std::cerr << "overlay window creation failed\n";
        return 4;
    }
    clipboard_history.set_owner(window.native_handle());
    if (!window.set_capture_protection(capture_protected, &error)) {
        std::cerr << "overlay capture protection initialization failed: " << error << "\n";
        window.destroy();
        return 4;
    }
    if (!renderer.initialize(scene_width, scene_height, &error, rhi::Format::BGRA8Unorm)) {
        std::cerr << "3D renderer initialization failed: " << error << "\n";
        return 7;
    }
    overlay::platform::DirectCompositionOutput output;
    if (!output.initialize(window.native_handle(), renderer, scene_width, scene_height, capture_protected, &error)) {
        std::cerr << "transparent composition output initialization failed: " << error << "\n";
        return 8;
    }
#if defined(OVERLAY_WITH_CEF)
    const auto executable_directory = paths.executable;
    if (!cef.initialize(profiles.storage_paths(), &error)) {
        std::cerr << "CEF initialization failed: " << error << "\n";
        return 5;
    }
    overlay::InputCoordinator input_coordinator(control_plane.input(), cef);
    overlay::platform::KeyboardCaptureHook keyboard_capture;
    if (!keyboard_capture.install([&window](const overlay::platform::InputEvent& event) {
            return window.enqueue_captured_key(event);
        }, &error)) {
        std::cerr << "keyboard capture hook unavailable: " << error << "\n";
    }
    input_coordinator.set_desktop_focus_handler([&keyboard_capture](bool focused) {
        keyboard_capture.set_enabled(focused);
    });
    input_coordinator.set_modifier_observation([&keyboard_capture] { return keyboard_capture.observes_modifiers(); });
    input_coordinator.set_focus_transition_handler([&control_plane] {
        control_plane.hotkeys().cancel_non_global();
    });
    keyboard_capture.set_global_bindings(control_plane.hotkeys().global_bindings());
    control_plane.hotkeys().set_capture_error(keyboard_capture.last_error());
    overlay::PluginPages plugin_pages(control_plane, cef, input_coordinator, desktop_output_id, camera_node,
        dom_regions_mutex, page_views, page_nodes, page_surfaces, view_pages, page_sizes,
        page_owners, tab_pages, ime_ranges_mutex, ime_ranges, clipboard_history);
    overlay::PageBackend page_backend{control_plane, cef, renderer, input_coordinator, plugin_pages, camera_node, desktop_output_id, dom_regions, dom_regions_mutex, ime_ranges_mutex, ime_ranges, page_views, page_nodes, page_surfaces, page_sizes, view_pages, surface_pages, page_owners, popup_surfaces};
    page_backend.bind();
    plugin_pages.bind();
    window.set_clipboard_callback([&clipboard_history] { clipboard_history.changed(); });
    if (!AddClipboardFormatListener(static_cast<HWND>(window.native_handle())))
        std::cerr << "clipboard listener registration failed: " << GetLastError() << "\n";
    clipboard_history.changed();
    overlay::BrowserWorkspaceController browser_workspaces(control_plane, cef, browser_history, runtime_settings, tab_pages, page_owners);
    browser_workspaces.register_commands();
    overlay::HostCatalog catalog(control_plane, cef, keyboard_capture, page_owners);
    overlay::register_runtime_inventory(control_plane, cef, plugin_pages,
        page_owners, tab_pages, page_views, surface_pages, view_pages);
    overlay::register_focus_commands(control_plane, input_coordinator, tab_pages);
    overlay::register_view_commands(control_plane, input_coordinator, tab_pages);
    if (!overlay::register_view_state(control_plane, profiles.database_path().parent_path() / "views.json", &startup_error)) {
        std::cerr << "View state load failed: " << startup_error << '\n';
        return 6;
    }
    overlay::ViewFrames view_frames(control_plane, renderer);
    std::string restore_error;
    if (!control_plane.plugin_catalog().restore(&restore_error) && !restore_error.empty()) {
        std::cerr << "plugin package restore failed: " << restore_error << "\n";
    }

    overlay::NativeOutputManager native_output_manager(
        control_plane, cef, input_coordinator, renderer, dom_regions, dom_regions_mutex,
        page_views, view_pages, surface_pages, page_sizes, popup_surfaces, ime_ranges_mutex, ime_ranges,
        capture_protected);
    overlay::register_settings_commands(control_plane, runtime_settings, cef, window, output, renderer, native_output_manager);
    native_output_manager.register_commands();

    overlay::DesktopInputBridge desktop_input(
        control_plane, cef, input_coordinator, window, camera_id, desktop_output_id, desktop.x, desktop.y,
        scene_width, scene_height, dom_regions, dom_regions_mutex, page_sizes, view_pages, surface_pages, popup_surfaces);
    desktop_input.install();

    bool desktop_enabled = true;
    overlay::register_input_commands(control_plane, cef, input_coordinator, desktop_input, window, keyboard_capture, desktop_enabled, native_output_manager);

    std::string plugin_error;
    const auto plugin_root = executable_directory;
    control_plane.plugins().set_storage_root(paths.data / "plugins");

    if (!control_plane.plugins().load(plugin_root, "overlay_sample_plugin", "0.1.0", &plugin_error)) {
        std::cerr << "sample page plugin not loaded: " << plugin_error << "\n";
    }
    plugin_error.clear();
    const auto fyde_rhythm_root = executable_directory / "fyde_rhythm";
    if (std::filesystem::exists(fyde_rhythm_root / "plugin.json") && !control_plane.plugins().load(fyde_rhythm_root, "fyde_rhythm", "3.1.0-overlay.1", &plugin_error)) {
        std::cerr << "FydeRhythm input method not loaded: " << plugin_error << "\n";
    }
    std::thread manager_plugin_loader = overlay::start_builtin_script_plugins(control_plane, executable_directory);
#endif
    control_plane.set_main_thread_wake([&window] { window.wake(); });
    window.show();
    overlay::HostLoop{control_plane, window, clipboard_history, runtime_settings, plugin_pages,
        native_output_manager, keyboard_capture, input_coordinator, desktop_input, cef,
        browser_workspaces, renderer, output, view_frames, desktop_enabled, catalog,
        camera_id, desktop_output_id, page_surfaces, surface_pages, {}, 0, {}, {}, false}.run();
    control_plane.set_main_thread_wake({});

#else
    std::this_thread::sleep_for(std::chrono::seconds(1));
#endif
#if defined(OVERLAY_WITH_CEF)
    // Publish shutdown before draining/destroying host-owned objects so any
    // control request waiting on the main-thread queue can return promptly.
    control_plane.request_shutdown();
    RemoveClipboardFormatListener(static_cast<HWND>(window.native_handle()));
    control_plane.script_plugins().request_shutdown();
    if (manager_plugin_loader.joinable()) manager_plugin_loader.join();
    // The manager plugin may already have reached ready before shutdown was
    // requested.  request_shutdown() cancels in-flight loads, while ready
    // instances still need their normal stop path to close the Node process
    // and unregister callbacks before CEF is torn down.
    for (const std::string& plugin_id : control_plane.script_plugins().list()) {
        std::string plugin_stop_error;
        if (!control_plane.script_plugins().stop(plugin_id, &plugin_stop_error) && !plugin_stop_error.empty()) {
            std::cerr << "script plugin stop failed during shutdown: " << plugin_stop_error << "\n";
        }
    }
    control_plane.destroy_all_pages();
    for (const std::string& plugin_id : control_plane.plugins().list()) {
        std::string plugin_stop_error;
        if (!control_plane.plugins().stop(plugin_id, &plugin_stop_error) && !plugin_stop_error.empty()) {
            std::cerr << "plugin stop failed during shutdown: " << plugin_stop_error << "\n";
        }
    }
    cef.shutdown();
    std::string flush_error;
    if (!control_plane.workspaces().flush(&flush_error)) {
        std::cerr << "workspace shutdown save failed: " << flush_error << '\n';
        return 6;
    }
#endif
    return 0;
}

#if defined(_WIN32)
int APIENTRY wWinMain(HINSTANCE, HINSTANCE, LPWSTR, int) {
    return overlay_main();
}
#else
int main() { return overlay_main(); }
#endif
