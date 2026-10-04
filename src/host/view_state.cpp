#include <overlay/view_state.h>
#include <overlay/json_file.h>
#include <nlohmann/json.hpp>
#include <memory>
#include <cmath>

namespace overlay {
using nlohmann::json;
namespace {
struct ViewState {
    ControlPlane& control;
    std::filesystem::path path;
    json entries = json::object();
    std::unordered_map<ovl_id, std::string> keys;
    bool restoring{};

    json target(const json& request) {
        const auto result = control.execute("overlay.runtime.inventory", "{}");
        if (result.code != OVL_OK) throw std::runtime_error(result.error);
        for (const auto& view : json::parse(result.json).at("views")) {
            if (view.value("automatic", true)) continue;
            if (request.contains("view") ? view.at("id") == request.at("view") :
                request.contains("page") && view.at("page") == request.at("page")) return view;
        }
        return nullptr;
    }
    std::string key(const json& view) const {
        if (view.value("tab", uint64_t{})) return "tab:" + std::to_string(view.at("tab").get<uint64_t>());
        const auto found = keys.find(view.at("id").get<ovl_id>());
        return found == keys.end() ? std::string{} : found->second;
    }
    CommandResult save(const json& request) {
        if (restoring) return {OVL_OK, "{}", {}};
        if (request.contains("zoomLevel")) {
            if (!request.at("zoomLevel").is_number()) return {OVL_INVALID_ARGUMENT, {}, "zoomLevel must be a number"};
            const auto zoom = request.at("zoomLevel").get<double>();
            if (!std::isfinite(zoom) || zoom < -10 || zoom > 10)
                return {OVL_INVALID_ARGUMENT, {}, "zoomLevel must be between -10 and 10"};
        }
        const auto view = target(request);
        if (view.is_null()) return {OVL_OK, "{}", {}};
        const auto name = key(view);
        if (name.empty()) return {OVL_OK, "{}", {}};
        auto state = entries.value(name, json::object());
        // Browser placement/pinning stays in WorkspaceStore; never save its
        // temporary manager-window geometry or duplicate its transform.
        for (const char* field : {"opacity", "interactive", "topmost"}) state[field] = view.at(field);
        if (!view.value("tab", uint64_t{})) {
            state["matrix"] = view.at("transform");
            state["visible"] = view.at("visible");
        }
        if (request.contains("zoomLevel")) state["zoomLevel"] = request.at("zoomLevel");
        if (entries.contains(name) && entries.at(name) == state) return {OVL_OK, state.dump(), {}};
        auto next = entries;
        next[name] = state;
        std::string error;
        if (!write_json_file(path, json{{"version", 1}, {"views", next}}, &error))
            return {OVL_INTERNAL_ERROR, {}, error};
        entries = std::move(next);
        return {OVL_OK, state.dump(), {}};
    }
    CommandResult bind(const json& request) {
        const auto view = target(request);
        if (view.is_null() || !view.value("canTransform", false))
            return {OVL_UNSUPPORTED, {}, "only user-managed primary Views can persist placement"};
        const auto id = view.at("id").get<ovl_id>();
        const bool browser = view.value("tab", uint64_t{}) != 0;
        if (!browser) {
            const auto local = request.at("key").get<std::string>();
            if (local.empty() || local.size() > 128)
                return {OVL_INVALID_ARGUMENT, {}, "a stable nonempty View key (up to 128 bytes) is required"};
            const auto owner = view.value("owner", std::string{});
            keys[id] = (owner.empty() ? "view:" : "plugin:" + owner + ":") + local;
        }
        const auto name = key(view);
        if (entries.contains(name)) {
            const auto state = entries.at(name);
            struct RestoreScope { bool& flag; RestoreScope(bool& f) : flag(f) { flag = true; } ~RestoreScope() { flag = false; } } scope(restoring);
            if (!browser && state.contains("matrix")) {
                const auto result = control.execute("overlay.view.transform", json{{"view", id}, {"matrix", state.at("matrix")}}.dump());
                if (result.code != OVL_OK) return result;
            }
            // PluginPages owns the hidden/shown policy; use its normal command
            // so a later host tick cannot undo the restored visibility.
            auto update = json{{view.at("category") == "plugin" ? "page" : "id", view.at("category") == "plugin" ? view.at("page") : view.at("id")}};
            for (const char* field : {"visible", "opacity", "interactive", "topmost"})
                if (state.contains(field)) update[field] = state.at(field);
            const auto result = control.execute(view.at("category") == "plugin" ? "overlay.plugin.page.view.update" : "overlay.scene.view.update", update.dump());
            if (result.code != OVL_OK) return result;
            if (state.contains("zoomLevel")) {
                const auto zoom = control.execute("overlay.page.zoom.set", json{{"page", view.at("page")}, {"level", state.at("zoomLevel")}}.dump());
                if (zoom.code != OVL_OK) return zoom;
            }
        } else {
            const auto result = save(request);
            if (result.code != OVL_OK) return result;
        }
        return {OVL_OK, target(request).dump(), {}};
    }
};
}
bool register_view_state(ControlPlane& control, const std::filesystem::path& path, std::string* error) {
    auto state = std::make_shared<ViewState>(control, path);
    json data;
    if (!read_json_file(path, data, error)) return false;
    if (!data.is_null()) {
        if (data.value("version", 0) != 1 || !data.contains("views") || !data.at("views").is_object()) {
            if (error) *error = "invalid View state file: " + path.string();
            return false;
        }
        state->entries = data.at("views");
    }
    control.commands().register_command({"overlay.view.state.bind", "Restore and track primary View settings using a stable owner-local key", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"anyOf":[{"required":["view"]},{"required":["page"]}],"properties":{"key":{"maxLength":128,"minLength":1,"type":"string","description":"Stable owner-local persistence key; required for non-browser primary Views and unused for browser tabs."},"page":{"type":"integer","description":"Live Page ID returned by Page creation or runtime inventory.","minimum":0},"view":{"type":"integer","description":"Live View ID returned by creation or runtime inventory.","minimum":0}},"type":"object"})"},
        [state](const std::string& args) { return state->bind(json::parse(args)); }, 0);
    control.commands().register_command({"overlay.view.state.save", "Commit a tracked primary View's user settings", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"anyOf":[{"required":["view"]},{"required":["page"]}],"properties":{"page":{"type":"integer","description":"Live Page ID returned by Page creation or runtime inventory.","minimum":0},"view":{"type":"integer","description":"Live View ID returned by creation or runtime inventory.","minimum":0},"zoomLevel":{"maximum":10,"minimum":-10,"type":"number","description":"CEF zoom level to persist, from -10 to 10; zero is default."}},"type":"object"})"},
        [state](const std::string& args) { return state->save(json::parse(args)); }, 0);
    return true;
}
}
