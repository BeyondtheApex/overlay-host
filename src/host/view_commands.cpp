#include <overlay/view_commands.h>
#include <overlay/transform_json.h>
#include <algorithm>
#include <cmath>
#include <tuple>
#include <nlohmann/json.hpp>
namespace overlay {
using nlohmann::json;
void register_view_commands(ControlPlane& control, InputCoordinator& input,
                            const std::unordered_map<uint64_t, ovl_id>& tab_pages) {
    const auto target = [&control](ovl_id id) -> json {
        const auto result = control.execute("overlay.runtime.inventory", "{}");
        if (result.code == OVL_OK) {
            const auto inventory = json::parse(result.json);
            for (const auto& view : inventory.at("views"))
                if (view.at("id").get<ovl_id>() == id) return view;
        }
        return {};
    };
    control.commands().register_command({"overlay.view.transform", "Set full local View transform: matrix or position/rotation/scale (radians)", 0, {}, {}, {}, {},
        R"({"type":"object","required":["view"],"properties":{"view":{"type":"integer","minimum":1,"description":"Live View ID returned by creation or runtime inventory."},"matrix":{"type":"array","items":{"type":"number"},"minItems":16,"maxItems":16,"description":"Column-major 4\u00d74 local transform (16 numbers); translation is at indices 12, 13 and 14."},"position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3,"description":"Local position vector [x, y, z] in scene units."},"rotation":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3,"description":"Local Euler rotation [x, y, z] in radians, composed in Z-Y-X order; defaults to [0, 0, 0]."},"scale":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3,"description":"Local scale factors [x, y, z]."}},"additionalProperties":false})"},
        [&control, target, &tab_pages](const std::string& args) {
            const auto request = json::parse(args);
            const auto id = request.at("view").get<ovl_id>();
            const auto view = target(id);
            if (view.empty()) return CommandResult{OVL_NOT_FOUND, {}, "View not found"};
            if (!view.value("canTransform", false)) return CommandResult{OVL_UNSUPPORTED, {}, "View placement is owner-managed"};
            Transform transform;
            if (!parse_transform(request, transform)) return CommandResult{OVL_INVALID_ARGUMENT, {}, "invalid transform"};
            const auto& m = transform.matrix;
            const float width = std::hypot(m[0], m[1], m[2]), height = std::hypot(m[4], m[5], m[6]);
            if (width < 1 || width > 8192 || height < 1 || height > 8192 ||
                m[3] != 0 || m[7] != 0 || m[11] != 0 || m[15] != 1)
                return CommandResult{OVL_INVALID_ARGUMENT, {}, "expected affine transform with View size between 1 and 8192"};
            for (const auto& [tab, page] : tab_pages)
                if (page == view.at("page").get<ovl_id>())
                    return control.execute("overlay.tab.placement.update", json{{"tab", tab}, {"matrix", m}}.dump());
            return control.execute("overlay.runtime.view.transform", json{{"view", id}, {"matrix", m}}.dump());
        }, 0);
    control.commands().register_command({"overlay.view.move", "Move or resize a user-adjustable View", 0, {}, {}, {}, {},
        R"({"type":"object","required":["view"],"properties":{"view":{"type":"integer","minimum":1,"description":"Live View ID returned by creation or runtime inventory."},"x":{"type":"number","description":"Local scene translation x (matrix index 12), in parent-node units."},"y":{"type":"number","description":"Local scene translation y (matrix index 13), in parent-node units; positive y points upward."},"dx":{"type":"number","description":"Change to local x translation in parent-node units; added to current x when x is omitted."},"dy":{"type":"number","description":"Change to local y translation in parent-node units; added to current y when y is omitted."},"width":{"type":"number","minimum":1,"maximum":8192,"description":"Local plane width measured as the first matrix column length, in parent-node scene units; preserves rotation."},"height":{"type":"number","minimum":1,"maximum":8192,"description":"Local plane height measured as the second matrix column length, in parent-node scene units; preserves rotation."},"dw":{"type":"number","description":"Change to local plane width in parent-node scene units; used only when width is omitted."},"dh":{"type":"number","description":"Change to local plane height in parent-node scene units; used only when height is omitted."}},"additionalProperties":false})"},
        [&control, target](const std::string& args) {
            const auto request = json::parse(args);
            const auto view_id = request.at("view").get<ovl_id>();
            const auto view = target(view_id);
            if (view.is_null() || view.empty()) return CommandResult{OVL_NOT_FOUND, {}, "View not found"};
            if (!view.value("canTransform", false)) return CommandResult{OVL_UNSUPPORTED, {}, "View is not movable"};
            auto matrix = view.at("transform");
            if (!matrix.is_array() || matrix.size() != 16) return CommandResult{OVL_INTERNAL_ERROR, {}, "View transform unavailable"};
            const double x = request.contains("x") ? request.at("x").get<double>() :
                matrix.at(12).get<double>() + request.value("dx", 0.0);
            const double y = request.contains("y") ? request.at("y").get<double>() :
                matrix.at(13).get<double>() + request.value("dy", 0.0);
            if (!std::isfinite(x) || !std::isfinite(y))
                return CommandResult{OVL_INVALID_ARGUMENT, {}, "View position must be finite"};
            matrix[12] = x;
            matrix[13] = y;
            for (const auto [base, size, delta] : {std::tuple{0, "width", "dw"}, std::tuple{4, "height", "dh"}}) {
                const double current = std::hypot(matrix.at(base).get<double>(),
                    matrix.at(base + 1).get<double>(), matrix.at(base + 2).get<double>());
                if (current <= 0.0) return CommandResult{OVL_INTERNAL_ERROR, {}, "View has no size"};
                const double desired = request.contains(size) ? request.at(size).get<double>() :
                    current + request.value(delta, 0.0);
                if (!std::isfinite(desired) || desired < 1.0 || desired > 8192.0)
                    return CommandResult{OVL_INVALID_ARGUMENT, {}, "View size must be between 1 and 8192"};
                const double factor = desired / current;
                for (int axis = 0; axis < 3; ++axis)
                    matrix[base + axis] = matrix.at(base + axis).get<double>() * factor;
            }
            return control.execute("overlay.view.transform", json{{"view", view_id}, {"matrix", matrix}}.dump());
        }, 0);
    control.commands().register_command({"overlay.view.update", "Update an adjustable View's display state", 0, {}, {}, {}, {},
        R"({"type":"object","required":["view"],"properties":{"view":{"type":"integer","minimum":1,"description":"Live View ID returned by creation or runtime inventory."},"visible":{"type":"boolean","description":"Whether this scene element participates in rendering."},"opacity":{"type":"number","minimum":0,"maximum":1,"description":"View opacity from 0 (transparent) to 1 (opaque)."},"topmost":{"type":"boolean","description":"Whether the View renders in the topmost Overlay layer."},"interactive":{"type":"boolean","description":"Whether this View accepts pointer hit testing and user interaction."}},"additionalProperties":false})"},
        [&control, target](const std::string& args) {
            const auto request = json::parse(args);
            const auto view_id = request.at("view").get<ovl_id>();
            const auto view = target(view_id);
            if (view.is_null() || view.empty()) return CommandResult{OVL_NOT_FOUND, {}, "View not found"};
            if (view.value("automatic", false)) return CommandResult{OVL_UNSUPPORTED, {}, "View is owner-managed"};
            if (request.contains("visible") && !view.value("canHide", false))
                return CommandResult{OVL_UNSUPPORTED, {}, "View visibility is owner-managed"};
            if (request.contains("opacity") && !view.value("canSetOpacity", false))
                return CommandResult{OVL_UNSUPPORTED, {}, "View opacity is owner-managed"};
            if (request.contains("topmost") && !view.value("canSetTopmost", false))
                return CommandResult{OVL_UNSUPPORTED, {}, "View topmost is owner-managed"};
            if (request.contains("interactive") && !view.value("canSetInteractive", false))
                return CommandResult{OVL_UNSUPPORTED, {}, "View input is owner-managed"};
            if (view.value("category", "") == "plugin") {
                json update{{"page", view.at("page")}};
                for (const char* field : {"visible", "opacity", "topmost", "interactive"})
                    if (request.contains(field)) update[field] = request.at(field);
                return control.execute("overlay.plugin.page.view.update", update.dump());
            }
            if (view.value("category", "") != "independent" && view.value("category", "") != "browser")
                return CommandResult{OVL_UNSUPPORTED, {}, "View display is owner-managed"};
            json update{{"id", view_id}, {"visible", request.value("visible", view.value("visible", true))},
                        {"opacity", request.value("opacity", view.value("opacity", 1.0))},
                        {"interactive", request.value("interactive", view.value("interactive", true))},
                        {"topmost", request.value("topmost", view.value("topmost", false))}};
            const auto result = control.execute("overlay.scene.view.update", update.dump());
            if (result.code != OVL_OK) return result;
            return control.execute("overlay.view.state.save", json{{"view", view_id}}.dump());
        }, 0);
    control.commands().register_command({"overlay.view.close", "Close the resource for a user-adjustable View", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"view":{"type":"integer","description":"Live View ID returned by creation or runtime inventory.","minimum":0}},"required":["view"],"type":"object"})"},
        [&control, target, &tab_pages](const std::string& args) {
            const auto view = target(json::parse(args).at("view").get<ovl_id>());
            if (view.is_null() || view.empty()) return CommandResult{OVL_NOT_FOUND, {}, "View not found"};
            if (!view.value("canClose", false))
                return CommandResult{OVL_UNSUPPORTED, {}, "View is owner-managed"};
            const auto page = view.value("page", ovl_id{0});
            if (!page) return CommandResult{OVL_UNSUPPORTED, {}, "View has no closeable Page"};
            for (const auto& [tab, tab_page] : tab_pages)
                if (tab_page == page) return control.execute("overlay.tab.close", json{{"tab", tab}}.dump());
            if (view.value("category", "") == "settings")
                return control.execute("overlay.plugin.settings.close", json{{"id", view.at("owner")}}.dump());
            return control.execute("overlay.page.destroy", json{{"page", page}}.dump());
        }, 0);
    control.commands().register_command({"overlay.view.hide.focused", "Hide the current focused View", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [&input, &control, target, &tab_pages](const std::string&) {
            const auto active = input.active_target();
            if (!active) return CommandResult{OVL_NOT_FOUND, {}, "no focused View"};
            const auto view = target(active->view);
            if (view.is_null() || view.empty()) return CommandResult{OVL_NOT_FOUND, {}, "focused View not found"};
            const auto tab = view.value("tab", uint64_t{0});
            if (view.value("category", "") == "browser" && tab) {
                input.clear_overlay();
                return control.execute("overlay.tab.pin", json{{"tab", tab}, {"pinned", false}}.dump());
            }
            if (!view.value("canHide", false)) return CommandResult{OVL_UNSUPPORTED, {}, "focused View cannot be hidden"};
            input.clear_overlay();
            return control.execute("overlay.view.update", json{{"view", active->view}, {"visible", false}}.dump());
        }, 0);
}
}
