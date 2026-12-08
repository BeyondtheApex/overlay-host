#include <overlay/settings_commands.h>
#include <nlohmann/json.hpp>
#include <cmath>
namespace overlay {
void register_settings_commands(ControlPlane& control_plane, RuntimeSettings& runtime_settings, CefRuntime& cef, platform::OverlayWindow& window, platform::DirectCompositionOutput& output, RenderCore& renderer, NativeOutputManager& native_output_manager, DesktopInputBridge& desktop_input, InputCoordinator& input) {
    const auto settings_json = [&runtime_settings] {
        const auto settings = runtime_settings.snapshot();
        return nlohmann::json{{"maxFrameRate", settings.max_frame_rate},
                              {"globalOpacity", settings.global_opacity},
                              {"excludeFromCapture", settings.exclude_from_capture},
                              {"sharedInput", settings.shared_input},
                              {"sharedMouseInput", settings.shared_mouse_input},
                              {"desktopViewBounds", settings.desktop_view_bounds.bounds},
                              {"searchUrl", settings.search_url}, {"tabIdleMinutes", settings.tab_idle_minutes},
                              {"tabArchiveDays", settings.tab_archive_days}, {"pluginIdleMinutes", settings.plugin_idle_minutes},
                              {"clipboardRetentionDays", settings.clipboard_retention_days},
                              {"downloadDirectory", settings.download_directory}}.dump();
    };
    control_plane.commands().register_command(
        {"overlay.settings.get", "Get host runtime settings", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [settings_json](const std::string&) { return overlay::CommandResult{OVL_OK, settings_json(), {}}; }, 0);
    control_plane.commands().register_command(
        {"overlay.settings.update", "Update host and CEF runtime settings", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"clipboardRetentionDays":{"type":"integer","minimum":0,"maximum":4294967295,"description":"Days to retain clipboard history; zero disables automatic expiration."},"desktopViewBounds":{"type":"array","items":{"type":"number","minimum":0,"maximum":1},"minItems":4,"maxItems":4,"description":"Normalized desktop bounds [left, top, right, bottom]; must satisfy 0 <= left < right <= 1 and 0 <= top < bottom <= 1."},"downloadDirectory":{"type":"string","description":"Directory used for downloaded files."},"excludeFromCapture":{"type":"boolean","description":"Whether Overlay windows should be excluded from supported screen-capture APIs."},"globalOpacity":{"type":"number","minimum":0,"maximum":1,"description":"Opacity of the final Slang-rendered output across desktop and native windows; 0 is invisible, 1 is unchanged."},"maxFrameRate":{"type":"integer","minimum":1,"maximum":240,"description":"Maximum rendering rate in frames per second (1\u2013240)."},"pluginIdleMinutes":{"type":"integer","minimum":0,"maximum":4294967295,"description":"Minutes before idle plugin cleanup; zero disables the timeout."},"sharedMouseInput":{"type":"boolean","description":"Whether Overlay and underlying system windows receive simultaneous mouse input; persisted independently of keyboard sharing."},"sharedInput":{"type":"boolean","description":"Whether Overlay and the foreground system window receive simultaneous keyboard input; persisted independently of mouse sharing."},"searchUrl":{"type":"string","description":"HTTP(S) search URL template containing the literal {query} placeholder."},"tabArchiveDays":{"type":"integer","minimum":0,"maximum":4294967295,"description":"Days before inactive tabs are archived; zero disables automatic archival."},"tabIdleMinutes":{"type":"integer","minimum":0,"maximum":4294967295,"description":"Minutes before idle browser tabs are suspended; zero disables suspension."}},"type":"object"})"},
        [&control_plane, &runtime_settings, &cef, &window, &output, &renderer, &native_output_manager, &desktop_input, &input,
         settings_json](const std::string& arguments) {
            const auto value = nlohmann::json::parse(arguments);
            const auto previous = runtime_settings.snapshot();
            auto desired = previous;
            if (value.contains("sharedInput")) {
                if (!value.at("sharedInput").is_boolean())
                    return CommandResult{OVL_INVALID_ARGUMENT, {}, "sharedInput must be a boolean"};
                desired.shared_input = value.at("sharedInput").get<bool>();
            }
            if (value.contains("sharedMouseInput")) {
                if (!value.at("sharedMouseInput").is_boolean())
                    return CommandResult{OVL_INVALID_ARGUMENT, {}, "sharedMouseInput must be a boolean"};
                desired.shared_mouse_input = value.at("sharedMouseInput").get<bool>();
            }
            if (value.contains("globalOpacity")) {
                if (!value.at("globalOpacity").is_number())
                    return CommandResult{OVL_INVALID_ARGUMENT, {}, "globalOpacity must be a number"};
                desired.global_opacity = value.at("globalOpacity").get<float>();
                if (!std::isfinite(desired.global_opacity) || desired.global_opacity < 0.0f || desired.global_opacity > 1.0f)
                    return CommandResult{OVL_INVALID_ARGUMENT, {}, "globalOpacity must be between 0 and 1"};
            }
            if (value.contains("desktopViewBounds")) {
                const auto& bounds = value.at("desktopViewBounds");
                if (!bounds.is_array() || bounds.size() != 4 ||
                    !std::all_of(bounds.begin(), bounds.end(), [](const auto& v) { return v.is_number(); }))
                    return CommandResult{OVL_INVALID_ARGUMENT, {}, "desktopViewBounds requires four numbers: left, top, right, bottom"};
                desired.desktop_view_bounds.bounds = bounds.get<std::array<float, 4>>();
                if (!desired.desktop_view_bounds.valid())
                    return CommandResult{OVL_INVALID_ARGUMENT, {}, "desktopViewBounds must satisfy 0 <= left < right <= 1 and 0 <= top < bottom <= 1"};
            }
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
                !value.contains("downloadDirectory") && !value.contains("clipboardRetentionDays") && !value.contains("desktopViewBounds") &&
                !value.contains("globalOpacity") && !value.contains("sharedInput") && !value.contains("sharedMouseInput"))
                return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "no supported settings were provided"};
            std::string settings_error;
            auto restore_capture = [&] {
                if (desired.exclude_from_capture == previous.exclude_from_capture) return;
                native_output_manager.set_capture_protection(previous.exclude_from_capture, nullptr);
                output.set_capture_protection(renderer, previous.exclude_from_capture, nullptr);
                window.set_capture_protection(previous.exclude_from_capture, nullptr);
                cef.set_capture_protection(previous.exclude_from_capture, nullptr);
            };
            if (desired.exclude_from_capture != previous.exclude_from_capture) {
                if (!window.set_capture_protection(desired.exclude_from_capture, &settings_error) ||
                    !output.set_capture_protection(renderer, desired.exclude_from_capture, &settings_error) ||
                    !native_output_manager.set_capture_protection(desired.exclude_from_capture, &settings_error) ||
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
            renderer.set_global_opacity(desired.global_opacity);
            desktop_input.set_shared_mouse(desired.shared_mouse_input);
            input.set_shared_input(desired.shared_input);
            if (desired.desktop_view_bounds != previous.desktop_view_bounds)
                for (const auto& destination : control_plane.scene().snapshot().outputs)
                    if (destination.kind == "desktop.overlay")
                        control_plane.scene().set_output_clip(destination.id, desired.desktop_view_bounds);
            return overlay::CommandResult{OVL_OK, settings_json(), {}};
        }, 0);
}
}
