#pragma once
#include <overlay/scene.h>
#include <nlohmann/json_fwd.hpp>
namespace overlay {
// Column-major local matrix, or T * Rz * Ry * Rx * S; Euler angles in radians.
bool parse_transform(const nlohmann::json& value, Transform& transform);
}
