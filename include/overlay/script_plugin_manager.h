#pragma once

#include <overlay/command_registry.h>
#include <overlay/event_bus.h>
#include <overlay/input_router.h>
#include <overlay/plugin_policy.h>

#include <filesystem>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace overlay {

// Runs a JS/TS package in a managed Node process. The process owns ordinary
// Node capabilities; host mutations stay on the same control-plane commands
// used by native plugins and the CLI.
class ScriptPluginManager final {
public:
    struct Instance;
    using HostCall = std::function<CommandResult(const std::string&, const std::string&, const std::string&)>;
    using ResourceCleanup = std::function<bool(const std::string&, std::string*)>;

    ScriptPluginManager(CommandRegistry& commands, EventBus& events, InputRouter& input, HostCall host_call);
    ~ScriptPluginManager();

    ScriptPluginManager(const ScriptPluginManager&) = delete;
    ScriptPluginManager& operator=(const ScriptPluginManager&) = delete;

    void set_runner_path(std::filesystem::path path);
    void set_resource_cleanup(ResourceCleanup cleanup) { resource_cleanup_ = std::move(cleanup); }
    void set_wait_pump(std::function<void()> pump) { wait_pump_ = std::move(pump); }
    void set_host_dispatch(std::function<bool(std::function<void()>)> dispatch) { host_dispatch_ = std::move(dispatch); }
    void pump_while_waiting() const { if (wait_pump_) wait_pump_(); }
    void request_shutdown();
    bool load(const std::filesystem::path& package_root, std::string id, std::string version, std::string* error);
    bool stop(const std::string& id, std::string* error);
    std::vector<std::string> list() const;
    std::filesystem::path package_root(const std::string& id) const;
    PluginPolicy policy(const std::string& id) const;
    std::string failure(const std::string& id) const;
    bool running(const std::string& id) const;

private:
    bool handle_message(Instance& instance, const std::string& line);
    CommandRegistry& commands_;
    EventBus& events_;
    InputRouter& input_;
    HostCall host_call_;
    ResourceCleanup resource_cleanup_;
    std::function<void()> wait_pump_;
    std::function<bool(std::function<void()>)> host_dispatch_;
    std::filesystem::path runner_path_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, std::unique_ptr<Instance>> instances_;
    std::atomic<bool> shutting_down_{false};
};

} // namespace overlay
