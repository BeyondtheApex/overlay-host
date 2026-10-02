#pragma once
#include <overlay/desktop_input_bridge.h>
#include <overlay/keyboard_capture_hook.h>
#include <overlay/native_output_manager.h>
namespace overlay {
void register_input_commands(ControlPlane& control_plane, CefRuntime& cef, InputCoordinator& input_coordinator, DesktopInputBridge& desktop_input, platform::OverlayWindow& window, platform::KeyboardCaptureHook& keyboard_capture, bool& desktop_enabled, NativeOutputManager& native_outputs);
}
