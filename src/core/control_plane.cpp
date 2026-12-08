#include <overlay/control_plane.h>
#include <overlay/base64.h>
#include <overlay/transform_json.h>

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

json operation_json(const OperationManager::Snapshot& operation) {
    return {{"id", operation.id}, {"name", operation.name}, {"state", operation_state_name(operation.state)},
            {"code", operation.result.code}, {"result", operation.result.json}, {"error", operation.result.error},
            {"progress", operation.progress.empty() ? json() : json::parse(operation.progress, nullptr, false)}};
}

json service_json(const ServiceManager::Status& service) {
    return {{"id", service.id}, {"name", service.name}, {"running", service.running}, {"ready", service.ready},
            {"restartable", service.restartable}, {"exitCode", service.exit_code}, {"log", service.log}};
}

json buffer_json(const SharedBufferManager::Info& buffer) {
    return {{"id", buffer.id}, {"owner", buffer.owner}, {"mimeType", buffer.mime_type},
            {"size", buffer.size}, {"generation", buffer.generation}};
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
    : hotkeys_(commands_, input_), plugins_(commands_, events_, scene_, input_),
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
    script_plugins_.set_wait_pump([this] { drain_main_thread_tasks(4); });
    script_plugins_.set_host_dispatch([this](std::function<void()> task) { return post_on_main(std::move(task)); });
    hotkeys_.set_owner_lookup([this] { return current_caller(); });
    plugins_.set_registration_cleanup([this](const std::string& owner) { hotkeys_.remove_defaults(owner); });
    const auto invalid = [](const std::string& message) {
        return CommandResult{OVL_INVALID_ARGUMENT, {}, message};
    };
    commands_.register_command(
        {"overlay.service.start", "Start a managed local service process", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"commandLine":{"type":"string","description":"Windows command line for the managed process, including correctly quoted executable and arguments."},"name":{"type":"string","description":"Human-readable display name for the created or selected resource."},"readyMarker":{"type":"string","description":"Text in process output marking readiness; empty means no output marker is required."},"readyTimeoutMs":{"type":"integer","description":"Maximum milliseconds to wait for the process readiness marker."},"workingDirectory":{"type":"string","description":"Working directory used to launch the managed local process."}},"required":["name","commandLine"],"type":"object"})"},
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
        {"overlay.service.query", "Query a managed local service", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"integer","description":"Identifier of the managed service to address."}},"required":["id"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto service = services_.query(json::parse(arguments).at("id").get<uint64_t>());
            if (!service) return invalid("service not found");
            return CommandResult{OVL_OK, service_json(*service).dump(), {}};
        }, 0);
    commands_.register_command(
        {"overlay.service.stop", "Stop a managed local service", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"integer","description":"Identifier of the managed service to address."}},"required":["id"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            std::string error;
            if (!services_.stop(json::parse(arguments).at("id").get<uint64_t>(), &error)) return invalid(error);
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);
    commands_.register_command(
        {"overlay.service.list", "List managed local services", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) { json value = json::array(); for (const auto& service : services_.list()) value.push_back(service_json(service)); return CommandResult{OVL_OK, value.dump(), {}}; }, 0);
    commands_.register_command(
        {"overlay.buffer.create", "Create an owned shared binary buffer from base64 data", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"base64":{"type":"string","description":"Standard Base64-encoded bytes used to initialize the buffer."},"mimeType":{"type":"string","description":"MIME type describing the shared buffer contents; defaults to application/octet-stream."},"owner":{"type":"string","description":"Owner label used to group and locate shared buffers."}},"required":["base64"],"type":"object"})"},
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
        {"overlay.buffer.append", "Append a bounded upload chunk with an expected-size concurrency guard", 0, {}, {}, {}, {},
            R"({"type":"object","properties":{"id":{"type":"integer","minimum":1,"description":"Buffer created with the first upload chunk."},"expectedSize":{"type":"integer","minimum":0,"description":"Exact current byte size; stale or duplicate append attempts fail."},"base64":{"type":"string","minLength":4,"maxLength":349528,"description":"Next standard Base64 chunk, at most 256 KiB decoded."}},"required":["id","expectedSize","base64"],"additionalProperties":false})"},
        [this, invalid](const std::string& arguments) {
            const auto value=json::parse(arguments);const auto data=base64_decode(value.at("base64").get<std::string>());
            if(!data)return invalid("invalid base64 upload chunk");
            std::string error;const auto info=shared_buffers_.append(value.at("id").get<uint64_t>(),value.at("expectedSize").get<uint64_t>(),*data,&error);
            return info?CommandResult{OVL_OK,buffer_json(*info).dump(),{}}:invalid(error);
        },0);
    commands_.register_command(
        {"overlay.buffer.read", "Read a bounded base64 chunk from a shared binary buffer", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"integer","description":"Identifier of the shared buffer to address."},"length":{"type":"integer","description":"Maximum number of buffer bytes to read from offset.","minimum":0},"offset":{"type":"integer","description":"Zero-based byte offset within the shared buffer; defaults to 0.","minimum":0}},"required":["id"],"type":"object"})"},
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
        {"overlay.buffer.query", "Query shared buffer metadata", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"integer","description":"Identifier of the shared buffer to address."}},"required":["id"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto buffer = shared_buffers_.query(json::parse(arguments).at("id").get<uint64_t>());
            return buffer ? CommandResult{OVL_OK, buffer_json(*buffer).dump(), {}} : invalid("shared buffer not found");
        }, 0);
    commands_.register_command(
        {"overlay.buffer.list", "List shared buffers, optionally filtered by owner", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"owner":{"type":"string","description":"Owner label used to group and locate shared buffers."}},"type":"object"})"},
        [this](const std::string& arguments) {
            const auto value = json::parse(arguments);
            json result = json::array();
            for (const auto& buffer : shared_buffers_.list(value.value("owner", ""))) result.push_back(buffer_json(buffer));
            return CommandResult{OVL_OK, result.dump(), {}};
        }, 0);
    commands_.register_command(
        {"overlay.buffer.release", "Release shared binary buffers", 0, {}, {}, {}, {},
            R"({"type":"object","properties":{"id":{"type":"integer","minimum":1,"description":"One shared buffer to release."},"ids":{"type":"array","maxItems":64,"uniqueItems":true,"items":{"type":"integer","minimum":1},"description":"Shared buffers to release together; an empty list is allowed."},"ignoreMissing":{"type":"boolean","description":"Treat already-released buffers as success; defaults to false."}},"oneOf":[{"required":["id"]},{"required":["ids"]}],"additionalProperties":false})"},
        [this, invalid](const std::string& arguments) {
            const auto value=json::parse(arguments);
            const auto ids=value.contains("id")?std::vector<uint64_t>{value.at("id").get<uint64_t>()}:value.at("ids").get<std::vector<uint64_t>>();
            std::string error;
            for(const auto id:ids)
                if(!shared_buffers_.release(id,&error)&&!value.value("ignoreMissing",false))return invalid(error);
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);
    commands_.register_command(
        {"overlay.task.schedule", "Schedule a control-plane command and return an operation ID", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"arguments":{"description":"Dynamic JSON value for the scheduled command, including booleans, strings, arrays or objects. Its own input Schema is validated at execution."},"command":{"type":"string","description":"Registered command name to invoke.","minLength":1},"delayMs":{"type":"integer","description":"Delay before starting the command, in milliseconds; defaults to 0.","minimum":0,"maximum":86400000}},"required":["command"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const std::string command = value.at("command").get<std::string>();
            const std::string payload = value.value("arguments", json::object()).dump();
            const int64_t delay = value.value("delayMs", int64_t{0});
            if (delay < 0 || delay > 86'400'000) return invalid("delayMs must be between 0 and one day");
            const uint64_t id = operations_.schedule(command, std::chrono::milliseconds(delay),
                [this, command, payload, caller = current_caller()](std::stop_token stop) {
                    if (stop.stop_requested()) return CommandResult{OVL_BUSY, {}, "operation canceled"};
                    return execute_on_main(command, payload, stop, caller);
                });
            return CommandResult{OVL_OK, json{{"operation", id}}.dump(), {}};
        }, 0);
    commands_.register_command(
        {"overlay.operation.query", "Query an operation by ID", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"integer","description":"Identifier of the asynchronous operation to address."}},"required":["id"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const auto operation = operations_.query(value.at("id").get<uint64_t>());
            if (!operation) return invalid("operation not found");
            return CommandResult{OVL_OK, operation_json(*operation).dump(), {}};
        }, 0);
    commands_.register_command(
        {"overlay.operation.cancel", "Request cancellation of an operation", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"integer","description":"Identifier of the asynchronous operation to address."}},"required":["id"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            if (!operations_.cancel(value.at("id").get<uint64_t>())) return invalid("operation not found");
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);
    commands_.register_command(
        {"overlay.operation.list", "List operations", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) {
            json value = json::array();
            for (const auto& operation : operations_.list()) value.push_back(operation_json(operation));
            return CommandResult{OVL_OK, value.dump(), {}};
        }, 0);
    commands_.register_command(
        {"overlay.package.update", "Install and activate a newer native or script package", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"string","description":"Identifier of the plugin package to address."},"kind":{"type":"string","description":"Package runtime kind: native DLL or managed script.","enum":["native","script"]},"scope":{"type":"string","description":"Package catalog scope: global or current profile.","enum":["global","profile"]},"source":{"type":"string","description":"Filesystem directory or ZIP archive containing plugin.json and package files."},"version":{"type":"string","description":"Required immutable package version label."}},"required":["source","id","version","kind"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!plugin_catalog_.install(value.at("source").get<std::string>(), value.at("id").get<std::string>(),
                                         value.at("version").get<std::string>(), value.at("kind").get<std::string>(),
                                         true, &error, value.value("scope", "global"))) return invalid(error);
            return CommandResult{OVL_OK, plugin_catalog_.to_json(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.package.install", "Install a native or script directory package", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"enable":{"type":"boolean","description":"Whether to enable and activate this package after installation; defaults to true."},"id":{"type":"string","description":"Identifier of the plugin package to address."},"kind":{"type":"string","description":"Package runtime kind: native DLL or managed script.","enum":["native","script"]},"scope":{"type":"string","description":"Package catalog scope: global or current profile.","enum":["global","profile"]},"source":{"type":"string","description":"Filesystem directory or ZIP archive containing plugin.json and package files."},"version":{"type":"string","description":"Required immutable package version label."}},"required":["source","id","version","kind"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!plugin_catalog_.install(value.at("source").get<std::string>(), value.at("id").get<std::string>(),
                                         value.at("version").get<std::string>(), value.at("kind").get<std::string>(),
                                         value.value("enable", false), &error, value.value("scope", "global"))) return invalid(error);
            return CommandResult{OVL_OK, plugin_catalog_.to_json(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.package.link", "Link a development plugin directory without copying it", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"enable":{"type":"boolean","description":"Whether to enable and activate this package after installation; defaults to true."},"id":{"type":"string","description":"Identifier of the plugin package to address."},"kind":{"type":"string","description":"Package runtime kind: native DLL or managed script.","enum":["native","script"]},"scope":{"type":"string","description":"Package catalog scope: global or current profile.","enum":["global","profile"]},"source":{"type":"string","description":"Filesystem directory containing plugin.json and package files."},"version":{"type":"string","description":"Required immutable package version label."}},"required":["source","id","version","kind"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!plugin_catalog_.link(value.at("source").get<std::string>(), value.at("id").get<std::string>(),
                                      value.at("version").get<std::string>(), value.at("kind").get<std::string>(),
                                      value.value("enable", true), &error, value.value("scope", "global"))) return invalid(error);
            return CommandResult{OVL_OK, plugin_catalog_.to_json(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.package.enable", "Enable an installed plugin version", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"string","description":"Identifier of the plugin package to address."},"scope":{"type":"string","description":"Package catalog scope: global or current profile.","enum":["global","profile"]},"version":{"type":"string","description":"Package version label; optional for selecting an installed package version."}},"required":["id"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!plugin_catalog_.enable(value.at("id").get<std::string>(), value.value("version", ""), &error,
                                        value.value("scope", "global"))) return invalid(error);
            return CommandResult{OVL_OK, plugin_catalog_.to_json(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.package.disable", "Disable an installed plugin", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"string","description":"Identifier of the plugin package to address."},"scope":{"type":"string","description":"Package catalog scope: global or current profile.","enum":["global","profile"]}},"required":["id"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!plugin_catalog_.disable(value.at("id").get<std::string>(), &error,
                                         value.value("scope", "global"))) return invalid(error);
            return CommandResult{OVL_OK, plugin_catalog_.to_json(), {}};
        }, 0);
    commands_.register_command(
        {"overlay.package.start", "Start an enabled plugin without changing its installed state", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"string","description":"Identifier of the plugin package to address."},"scope":{"type":"string","description":"Package catalog scope: global or current profile.","enum":["global","profile"]},"version":{"type":"string","description":"Package version label; optional for selecting an installed package version."}},"required":["id"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments); std::string error;
            if (!plugin_catalog_.start_runtime(value.at("id").get<std::string>(), value.value("version", std::string{}),
                                               &error, value.value("scope", "global"))) return invalid(error);
            return CommandResult{OVL_OK, plugin_catalog_.to_json(), {}};
        }, 0);
    commands_.register_command(
        {"overlay.package.stop", "Stop an enabled plugin while keeping it installed and enabled", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"string","description":"Identifier of the plugin package to address."},"scope":{"type":"string","description":"Package catalog scope: global or current profile.","enum":["global","profile"]}},"required":["id"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            std::string error;
            const auto value = json::parse(arguments);
            if (!plugin_catalog_.stop_runtime(value.at("id").get<std::string>(), &error,
                                              value.value("scope", "global"))) return invalid(error);
            return CommandResult{OVL_OK, plugin_catalog_.to_json(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.package.remove", "Remove an installed plugin version", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"string","description":"Identifier of the plugin package to address."},"scope":{"type":"string","description":"Package catalog scope: global or current profile.","enum":["global","profile"]},"version":{"type":"string","description":"Package version label; optional for selecting an installed package version."}},"required":["id"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!plugin_catalog_.remove(value.at("id").get<std::string>(), value.value("version", ""), &error,
                                        value.value("scope", "global"))) return invalid(error);
            return CommandResult{OVL_OK, plugin_catalog_.to_json(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.package.list", "List installed native and script packages", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) { return CommandResult{OVL_OK, plugin_catalog_.to_json(), {}}; }, 0);

    commands_.register_command(
        {"overlay.input.status", "Return host input routing status", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) {
            if (input_status_provider_) return CommandResult{OVL_OK, input_status_provider_(), {}};
            json value{{"registrations", input_.registration_count()},
                       {"hostHotkeys", true},
                       {"rawInputObserved", true}};
            return CommandResult{OVL_OK, value.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.status", "Return host and scene status", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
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
        {"overlay.frame.status", "Return the last submitted frame phase and scene generations", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) { return CommandResult{OVL_OK, frame_json(frame_status()).dump(), {}}; }, 0);

    commands_.register_command(
        {"overlay.script.load", "Load a JS or TS plugin package", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"string","description":"Identifier of the script plugin to address."},"root":{"type":"string","description":"Filesystem directory containing the plugin.json manifest and plugin entry."},"version":{"type":"string","description":"Package version label; optional for selecting an installed package version."}},"required":["root","id"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!script_plugins_.load(value.at("root").get<std::string>(), value.at("id").get<std::string>(),
                                      value.value("version", "0.0.0"), &error)) return invalid(error);
            return CommandResult{OVL_OK, json{{"id", value.at("id")}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.script.stop", "Stop a JS or TS plugin", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"string","description":"Identifier of the script plugin to address."}},"required":["id"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!script_plugins_.stop(value.at("id").get<std::string>(), &error)) return invalid(error);
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);

    commands_.register_command(
        {"overlay.script.list", "List active JS and TS plugins", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) { return CommandResult{OVL_OK, json(script_plugins_.list()).dump(), {}}; }, 0);

    commands_.register_command(
        {"overlay.shutdown", "Request a clean host shutdown", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) {
            request_shutdown();
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);

    commands_.register_command(
        {"overlay.commands.list", "List discovered commands", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) {
            json value = json::array();
            for (const CommandDescription& command : commands_.list()) {
                value.push_back({{"name", command.name}, {"summary", command.summary}, {"flags", command.flags},
                    {"argumentType", command.flags & OVL_COMMAND_ARGUMENT_BOOL ? "boolean" : "json"},
                    {"owner", command.owner}, {"category", command.category},
                    {"parameters", command.parameters}, {"returns", command.returns},
                    {"inputSchema", command.input_schema_json.empty() ? json() : json::parse(command.input_schema_json, nullptr, false)},
                    {"outputSchema", command.output_schema_json.empty() ? json() : json::parse(command.output_schema_json, nullptr, false)},
                    {"userAction", command.user_action}, {"toolVisible", command.tool_visible}, {"inputMethod", command.input_method}});
            }
            return CommandResult{OVL_OK, value.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.query", "Return the current scene snapshot", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) {
            return CommandResult{OVL_OK, scene_.to_json(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.surface.create", "Create a Surface", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"height":{"type":"integer","description":"Height of the target rectangle or viewport in pixels."},"source":{"type":"string","description":"Source label identifying the producer of this pixel Surface."},"width":{"type":"integer","description":"Width of the target rectangle or viewport in pixels."}},"required":["width","height"],"type":"object"})"},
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
        {"overlay.page.create", "Create an unplaced Page and its Surface", 0, {}, {}, {}, {},
            R"({"type":"object","required":["url","width","height"],"properties":{"url":{"type":"string","minLength":1,"description":"URL to load or navigate to."},"width":{"type":"integer","minimum":1,"maximum":8192,"description":"Width of the target rectangle or viewport in pixels."},"height":{"type":"integer","minimum":1,"maximum":8192,"description":"Height of the target rectangle or viewport in pixels."},"parent":{"type":"integer","description":"Parent scene Node ID; zero selects the scene root where supported."},"x":{"type":"number","description":"Initial X translation relative to the parent Node, in scene units."},"y":{"type":"number","description":"Initial Y translation relative to the parent Node, in scene units."},"z":{"type":"number","description":"Depth along the scene z axis, in scene units."},"scaleX":{"type":"number","description":"Initial Page plane width scale in scene units."},"scaleY":{"type":"number","description":"Initial Page plane height scale in scene units."},"opacity":{"type":"number","minimum":0,"maximum":1,"description":"View opacity from 0 (transparent) to 1 (opaque)."},"topmost":{"type":"boolean","description":"Whether the View renders in the topmost Overlay layer."}},"additionalProperties":false})"},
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
                {"node", response.node}, {"view", response.view}, {"output", response.output}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.page.destroy", "Destroy a Page and its owned scene entities", 0, {}, {}, {}, {},
            R"({"type":"object","properties":{"page":{"type":"integer","description":"Live Page ID returned by Page creation or runtime inventory.","minimum":0}},"additionalProperties":false,"required":["page"]})"},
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
        {"overlay.page.scene", "Get the scene entities owned by a managed Page", 0, {}, {}, {}, {},
            R"({"type":"object","properties":{"page":{"type":"integer","description":"Live Page ID returned by Page creation or runtime inventory.","minimum":0}},"additionalProperties":false,"required":["page"]})"},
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
        {"overlay.page.update", "Update a managed Page window transform and visibility", 0, {}, {}, {}, {},
            R"({"type":"object","required":["page"],"properties":{"page":{"type":"integer","minimum":1,"description":"Live Page ID returned by Page creation or runtime inventory."},"matrix":{"type":"array","items":{"type":"number"},"minItems":16,"maxItems":16,"description":"Column-major 4\u00d74 local transform (16 numbers); translation is at indices 12, 13 and 14."},"position":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3,"description":"Local position vector [x, y, z] in scene units."},"rotation":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3,"description":"Local Euler rotation [x, y, z] in radians, composed in Z-Y-X order; defaults to [0, 0, 0]."},"scale":{"type":"array","items":{"type":"number"},"minItems":3,"maxItems":3,"description":"Local scale factors [x, y, z]."},"order":{"type":"integer","description":"Sibling drawing order; larger values are ordered after lower values."},"visible":{"type":"boolean","description":"Whether this scene element participates in rendering."},"opacity":{"type":"number","minimum":0,"maximum":1,"description":"View opacity from 0 (transparent) to 1 (opaque)."},"interactive":{"type":"boolean","description":"Whether this View accepts pointer hit testing and user interaction."}},"additionalProperties":false})"},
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
        {"overlay.page.detach", "Detach a managed Page Surface from every Output", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"page":{"type":"integer","description":"Live Page ID returned by Page creation or runtime inventory.","minimum":0}},"required":["page"],"type":"object"})"},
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
        {"overlay.page.attach", "Attach an existing Page Surface to an Output rectangle", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"height":{"type":"number","description":"Height of the target rectangle or viewport in pixels."},"interactive":{"type":"boolean","description":"Whether this View accepts pointer hit testing and user interaction."},"opacity":{"type":"number","description":"View opacity from 0 (transparent) to 1 (opaque)."},"order":{"type":"integer","description":"Sibling drawing order; larger values are ordered after lower values."},"output":{"type":"integer","description":"Scene Output ID to receive the View or projection.","minimum":0},"page":{"type":"integer","description":"Live Page ID returned by Page creation or runtime inventory.","minimum":0},"width":{"type":"number","description":"Width of the target rectangle or viewport in pixels."},"x":{"type":"number","description":"Horizontal coordinate in pixels relative to the target Output origin."},"y":{"type":"number","description":"Vertical coordinate in pixels relative to the target Output origin."},"z":{"type":"number","description":"Depth along the scene z axis, in scene units."}},"required":["page","output"],"type":"object"})"},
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
        {"overlay.page.consumer.create", "Create an independent scene View for a Page Surface", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"height":{"type":"number","description":"Height of the target rectangle or viewport in pixels."},"interactive":{"type":"boolean","description":"Whether this View accepts pointer hit testing and user interaction."},"opacity":{"type":"number","description":"View opacity from 0 (transparent) to 1 (opaque)."},"order":{"type":"integer","description":"Sibling drawing order; larger values are ordered after lower values."},"output":{"type":"integer","description":"Scene Output ID to receive the View or projection.","minimum":0},"page":{"type":"integer","description":"Live Page ID returned by Page creation or runtime inventory.","minimum":0},"width":{"type":"number","description":"Width of the target rectangle or viewport in pixels."},"x":{"type":"number","description":"Horizontal coordinate in pixels relative to the target Output origin."},"y":{"type":"number","description":"Vertical coordinate in pixels relative to the target Output origin."},"z":{"type":"number","description":"Depth along the scene z axis, in scene units."}},"required":["page","output"],"type":"object"})"},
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
        {"overlay.page.resize", "Resize a managed Page viewport and its backing Surface", 0, {}, {}, {}, {},
            R"({"type":"object","required":["page","width","height"],"properties":{"page":{"type":"integer","minimum":1,"description":"Live Page ID returned by Page creation or runtime inventory."},"width":{"type":"integer","minimum":1,"maximum":8192,"description":"Width of the target rectangle or viewport in pixels."},"height":{"type":"integer","minimum":1,"maximum":8192,"description":"Height of the target rectangle or viewport in pixels."}},"additionalProperties":false})"},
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
        {"overlay.page.navigate", "Navigate a Page without replacing its scene entities", 0, {}, {}, {}, {},
            R"({"type":"object","properties":{"page":{"type":"integer","description":"Live Page ID returned by Page creation or runtime inventory.","minimum":0},"url":{"type":"string","minLength":1,"description":"URL to load or navigate to."}},"additionalProperties":false,"required":["page","url"]})"},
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
        {"overlay.scene.node.create", "Create a scene Node", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"name":{"type":"string","description":"Human-readable display name for the created or selected resource."},"order":{"type":"integer","description":"Sibling drawing order; larger values are ordered after lower values."},"parent":{"type":"integer","description":"Parent scene Node ID; zero selects the scene root where supported."},"visible":{"type":"boolean","description":"Whether this scene element participates in rendering."}},"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const auto id = scene_.create_node(value.value("parent", ovl_id{0}), value.value("name", std::string{}));
            if (!id) return invalid("node creation failed");
            track_scene_entity(id);
            return CommandResult{OVL_OK, json{{"id", id}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.node.update", "Update a node transform, order and visibility", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"integer","description":"Identifier of the scene Node to address."},"matrix":{"items":{"type":"number"},"maxItems":16,"minItems":16,"type":"array","description":"Column-major 4\u00d74 local transform (16 numbers); translation is at indices 12, 13 and 14."},"order":{"type":"integer","description":"Sibling drawing order; larger values are ordered after lower values."},"parent":{"type":"integer","description":"Parent scene Node ID; zero selects the scene root where supported."},"position":{"items":{"type":"number"},"maxItems":3,"minItems":3,"type":"array","description":"Local position vector [x, y, z] in scene units."},"rotation":{"items":{"type":"number"},"maxItems":3,"minItems":3,"type":"array","description":"Local Euler rotation [x, y, z] in radians, composed in Z-Y-X order; defaults to [0, 0, 0]."},"scale":{"items":{"type":"number"},"maxItems":3,"minItems":3,"type":"array","description":"Local scale factors [x, y, z]."},"visible":{"type":"boolean","description":"Whether this scene element participates in rendering."}},"required":["id"],"type":"object"})"},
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
        {"overlay.scene.node.reparent", "Move a node and its descendants to another parent", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"integer","description":"Identifier of the scene Node to address."},"parent":{"type":"integer","description":"Parent scene Node ID; zero selects the scene root where supported."}},"required":["id"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            if (!scene_.reparent_node(value.at("id").get<ovl_id>(), value.value("parent", ovl_id{0}))) {
                return invalid("node reparent failed");
            }
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.node.batch", "Atomically apply multiple node transforms", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"updates":{"items":{"additionalProperties":false,"properties":{"id":{"type":"integer","description":"Identifier of the scene Node to address."},"matrix":{"items":{"type":"number"},"maxItems":16,"minItems":16,"type":"array","description":"Column-major 4\u00d74 local transform (16 numbers); translation is at indices 12, 13 and 14."},"order":{"type":"integer","description":"Sibling drawing order; larger values are ordered after lower values."},"parent":{"type":"integer","description":"Parent scene Node ID; zero selects the scene root where supported."},"position":{"items":{"type":"number"},"maxItems":3,"minItems":3,"type":"array","description":"Local position vector [x, y, z] in scene units."},"rotation":{"items":{"type":"number"},"maxItems":3,"minItems":3,"type":"array","description":"Local Euler rotation [x, y, z] in radians, composed in Z-Y-X order; defaults to [0, 0, 0]."},"scale":{"items":{"type":"number"},"maxItems":3,"minItems":3,"type":"array","description":"Local scale factors [x, y, z]."},"visible":{"type":"boolean","description":"Whether this scene element participates in rendering."}},"required":["id"],"type":"object"},"type":"array","description":"Atomic list of Node updates, each addressing its own id."}},"required":["updates"],"type":"object"})"},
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
        {"overlay.scene.node.children", "List direct children of a node", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"parent":{"type":"integer","description":"Parent scene Node ID; zero selects the scene root where supported."}},"type":"object"})"},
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
        {"overlay.scene.view.create", "Create a scene View", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"interactive":{"type":"boolean","description":"Whether this View accepts pointer hit testing and user interaction."},"node":{"type":"integer","description":"Scene Node ID to bind to the resource.","minimum":0},"opacity":{"type":"number","description":"View opacity from 0 (transparent) to 1 (opaque)."},"surface":{"type":"integer","description":"Scene Surface ID supplying the View pixels.","minimum":0},"topmost":{"type":"boolean","description":"Whether the View renders in the topmost Overlay layer."},"visible":{"type":"boolean","description":"Whether this scene element participates in rendering."}},"required":["node","surface"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const auto id = scene_.create_view(value.at("node").get<ovl_id>(),
                                               value.at("surface").get<ovl_id>());
            if (!id) return invalid("view creation failed");
            track_scene_entity(id);
            return CommandResult{OVL_OK, json{{"id", id}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.view.update", "Update View visibility, opacity, interaction and orthographic topmost", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"integer","description":"Identifier of the scene View to address."},"interactive":{"type":"boolean","description":"Whether this View accepts pointer hit testing and user interaction."},"opacity":{"type":"number","description":"View opacity from 0 (transparent) to 1 (opaque)."},"topmost":{"type":"boolean","description":"Whether the View renders in the topmost Overlay layer."},"visible":{"type":"boolean","description":"Whether this scene element participates in rendering."}},"required":["id"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const ovl_id id = value.at("id").get<ovl_id>();
            const auto snapshot = scene_.snapshot();
            const auto found = std::find_if(snapshot.views.begin(), snapshot.views.end(),
                [id](const View& view) { return view.id == id; });
            if (found == snapshot.views.end()) return CommandResult{OVL_NOT_FOUND, {}, "View not found"};
            if (!scene_.update_view(id, value.value("opacity", found->opacity),
                                    value.value("interactive", found->interactive),
                                    value.value("visible", found->visible),
                                    value.contains("topmost") ? std::optional<bool>(value.at("topmost").get<bool>()) : std::nullopt)) {
                return invalid("view update failed");
            }
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);

    commands_.register_command(
        {"overlay.commands.describe", "Describe one discovered command", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"name":{"type":"string","description":"Exact registered command name whose contract is requested."}},"required":["name"],"type":"object"})"},
        [this](const std::string& arguments) {
            const auto name = json::parse(arguments).at("name").get<std::string>();
            for (const CommandDescription& command : commands_.list()) {
                if (command.name != name) continue;
                return CommandResult{OVL_OK, json{{"name", command.name}, {"summary", command.summary},
                    {"flags", command.flags}, {"argumentType", command.flags & OVL_COMMAND_ARGUMENT_BOOL ? "boolean" : "json"},
                    {"owner", command.owner}, {"category", command.category},
                    {"parameters", command.parameters}, {"returns", command.returns},
                    {"inputSchema", command.input_schema_json.empty() ? json() : json::parse(command.input_schema_json, nullptr, false)},
                    {"outputSchema", command.output_schema_json.empty() ? json() : json::parse(command.output_schema_json, nullptr, false)},
                    {"userAction", command.user_action}, {"toolVisible", command.tool_visible}, {"inputMethod", command.input_method}}.dump(), {}};
            }
            return CommandResult{OVL_NOT_FOUND, {}, "command not found: " + name};
        }, 0);

    commands_.register_command(
        {"overlay.scene.view.overlay", "Associate an auxiliary View with its stacking/visibility owner (0 detaches)", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"parent":{"type":"integer","description":"Parent View ID whose overlay this View becomes; zero removes the overlay relationship."},"view":{"type":"integer","description":"Live View ID returned by creation or runtime inventory.","minimum":0},"layout":{"description":"Optional edge attachment. Omit or null for ordinary scene transforms. Follows owner position/rotation/width/output while retaining height independently of owner resize.","type":["object","null"],"properties":{"edge":{"type":"string","enum":["top","bottom"],"description":"Owner edge to attach outside."},"height":{"type":"number","minimum":1,"maximum":4096,"description":"Fixed plane height in scene units (pixels on the standard desktop camera); also determines browser viewport height."},"gap":{"type":"number","minimum":0,"maximum":4096,"description":"Spacing outside the owner edge in scene units; defaults to zero."}},"required":["edge","height"],"additionalProperties":false}},"required":["view"],"type":"object"})"},
        [this](const std::string& args) {
            const auto value = json::parse(args);
            std::optional<ViewEdgeLayout> layout;
            if (value.contains("layout") && !value.at("layout").is_null()) {
                const auto& data = value.at("layout");
                const auto edge = data.at("edge").get<std::string>();
                if (edge != "top" && edge != "bottom") return CommandResult{OVL_INVALID_ARGUMENT, {}, "invalid attachment edge"};
                layout = ViewEdgeLayout{data.at("height").get<float>(), data.value("gap", 0.f), edge == "bottom"};
            }
            if (!scene_.set_view_overlay_parent(value.at("view").get<ovl_id>(), value.value("parent", ovl_id{0}), layout))
                return CommandResult{OVL_INVALID_ARGUMENT, {}, "invalid auxiliary View relationship"};
            return CommandResult{OVL_OK, "true", {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.view.output.bind", "Bind a scene View to an Output", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"output":{"type":"integer","description":"Scene Output ID to receive the View or projection.","minimum":0},"view":{"type":"integer","description":"Live View ID returned by creation or runtime inventory.","minimum":0}},"required":["view","output"],"type":"object"})"},
        [this](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const ovl_id view = value.at("view").get<ovl_id>();
            const ovl_id output = value.at("output").get<ovl_id>();
            if (!scene_.bind_view_output(view, output))
                return CommandResult{OVL_NOT_FOUND, {}, "View or Output not found"};
            return CommandResult{OVL_OK, json{{"view", view}, {"output", output}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.view.bind", "Bind an existing View to a node and Surface", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"node":{"type":"integer","description":"Scene Node ID to bind to the resource.","minimum":0},"surface":{"type":"integer","description":"Scene Surface ID supplying the View pixels.","minimum":0},"view":{"type":"integer","description":"Live View ID returned by creation or runtime inventory.","minimum":0}},"required":["view","node","surface"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            if (!scene_.bind_view(value.at("view").get<ovl_id>(), value.at("node").get<ovl_id>(),
                                  value.at("surface").get<ovl_id>())) return invalid("view bind failed");
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.pick", "Pick the top interactive View using the active 3D transforms", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"camera":{"type":"integer","description":"Scene Camera ID to use for projection.","minimum":0},"height":{"type":"integer","description":"Height of the target rectangle or viewport in pixels."},"output":{"type":"integer","description":"Scene Output ID to receive the View or projection.","minimum":0},"width":{"type":"integer","description":"Width of the target rectangle or viewport in pixels."},"x":{"type":"number","description":"Pointer x coordinate in the selected viewport, in pixels."},"y":{"type":"number","description":"Pointer y coordinate in the selected viewport, in pixels."}},"required":["camera","x","y","width","height"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const auto hit = scene_.pick(value.at("camera").get<ovl_id>(), value.at("x").get<float>(),
                                          value.at("y").get<float>(), value.at("width").get<uint32_t>(),
                                          value.at("height").get<uint32_t>(), value.value("output", ovl_id{0}));
            if (!hit) return CommandResult{OVL_NOT_FOUND, "null", "no interactive view hit"};
            return CommandResult{OVL_OK, json{{"view", hit->view}, {"node", hit->node},
                                               {"distance", hit->distance}, {"order", hit->order},
                                               {"u", hit->u}, {"v", hit->v}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.camera.create", "Create a perspective or orthographic Camera", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"aspectRatio":{"type":"number","description":"Camera projection width divided by height."},"node":{"type":"integer","description":"Scene Node ID to bind to the resource.","minimum":0},"projection":{"type":"string","description":"Camera projection model."}},"required":["node"],"type":"object"})"},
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
        {"overlay.scene.camera.update", "Update camera projection parameters", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"aspectRatio":{"type":"number","description":"Camera projection width divided by height."},"farPlane":{"type":"number","description":"Far clipping distance in scene units; must be greater than the near plane."},"id":{"type":"integer","description":"Identifier of the scene Camera to address."},"nearPlane":{"type":"number","description":"Near clipping distance in scene units; must be less than the far plane."},"orthographicHeight":{"type":"number","description":"Vertical span of the orthographic projection in scene units."},"projection":{"type":"string","description":"Camera projection model."},"verticalFovRadians":{"type":"number","description":"Vertical perspective field of view in radians."}},"required":["id","projection","aspectRatio"],"type":"object"})"},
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
        {"overlay.scene.outputs.list", "List scene Outputs and their dimensions", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) {
            json result = json::array();
            for (const auto& output : scene_.snapshot().outputs)
                result.push_back({{"id", output.id}, {"kind", output.kind},
                    {"width", output.width}, {"height", output.height}});
            return CommandResult{OVL_OK, result.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.output.create", "Create an Output", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"camera":{"type":"integer","description":"Scene Camera ID to use for projection.","minimum":0},"height":{"type":"integer","description":"Height of the target rectangle or viewport in pixels."},"kind":{"type":"string","description":"Kind of resource to create."},"transparent":{"type":"boolean","description":"Whether the Output clears its background transparently."},"width":{"type":"integer","description":"Width of the target rectangle or viewport in pixels."}},"required":["width","height"],"type":"object"})"},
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
        {"overlay.scene.output.bind_camera", "Bind an Output to a Camera", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"camera":{"type":"integer","description":"Scene Camera ID to use for projection.","minimum":0},"output":{"type":"integer","description":"Scene Output ID to receive the View or projection.","minimum":0}},"required":["output"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            const auto value = json::parse(arguments);
            if (!scene_.bind_output_camera(value.at("output").get<ovl_id>(), value.value("camera", ovl_id{0}))) {
                return invalid("output camera binding failed");
            }
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);

    commands_.register_command(
        {"overlay.scene.destroy", "Destroy a scene entity", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"integer","description":"Identifier of the scene entity to address."}},"required":["id"],"type":"object"})"},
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
        {"overlay.service.restart", "Restart a stopped managed local service", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"integer","description":"Identifier of the managed service to address."}},"required":["id"],"type":"object"})"},
        [this, invalid](const std::string& arguments) {
            std::string error;
            const auto id = services_.restart(json::parse(arguments).at("id").get<uint64_t>(), &error);
            if (!id) return invalid(error);
            return CommandResult{OVL_OK, json{{"service", id}}.dump(), {}};
        }, 0);

    commands_.register_command(
        {"overlay.plugin.load", "Load a native plugin package", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"string","description":"Identifier of the native plugin to address."},"root":{"type":"string","description":"Filesystem directory containing the plugin.json manifest and plugin entry."},"version":{"type":"string","description":"Package version label; optional for selecting an installed package version."}},"required":["root","id"],"type":"object"})"},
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
        {"overlay.plugin.stop", "Stop a native plugin", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"string","description":"Identifier of the native plugin to address."}},"required":["id"],"type":"object"})"},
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
        hotkeys_.remove_defaults(owner);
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
    {
        std::lock_guard lock(main_thread_mutex_);
        main_thread_id_ = std::this_thread::get_id();
        main_thread_bound_ = true;
    }
    hotkeys_.set_async_execution(operations_,
        [this](const std::string& name, const std::string& arguments, std::stop_token stop,
               const std::string& caller) { return execute_on_main(name, arguments, stop, caller); },
        [this] { return current_caller(); });
}

size_t ControlPlane::drain_main_thread_tasks(size_t maximum) {
    {
        std::lock_guard lock(main_thread_mutex_);
        if (main_thread_bound_ && main_thread_id_ != std::this_thread::get_id()) return 0;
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

bool ControlPlane::post_on_main(std::function<void()> task) const {
    // A pipe reader must remain free to receive responses while a plugin's
    // host call reenters its own command handler. Always enqueue, never wait.
    std::lock_guard lock(main_thread_mutex_);
    if (shutdown_requested() || main_thread_tasks_.size() >= 1024) return false;
    main_thread_tasks_.emplace_back([task = std::move(task), allowed = CommandScope::current()] {
        CommandScope scope(allowed);
        task();
        return CommandResult{OVL_OK, "{}", {}};
    }, std::promise<CommandResult>{});
    if (main_thread_wake_) main_thread_wake_();
    return true;
}

CommandResult ControlPlane::invoke_on_main(std::function<CommandResult()> task, std::stop_token stop) const {
    task = [task = std::move(task), allowed = CommandScope::current()] {
        CommandScope scope(allowed);
        return task();
    };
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
        if (main_thread_wake_) main_thread_wake_();
    }
    while (future.wait_for(std::chrono::milliseconds(5)) != std::future_status::ready) {
        if (stop.stop_requested() || shutdown_requested()) return {OVL_BUSY, {}, "host is stopping"};
    }
    return future.get();
}

void ControlPlane::set_main_thread_wake(std::function<void()> wake) {
    std::lock_guard lock(main_thread_mutex_);
    main_thread_wake_ = std::move(wake);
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
        if (view.surface != surface || !view.output || view.overlay_parent) continue;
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
    // Host implementation helpers are part of the selected command. Dynamic
    // caller-selected dispatch (sequences, tasks, plugin host.call) always goes
    // through execute_on_main and retains the original restricted scope.
    return commands_.execute(name, arguments_json, false);
}

std::string ControlPlane::describe() const {
    json value = json::array();
    for (const CommandDescription& command : commands_.list()) {
        value.push_back({{"name", command.name}, {"summary", command.summary}, {"flags", command.flags},
            {"argumentType", command.flags & OVL_COMMAND_ARGUMENT_BOOL ? "boolean" : "json"},
            {"inputSchema", command.input_schema_json.empty() ? json() : json::parse(command.input_schema_json)},
            {"outputSchema", command.output_schema_json.empty() ? json() : json::parse(command.output_schema_json)}});
    }
    return value.dump();
}

}
