#include <overlay/host_catalog.h>
#include <nlohmann/json.hpp>
namespace overlay {
HostCatalog::HostCatalog(ControlPlane& c, CefRuntime& browser, platform::KeyboardCaptureHook& capture,
 const std::unordered_map<ovl_id,std::string>& owners)
 : control_plane(c), cef(browser), keyboard_capture(capture), page_owners(owners) {
    tick();
}
void HostCatalog::tick() {
    if (std::chrono::steady_clock::now() >= next_selection_check) {
        next_selection_check = std::chrono::steady_clock::now() + std::chrono::milliseconds(100);
        const auto workspace = control_plane.workspaces().active_workspace();
        const auto tab = control_plane.workspaces().workspace(workspace).value_or(overlay::WorkspaceRecord{}).active_tab;
        if (workspace != notified_workspace || tab != notified_tab) {
            const auto event = nlohmann::json{{"method", "host.workspace.changed"},
                {"payload", {{"workspace", workspace}, {"tab", tab}}}}.dump();
            for (const auto& [page, owner] : page_owners)
                if (!owner.empty()) cef.send_host_event(page, event);
            notified_workspace = workspace;
            notified_tab = tab;
        }
    }
    const auto hotkey_revision = control_plane.hotkeys().revision();
    const auto hotkey_availability = control_plane.hotkeys().availability_generation();
    const auto command_generation = control_plane.commands().generation();
    if (hotkey_revision != notified_hotkey_revision || hotkey_availability != notified_hotkey_availability ||
        command_generation != notified_command_generation) {
        keyboard_capture.set_global_bindings(control_plane.hotkeys().global_bindings());
        control_plane.hotkeys().set_capture_error(keyboard_capture.last_error());
        const auto event = nlohmann::json{{"method", "host.catalog.changed"},
            {"payload", {{"hotkeyRevision", hotkey_revision},
                {"hotkeyAvailabilityGeneration", hotkey_availability},
                {"commandGeneration", command_generation}}}}.dump();
        for (const auto& [page, owner] : page_owners)
            if (!owner.empty()) cef.send_host_event(page, event);
        notified_hotkey_revision = hotkey_revision;
        notified_hotkey_availability = hotkey_availability;
        notified_command_generation = command_generation;
    }
    control_plane.hotkeys().set_capture_error(keyboard_capture.last_error());
}
}
