#include <overlay/control_plane.h>
#include <overlay/browser_workspace_controller.h>
#include <overlay/cef_scene_state.h>
#include <overlay/control_server.h>
#include <overlay/cef_runtime.h>
#include <overlay/plugin_pages.h>
#include <overlay/runtime_inventory.h>
#include <overlay/desktop_input_bridge.h>
#include <overlay/input_coordinator.h>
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
#include <cmath>
#include <cstddef>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <thread>
#include <tuple>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <nlohmann/json.hpp>

#if defined(_WIN32)
#include <windows.h>
#include <windowsx.h>
#endif

namespace {

constexpr uint32_t cef_event_flags(uint32_t modifiers) {
    uint32_t flags = 0;
    if (modifiers & 1u) flags |= 1u << 1;
    if (modifiers & 2u) flags |= 1u << 2;
    if (modifiers & 4u) flags |= 1u << 3;
    if (modifiers & 8u) flags |= 1u << 7;
    return flags;
}

#if defined(OVERLAY_WITH_CEF)
using overlay::DomRegion;
using overlay::DomSnapshot;
using overlay::PopupSurface;
using overlay::compose_dom_regions;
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
    profiles.register_commands(control_plane.commands());
    control_plane.script_plugins().set_runner_path(paths.executable / "plugin_runner.mjs");
    control_plane.plugin_catalog().set_root(paths.data / "plugins");
    control_plane.plugin_catalog().set_profile_root(
        paths.data / "profiles" / ("profile-" + profiles.active()) / "plugins");
    control_plane.plugin_catalog().reserve_global_id("overlay_sample_plugin");
    control_plane.plugin_catalog().reserve_global_id("workspace-manager");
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
    const std::string trusted_manager_prefix = "file:///" +
        std::filesystem::weakly_canonical(executable_directory / "workspace_manager" / "index.html").generic_string();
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
    overlay::NativeOutputManager* native_output_manager_ptr = nullptr;
    const auto settings_json = [&runtime_settings] {
        const auto settings = runtime_settings.snapshot();
        return nlohmann::json{{"maxFrameRate", settings.max_frame_rate},
                              {"excludeFromCapture", settings.exclude_from_capture},
                              {"searchUrl", settings.search_url}, {"tabIdleMinutes", settings.tab_idle_minutes},
                              {"tabArchiveDays", settings.tab_archive_days}, {"pluginIdleMinutes", settings.plugin_idle_minutes},
                              {"clipboardRetentionDays", settings.clipboard_retention_days},
                              {"downloadDirectory", settings.download_directory}}.dump();
    };
    control_plane.commands().register_command(
        {"overlay.settings.get", "Get host runtime settings", 0},
        [settings_json](const std::string&) { return overlay::CommandResult{OVL_OK, settings_json(), {}}; }, 0);
    control_plane.commands().register_command(
        {"overlay.settings.update", "Update host and CEF runtime settings", 0},
        [&runtime_settings, &cef, &window, &output, &renderer, &native_output_manager_ptr,
         settings_json](const std::string& arguments) {
            const auto value = nlohmann::json::parse(arguments);
            const auto previous = runtime_settings.snapshot();
            auto desired = previous;
            if (value.contains("maxFrameRate")) {
                if (!value.at("maxFrameRate").is_number_unsigned())
                    return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "maxFrameRate must be an integer"};
                const auto frame_rate = value.at("maxFrameRate").get<uint64_t>();
                if (frame_rate < 1 || frame_rate > 240)
                    return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "maxFrameRate must be between 1 and 240"};
                desired.max_frame_rate = static_cast<uint32_t>(frame_rate);
            }
            if (value.contains("searchUrl")) {
                if (!value.at("searchUrl").is_string())
                    return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "searchUrl must be a string"};
                desired.search_url = value.at("searchUrl").get<std::string>();
                if (!overlay::RuntimeSettings::valid_search_url(desired.search_url))
                    return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "searchUrl must use http or https and contain {query}"};
            }
            if (value.contains("tabIdleMinutes")) {
                if (!value.at("tabIdleMinutes").is_number_unsigned())
                    return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "tabIdleMinutes must be an integer"};
                const auto minutes = value.at("tabIdleMinutes").get<uint64_t>();
                if (minutes > UINT32_MAX) return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "tabIdleMinutes is too large"};
                desired.tab_idle_minutes = static_cast<uint32_t>(minutes);
            }
            if (value.contains("tabArchiveDays")) {
                if (!value.at("tabArchiveDays").is_number_unsigned())
                    return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "tabArchiveDays must be an integer"};
                const auto days = value.at("tabArchiveDays").get<uint64_t>();
                if (days > UINT32_MAX) return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "tabArchiveDays is too large"};
                desired.tab_archive_days = static_cast<uint32_t>(days);
            }
            if (value.contains("pluginIdleMinutes")) {
                if (!value.at("pluginIdleMinutes").is_number_unsigned())
                    return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "pluginIdleMinutes must be an integer"};
                const auto minutes = value.at("pluginIdleMinutes").get<uint64_t>();
                if (minutes > UINT32_MAX) return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "pluginIdleMinutes is too large"};
                desired.plugin_idle_minutes = static_cast<uint32_t>(minutes);
            }
            if (value.contains("clipboardRetentionDays")) {
                if (!value.at("clipboardRetentionDays").is_number_unsigned())
                    return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "clipboardRetentionDays must be an integer"};
                const auto days = value.at("clipboardRetentionDays").get<uint64_t>();
                if (days < 1 || days > 3650)
                    return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "clipboardRetentionDays must be between 1 and 3650"};
                desired.clipboard_retention_days = static_cast<uint32_t>(days);
            }
            if (value.contains("downloadDirectory")) {
                if (!value.at("downloadDirectory").is_string())
                    return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "downloadDirectory must be a string"};
                desired.download_directory = value.at("downloadDirectory").get<std::string>();
            }
            if (value.contains("excludeFromCapture")) {
                if (!value.at("excludeFromCapture").is_boolean())
                    return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "excludeFromCapture must be a boolean"};
                desired.exclude_from_capture = value.at("excludeFromCapture").get<bool>();
            }
            if (!value.contains("maxFrameRate") && !value.contains("excludeFromCapture") && !value.contains("searchUrl") &&
                !value.contains("tabIdleMinutes") && !value.contains("tabArchiveDays") && !value.contains("pluginIdleMinutes") &&
                !value.contains("downloadDirectory") && !value.contains("clipboardRetentionDays"))
                return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "no supported settings were provided"};
            std::string settings_error;
            auto restore_capture = [&] {
                if (desired.exclude_from_capture == previous.exclude_from_capture) return;
                if (native_output_manager_ptr)
                    native_output_manager_ptr->set_capture_protection(previous.exclude_from_capture, nullptr);
                output.set_capture_protection(renderer, previous.exclude_from_capture, nullptr);
                window.set_capture_protection(previous.exclude_from_capture, nullptr);
                cef.set_capture_protection(previous.exclude_from_capture, nullptr);
            };
            if (desired.exclude_from_capture != previous.exclude_from_capture) {
                if (!window.set_capture_protection(desired.exclude_from_capture, &settings_error) ||
                    !output.set_capture_protection(renderer, desired.exclude_from_capture, &settings_error) ||
                    !native_output_manager_ptr ||
                    !native_output_manager_ptr->set_capture_protection(desired.exclude_from_capture, &settings_error) ||
                    !cef.set_capture_protection(desired.exclude_from_capture, &settings_error)) {
                    restore_capture();
                    return overlay::CommandResult{OVL_INTERNAL_ERROR, {}, settings_error.empty() ?
                        "failed to apply capture protection" : settings_error};
                }
            }
            cef.set_windowless_frame_rate(desired.max_frame_rate);
            cef.set_download_directory(std::filesystem::u8path(desired.download_directory));
            if (!runtime_settings.update(desired, &settings_error)) {
                cef.set_windowless_frame_rate(previous.max_frame_rate);
                cef.set_download_directory(std::filesystem::u8path(previous.download_directory));
                restore_capture();
                return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, std::move(settings_error)};
            }
            return overlay::CommandResult{OVL_OK, settings_json(), {}};
        }, 0);
    control_plane.commands().register_command(
        {"overlay.page.devtools.show", "Open CEF DevTools for a managed Page", 0},
        [&cef](const std::string& arguments) {
            const auto value = nlohmann::json::parse(arguments);
            std::string command_error;
            if (!cef.show_devtools(value.at("page").get<ovl_id>(), &command_error))
                return overlay::CommandResult{OVL_NOT_FOUND, {}, command_error};
            return overlay::CommandResult{OVL_OK, nlohmann::json{{"page", value.at("page")}, {"open", true},
                {"endpoint", "http://127.0.0.1:9222"}}.dump(), {}};
        }, 0);
    control_plane.commands().register_command(
        {"overlay.page.devtools.close", "Close CEF DevTools for a managed Page", 0},
        [&cef](const std::string& arguments) {
            const auto value = nlohmann::json::parse(arguments);
            std::string command_error;
            if (!cef.close_devtools(value.at("page").get<ovl_id>(), &command_error))
                return overlay::CommandResult{OVL_NOT_FOUND, {}, command_error};
            return overlay::CommandResult{OVL_OK, nlohmann::json{{"page", value.at("page")}, {"open", false}}.dump(), {}};
        }, 0);
    control_plane.commands().register_command(
        {"overlay.page.status", "Query CEF browser and DevTools state for a Page", 0},
        [&cef](const std::string& arguments) {
            const auto value = nlohmann::json::parse(arguments);
            overlay::CefRuntime::PageStatus status;
            std::string command_error;
            if (!cef.query_page(value.at("page").get<ovl_id>(), &status, &command_error))
                return overlay::CommandResult{OVL_NOT_FOUND, {}, command_error};
            return overlay::CommandResult{OVL_OK, nlohmann::json{
                {"page", status.page_id}, {"browserId", status.browser_id},
                {"browserCreated", status.browser_created}, {"loading", status.loading},
                {"devtools", status.devtools}, {"rendererCrashed", status.renderer_crashed},
                {"url", status.url}}.dump(), {}};
        }, 0);
    control_plane.commands().register_command(
        {"overlay.page.input.regions", "Query composed DOM input regions for a managed Page", 0},
        [&dom_regions, &dom_regions_mutex](const std::string& arguments) {
            const auto value = nlohmann::json::parse(arguments);
            const ovl_id page = value.at("page").get<ovl_id>();
            std::lock_guard lock(dom_regions_mutex);
            const auto found = dom_regions.find(page);
            if (found == dom_regions.end()) return overlay::CommandResult{OVL_NOT_FOUND, {}, "DOM input regions are unavailable"};
            nlohmann::json regions = nlohmann::json::array();
            for (const DomRegion& region : compose_dom_regions(found->second)) {
                regions.push_back({{"x", region.x}, {"y", region.y}, {"width", region.width},
                                   {"height", region.height}, {"capture", region.capture}, {"order", region.order}});
            }
            return overlay::CommandResult{OVL_OK, nlohmann::json{{"page", page}, {"width", found->second.width},
                {"height", found->second.height}, {"regions", std::move(regions)}}.dump(), {}};
        }, 0);
    overlay::PluginPages plugin_pages(control_plane, cef, input_coordinator, desktop_output_id, camera_node,
        dom_regions_mutex, page_views, page_nodes, page_surfaces, view_pages, page_sizes,
        page_owners, tab_pages, ime_ranges_mutex, ime_ranges, clipboard_history);
    auto page_creator =
        [&plugin_pages, &control_plane, &cef, &renderer, &input_coordinator, camera_node, desktop_output_id, trusted_manager_prefix, &dom_regions, &dom_regions_mutex, &ime_ranges_mutex, &ime_ranges, &page_views, &page_nodes, &page_surfaces, &page_sizes, &view_pages, &surface_pages, &page_owners, &popup_surfaces](const ovl_page_create_request* request,
                                                        ovl_page_create_response* response, const std::string& owner) {
            if (!request || !response || !request->url.data || request->url.size == 0 || request->width == 0 ||
                request->height == 0 || !std::isfinite(request->x) || !std::isfinite(request->y) ||
                !std::isfinite(request->z) || !std::isfinite(request->scale_x) ||
                !std::isfinite(request->scale_y) || !std::isfinite(request->opacity) ||
                request->opacity < 0.0f || request->opacity > 1.0f) {
                return ovl_result{OVL_INVALID_ARGUMENT, {"invalid page parameters", 23}};
            }
            const bool background = request->size >= offsetof(ovl_page_create_request, flags) + sizeof(request->flags) &&
                (request->flags & OVL_PAGE_BACKGROUND) != 0;
            const bool topmost = request->size >= offsetof(ovl_page_create_request, flags) + sizeof(request->flags) &&
                (request->flags & OVL_PAGE_TOPMOST) != 0;
            const ovl_id parent = request->parent_node ? request->parent_node : camera_node;
            const ovl_id node = background ? 0 : control_plane.scene().create_node(parent, "page");
            const ovl_id surface = control_plane.scene().create_surface("cef", request->width, request->height);
            if ((!background && !node) || !surface) {
                if (node) control_plane.scene().destroy(node);
                if (surface) control_plane.scene().destroy(surface);
                return ovl_result{OVL_INTERNAL_ERROR, {"scene allocation failed", 23}};
            }
            ovl_id view = 0;
            if (!background) {
            overlay::Transform transform = overlay::Transform::identity();
            transform.matrix[0] = request->scale_x > 0.0f ? request->scale_x : static_cast<float>(request->width);
            transform.matrix[5] = request->scale_y > 0.0f ? request->scale_y : static_cast<float>(request->height);
            transform.matrix[12] = request->x;
            transform.matrix[13] = request->y;
            transform.matrix[14] = request->z;
            if (!control_plane.scene().update_node(node, transform, 0, true)) {
                control_plane.scene().destroy(node);
                control_plane.scene().destroy(surface);
                return ovl_result{OVL_INTERNAL_ERROR, {"node initialization failed", 25}};
            }
            view = control_plane.scene().create_view(node, surface);
            if (!view || !control_plane.scene().update_view(view, request->opacity, true, true, topmost)) {
                control_plane.scene().destroy(node);
                control_plane.scene().destroy(surface);
                return ovl_result{OVL_INTERNAL_ERROR, {"view allocation failed", 22}};
            }
            // Native plugin pages retain the historical desktop default. Script
            // pages are unplaced until their owner explicitly attaches them;
            // this keeps a manager page from briefly becoming a desktop overlay
            // while it is being attached to its native window.
            if (control_plane.plugins().is_plugin_caller(owner) &&
                !control_plane.scene().bind_view_output(view, desktop_output_id)) {
                if (view) control_plane.scene().destroy(view);
                if (node) control_plane.scene().destroy(node);
                control_plane.scene().destroy(surface);
                return ovl_result{OVL_INTERNAL_ERROR, {"IME view binding failed", 23}};
            }
            }
            std::string url(request->url.data, request->url.size);
            const auto host_api_policy = [trusted_manager_prefix](const std::string& candidate) {
                return candidate.rfind(trusted_manager_prefix, 0) == 0 &&
                    (candidate.size() == trusted_manager_prefix.size() ||
                     candidate[trusted_manager_prefix.size()] == '?' || candidate[trusted_manager_prefix.size()] == '#');
            };
            const bool manager_page = owner == "workspace-manager" && host_api_policy(url);
            const std::string plugin_origin = "ovl-plugin://" + owner + "/";
            const bool plugin_page = control_plane.plugins().is_plugin_caller(owner) && url.starts_with(plugin_origin);
            const bool expose_host_api = manager_page || plugin_page;
            const auto page_host_api_policy = [manager_page, plugin_page, host_api_policy, plugin_origin](const std::string& candidate) {
                return (manager_page && host_api_policy(candidate)) || (plugin_page && candidate.starts_with(plugin_origin));
            };
            int64_t browser_id = 0;
            std::string page_error;
            const bool created = cef.create_page(
                url, request->width, request->height,
                [&control_plane, &renderer, &dom_regions_mutex, &page_surfaces, &popup_surfaces](const overlay::CefAcceleratedFrame& frame) {
                    ovl_id target_surface{};
                    // Keep the lookup and import together: Page destruction
                    // removes the mapping and releases the GPU surface under
                    // this same lock, so a late CEF frame cannot recreate it.
                    std::lock_guard lock(dom_regions_mutex);
                    if (frame.element_type == 0) {
                        const auto found = page_surfaces.find(static_cast<ovl_id>(frame.browser_id));
                        if (found != page_surfaces.end()) target_surface = found->second;
                    } else {
                        const auto found = popup_surfaces.find(static_cast<ovl_id>(frame.browser_id));
                        if (found != popup_surfaces.end()) target_surface = found->second.surface;
                    }
                    if (!target_surface || frame.width == 0 || frame.height == 0) return;
                    std::string frame_error;
                    if (!renderer.copy_cef_shared_texture(target_surface, frame.shared_texture_handle,
                                                          frame.width, frame.height, &frame_error)) {
                        std::cerr << "CEF surface import failed (page " << frame.browser_id << ", element " << frame.element_type << "): " << frame_error << "\n";
                        return;
                    }
                    control_plane.scene().update_surface(target_surface, frame.width, frame.height, frame.sequence);
                },
                [&dom_regions, &dom_regions_mutex](int64_t page, const std::string& payload) {
                    try {
                        const auto value = nlohmann::json::parse(payload);
                        DomSnapshot::Frame frame;
                        frame.id = value.value("frameId", std::string{});
                        if (value.value("detached", false)) {
                            if (!frame.id.empty()) {
                                std::lock_guard lock(dom_regions_mutex);
                                if (const auto snapshot = dom_regions.find(static_cast<ovl_id>(page));
                                    snapshot != dom_regions.end()) {
                                    snapshot->second.frames.erase(frame.id);
                                }
                            }
                            return;
                        }
                        frame.parent = value.value("parentFrameId", std::string{});
                        frame.embed_x = value.value("embedX", 0.0f);
                        frame.embed_y = value.value("embedY", 0.0f);
                        if (frame.id.empty()) return;
                        for (const auto& region : value.value("regions", nlohmann::json::array())) {
                            const std::string mode = region.value("mode", "inherit");
                            const bool input_declared = region.value("inputDeclared", mode != "inherit");
                            const std::string window_action = region.value("windowAction", region.value("window", std::string{}));
                            if (!input_declared && window_action.empty()) continue;
                            frame.regions.push_back(DomRegion{
                                region.value("x", 0.0f), region.value("y", 0.0f),
                                region.value("w", 0.0f), region.value("h", 0.0f),
                                mode == "capture", input_declared, region.value("order", 0), window_action});
                        }
                        std::lock_guard lock(dom_regions_mutex);
                        DomSnapshot& snapshot = dom_regions[static_cast<ovl_id>(page)];
                        if (const auto previous = snapshot.frames.find(frame.id); previous != snapshot.frames.end())
                            frame.sequence = previous->second.sequence;
                        else
                            frame.sequence = snapshot.next_sequence++;
                        if (value.value("mainFrame", false)) {
                            snapshot.width = value.value("width", 0.0f);
                            snapshot.height = value.value("height", 0.0f);
                        }
                        snapshot.frames[frame.id] = std::move(frame);
                    } catch (const std::exception& exception) {
                        std::cerr << "invalid DOM input region snapshot: " << exception.what() << "\n";
                    }
                }, [&input_coordinator](int64_t page, bool focused) {
                    input_coordinator.set_page_text_focus(static_cast<ovl_id>(page), focused);
                }, [&ime_ranges_mutex, &ime_ranges](int64_t page, int x, int y, int width, int height) {
                    std::lock_guard lock(ime_ranges_mutex);
                    ime_ranges[static_cast<ovl_id>(page)] = RECT{x, y, x + width, y + height};
                }, [&control_plane, &input_coordinator, &dom_regions_mutex, &page_views, &page_sizes, &view_pages, &popup_surfaces](int64_t raw_page, bool show, int x, int y, uint32_t width, uint32_t height) {
                    const ovl_id page = static_cast<ovl_id>(raw_page);
                    std::lock_guard lock(dom_regions_mutex);
                    const auto existing = popup_surfaces.find(page);
                    if (!show) {
                        if (existing != popup_surfaces.end()) control_plane.scene().update_view(existing->second.view, 1.0f, true, false);
                        return;
                    }
                    if (width == 0 || height == 0) return;
                    const auto scene = control_plane.scene().snapshot();
                    const auto focused = input_coordinator.active_target();
                    ovl_id source_view = focused && focused->page == page ? focused->view :
                        (page_views.contains(page) ? page_views.at(page) : 0);
                    // A popup receives the click itself, so focus may point at
                    // the popup View. Resolve that View back to its page View
                    // before creating/reparenting the popup surface.
                    if (const auto popup_it = popup_surfaces.find(page); popup_it != popup_surfaces.end() &&
                        popup_it->second.view == source_view) {
                        const auto popup_node = std::find_if(scene.nodes.begin(), scene.nodes.end(),
                            [&](const auto& node) { return node.id == popup_it->second.node; });
                        if (popup_node != scene.nodes.end()) {
                            const auto parent_view = std::find_if(scene.views.begin(), scene.views.end(),
                                [&](const auto& view) { return view.node == popup_node->parent && view.id != source_view; });
                            if (parent_view != scene.views.end()) source_view = parent_view->id;
                        }
                    }
                    const auto source = std::find_if(scene.views.begin(), scene.views.end(),
                        [source_view](const auto& view) { return view.id == source_view; });
                    if (source == scene.views.end()) return;
                    const auto size = page_sizes.find(page);
                    if (size == page_sizes.end() || !size->second.first || !size->second.second) return;
                    PopupSurface& popup = popup_surfaces[page];
                    if (!popup.surface) {
                        popup.node = control_plane.scene().create_node(source->node, "cef-popup");
                        popup.surface = control_plane.scene().create_surface("cef.popup", width, height);
                        popup.view = control_plane.scene().create_view(popup.node, popup.surface);
                        if (!popup.node || !popup.surface || !popup.view) {
                            if (popup.view) control_plane.scene().destroy(popup.view);
                            if (popup.node) control_plane.scene().destroy(popup.node);
                            if (popup.surface) control_plane.scene().destroy(popup.surface);
                            popup = {};
                            return;
                        }
                        view_pages[popup.view] = page;
                    }
                    control_plane.scene().reparent_node(popup.node, source->node);
                    control_plane.scene().bind_view_output(popup.view, source->output);
                    popup.x = x; popup.y = y; popup.width = width; popup.height = height;
                    overlay::Transform transform = overlay::Transform::identity();
                    // The popup is a child of the Page node, whose transform is
                    // already expressed in page pixels. Use normalized Page-local coordinates.
                    const float page_width = static_cast<float>(size->second.first);
                    const float page_height = static_cast<float>(size->second.second);
                    transform.matrix[0] = static_cast<float>(width) / page_width;
                    transform.matrix[5] = static_cast<float>(height) / page_height;
                    transform.matrix[12] = (static_cast<float>(x) + static_cast<float>(width) * 0.5f) / page_width - 0.5f;
                    transform.matrix[13] = 0.5f - (static_cast<float>(y) + static_cast<float>(height) * 0.5f) / page_height;
                    transform.matrix[14] = 1.0f;
                    control_plane.scene().update_node(popup.node, transform, 1000, true);
                    control_plane.scene().update_view(popup.view, 1.0f, true, true);
                }, &browser_id, &page_error,
                expose_host_api,
                [&plugin_pages, owner, manager_page](int64_t page, const std::string& command, const std::string& arguments) {
                    return plugin_pages.host_call(static_cast<ovl_id>(page), owner, manager_page, command, arguments);
                },
                 page_host_api_policy);
            if (!created) {
                if (view) control_plane.scene().destroy(view);
                if (node) control_plane.scene().destroy(node);
                control_plane.scene().destroy(surface);
                return ovl_result{OVL_INTERNAL_ERROR, {"CEF page creation failed", 25}};
            }
            response->page = static_cast<ovl_id>(browser_id);
            response->surface = surface;
            response->node = node;
            response->view = view;
            if (response->size >= offsetof(ovl_page_create_response, output) + sizeof(response->output))
                response->output = background ? 0 : (owner.empty() ? 0 : desktop_output_id);
            {
                std::lock_guard lock(dom_regions_mutex);
                if (view) page_views[response->page] = view;
                if (node) page_nodes[response->page] = node;
                page_surfaces[response->page] = surface;
                surface_pages[surface] = response->page;
                page_owners[response->page] = owner;
                page_sizes[response->page] = {request->width, request->height};
                if (view) view_pages[view] = response->page;
            }
            plugin_pages.created(response->page, background, topmost);
            return ovl_result{OVL_OK, {nullptr, 0}};
        };
    auto page_destroyer =
        [&plugin_pages, &control_plane, &cef, &renderer, &input_coordinator, &dom_regions, &dom_regions_mutex, &ime_ranges_mutex, &ime_ranges, &page_views, &page_nodes, &page_surfaces, &page_sizes, &view_pages, &surface_pages, &page_owners, &popup_surfaces](const ovl_page_destroy_request* request) {
            if (!request) return ovl_result{OVL_INVALID_ARGUMENT, {"invalid page destroy request", 28}};
            std::string error;
            overlay::CefRuntime::PageStatus existing;
            if (cef.query_page(static_cast<int64_t>(request->page), &existing) &&
                !cef.close_page(static_cast<int64_t>(request->page), &error)) {
                return ovl_result{OVL_NOT_FOUND, {"CEF page close failed", 21}};
            }
            input_coordinator.remove_page(request->page);
            const auto live_view = page_views.find(request->page);
            const auto live_node = page_nodes.find(request->page);
            if (live_view != page_views.end()) {
                control_plane.scene().destroy(live_view->second);
                view_pages.erase(live_view->second);
            }
            if (live_node != page_nodes.end()) control_plane.scene().destroy(live_node->second);
            plugin_pages.removed(request->page);
            control_plane.scene().destroy(request->surface);
            {
                std::lock_guard lock(dom_regions_mutex);
                const auto popup = popup_surfaces.find(request->page);
                if (popup != popup_surfaces.end()) {
                    control_plane.scene().destroy(popup->second.view);
                    control_plane.scene().destroy(popup->second.node);
                    control_plane.scene().destroy(popup->second.surface);
                    renderer.release_surface(popup->second.surface);
                    view_pages.erase(popup->second.view);
                    popup_surfaces.erase(popup);
                }
                page_views.erase(request->page);
                page_owners.erase(request->page);
                page_nodes.erase(request->page);
                page_surfaces.erase(request->page);
                surface_pages.erase(request->surface);
                renderer.release_surface(request->surface);
                page_sizes.erase(request->page);
                view_pages.erase(request->view);
                dom_regions.erase(request->page);
            }
            {
                std::lock_guard lock(ime_ranges_mutex);
                ime_ranges.erase(request->page);
            }
            return ovl_result{OVL_OK, {nullptr, 0}};
        };
    auto page_resizer =
        [&control_plane, &cef, &dom_regions_mutex, &page_surfaces, &page_sizes, &page_views, &popup_surfaces](const ovl_page_resize_request* request) {
            if (!request || request->width == 0 || request->height == 0) {
                return ovl_result{OVL_INVALID_ARGUMENT, {"invalid page resize request", 27}};
            }
            uint32_t width = request->width, height = request->height;
            // A desktop overlay is the authoritative renderer for a Page. The
            // manager or another native consumer may request a different
            // viewport, but changing that consumer must never stretch a Page
            // that is currently pinned into the overlay.
            ovl_id surface{};
            ovl_id primary_view{};
            {
                std::lock_guard lock(dom_regions_mutex);
                const auto found = page_surfaces.find(request->page);
                if (found == page_surfaces.end()) return ovl_result{OVL_NOT_FOUND, {"page not found", 14}};
                surface = found->second;
                if (const auto view = page_views.find(request->page); view != page_views.end()) primary_view = view->second;
            }
            const auto scene = control_plane.scene().snapshot();
            const overlay::View* overlay_view = nullptr;
            for (const auto& view : scene.views) {
                if (view.surface != surface || !view.output) continue;
                const auto output = std::find_if(scene.outputs.begin(), scene.outputs.end(),
                    [id = view.output](const auto& item) { return item.id == id && item.kind == "desktop.overlay"; });
                if (output == scene.outputs.end()) continue;
                if (view.id == primary_view) { overlay_view = &view; break; }
                if (!overlay_view) overlay_view = &view;
            }
            if (overlay_view) {
                const auto node = std::find_if(scene.nodes.begin(), scene.nodes.end(),
                    [id = overlay_view->node](const auto& item) { return item.id == id; });
                if (node != scene.nodes.end()) {
                    const float overlay_width = std::hypot(node->local_transform.matrix[0], node->local_transform.matrix[1], node->local_transform.matrix[2]);
                    const float overlay_height = std::hypot(node->local_transform.matrix[4], node->local_transform.matrix[5], node->local_transform.matrix[6]);
                    if (std::isfinite(overlay_width) && std::isfinite(overlay_height) && overlay_width >= 1.0f && overlay_height >= 1.0f) {
                        width = static_cast<uint32_t>(std::lround(overlay_width));
                        height = static_cast<uint32_t>(std::lround(overlay_height));
                    }
                }
            }
            {
                std::lock_guard lock(dom_regions_mutex);
                const auto current = page_sizes.find(request->page);
                if (current != page_sizes.end() && current->second == std::pair{width, height})
                    return ovl_result{OVL_OK, {nullptr, 0}};
            }
            if (!cef.resize_page(static_cast<int64_t>(request->page), width, height)) {
                return ovl_result{OVL_NOT_FOUND, {"CEF page not found", 18}};
            }
            control_plane.scene().update_surface(surface, width, height, 0);
            std::lock_guard lock(dom_regions_mutex);
            page_sizes[request->page] = {width, height};
            if (const auto popup = popup_surfaces.find(request->page); popup != popup_surfaces.end()) {
                control_plane.scene().update_view(popup->second.view, 1.0f, true, false);
            }
            return ovl_result{OVL_OK, {nullptr, 0}};
        };
    auto page_navigator =
        [&cef, &dom_regions_mutex, &page_surfaces](const ovl_page_navigate_request* request) {
            if (!request || !request->url.data || request->url.size == 0) {
                return ovl_result{OVL_INVALID_ARGUMENT, {"invalid page navigation request", 32}};
            }
            {
                std::lock_guard lock(dom_regions_mutex);
                if (!page_surfaces.contains(request->page)) return ovl_result{OVL_NOT_FOUND, {"page not found", 14}};
            }
            const std::string url(request->url.data, request->url.size);
            return cef.navigate_page(static_cast<int64_t>(request->page), url)
                ? ovl_result{OVL_OK, {nullptr, 0}}
                : ovl_result{OVL_NOT_FOUND, {"CEF page not found", 18}};
        };
    control_plane.set_page_backend(page_creator, page_destroyer, page_resizer, page_navigator);
    control_plane.plugins().set_page_creator(page_creator);
    control_plane.plugins().set_page_destroyer(page_destroyer);
    control_plane.plugins().set_page_resizer(page_resizer);
    control_plane.plugins().set_page_navigator(page_navigator);
    control_plane.plugins().set_resource_registrar([&cef](const std::string& id, const std::filesystem::path& root) {
        if (!cef.register_plugin_resources(id, root)) std::cerr << "plugin resource origin registration failed: " << id << "\n";
    });
    plugin_pages.bind();
    window.set_clipboard_callback([&clipboard_history] { clipboard_history.changed(); });
    if (!AddClipboardFormatListener(static_cast<HWND>(window.native_handle())))
        std::cerr << "clipboard listener registration failed: " << GetLastError() << "\n";
    clipboard_history.changed();
    overlay::BrowserWorkspaceController browser_workspaces(control_plane, cef, browser_history, runtime_settings, tab_pages, page_owners);
    browser_workspaces.register_commands();
    overlay::register_runtime_inventory(control_plane, cef, plugin_pages,
        page_owners, tab_pages, surface_pages, view_pages);
    std::string restore_error;
    if (!control_plane.plugin_catalog().restore(&restore_error) && !restore_error.empty()) {
        std::cerr << "plugin package restore failed: " << restore_error << "\n";
    }

    overlay::NativeOutputManager native_output_manager(
        control_plane, cef, input_coordinator, renderer, dom_regions, dom_regions_mutex,
        page_views, view_pages, surface_pages, page_sizes, popup_surfaces, ime_ranges_mutex, ime_ranges,
        capture_protected);
    native_output_manager_ptr = &native_output_manager;
    native_output_manager.register_commands();

    overlay::DesktopInputBridge desktop_input(
        control_plane, cef, input_coordinator, window, camera_id, desktop_output_id, desktop.x, desktop.y,
        scene_width, scene_height, dom_regions, dom_regions_mutex, page_sizes, view_pages, surface_pages, popup_surfaces);
    desktop_input.install();

    control_plane.commands().register_command(
        {"overlay.input.shared.set", "Set simultaneous overlay and foreground-app keyboard input", OVL_COMMAND_ARGUMENT_BOOL},
        [&input_coordinator](const std::string& arguments) {
            const auto value = nlohmann::json::parse(arguments);
            input_coordinator.set_shared_input(value.get<bool>());
            return overlay::CommandResult{OVL_OK, nlohmann::json(input_coordinator.shared_input()).dump(), {}};
        }, 0);
    control_plane.commands().register_command(
        {"overlay.input.shared.get", "Return simultaneous keyboard input state", 0},
        [&input_coordinator](const std::string&) {
            return overlay::CommandResult{OVL_OK, nlohmann::json(input_coordinator.shared_input()).dump(), {}};
        }, 0);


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
    std::thread manager_plugin_loader([&] {
        std::string manager_error;
        if (!control_plane.script_plugins().load(executable_directory / "workspace_manager", "workspace-manager", "0.1.0", &manager_error))
            std::cerr << "workspace manager plugin not loaded: " << manager_error << "\n";
    });
#endif
    window.show();
    using Clock = std::chrono::steady_clock;
    auto next_external_frame = Clock::now();
    auto next_frame_deadline = next_external_frame;
    auto next_session_flush = next_external_frame;
    std::string last_session_error;
    uint64_t last_render_generation = 0;
    uint64_t last_render_surface_generation = 0;
    uint64_t last_focus_generation = 0;
    bool browser_pages_restored = false;
    while (!window.should_close() && !control_plane.shutdown_requested()) {
        window.pump_messages();
        if (clipboard_history.tick(runtime_settings.snapshot().clipboard_retention_days))
            plugin_pages.clipboard_changed();
        native_output_manager.collect_closed();
        control_plane.begin_frame();
        control_plane.drain_main_thread_tasks();
        plugin_pages.tick();
        const auto frame_snapshot = control_plane.scene().snapshot();
        control_plane.frame_applied(frame_snapshot.generation);
        const auto max_frame_rate = runtime_settings.snapshot().max_frame_rate;
        const auto frame_interval = std::chrono::duration_cast<Clock::duration>(
            std::chrono::duration<double>(1.0 / static_cast<double>(max_frame_rate)));
        const auto now = Clock::now();
        if (now >= next_session_flush) {
            std::string storage_error;
            if (!control_plane.workspaces().flush(&storage_error)) {
                if (storage_error != last_session_error) std::cerr << "workspace save failed: " << storage_error << '\n';
            }
            last_session_error = std::move(storage_error);
            next_session_flush = now + std::chrono::milliseconds(500);
        }
        if (now >= next_external_frame) {
            std::unordered_set<ovl_id> consuming_pages;
            for (const auto& view : frame_snapshot.views) {
                if (view.output == 0 || !view.visible) continue;
                const auto consuming_output = std::find_if(frame_snapshot.outputs.begin(), frame_snapshot.outputs.end(),
                    [&](const auto& item) { return item.id == view.output; });
                if (consuming_output == frame_snapshot.outputs.end() ||
                    (consuming_output->id != desktop_output_id && native_output_manager_ptr &&
                     !native_output_manager_ptr->output_visible(consuming_output->id))) continue;
                auto node = std::find_if(frame_snapshot.nodes.begin(), frame_snapshot.nodes.end(),
                    [&](const auto& item) { return item.id == view.node; });
                bool visible = true;
                while (node != frame_snapshot.nodes.end()) {
                    if (!node->visible) { visible = false; break; }
                    const ovl_id parent = node->parent;
                    if (!parent) break;
                    node = std::find_if(frame_snapshot.nodes.begin(), frame_snapshot.nodes.end(),
                        [parent](const auto& item) { return item.id == parent; });
                }
                if (!visible || node == frame_snapshot.nodes.end()) continue;
                if (const auto found = surface_pages.find(view.surface); found != surface_pages.end()) consuming_pages.insert(found->second);
            }
            for (const auto& [page, surface] : page_surfaces) {
                (void)surface;
                const bool visible = consuming_pages.contains(page);
                cef.set_page_visible(page, visible || plugin_pages.background(page));
            }
            browser_workspaces.tick(consuming_pages, std::chrono::system_clock::now());
            next_external_frame = now + frame_interval;
        }
        const auto input_events = window.drain_input_events();
        for (const auto& raw : input_events) {
            if (raw.kind == overlay::platform::InputEventKind::MouseButton)
                desktop_input.raw_mouse_button(raw.flags, raw.screen_x, raw.screen_y);
            overlay::RoutedInputKind kind = overlay::RoutedInputKind::MouseMove;
            switch (raw.kind) {
            case overlay::platform::InputEventKind::MouseButton: kind = overlay::RoutedInputKind::MouseButton; break;
            case overlay::platform::InputEventKind::MouseWheel: kind = overlay::RoutedInputKind::MouseWheel; break;
            case overlay::platform::InputEventKind::Keyboard: kind = overlay::RoutedInputKind::Keyboard; break;
            default: break;
            }
            const bool pressed = kind != overlay::RoutedInputKind::Keyboard || (raw.flags & RI_KEY_BREAK) == 0;
            input_coordinator.dispatch_raw({kind, raw.flags, raw.code, raw.value_x, raw.value_y,
                raw.timestamp, 0, pressed});
        }
#if defined(OVERLAY_WITH_CEF)
        cef.pump();
        // CEF must process its initial browser-context work before restoring
        // persisted tabs. Creating a browser while CefInitialize is still
        // draining startup tasks can leave Chromium's ZIP/component loader
        // with a null service and crash inside CefDoMessageLoopWork.
        if (!browser_pages_restored) {
            browser_workspaces.restore_pages();
            browser_pages_restored = true;
        }
#endif
        const auto focus_snapshot = input_coordinator.input_focus();
        const bool frame_dirty = frame_snapshot.generation != last_render_generation ||
            frame_snapshot.surface_generation != last_render_surface_generation ||
            focus_snapshot.generation != last_focus_generation;
        if (frame_dirty) {
            if (output.begin_frame(renderer, &error) &&
                renderer.render(frame_snapshot, camera_id, desktop_output_id, &error,
                    focus_snapshot.active && focus_snapshot.active->domain == overlay::InputDomain::DesktopOverlay
                        ? focus_snapshot.active->view : 0)) {
                control_plane.frame_ready(frame_snapshot.generation);
                if (output.present(&error)) control_plane.frame_presented(frame_snapshot.generation);
                else control_plane.frame_failed(error);
            } else {
                control_plane.frame_failed(error);
            }
            last_render_generation = frame_snapshot.generation;
            last_render_surface_generation = frame_snapshot.surface_generation;
            last_focus_generation = focus_snapshot.generation;
            native_output_manager.render(frame_snapshot);
        }
        next_frame_deadline += frame_interval;
        const auto frame_finished = Clock::now();
        if (next_frame_deadline < frame_finished) next_frame_deadline = frame_finished;
        std::this_thread::sleep_until(next_frame_deadline);
    }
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
