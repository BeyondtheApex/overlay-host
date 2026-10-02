#pragma once
#include <overlay/control_plane.h>
#include <filesystem>

namespace overlay {
// Host-owned user placement, keyed independently of ephemeral Page/View IDs.
bool register_view_state(ControlPlane&, const std::filesystem::path&, std::string* error);
}
