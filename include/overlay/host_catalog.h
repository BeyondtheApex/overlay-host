#pragma once
#include <overlay/control_plane.h>
#include <overlay/cef_runtime.h>
#include <overlay/keyboard_capture_hook.h>
#include <chrono>
namespace overlay {
// Publishes shared workspace/command changes and updates hook capture bindings.
class HostCatalog final {
public:
    HostCatalog(ControlPlane&, CefRuntime&, platform::KeyboardCaptureHook&,
                const std::unordered_map<ovl_id,std::string>&);
    void tick();
private:
    ControlPlane& control_plane;
    CefRuntime& cef;
    platform::KeyboardCaptureHook& keyboard_capture;
    const std::unordered_map<ovl_id,std::string>& page_owners;
    uint64_t notified_hotkey_revision{}, notified_hotkey_availability{}, notified_command_generation{};
    uint64_t notified_workspace{}, notified_tab{};
    std::chrono::steady_clock::time_point next_selection_check{};
};
}
