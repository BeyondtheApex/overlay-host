#include <overlay/input_commands.h>
#include <overlay/host_defaults.h>
#include <nlohmann/json.hpp>
#include <vector>
namespace overlay {
void register_input_commands(ControlPlane& control_plane, CefRuntime& cef, InputCoordinator& input_coordinator, DesktopInputBridge& desktop_input, platform::OverlayWindow& window, platform::KeyboardCaptureHook& keyboard_capture, bool& desktop_enabled, NativeOutputManager& native_outputs) {
    control_plane.commands().register_command(
        {"overlay.input.pointer", "Query pointer Output coordinates and direct scene hit; optionally exclude Views", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"exclude":{"type":"array","items":{"type":"integer","minimum":1},"description":"View IDs to exclude from scene hit testing."}},"type":"object"})"},
        [&](const std::string& arguments) {
            using nlohmann::json;
            POINT point{};
            if (!GetCursorPos(&point)) return CommandResult{OVL_INTERNAL_ERROR, {}, "pointer position unavailable"};
            POINT desktop_point = point;
            const bool desktop_on_top = GetAncestor(WindowFromPoint(point), GA_ROOT) ==
                static_cast<HWND>(window.native_handle());
            const auto excluded = json::parse(arguments).value("exclude", std::vector<ovl_id>{});
            auto output_id = native_outputs.output_at(point, window.native_handle());
            const auto scene = control_plane.scene().snapshot();
            if (!output_id && desktop_enabled) {
                for (const auto& output : scene.outputs)
                    if (output.kind == "desktop.overlay") { output_id = output.id; break; }
                if (!ScreenToClient(static_cast<HWND>(window.native_handle()), &point)) output_id = 0;
            }
            json result{{"output", output_id}, {"x", point.x}, {"y", point.y},
                        {"leftDown", (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0}, {"view", 0}};
            const auto focus = input_coordinator.active_target();
            // Desktop content is rendered above native windows when its HWND
            // is on top. Excluding a mask must not select a covered native View.
            if (output_id && desktop_enabled && desktop_on_top &&
                ScreenToClient(static_cast<HWND>(window.native_handle()), &desktop_point)) {
                for (const auto& output : scene.outputs) {
                    if (output.kind != "desktop.overlay" || output.id == output_id) continue;
                    const auto hit = control_plane.scene().pick(output.camera, static_cast<float>(desktop_point.x),
                        static_cast<float>(desktop_point.y), output.width, output.height, output.id, 0,
                        focus && focus->output == output.id ? focus->view : 0, excluded);
                    if (hit) {
                        result["output"] = output.id; result["x"] = desktop_point.x; result["y"] = desktop_point.y;
                        result["view"] = hit->view;
                        return CommandResult{OVL_OK, result.dump(), {}};
                    }
                    break;
                }
            }
            for (const auto& output : scene.outputs) {
                if (output.id != output_id) continue;
                const auto hit = control_plane.scene().pick(output.camera, static_cast<float>(point.x),
                    static_cast<float>(point.y), output.width, output.height, output.id, 0,
                    focus && focus->output == output.id ? focus->view : 0, excluded);
                if (hit) result["view"] = hit->view;
                break;
            }
            return CommandResult{OVL_OK, result.dump(), {}};
        }, 0);
    control_plane.commands().register_command(
        {"overlay.enabled.get", "Return desktop Overlay enabled state", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [&desktop_enabled](const std::string&) {
            return overlay::CommandResult{OVL_OK, nlohmann::json(desktop_enabled).dump(), {}};
        }, 0);
    control_plane.commands().register_command(
        {"overlay.enabled.set", "Enable or disable the desktop Overlay", OVL_COMMAND_ARGUMENT_BOOL, {}, {}, {}, {},
            R"({"type":"boolean"})"},
        [&desktop_enabled, &window, &desktop_input, &input_coordinator, &keyboard_capture](const std::string& arguments) {
            const bool enabled = nlohmann::json::parse(arguments).get<bool>();
            if (desktop_enabled == enabled) return overlay::CommandResult{OVL_OK, arguments, {}};
            desktop_enabled = enabled;
            if (enabled) {
                input_coordinator.set_desktop_enabled(true);
                desktop_input.set_enabled(true);
            } else {
                desktop_input.set_enabled(false);
                input_coordinator.set_desktop_enabled(false);
                keyboard_capture.set_enabled(false);
                window.hide();
            }
            return overlay::CommandResult{OVL_OK, arguments, {}};
        }, 0);

    // Host-owned defaults are kept separate from plugin manifests.
    overlay::register_host_hotkey_defaults(control_plane);

    control_plane.commands().register_command(
        {"overlay.input.shared.set", "Set simultaneous Overlay and system keyboard input independently of mouse sharing", OVL_COMMAND_ARGUMENT_BOOL, {}, {}, {}, {},
            R"({"type":"boolean"})"},
        [&control_plane, &input_coordinator](const std::string& arguments) {
            const auto value = nlohmann::json::parse(arguments);
            const auto result = control_plane.execute("overlay.settings.update",
                nlohmann::json{{"sharedInput", value.get<bool>()}}.dump());
            if (result.code != OVL_OK) return result;
            return overlay::CommandResult{OVL_OK, nlohmann::json(input_coordinator.shared_input()).dump(), {}};
        }, 0);
    control_plane.commands().register_command(
        {"overlay.input.shared.get", "Return simultaneous keyboard input state", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [&input_coordinator](const std::string&) {
            return overlay::CommandResult{OVL_OK, nlohmann::json(input_coordinator.shared_input()).dump(), {}};
        }, 0);

    const auto text_target = [&input_coordinator]() -> std::optional<ovl_id> {
        const auto target = input_coordinator.keyboard_target();
        if (!target || target->domain != overlay::InputDomain::DesktopOverlay ||
            !input_coordinator.text_focused(target->page)) return std::nullopt;
        return target->page;
    };
    control_plane.commands().register_command(
        {"overlay.text.insert", "Insert text into the focused Overlay text field", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"text":{"type":"string","description":"Plain text to submit; the caller controls the prompt contents."}},"required":["text"],"type":"object"})"},
        [&cef, text_target](const std::string& arguments) {
            const auto value = nlohmann::json::parse(arguments);
            if (!value.is_object() || !value.contains("text") || !value.at("text").is_string() ||
                value.at("text").get<std::string>().empty())
                return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "text must be a nonempty string"};
            const auto page = text_target();
            if (!page) return overlay::CommandResult{OVL_NOT_FOUND, {}, "no focused Overlay text field"};
            if (!cef.send_ime_composition(*page, value.at("text").get<std::string>(), 0, 0, true))
                return overlay::CommandResult{OVL_NOT_FOUND, {}, "focused Page is unavailable"};
            return overlay::CommandResult{OVL_OK,
                nlohmann::json{{"page", *page}, {"phase", "accepted"}}.dump(), {}};
        }, 0);
    control_plane.commands().register_command(
        {"overlay.text.paste", "Paste clipboard content into the focused Overlay text field", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [&cef, text_target](const std::string&) {
            const auto page = text_target();
            if (!page) return overlay::CommandResult{OVL_NOT_FOUND, {}, "no focused Overlay text field"};
            if (!cef.paste_page(*page))
                return overlay::CommandResult{OVL_NOT_FOUND, {}, "focused Page is unavailable"};
            return overlay::CommandResult{OVL_OK,
                nlohmann::json{{"page", *page}, {"phase", "accepted"}}.dump(), {}};
        }, 0);

    control_plane.set_input_status_provider([&] {
        const auto focus = input_coordinator.active_target();
        return nlohmann::json{{"overlayEnabled", desktop_enabled},
            {"desktopCaptureEnabled", keyboard_capture.enabled()},
            {"desktopCaptureError", keyboard_capture.last_error()},
            {"sharedInput", input_coordinator.shared_input()},
            {"sharedMouseInput", desktop_input.shared_mouse()},
            {"registrationCount", control_plane.input().registration_count()},
            {"hotkeyRevision", control_plane.hotkeys().revision()},
            {"focus", focus ? nlohmann::json{{"output", focus->output}, {"view", focus->view},
                {"page", focus->page}, {"domain", static_cast<uint32_t>(focus->domain)}} : nlohmann::json()}}.dump();
    });


}
}
