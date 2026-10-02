#include <overlay/host_defaults.h>
#include <overlay/control_plane.h>

#include <nlohmann/json.hpp>
#include <iostream>

namespace overlay {
void register_host_hotkey_defaults(ControlPlane& control_plane) {
    std::string error;
    const nlohmann::json hide_default{
        {"id", "host.view.hide.ctrl-w"}, {"name", "Hide focused View"},
        {"key", 0x57}, {"modifiers", 0x02}, {"context", "global"}, {"mode", "press"}, {"enabled", true},
        {"steps", nlohmann::json::array({{{"command", "overlay.view.hide.focused"}}})}};
    if (!control_plane.hotkeys().register_default(hide_default, &error))
        std::cerr << "host hide shortcut registration failed: " << error << '\n';
    error.clear();
    const nlohmann::json toggle_default{
        {"id", "host.overlay.toggle.ctrl-tab"}, {"name", "Toggle Overlay"},
        {"key", 0x09}, {"modifiers", 0x02}, {"context", "global"}, {"mode", "toggle"}, {"enabled", true},
        {"command", "overlay.enabled.set"}, {"stateCommand", "overlay.enabled.get"}};
    if (!control_plane.hotkeys().register_default(toggle_default, &error))
        std::cerr << "host overlay shortcut registration failed: " << error << '\n';
}
}
