#pragma once

#include <overlay/command_registry.h>
#include <overlay/input_router.h>
#include <overlay/operation_manager.h>

#include <filesystem>
#include <chrono>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <utility>
#include <nlohmann/json.hpp>

namespace overlay {

// Host-owned bindings. Plugins provide commands and optional defaults; only
// this object matches keys and stores user choices.
class HotkeyManager final {
public:
    HotkeyManager(CommandRegistry& commands, InputRouter& input);
    ~HotkeyManager();
    void set_path(std::filesystem::path path);
    void set_owner_lookup(std::function<std::string()> lookup) { owner_lookup_ = std::move(lookup); }
    bool load(std::string* error);
    bool register_default(const nlohmann::json& binding, std::string* error);
    void remove_defaults(const std::string& owner);
    bool dispatch(const RoutedInputEvent& event);
    void register_commands();
    uint64_t revision() const;
    uint64_t availability_generation() const;
    std::vector<std::pair<uint32_t, uint32_t>> global_bindings() const;
    void set_input_provider(std::string provider, std::string schema);
    void set_capture_error(uint32_t error);
    void cancel_non_global();
    void set_async_execution(OperationManager& operations,
        std::function<CommandResult(const std::string&, const std::string&, std::stop_token, const std::string&)> execute,
        std::function<std::string()> caller);

private:
    using json = nlohmann::json;
    CommandResult run_binding(const json& binding);
    CommandResult run_sequence(const json& steps, std::stop_token stop = {},
                               OperationManager::Progress progress = {}, const std::string& caller = {},
                               const json& inputs = json::object());
    CommandResult schedule_sequence(const json& steps, const std::string& binding_id = {},
                                    const json& inputs = json::object());
    CommandResult invoke(const std::string& name, const json& arguments,
                         std::stop_token stop = {}, const std::string& caller = {});
    CommandResult validate_binding(const json& binding, const std::string& except = {},
                                   bool require_commands = true, bool check_conflicts = true) const;
    CommandResult commit_overrides(json next, const json& request);
    const json& effective_locked() const;
    json status_locked() const;
    bool save_locked(std::string* error);
    CommandResult edit(const json& request, const std::string& action);
    static bool context_matches(const std::string& context, const RoutedInputEvent& event);
    static bool contexts_overlap(const std::string& a, const std::string& b);
    void release_modifier_holds(uint32_t modifiers, bool unordered);

    CommandRegistry& commands_;
    InputRouter& input_;
    std::filesystem::path path_;
    std::function<std::string()> owner_lookup_;
    OperationManager* operations_{};
    std::function<CommandResult(const std::string&, const std::string&, std::stop_token, const std::string&)> execute_on_main_;
    std::function<std::string()> caller_lookup_;
    mutable std::mutex mutex_;
    json defaults_ = json::object();
    json overrides_ = json::object();
    mutable json cached_effective_;
    mutable uint64_t cached_revision_{};
    mutable uint64_t cached_availability_{};
    std::unordered_map<uint32_t, json> held_;
    std::unordered_set<uint32_t> hold_keys_down_;
    std::unordered_set<uint32_t> captured_holds_;
    std::unordered_set<uint32_t> canceled_keys_;
    std::unordered_map<std::string, uint64_t> running_;
    std::unordered_map<uint32_t, bool> modifier_used_;
    json last_execution_;
    std::string active_provider_;
    std::string active_schema_;
    uint32_t capture_error_{};
    uint64_t revision_{1};
    uint64_t availability_generation_{1};
    uint64_t next_capture_{1};
    uint64_t capture_id_{};
    std::chrono::steady_clock::time_point capture_started_{};
    json capture_value_;
    uint32_t capture_pending_key_{};
    uint32_t capture_pending_modifiers_{};
    std::unordered_set<uint32_t> capture_pressed_;
};

} // namespace overlay
