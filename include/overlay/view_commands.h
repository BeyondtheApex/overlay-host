#pragma once
#include <overlay/control_plane.h>
#include <overlay/input_coordinator.h>
namespace overlay {
void register_view_commands(ControlPlane&, InputCoordinator&, const std::unordered_map<uint64_t, ovl_id>&);
}
