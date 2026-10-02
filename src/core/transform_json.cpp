#include <overlay/transform_json.h>
#include <nlohmann/json.hpp>
#include <cmath>
namespace overlay {
using nlohmann::json;
bool finite_array(const json& value, size_t count) {
    return value.is_array() && value.size() == count &&
        std::all_of(value.begin(), value.end(), [](const json& item) {
            return item.is_number_float() || item.is_number_integer();
        });
}

bool parse_transform(const json& value, Transform& transform) {
    transform = Transform::identity();
    if (value.contains("matrix")) {
        if (!finite_array(value.at("matrix"), 16)) return false;
        for (size_t index = 0; index < 16; ++index) transform.matrix[index] = value.at("matrix").at(index).get<float>();
        return std::all_of(transform.matrix.begin(), transform.matrix.end(), [](float v) { return std::isfinite(v); });
    }
    const auto position = value.value("position", json::array({0.0, 0.0, 0.0}));
    const auto scale = value.value("scale", json::array({1.0, 1.0, 1.0}));
    const auto rotation = value.value("rotation", json::array({0.0, 0.0, 0.0}));
    if (!finite_array(position, 3) || !finite_array(scale, 3) || !finite_array(rotation, 3)) return false;
    const float x = rotation.at(0).get<float>(), y = rotation.at(1).get<float>(), z = rotation.at(2).get<float>();
    const float cx = std::cos(x), sx = std::sin(x), cy = std::cos(y), sy = std::sin(y), cz = std::cos(z), sz = std::sin(z);
    const float sxv = scale.at(0).get<float>(), syv = scale.at(1).get<float>(), szv = scale.at(2).get<float>();
    transform.matrix = {
        (cz * cy) * sxv, (sz * cy) * sxv, (-sy) * sxv, 0.0f,
        (cz * sy * sx - sz * cx) * syv, (sz * sy * sx + cz * cx) * syv, (cy * sx) * syv, 0.0f,
        (cz * sy * cx + sz * sx) * szv, (sz * sy * cx - cz * sx) * szv, (cy * cx) * szv, 0.0f,
        position.at(0).get<float>(), position.at(1).get<float>(), position.at(2).get<float>(), 1.0f};
    return std::all_of(transform.matrix.begin(), transform.matrix.end(), [](float v) { return std::isfinite(v); });
}

}
