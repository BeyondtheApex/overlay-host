#pragma once
#include <overlay/native_output_manager.h>
#include <overlay/runtime_settings.h>
#include <overlay/overlay_window.h>
#include <overlay/desktop_input_bridge.h>
namespace overlay {
void register_settings_commands(ControlPlane& control_plane, RuntimeSettings& runtime_settings, CefRuntime& cef, platform::OverlayWindow& window, platform::DirectCompositionOutput& output, RenderCore& renderer, NativeOutputManager& native_output_manager, DesktopInputBridge& desktop_input, InputCoordinator& input);
}
