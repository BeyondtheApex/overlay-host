#include <overlay/control_plane.h>

#include <nlohmann/json.hpp>

#include <filesystem>
#include <cmath>
#include <array>
#include <algorithm>
#include <chrono>
#include <limits>
#include <unordered_set>

namespace overlay {

using nlohmann::json;

namespace {

// Caller identity is scoped to execution, including nested commands. It must
// neither leak to other threads nor require holding the task-queue mutex while
// calling a handler (handlers can query their caller and dispatch again).
struct CallerScope {
    const ControlPlane* owner;
    std::string caller;
    const CallerScope* previous;
    static thread_local const CallerScope* current;
    CallerScope(const ControlPlane* owner, std::string caller)
        : owner(owner), caller(std::move(caller)), previous(current) { current = this; }
    ~CallerScope() { current = previous; }
};
thread_local const CallerScope* CallerScope::current = nullptr;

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

json operation_json(const OperationManager::Snapshot& operation) {
    return {{"id", operation.id}, {"name", operation.name}, {"state", operation_state_name(operation.state)},
            {"code", operation.result.code}, {"result", operation.result.json}, {"error", operation.result.error}};
}

json service_json(const ServiceManager::Status& service) {
    return {{"id", service.id}, {"name", service.name}, {"running", service.running}, {"ready", service.ready},
            {"restartable", service.restartable}, {"exitCode", service.exit_code}, {"log", service.log}};
}

json buffer_json(const SharedBufferManager::Info& buffer) {
    return {{"id", buffer.id}, {"owner", buffer.owner}, {"mimeType", buffer.mime_type},
            {"size", buffer.size}, {"generation", buffer.generation}};
}

const char kBase64Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64_encode(const std::vector<uint8_t>& bytes) {
    std::string output;
    output.reserve(((bytes.size() + 2) / 3) * 4);
    for (size_t index = 0; index < bytes.size(); index += 3) {
        const uint32_t value = static_cast<uint32_t>(bytes[index]) << 16 |
            (index + 1 < bytes.size() ? static_cast<uint32_t>(bytes[index + 1]) << 8 : 0) |
            (index + 2 < bytes.size() ? bytes[index + 2] : 0);
        output.push_back(kBase64Alphabet[(value >> 18) & 63]);
        output.push_back(kBase64Alphabet[(value >> 12) & 63]);
        output.push_back(index + 1 < bytes.size() ? kBase64Alphabet[(value >> 6) & 63] : '=');
        output.push_back(index + 2 < bytes.size() ? kBase64Alphabet[value & 63] : '=');
    }
    return output;
}

std::optional<std::vector<uint8_t>> base64_decode(const std::string& text) {
    if (text.empty() || text.size() % 4 != 0) return std::nullopt;
    std::array<int8_t, 256> table{};
    table.fill(-1);
    for (int index = 0; index < 64; ++index) table[static_cast<uint8_t>(kBase64Alphabet[index])] = static_cast<int8_t>(index);
    std::vector<uint8_t> output;
    output.reserve(text.size() / 4 * 3);
    for (size_t index = 0; index < text.size(); index += 4) {
        const bool third_padding = text[index + 2] == '=';
        const bool fourth_padding = text[index + 3] == '=';
        if ((third_padding && !fourth_padding) || (third_padding || fourth_padding) && index + 4 != text.size()) return std::nullopt;
        const int first = table[static_cast<uint8_t>(text[index])];
        const int second = table[static_cast<uint8_t>(text[index + 1])];
        const int third = third_padding ? 0 : table[static_cast<uint8_t>(text[index + 2])];
        const int fourth = fourth_padding ? 0 : table[static_cast<uint8_t>(text[index + 3])];
        if (first < 0 || second < 0 || third < 0 || fourth < 0) return std::nullopt;
        const uint32_t value = static_cast<uint32_t>(first << 18 | second << 12 | third << 6 | fourth);
        output.push_back(static_cast<uint8_t>(value >> 16));
        if (!third_padding) output.push_back(static_cast<uint8_t>(value >> 8));
        if (!fourth_padding) output.push_back(static_cast<uint8_t>(value));
    }
    return output;
}

const char* frame_phase_name(ControlPlane::FramePhase phase) {
    switch (phase) {
    case ControlPlane::FramePhase::Idle: return "idle";
    case ControlPlane::FramePhase::Accepted: return "accepted";
    case ControlPlane::FramePhase::Applied: return "applied";
    case ControlPlane::FramePhase::Ready: return "ready";
    case ControlPlane::FramePhase::Presented: return "presented";
    case ControlPlane::FramePhase::Failed: return "failed";
    }
    return "unknown";
}

json frame_json(const ControlPlane::FrameStatus& status) {
    return {{"id", status.id}, {"phase", frame_phase_name(status.phase)},
            {"acceptedGeneration", status.accepted_generation},
            {"appliedGeneration", status.applied_generation},
            {"readyGeneration", status.ready_generation},
            {"presentedGeneration", status.presented_generation}, {"error", status.error}};
}

}

ControlPlane::ControlPlane()
    : plugins_(commands_, events_, scene_, input_),
      script_plugins_(commands_, events_, input_, [this](const std::string& caller, const std::string& name, const std::string& arguments) {
          // Script plugin stdout is read on its own thread. Route mutations to
          // the host loop so HWND, CEF and Scene ownership stays coherent.
          return execute_on_main(name, arguments, {}, caller);
      }),
      plugin_catalog_(plugins_, script_plugins_) {
    plugins_.set_command_executor([this](const std::string& caller, const std::string& name, const std::string& arguments, std::stop_token stop) {
        return execute_on_main(name, arguments, stop, caller);
    });
    script_plugins_.set_resource_cleanup([this](const std::string& owner, std::string* error) {
        return cleanup_script_resources(owner, error);
    });
    const auto invalid = [](const std::string& message) {
        return CommandResult{OVL_INVALID_ARGUMENT, {}, message};
    };
    commands_.register_command(
        {"overlay.service.start", "Start a managed local service process", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            const auto id = services_.start(value.at("name").get<std::string>(), value.at("commandLine").get<std::string>(),
                                             value.value("workingDirectory", ""), value.value("readyMarker", ""),
                                             value.value("readyTimeoutMs", uint32_t{5000}), &error);
            if (!id) return invalid(error);
            return CommandResult{OVL_OK, json{{"service", id}}.dump(), {}};
        }, 0);
    commands_.register_command(
        {"overlay.service.query", "Query a managed local service", 0},
        [this, invalid](const std::string& arguments) {
            const auto service = services_.query(json::parse(arguments).at("id").get<uint64_t>());
            if (!service) return invalid("service not found");
            return CommandResult{OVL_OK, service_json(*service).dump(), {}};
        }, 0);
    commands_.register_command(
        {"overlay.service.stop", "Stop a managed local service", 0},
        [this, invalid](const std::string& arguments) {
            std::string error;
            if (!services_.stop(json::parse(arguments).at("id").get<uint64_t>(), &error)) return invalid(error);
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);
    commands_.register_command(
        {"overlay.service.list", "List managed local services", 0},
        [this](const std::string&) { json value = json::array(); for (const auto& service : services_.list()) value.push_back(service_json(service)); return CommandResult{OVL_OK, value.dump(), {}}; }, 0);
    commands_.register_command(
        {"overlay.buffer.create", "Create an owned shared binary buffer from base64 data", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const auto data = base64_decode(value.at("base64").get<std::string>());
            if (!data) return invalid("base64 data is invalid");
            std::string error;
            const auto buffer = shared_buffers_.create(value.value("owner", "control"),
                                                       value.value("mimeType", "application/octet-stream"),
                                                       *data, &error);
            if (!buffer) return invalid(error);
            return CommandResult{OVL_OK, buffer_json(*buffer).dump(), {}};
        }, 0);
    commands_.register_command(
        {"overlay.buffer.read", "Read a bounded base64 chunk from a shared binary buffer", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const uint64_t id = value.at("id").get<uint64_t>();
            const auto info = shared_buffers_.query(id);
            if (!info) return invalid("shared buffer not found");
            const uint64_t offset = value.value("offset", uint64_t{0});
            const uint64_t length = value.value("length", std::min<uint64_t>(info->size - std::min(info->size, offset), 1024ull * 1024ull));
            if (length > 1024ull * 1024ull) return invalid("shared buffer read is limited to 1 MiB");
            std::string error;
            const auto data = shared_buffers_.read(id, offset, length, &error);
            if (!data) return invalid(error);
            return CommandResult{OVL_OK, json{{"buffer", buffer_json(*info)}, {"offset", offset},
                                               {"base64", base64_encode(*data)}}.dump(), {}};
        }, 0);
    commands_.register_command(
        {"overlay.buffer.query", "Query shared buffer metadata", 0},
        [this, invalid](const std::string& arguments) {
            const auto buffer = shared_buffers_.query(json::parse(arguments).at("id").get<uint64_t>());
            return buffer ? CommandResult{OVL_OK, buffer_json(*buffer).dump(), {}} : invalid("shared buffer not found");
        }, 0);
    commands_.register_command(
        {"overlay.buffer.list", "List shared buffers, optionally filtered by owner", 0},
        [this](const std::string& arguments) {
            const auto value = json::parse(arguments);
            json result = json::array();
            for (const auto& buffer : shared_buffers_.list(value.value("owner", ""))) result.push_back(buffer_json(buffer));
            return CommandResult{OVL_OK, result.dump(), {}};
        }, 0);
    commands_.register_command(
        {"overlay.buffer.release", "Release a shared binary buffer", 0},
        [this, invalid](const std::string& arguments) {
            std::string error;
            if (!shared_buffers_.release(json::parse(arguments).at("id").get<uint64_t>(), &error)) return invalid(error);
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);
    commands_.register_command(
        {"overlay.task.schedule", "Schedule a control-plane command and return an operation ID", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const std::string command = value.at("command").get<std::string>();
            const std::string payload = value.value("arguments", json::object()).dump();
            const int64_t delay = value.value("delayMs", int64_t{0});
            if (delay < 0 || delay > 86'400'000) return invalid("delayMs must be between 0 and one day");
            const uint64_t id = operations_.schedule(command, std::chrono::milliseconds(delay),
                [this, command, payload](std::stop_token stop) {
                    if (stop.stop_requested()) return CommandResult{OVL_BUSY, {}, "operation canceled"};
                    return execute_on_main(command, payload, stop);
                });
            return CommandResult{OVL_OK, json{{"operation", id}}.dump(), {}};
        }, 0);
    commands_.register_command(
        {"overlay.operation.query", "Query an operation by ID", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const auto operation = operations_.query(value.at("id").get<uint64_t>());
            if (!operation) return invalid("operation not found");
            return CommandResult{OVL_OK, operation_json(*operation).dump(), {}};
        }, 0);
    commands_.register_command(
        {"overlay.operation.cancel", "Request cancellation of an operation", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            if (!operations_.cancel(value.at("id").get<uint64_t>())) return invalid("operation not found");
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);
    commands_.register_command(
        {"overlay.operation.list", "List operations", 0},
        [this](const std::string&) {
            json value = json::array();
            for (const auto& operation : operations_.list()) value.push_back(operation_json(operation));
            return CommandResult{OVL_OK, value.dump(), {}};
        }, 0);
    commands_.register_command(
        {"overlay.package.update", "Install and activate a newer native or script package", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!plugin_catalog_.install(value.at("source").get<std::string>(), value.at("id").get<std::string>(),
                                         value.at("version").get<std::string>(), value.at("kind").get<std::string>(),
                                         true, &error, value.value("scope", "global"))) return invalid(error);
            return CommandResult{OVL_OK, plugin_catalog_.to_json(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.package.install", "Install a native or script directory package", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!plugin_catalog_.install(value.at("source").get<std::string>(), value.at("id").get<std::string>(),
                                         value.at("version").get<std::string>(), value.at("kind").get<std::string>(),
                                         value.value("enable", false), &error, value.value("scope", "global"))) return invalid(error);
            return CommandResult{OVL_OK, plugin_catalog_.to_json(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.package.link", "Link a development plugin directory without copying it", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!plugin_catalog_.link(value.at("source").get<std::string>(), value.at("id").get<std::string>(),
                                      value.at("version").get<std::string>(), value.at("kind").get<std::string>(),
                                      value.value("enable", true), &error, value.value("scope", "global"))) return invalid(error);
            return CommandResult{OVL_OK, plugin_catalog_.to_json(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.package.enable", "Enable an installed plugin version", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!plugin_catalog_.enable(value.at("id").get<std::string>(), value.value("version", ""), &error,
                                        value.value("scope", "global"))) return invalid(error);
            return CommandResult{OVL_OK, plugin_catalog_.to_json(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.package.disable", "Disable an installed plugin", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!plugin_catalog_.disable(value.at("id").get<std::string>(), &error,
                                         value.value("scope", "global"))) return invalid(error);
            return CommandResult{OVL_OK, plugin_catalog_.to_json(), {}};
        }, 0);
    commands_.register_command(
        {"overlay.package.start", "Start an enabled plugin without changing its installed state", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments); std::string error;
            if (!plugin_catalog_.start_runtime(value.at("id").get<std::string>(), value.value("version", std::string{}),
                                               &error, value.value("scope", "global"))) return invalid(error);
            return CommandResult{OVL_OK, plugin_catalog_.to_json(), {}};
        }, 0);
    commands_.register_command(
        {"overlay.package.stop", "Stop an enabled plugin while keeping it installed and enabled", 0},
        [this, invalid](const std::string& arguments) {
            std::string error;
            const auto value = json::parse(arguments);
            if (!plugin_catalog_.stop_runtime(value.at("id").get<std::string>(), &error,
                                              value.value("scope", "global"))) return invalid(error);
            return CommandResult{OVL_OK, plugin_catalog_.to_json(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.package.remove", "Remove an installed plugin version", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!plugin_catalog_.remove(value.at("id").get<std::string>(), value.value("version", ""), &error,
                                        value.value("scope", "global"))) return invalid(error);
            return CommandResult{OVL_OK, plugin_catalog_.to_json(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.package.list", "List installed native and script packages", 0},
        [this](const std::string&) { return CommandResult{OVL_OK, plugin_catalog_.to_json(), {}}; }, 0);

    commands_.register_command(
        {"overlay.input.status", "Return host input routing status", 0},
        [this](const std::string&) {
            json value{{"registrations", input_.registration_count()},
                       {"rawInputOnly", true},
                       {"systemConsumption", false},
                       {"focusOwner", "host-output"}};
            return CommandResult{OVL_OK, value.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.input.focus", "Deprecated: focus is selected by a native or overlay View click", 0},
        [](const std::string&) {
            return CommandResult{OVL_UNSUPPORTED, {}, "focus must be established by an output View"};
        }, 0);

    commands_.register_command(
        {"overlay.status", "Return host and scene status", 0},
        [this](const std::string&) {
            json value{
                {"ok", true},
                {"sceneGeneration", scene_.generation()},
                {"plugins", plugins_.list()},
                {"scriptPlugins", script_plugins_.list()},
            };
            return CommandResult{OVL_OK, value.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.frame.status", "Return the last submitted frame phase and scene generations", 0},
        [this](const std::string&) { return CommandResult{OVL_OK, frame_json(frame_status()).dump(), {}}; }, 0);

    commands_.register_command(
        {"overlay.script.load", "Load a JS or TS plugin package", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!script_plugins_.load(value.at("root").get<std::string>(), value.at("id").get<std::string>(),
                                      value.value("version", "0.0.0"), &error)) return invalid(error);
            return CommandResult{OVL_OK, json{{"id", value.at("id")}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.script.stop", "Stop a JS or TS plugin", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!script_plugins_.stop(value.at("id").get<std::string>(), &error)) return invalid(error);
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);

    commands_.register_command(
        {"overlay.script.list", "List active JS and TS plugins", 0},
        [this](const std::string&) { return CommandResult{OVL_OK, json(script_plugins_.list()).dump(), {}}; }, 0);

    commands_.register_command(
        {"overlay.shutdown", "Request a clean host shutdown", 0},
        [this](const std::string&) {
            request_shutdown();
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);

    commands_.register_command(
        {"overlay.commands.list", "List discovered commands", 0},
        [this](const std::string&) {
            json value = json::array();
            for (const CommandDescription& command : commands_.list()) {
                value.push_back({{"name", command.name}, {"summary", command.summary}, {"flags", command.flags},
                    {"argumentType", command.flags & OVL_COMMAND_ARGUMENT_BOOL ? "boolean" : "json"}});
            }
            return CommandResult{OVL_OK, value.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.query", "Return the current scene snapshot", 0},
        [this](const std::string&) {
            return CommandResult{OVL_OK, scene_.to_json(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.surface.create", "Create a Surface", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const auto id = scene_.create_surface(value.value("source", "native"),
                                                   value.at("width").get<uint32_t>(),
                                                   value.at("height").get<uint32_t>());
            if (!id) return invalid("surface creation failed");
            track_scene_entity(id);
            return CommandResult{OVL_OK, json{{"id", id}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.page.create", "Create an unplaced Page and its Surface", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            PageCreator creator;
            {
                std::lock_guard lock(page_mutex_);
                creator = page_creator_;
            }
            if (!creator) return invalid("page backend is not available");
            const std::string url = value.at("url").get<std::string>();
            ovl_page_create_request request{
                sizeof(ovl_page_create_request), OVL_ABI_VERSION,
                {url.data(), static_cast<uint32_t>(url.size())}, value.at("width").get<uint32_t>(),
                value.at("height").get<uint32_t>(), value.value("parent", ovl_id{0}),
                value.value("x", 0.0f), value.value("y", 0.0f), value.value("z", 100.0f),
                value.value("scaleX", static_cast<float>(value.at("width").get<uint32_t>())),
                value.value("scaleY", static_cast<float>(value.at("height").get<uint32_t>())),
                value.value("opacity", 1.0f), value.value("topmost", false) ? OVL_PAGE_TOPMOST : 0u};
            ovl_page_create_response response{sizeof(ovl_page_create_response), OVL_ABI_VERSION, 0, 0, 0, 0, 0};
            const ovl_result result = creator(&request, &response, current_caller());
            if (result.code != OVL_OK) return CommandResult{result.code, {}, std::string(result.message.data, result.message.size)};
            {
                std::lock_guard lock(page_mutex_);
                managed_pages_.emplace(response.page, response);
                page_owners_[response.page] = current_caller();
            }
            return CommandResult{OVL_OK, json{{"page", response.page}, {"surface", response.surface},
                {"node", response.node}, {"view", response.view}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.page.destroy", "Destroy a Page and its owned scene entities", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            ovl_page_create_response page{};
            PageDestroyer destroyer;
            {
                std::lock_guard lock(page_mutex_);
                const auto it = managed_pages_.find(value.at("page").get<ovl_id>());
                if (it == managed_pages_.end()) return invalid("page is not managed by the control plane");
                page = it->second;
                destroyer = page_destroyer_;
            }
            if (!destroyer) return invalid("page backend is not available");
            const ovl_page_destroy_request request{
                sizeof(ovl_page_destroy_request), OVL_ABI_VERSION,
                page.page, page.surface, page.node, page.view};
            const ovl_result result = destroyer(&request);
            if (result.code != OVL_OK) return CommandResult{result.code, {}, std::string(result.message.data, result.message.size)};
            std::lock_guard lock(page_mutex_);
            if (const auto consumers = page_consumers_.find(page.page); consumers != page_consumers_.end()) {
                for (const ovl_id node : consumers->second) scene_.destroy(node);
                page_consumers_.erase(consumers);
            }
            page_owners_.erase(page.page);
            managed_pages_.erase(page.page);
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);

    commands_.register_command(
        {"overlay.page.scene", "Get the scene entities owned by a managed Page", 0},
        [this, invalid](const std::string& arguments) {
            const ovl_id id = json::parse(arguments).at("page").get<ovl_id>();
            std::lock_guard lock(page_mutex_);
            const auto found = managed_pages_.find(id);
            if (found == managed_pages_.end()) return invalid("page is not managed by the control plane");
            const auto& page = found->second;
            return CommandResult{OVL_OK, json{{"page", page.page}, {"surface", page.surface},
                {"node", page.node}, {"view", page.view}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.page.update", "Update a managed Page window transform and visibility", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            ovl_page_create_response page{};
            {
                std::lock_guard lock(page_mutex_);
                const auto it = managed_pages_.find(value.at("page").get<ovl_id>());
                if (it == managed_pages_.end()) return invalid("page is not managed by the control plane");
                page = it->second;
            }
            Transform transform;
            if (!parse_transform(value, transform)) return invalid("invalid page transform");
            if (!scene_.update_node(page.node, transform, value.value("order", 0), value.value("visible", true))) {
                return invalid("page node update failed");
            }
            if (!scene_.update_view(page.view, value.value("opacity", 1.0f),
                                    value.value("interactive", true), value.value("visible", true))) {
                return invalid("page view update failed");
            }
            if (page_overlay_size(page.page)) {
                const auto width = static_cast<uint32_t>(std::max(1.0f,
                    std::hypot(transform.matrix[0], transform.matrix[1], transform.matrix[2])));
                const auto height = static_cast<uint32_t>(std::max(1.0f,
                    std::hypot(transform.matrix[4], transform.matrix[5], transform.matrix[6])));
                const auto resized = resize_managed_page(page.page, width, height);
                if (resized.code != OVL_OK) return resized;
            }
            return CommandResult{OVL_OK, json{{"generation", scene_.generation()}, {"phase", "accepted"}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.page.detach", "Detach a managed Page Surface from every Output", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const ovl_id id = value.at("page").get<ovl_id>();
            ovl_page_create_response page{};
            { std::lock_guard lock(page_mutex_); const auto found = managed_pages_.find(id);
              // UI cleanup can race tab destruction. Detaching an already
              // destroyed page is idempotent, not a failed navigation.
              if (found == managed_pages_.end()) return CommandResult{OVL_OK, json{{"page", id}, {"detached", true}}.dump(), {}};
              page = found->second; }
            if (!scene_.bind_view_output(page.view, 0) || !scene_.update_view(page.view, 1.0f, true, false))
                return invalid("page detachment failed");
            return CommandResult{OVL_OK, json{{"page", page.page}, {"surface", page.surface}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.page.attach", "Attach an existing Page Surface to an Output rectangle", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            ovl_page_create_response page{};
            { std::lock_guard lock(page_mutex_); const auto found = managed_pages_.find(value.at("page").get<ovl_id>());
              if (found == managed_pages_.end()) return invalid("page is not managed by the control plane"); page = found->second; }
            const ovl_id output_id = value.at("output").get<ovl_id>();
            const auto snapshot = scene_.snapshot();
            const auto output = std::find_if(snapshot.outputs.begin(), snapshot.outputs.end(), [output_id](const Output& item){ return item.id == output_id; });
            const auto camera = output == snapshot.outputs.end() ? snapshot.cameras.end() :
                std::find_if(snapshot.cameras.begin(), snapshot.cameras.end(), [&](const Camera& item){ return item.id == output->camera; });
            if (output == snapshot.outputs.end() || camera == snapshot.cameras.end()) return invalid("output does not exist or has no camera");
            const float width = value.value("width", static_cast<float>(output->width));
            const float height = value.value("height", static_cast<float>(output->height));
            const float x = value.value("x", 0.0f), y = value.value("y", 0.0f);
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(width) || !std::isfinite(height) || width <= 0 || height <= 0)
                return invalid("page rectangle is invalid");
            Transform transform = Transform::identity();
            transform.matrix[0] = width; transform.matrix[5] = height;
            transform.matrix[12] = x + width * 0.5f - static_cast<float>(output->width) * 0.5f;
            transform.matrix[13] = static_cast<float>(output->height) * 0.5f - y - height * 0.5f;
            transform.matrix[14] = value.value("z", 100.0f);
            if (!scene_.reparent_node(page.node, camera->node) ||
                !scene_.update_node(page.node, transform, value.value("order", 0), true) ||
                !scene_.bind_view_output(page.view, output_id) ||
                !scene_.update_view(page.view, value.value("opacity", 1.0f), value.value("interactive", true), true))
                return invalid("page attachment failed");
            const auto resized = resize_managed_page(page.page, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
            if (resized.code != OVL_OK) return resized;
            return CommandResult{OVL_OK, json{{"page", page.page}, {"surface", page.surface}, {"view", page.view}, {"output", output_id}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.page.consumer.create", "Create an independent scene View for a Page Surface", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            ovl_page_create_response page{};
            { std::lock_guard lock(page_mutex_); const auto found = managed_pages_.find(value.at("page").get<ovl_id>());
              if (found == managed_pages_.end()) return invalid("page is not managed by the control plane"); page = found->second; }
            const ovl_id output_id = value.at("output").get<ovl_id>();
            const auto snapshot = scene_.snapshot();
            const auto output = std::find_if(snapshot.outputs.begin(), snapshot.outputs.end(), [output_id](const Output& item) { return item.id == output_id; });
            const auto camera = output == snapshot.outputs.end() ? snapshot.cameras.end() :
                std::find_if(snapshot.cameras.begin(), snapshot.cameras.end(), [&](const Camera& item) { return item.id == output->camera; });
            if (output == snapshot.outputs.end() || camera == snapshot.cameras.end()) return invalid("output does not exist or has no camera");
            const float width = value.value("width", 800.0f), height = value.value("height", 600.0f);
            const float x = value.value("x", 0.0f), y = value.value("y", 0.0f);
            if (!std::isfinite(x) || !std::isfinite(y) || !std::isfinite(width) || !std::isfinite(height) || width <= 0 || height <= 0)
                return invalid("consumer rectangle is invalid");
            const ovl_id node = scene_.create_node(camera->node, "page-consumer");
            const ovl_id view = scene_.create_view(node, page.surface);
            Transform transform = Transform::identity();
            transform.matrix[0] = width; transform.matrix[5] = height;
            transform.matrix[12] = x + width * 0.5f - static_cast<float>(output->width) * 0.5f;
            transform.matrix[13] = static_cast<float>(output->height) * 0.5f - y - height * 0.5f;
            transform.matrix[14] = value.value("z", 100.0f);
            if (!node || !view || !scene_.update_node(node, transform, value.value("order", 0), true) ||
                !scene_.bind_view_output(view, output_id) ||
                !scene_.update_view(view, value.value("opacity", 1.0f), value.value("interactive", false), true)) {
                if (node) scene_.destroy(node);
                else if (view) scene_.destroy(view);
                return invalid("page consumer creation failed");
            }
            { std::lock_guard lock(page_mutex_); page_consumers_[page.page].push_back(node); }
            track_scene_entity(node);
            track_scene_entity(view);
            const auto resized = resize_managed_page(page.page, static_cast<uint32_t>(width), static_cast<uint32_t>(height));
            if (resized.code != OVL_OK) {
                scene_.destroy(node);
                std::lock_guard lock(page_mutex_);
                if (const auto consumers = page_consumers_.find(page.page); consumers != page_consumers_.end()) {
                    std::erase(consumers->second, node);
                    if (consumers->second.empty()) page_consumers_.erase(consumers);
                }
                scene_entity_owners_.erase(node);
                scene_entity_owners_.erase(view);
                return resized;
            }
            return CommandResult{OVL_OK, json{{"node", node}, {"view", view}, {"surface", page.surface}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.page.resize", "Resize a managed Page viewport and its backing Surface", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const ovl_id page_id = value.at("page").get<ovl_id>();
            const uint32_t width = value.at("width").get<uint32_t>();
            const uint32_t height = value.at("height").get<uint32_t>();
            if (!width || !height) return invalid("page dimensions must be non-zero");
            const auto resized = resize_managed_page(page_id, width, height);
            if (resized.code != OVL_OK) return resized;
            return CommandResult{OVL_OK, json{{"phase", "accepted"}, {"generation", scene_.generation()}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.page.navigate", "Navigate a Page without replacing its scene entities", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const ovl_id page_id = value.at("page").get<ovl_id>();
            const std::string url = value.at("url").get<std::string>();
            if (url.empty()) return invalid("page URL must be non-empty");
            PageNavigator navigator;
            { std::lock_guard lock(page_mutex_); navigator = page_navigator_; }
            if (!navigator) return invalid("page navigation backend is not available");
            const ovl_page_navigate_request request{sizeof(ovl_page_navigate_request), OVL_ABI_VERSION,
                                                    page_id, {url.data(), static_cast<uint32_t>(url.size())}};
            const ovl_result navigated = navigator(&request);
            if (navigated.code != OVL_OK) return CommandResult{navigated.code, {}, std::string(navigated.message.data, navigated.message.size)};
            return CommandResult{OVL_OK, json{{"page", page_id}, {"phase", "accepted"}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.node.create", "Create a scene Node", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const auto id = scene_.create_node(value.value("parent", ovl_id{0}), value.value("name", std::string{}));
            if (!id) return invalid("node creation failed");
            track_scene_entity(id);
            return CommandResult{OVL_OK, json{{"id", id}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.node.update", "Update a node transform, order and visibility", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            Transform transform;
            if (!parse_transform(value, transform)) return invalid("invalid node transform");
            const ovl_id id = value.at("id").get<ovl_id>();
            if (value.contains("parent") && !scene_.reparent_node(id, value.at("parent").get<ovl_id>())) {
                return invalid("node reparent failed");
            }
            if (!scene_.update_node(id, transform, value.value("order", 0), value.value("visible", true))) {
                return invalid("node update failed");
            }
            if (const auto page = managed_page_for_node(id); page && page_overlay_size(*page)) {
                const auto width = static_cast<uint32_t>(std::max(1.0f,
                    std::hypot(transform.matrix[0], transform.matrix[1], transform.matrix[2])));
                const auto height = static_cast<uint32_t>(std::max(1.0f,
                    std::hypot(transform.matrix[4], transform.matrix[5], transform.matrix[6])));
                const auto resized = resize_managed_page(*page, width, height);
                if (resized.code != OVL_OK) return resized;
            }
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.node.reparent", "Move a node and its descendants to another parent", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            if (!scene_.reparent_node(value.at("id").get<ovl_id>(), value.value("parent", ovl_id{0}))) {
                return invalid("node reparent failed");
            }
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.node.batch", "Atomically apply multiple node transforms", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            if (!value.contains("updates") || !value.at("updates").is_array()) return invalid("updates must be an array");
            std::vector<NodeUpdate> updates;
            for (const auto& item : value.at("updates")) {
                Transform transform;
                if (!parse_transform(item, transform)) return invalid("invalid node transform in batch");
                NodeUpdate update{item.at("id").get<ovl_id>(), transform, item.value("order", 0),
                                  item.value("visible", true), item.value("parent", ovl_id{0}), item.contains("parent")};
                updates.push_back(update);
            }
            if (!scene_.apply_node_updates(updates)) return invalid("node batch failed");
            for (const auto& update : updates) {
                const auto page = managed_page_for_node(update.id);
                if (!page || !page_overlay_size(*page)) continue;
                const auto width = static_cast<uint32_t>(std::max(1.0f,
                    std::hypot(update.transform.matrix[0], update.transform.matrix[1], update.transform.matrix[2])));
                const auto height = static_cast<uint32_t>(std::max(1.0f,
                    std::hypot(update.transform.matrix[4], update.transform.matrix[5], update.transform.matrix[6])));
                const auto resized = resize_managed_page(*page, width, height);
                if (resized.code != OVL_OK) return resized;
            }
            return CommandResult{OVL_OK, json{{"generation", scene_.generation()}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.node.children", "List direct children of a node", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const ovl_id parent = value.value("parent", ovl_id{0});
            json result = json::array();
            for (const auto& node : scene_.snapshot().nodes) {
                if (node.parent == parent) result.push_back({{"id", node.id}, {"name", node.name}, {"visible", node.visible}, {"order", node.order}});
            }
            return CommandResult{OVL_OK, result.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.view.create", "Create a scene View", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const auto id = scene_.create_view(value.at("node").get<ovl_id>(),
                                               value.at("surface").get<ovl_id>());
            if (!id) return invalid("view creation failed");
            track_scene_entity(id);
            return CommandResult{OVL_OK, json{{"id", id}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.view.update", "Update View visibility, opacity, interaction and orthographic topmost", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            if (!scene_.update_view(value.at("id").get<ovl_id>(), value.value("opacity", 1.0f),
                                    value.value("interactive", true), value.value("visible", true),
                                    value.contains("topmost") ? std::optional<bool>(value.at("topmost").get<bool>()) : std::nullopt)) {
                return invalid("view update failed");
            }
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.view.bind", "Bind an existing View to a node and Surface", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            if (!scene_.bind_view(value.at("view").get<ovl_id>(), value.at("node").get<ovl_id>(),
                                  value.at("surface").get<ovl_id>())) return invalid("view bind failed");
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.pick", "Pick the top interactive View using the active 3D transforms", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const auto hit = scene_.pick(value.at("camera").get<ovl_id>(), value.at("x").get<float>(),
                                          value.at("y").get<float>(), value.at("width").get<uint32_t>(),
                                          value.at("height").get<uint32_t>());
            if (!hit) return CommandResult{OVL_NOT_FOUND, "null", "no interactive view hit"};
            return CommandResult{OVL_OK, json{{"view", hit->view}, {"node", hit->node},
                                               {"distance", hit->distance}, {"order", hit->order},
                                               {"u", hit->u}, {"v", hit->v}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.camera.create", "Create a perspective or orthographic Camera", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const std::string projection_name = value.value("projection", "perspective");
            ProjectionKind projection;
            if (projection_name == "perspective") projection = ProjectionKind::Perspective;
            else if (projection_name == "orthographic") projection = ProjectionKind::Orthographic;
            else return invalid("projection must be perspective or orthographic");
            const auto id = scene_.create_camera(value.at("node").get<ovl_id>(), projection,
                                                 value.value("aspectRatio", 16.0f / 9.0f));
            if (!id) return invalid("camera creation failed");
            track_scene_entity(id);
            return CommandResult{OVL_OK, json{{"id", id}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.camera.update", "Update camera projection parameters", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const std::string projection_name = value.at("projection").get<std::string>();
            ProjectionKind projection;
            if (projection_name == "perspective") projection = ProjectionKind::Perspective;
            else if (projection_name == "orthographic") projection = ProjectionKind::Orthographic;
            else return invalid("projection must be perspective or orthographic");
            const bool updated = scene_.update_camera(
                value.at("id").get<ovl_id>(), projection,
                value.value("verticalFovRadians", 1.0471975512f),
                value.value("orthographicHeight", 10.0f), value.at("aspectRatio").get<float>(),
                value.value("nearPlane", 0.01f), value.value("farPlane", 1000.0f));
            if (!updated) return invalid("camera update failed");
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.output.create", "Create an Output", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const auto id = scene_.create_output(value.value("kind", "desktop.overlay"),
                                                  value.at("width").get<uint32_t>(),
                                                  value.at("height").get<uint32_t>(),
                                                  value.value("transparent", true),
                                                  value.value("camera", ovl_id{0}));
            if (!id) return invalid("output creation failed");
            track_scene_entity(id);
            return CommandResult{OVL_OK, json{{"id", id}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.output.bind_camera", "Bind an Output to a Camera", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            if (!scene_.bind_output_camera(value.at("output").get<ovl_id>(), value.value("camera", ovl_id{0}))) {
                return invalid("output camera binding failed");
            }
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.destroy", "Destroy a scene entity", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const ovl_id id = value.at("id").get<ovl_id>();
            if (!scene_.destroy(id)) return invalid("entity not found");
            bool tracked, consumers;
            {
                std::lock_guard lock(page_mutex_);
                tracked = !scene_entity_owners_.empty();
                consumers = !page_consumers_.empty();
            }
            std::unordered_set<ovl_id> live;
            if (tracked || consumers) {
                const auto snapshot = scene_.snapshot();
                for (const auto& item : snapshot.nodes) live.insert(item.id);
                if (tracked) {
                    for (const auto& item : snapshot.views) live.insert(item.id);
                    for (const auto& item : snapshot.surfaces) live.insert(item.id);
                    for (const auto& item : snapshot.cameras) live.insert(item.id);
                    for (const auto& item : snapshot.outputs) live.insert(item.id);
                }
            }
            std::lock_guard lock(page_mutex_);
            for (auto it = page_consumers_.begin(); it != page_consumers_.end();) {
                std::erase_if(it->second, [&](ovl_id node) { return !live.contains(node); });
                if (it->second.empty()) it = page_consumers_.erase(it);
                else ++it;
            }
            if (tracked) std::erase_if(scene_entity_owners_, [&](const auto& item) { return !live.contains(item.first); });
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);
    commands_.register_command(
        {"overlay.service.restart", "Restart a stopped managed local service", 0},
        [this, invalid](const std::string& arguments) {
            std::string error;
            const auto id = services_.restart(json::parse(arguments).at("id").get<uint64_t>(), &error);
            if (!id) return invalid(error);
            return CommandResult{OVL_OK, json{{"service", id}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.plugin.load", "Load a native plugin package", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!plugins_.load(value.at("root").get<std::string>(),
                               value.at("id").get<std::string>(),
                               value.value("version", "0.0.0"), &error)) {
                return invalid(error);
            }
            return CommandResult{OVL_OK, json{{"id", value.at("id")}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.plugin.stop", "Stop a native plugin", 0},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!plugins_.stop(value.at("id").get<std::string>(), &error)) return invalid(error);
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);
}

ControlPlane::~ControlPlane() {
    request_shutdown();
    script_plugins_.request_shutdown();
    std::deque<std::pair<std::function<CommandResult()>, std::promise<CommandResult>>> pending;
    {
        std::lock_guard lock(main_thread_mutex_);
        pending.swap(main_thread_tasks_);
    }
    for (auto& task : pending) task.second.set_value({OVL_BUSY, {}, "host is shutting down"});
    for (const auto& id : script_plugins_.list()) {
        std::string ignored;
        script_plugins_.stop(id, &ignored);
    }
    destroy_all_pages();
    script_plugins_.set_resource_cleanup({});
}

void ControlPlane::track_scene_entity(ovl_id id) {
    const auto owner = current_caller();
    if (owner.empty()) return;
    const auto scripts = script_plugins_.list();
    if (std::find(scripts.begin(), scripts.end(), owner) == scripts.end()) return;
    std::lock_guard lock(page_mutex_);
    scene_entity_owners_[id] = owner;
}

std::unordered_map<ovl_id, std::string> ControlPlane::scene_entity_owners() const {
    std::lock_guard lock(page_mutex_);
    return scene_entity_owners_;
}

bool ControlPlane::cleanup_script_resources(const std::string& owner, std::string* error) {
    const auto cleanup = [this, owner] {
        std::vector<ovl_id> pages;
        std::vector<ovl_id> entities;
        {
            std::lock_guard lock(page_mutex_);
            for (const auto& [page, id] : page_owners_)
                if (id == owner && managed_pages_.contains(page)) pages.push_back(page);
            for (const auto& [entity, id] : scene_entity_owners_)
                if (id == owner) entities.push_back(entity);
        }
        std::string failure;
        for (const ovl_id page : pages) {
            const auto result = execute("overlay.page.destroy", json{{"page", page}}.dump());
            if (result.code != OVL_OK) failure = result.error.empty() ? "failed to destroy a script Page" : result.error;
        }
        for (const ovl_id entity : entities)
            execute("overlay.scene.destroy", json{{"id", entity}}.dump());
        {
            std::lock_guard lock(page_mutex_);
            std::erase_if(scene_entity_owners_, [&](const auto& item) { return item.second == owner; });
        }
        return CommandResult{static_cast<uint32_t>(failure.empty() ? OVL_OK : OVL_INTERNAL_ERROR), "{}", std::move(failure)};
    };
    bool direct;
    {
        std::lock_guard lock(main_thread_mutex_);
        direct = !main_thread_bound_ || main_thread_id_ == std::this_thread::get_id();
    }
    const auto result = direct ? cleanup() : invoke_on_main(cleanup);
    if (result.code != OVL_OK && error) *error = result.error;
    return result.code == OVL_OK;
}

void ControlPlane::begin_frame() {
    std::lock_guard lock(frame_mutex_);
    ++frame_status_.id;
    frame_status_.phase = FramePhase::Accepted;
    frame_status_.accepted_generation = scene_.generation();
    frame_status_.applied_generation = 0;
    frame_status_.ready_generation = 0;
    frame_status_.presented_generation = 0;
    frame_status_.error.clear();
}

void ControlPlane::frame_applied(uint64_t generation) {
    std::lock_guard lock(frame_mutex_);
    frame_status_.phase = FramePhase::Applied;
    frame_status_.applied_generation = generation;
}

void ControlPlane::frame_ready(uint64_t generation) {
    std::lock_guard lock(frame_mutex_);
    frame_status_.phase = FramePhase::Ready;
    frame_status_.ready_generation = generation;
}

void ControlPlane::frame_presented(uint64_t generation) {
    std::lock_guard lock(frame_mutex_);
    frame_status_.phase = FramePhase::Presented;
    frame_status_.presented_generation = generation;
    completed_frame_status_ = frame_status_;
}

void ControlPlane::frame_failed(std::string error) {
    std::lock_guard lock(frame_mutex_);
    frame_status_.phase = FramePhase::Failed;
    frame_status_.error = std::move(error);
    completed_frame_status_ = frame_status_;
}

ControlPlane::FrameStatus ControlPlane::frame_status() const {
    std::lock_guard lock(frame_mutex_);
    return completed_frame_status_.id ? completed_frame_status_ : frame_status_;
}

void ControlPlane::bind_main_thread() {
    std::lock_guard lock(main_thread_mutex_);
    main_thread_id_ = std::this_thread::get_id();
    main_thread_bound_ = true;
}

size_t ControlPlane::drain_main_thread_tasks(size_t maximum) {
    {
        std::lock_guard lock(main_thread_mutex_);
        if (!main_thread_bound_ || main_thread_id_ != std::this_thread::get_id()) return 0;
    }
    size_t completed = 0;
    while (completed < maximum) {
        std::pair<std::function<CommandResult()>, std::promise<CommandResult>> task;
        {
            std::lock_guard lock(main_thread_mutex_);
            if (main_thread_tasks_.empty()) break;
            task = std::move(main_thread_tasks_.front());
            main_thread_tasks_.pop_front();
        }
        try {
            task.second.set_value(task.first());
        } catch (const std::exception& exception) {
            task.second.set_value({OVL_INTERNAL_ERROR, {}, exception.what()});
        } catch (...) {
            task.second.set_value({OVL_INTERNAL_ERROR, {}, "main-thread command threw an unknown exception"});
        }
        ++completed;
    }
    return completed;
}

CommandResult ControlPlane::execute_on_main(const std::string& name, const std::string& arguments_json,
                                             std::stop_token stop, const std::string& caller) const {
    if (shutdown_requested() && name != "overlay.shutdown") return {OVL_BUSY, {}, "host is shutting down"};
    return invoke_on_main([this, name, arguments_json, caller] {
        CallerScope scope(this, caller);
        return commands_.execute(name, arguments_json);
    }, stop);
}

CommandResult ControlPlane::invoke_on_main(std::function<CommandResult()> task, std::stop_token stop) const {
    if (stop.stop_requested() || shutdown_requested()) return {OVL_BUSY, {}, "host is stopping"};
    bool direct;
    {
        std::lock_guard lock(main_thread_mutex_);
        direct = !main_thread_bound_ || main_thread_id_ == std::this_thread::get_id();
    }
    if (direct) return task();
    std::promise<CommandResult> promise;
    auto future = promise.get_future();
    {
        std::lock_guard lock(main_thread_mutex_);
        if (main_thread_tasks_.size() >= 1024) return {OVL_BUSY, {}, "main-thread command queue is full"};
        main_thread_tasks_.emplace_back([this, task = std::move(task), stop] {
            if (stop.stop_requested() || shutdown_requested()) return CommandResult{OVL_BUSY, {}, "host is stopping"};
            return task();
        }, std::move(promise));
    }
    while (future.wait_for(std::chrono::milliseconds(5)) != std::future_status::ready) {
        if (stop.stop_requested() || shutdown_requested()) return {OVL_BUSY, {}, "host is stopping"};
    }
    return future.get();
}

std::string ControlPlane::current_caller() const {
    for (auto scope = CallerScope::current; scope; scope = scope->previous)
        if (scope->owner == this) return scope->caller;
    return {};
}

std::optional<std::pair<uint32_t, uint32_t>> ControlPlane::page_overlay_size(ovl_id page) const {
    ovl_id surface = 0, primary_view = 0;
    {
        std::lock_guard lock(page_mutex_);
        const auto found = managed_pages_.find(page);
        if (found == managed_pages_.end()) return std::nullopt;
        surface = found->second.surface;
        primary_view = found->second.view;
    }
    const auto snapshot = scene_.snapshot();
    const View* selected = nullptr;
    for (const auto& view : snapshot.views) {
        if (view.surface != surface || !view.output) continue;
        const auto output = std::find_if(snapshot.outputs.begin(), snapshot.outputs.end(),
            [id = view.output](const auto& item) { return item.id == id && item.kind == "desktop.overlay"; });
        if (output == snapshot.outputs.end()) continue;
        if (view.id == primary_view) { selected = &view; break; }
        if (!selected) selected = &view;
    }
    if (!selected) return std::nullopt;
    const auto node = std::find_if(snapshot.nodes.begin(), snapshot.nodes.end(),
        [id = selected->node](const auto& item) { return item.id == id; });
    if (node == snapshot.nodes.end()) return std::nullopt;
    const float width = std::hypot(node->local_transform.matrix[0], node->local_transform.matrix[1], node->local_transform.matrix[2]);
    const float height = std::hypot(node->local_transform.matrix[4], node->local_transform.matrix[5], node->local_transform.matrix[6]);
    if (!std::isfinite(width) || !std::isfinite(height) || width < 1.0f || height < 1.0f) return std::nullopt;
    return std::pair{static_cast<uint32_t>(std::lround(width)), static_cast<uint32_t>(std::lround(height))};
}

CommandResult ControlPlane::resize_managed_page(ovl_id page, uint32_t width, uint32_t height) const {
    if (!page || !width || !height) return {OVL_INVALID_ARGUMENT, {}, "page dimensions must be non-zero"};
    PageResizer resizer;
    {
        std::lock_guard lock(page_mutex_);
        resizer = page_resizer_;
    }
    if (!resizer) return {OVL_UNSUPPORTED, {}, "page resize backend is not available"};
    const ovl_page_resize_request request{sizeof(ovl_page_resize_request), OVL_ABI_VERSION, page, width, height};
    const ovl_result resized = resizer(&request);
    if (resized.code != OVL_OK) return {resized.code, {}, std::string(resized.message.data, resized.message.size)};
    return {OVL_OK, "{}", {}};
}

std::optional<ovl_id> ControlPlane::managed_page_for_node(ovl_id node) const {
    std::lock_guard lock(page_mutex_);
    for (const auto& [page, response] : managed_pages_)
        if (response.node == node) return page;
    return std::nullopt;
}

void ControlPlane::destroy_all_pages() {
    PageDestroyer destroyer;
    std::vector<ovl_page_create_response> pages;
    {
        std::lock_guard lock(page_mutex_);
        destroyer = page_destroyer_;
        for (const auto& [id, page] : managed_pages_) { (void)id; pages.push_back(page); }
        managed_pages_.clear();
    }
    if (!destroyer) return;
    for (const auto& page : pages) {
        const ovl_page_destroy_request request{
            sizeof(ovl_page_destroy_request), OVL_ABI_VERSION,
            page.page, page.surface, page.node, page.view};
        destroyer(&request);
    }
}

void ControlPlane::set_page_backend(PageCreator creator, PageDestroyer destroyer, PageResizer resizer, PageNavigator navigator) {
    std::lock_guard lock(page_mutex_);
    page_creator_ = std::move(creator);
    page_destroyer_ = std::move(destroyer);
    page_resizer_ = std::move(resizer);
    page_navigator_ = std::move(navigator);
}

CommandResult ControlPlane::execute(const std::string& name, const std::string& arguments_json) const {
    return commands_.execute(name, arguments_json);
}

std::string ControlPlane::describe() const {
    json value = json::array();
    for (const CommandDescription& command : commands_.list()) {
        value.push_back({{"name", command.name}, {"summary", command.summary}, {"flags", command.flags},
            {"argumentType", command.flags & OVL_COMMAND_ARGUMENT_BOOL ? "boolean" : "json"}});
    }
    return value.dump();
}

}
