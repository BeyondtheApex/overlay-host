#pragma once

#include <overlay/control_plane.h>
#include <overlay/input_coordinator.h>

#include <unordered_map>

namespace overlay {

void register_focus_commands(ControlPlane& control, InputCoordinator& input,
                             const std::unordered_map<uint64_t, ovl_id>& tab_pages);

} // namespace overlay
