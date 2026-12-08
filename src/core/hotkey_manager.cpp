#include <overlay/hotkey_manager.h>
#include <overlay/json_file.h>
#include <overlay/command_scope.h>

#include <algorithm>
#include <limits>
#include <thread>

namespace overlay {

using json = nlohmann::json;

namespace {
CommandResult invalid(std::string message) { return {OVL_INVALID_ARGUMENT, {}, std::move(message)}; }
CommandResult ok(const json& value) { return {OVL_OK, value.dump(), {}}; }

bool scopes_overlap(const json& a, const json& b) {
    const auto provider_a = a.value("provider", ""), provider_b = b.value("provider", "");
    if (!provider_a.empty() && !provider_b.empty() && provider_a != provider_b) return false;
    const auto schema_a = a.value("schema", ""), schema_b = b.value("schema", "");
    return schema_a.empty() || schema_b.empty() || schema_a == schema_b;
}

bool binding_key_matches(uint32_t configured, uint32_t physical) {
    if (configured == physical) return true;
    // Bindings use the user-facing aggregate modifier VKs. Input routing
    // keeps left/right modifier identity so releases can be paired safely.
    return (configured == 0x10 && (physical == 0xa0 || physical == 0xa1)) ||
           (configured == 0x11 && (physical == 0xa2 || physical == 0xa3)) ||
           (configured == 0x12 && (physical == 0xa4 || physical == 0xa5));
}

bool binding_keys_overlap(uint32_t a, uint32_t b) {
    return binding_key_matches(a, b) || binding_key_matches(b, a);
}

json resolve_arguments(const json& value, const json& results, const json& inputs) {
    if (value.is_object()) {
        if (value.size() == 1 && value.contains("$literal")) return value.at("$literal");
        if (value.size() == 1 && (value.contains("$result") || value.contains("$input"))) {
            const char* key = value.contains("$input") ? "$input" : "$result";
            if (!value.at(key).is_string()) throw std::runtime_error("reference must be a string");
            const std::string reference = value.at(key).get<std::string>();
            json answer = value.contains("$input") ? inputs : results;
            size_t start = 0;
            while (start < reference.size()) {
                const size_t end = reference.find('.', start);
                const std::string field = reference.substr(start, end - start);
                if (answer.is_object() && answer.contains(field)) answer = json(answer.at(field));
                else if (answer.is_array() && !field.empty() && field.find_first_not_of("0123456789") == std::string::npos) {
                    const auto index = std::stoull(field);
                    if (index >= answer.size()) throw std::runtime_error("array reference out of range: " + reference);
                    answer = json(answer.at(index));
                } else throw std::runtime_error("missing reference field: " + reference);
                if (end == std::string::npos) break;
                start = end + 1;
            }
            return answer;
        }
        json result = json::object();
        for (auto it = value.begin(); it != value.end(); ++it) result[it.key()] = resolve_arguments(it.value(), results, inputs);
        return result;
    }
    if (value.is_array()) {
        json result = json::array();
        for (const auto& item : value) result.push_back(resolve_arguments(item, results, inputs));
        return result;
    }
    return value;
}

CommandResult validate_steps(const json& steps, const CommandRegistry& commands, bool require_commands) {
    if (!steps.is_array() || steps.empty() || steps.size() > 64)
        return invalid("sequence needs 1 to 64 steps");
    std::unordered_set<std::string> saved;
    const auto catalog = commands.list();
    for (size_t index = 0; index < steps.size(); ++index) {
        const auto& step = steps.at(index);
        if (!step.is_object() || !step.contains("command") || !step.at("command").is_string())
            return invalid("invalid command at step " + std::to_string(index));
        const auto name = step.at("command").get<std::string>();
        const auto description = std::find_if(catalog.begin(), catalog.end(), [&](const auto& item) {
            return item.name == name;
        });
        if (require_commands && description == catalog.end())
            return invalid("command is unavailable at step " + std::to_string(index) + ": " + name);
        if (step.contains("repeat") && (!step.at("repeat").is_number_integer() ||
            step.at("repeat").get<int64_t>() < 1 || step.at("repeat").get<int64_t>() > 32))
            return invalid("repeat must be between 1 and 32 at step " + std::to_string(index));
        const auto& args = step.contains("args") ? step.at("args") : json::object();
        std::function<CommandResult(const json&)> check_refs = [&](const json& value) -> CommandResult {
            if (value.is_object()) {
                if (value.contains("$literal")) return value.size() == 1 ? ok(true) : invalid("$literal must be the only field");
                if (value.contains("$input")) {
                    if (value.size() != 1 || !value.at("$input").is_string()) return invalid("$input must be a string reference");
                    const auto ref = value.at("$input").get<std::string>();
                    if (!ref.empty() && (ref.front() == '.' || ref.back() == '.' || ref.find("..") != std::string::npos)) return invalid("malformed input reference");
                    return ok(true);
                }
                if (value.contains("$result")) {
                    if (value.size() != 1 || !value.at("$result").is_string())
                        return invalid("result reference must contain only a string $result");
                    const auto reference = value.at("$result").get<std::string>();
                    const auto dot = reference.find('.');
                    if (!saved.contains(reference.substr(0, dot)) ||
                        (dot != std::string::npos && (reference.back() == '.' || reference.find("..") != std::string::npos)))
                        return invalid("unknown or malformed result reference at step " + std::to_string(index) + ": " + reference);
                    return ok(true);
                }
                for (const auto& child : value) {
                    const auto checked = check_refs(child);
                    if (checked.code != OVL_OK) return checked;
                }
            } else if (value.is_array()) {
                for (const auto& child : value) {
                    const auto checked = check_refs(child);
                    if (checked.code != OVL_OK) return checked;
                }
            }
            return ok(true);
        };
        const auto checked = check_refs(args);
        if (checked.code != OVL_OK) return checked;
        if (description != catalog.end() && (description->flags & OVL_COMMAND_ARGUMENT_BOOL) &&
            !args.is_boolean() && !(args.is_object() && args.size() == 1 && (args.contains("$result") || args.contains("$input") || args.contains("$literal"))))
            return invalid("boolean command needs a boolean argument or result reference at step " + std::to_string(index));
        if (step.contains("saveAs")) {
            if (!step.at("saveAs").is_string()) return invalid("saveAs must be a string");
            const auto label = step.at("saveAs").get<std::string>();
            if (!label.empty()) {
                if (label.find('.') != std::string::npos) return invalid("saveAs cannot contain a period");
                saved.insert(label);
            }
        }
        if (step.contains("onError")) {
            const auto& cleanup=step.at("onError");
            if(!cleanup.is_array()||cleanup.empty()||cleanup.size()>16)return invalid("onError needs 1 to 16 cleanup commands");
            for(const auto& action:cleanup) {
                if(!action.is_object()||!action.contains("command")||!action.at("command").is_string())return invalid("invalid onError command");
                for(const auto& field:action.items())if(field.key()!="command"&&field.key()!="args")return invalid("onError supports only command and args");
                if(require_commands&&!commands.contains(action.at("command").get<std::string>()))return invalid("onError command is unavailable: "+action.at("command").get<std::string>());
                const auto checked=check_refs(action.value("args",json::object()));
                if(checked.code!=OVL_OK)return checked;
            }
        }
    }
    return ok(json{{"valid", true}});
}
}

HotkeyManager::HotkeyManager(CommandRegistry& commands, InputRouter& input) : commands_(commands), input_(input) {
    input_.set_hotkey_handler([this](const RoutedInputEvent& event) { return dispatch(event); });
    register_commands();
}

HotkeyManager::~HotkeyManager() { input_.set_hotkey_handler({}); }

uint64_t HotkeyManager::revision() const {
    std::lock_guard lock(mutex_);
    return revision_;
}

uint64_t HotkeyManager::availability_generation() const {
    std::lock_guard lock(mutex_);
    return availability_generation_;
}

void HotkeyManager::set_input_provider(std::string provider, std::string schema) {
    std::lock_guard lock(mutex_);
    if (active_provider_ == provider && active_schema_ == schema) return;
    active_provider_ = std::move(provider);
    active_schema_ = std::move(schema);
    ++availability_generation_;
}

void HotkeyManager::set_capture_error(uint32_t error) {
    std::lock_guard lock(mutex_);
    if (capture_error_ == error) return;
    capture_error_ = error;
    ++availability_generation_;
}

void HotkeyManager::set_async_execution(OperationManager& operations,
    std::function<CommandResult(const std::string&, const std::string&, std::stop_token, const std::string&)> execute,
    std::function<std::string()> caller) {
    operations_ = &operations;
    execute_on_main_ = std::move(execute);
    caller_lookup_ = std::move(caller);
}

void HotkeyManager::cancel_non_global() {
    std::vector<json> releases;
    {
        std::lock_guard lock(mutex_);
        for (auto held = held_.begin(); held != held_.end();) {
            const auto& binding = held->second;
            if (binding.value("context", "global") == "global") { ++held; continue; }
            if (!binding.value("holdModifiers", 0u) || hold_keys_down_.erase(held->first))
                canceled_keys_.insert(held->first);
            modifier_used_.erase(held->first);
            captured_holds_.erase(held->first);
            if (binding.value("mode", "press") == "hold" &&
                std::none_of(releases.begin(), releases.end(), [&](const auto& other) { return other.at("id") == binding.at("id"); }))
                releases.push_back(binding);
            held = held_.erase(held);
        }
    }
    for (const auto& binding : releases)
        if (commands_.contains(binding.at("command").get<std::string>()))
            invoke(binding.at("command").get<std::string>(), binding.at("up"));
}

std::vector<std::pair<uint32_t, uint32_t>> HotkeyManager::global_bindings() const {
    std::lock_guard lock(mutex_);
    std::vector<std::pair<uint32_t, uint32_t>> result;
    for (const auto& item : status_locked().at("bindings")) {
        if ((item.value("effective", false) ||
             (capture_error_ && item.value("enabled", true) && item.value("available", false) &&
              !item.contains("conflictWith"))) && item.value("context", "global") == "global") {
            const auto key = item.at("key").get<uint32_t>();
            const auto modifiers = item.value("modifiers", 0u);
            result.emplace_back(key, modifiers);
            // The low-level hook sees physical left/right modifier VKs.
            if (key == 0x10) { result.emplace_back(0xa0, modifiers); result.emplace_back(0xa1, modifiers); }
            else if (key == 0x11) { result.emplace_back(0xa2, modifiers); result.emplace_back(0xa3, modifiers); }
            else if (key == 0x12) { result.emplace_back(0xa4, modifiers); result.emplace_back(0xa5, modifiers); }
        }
    }
    return result;
}

void HotkeyManager::set_path(std::filesystem::path path) { path_ = std::move(path); }

bool HotkeyManager::load(std::string* error) {
    if (path_.empty()) return true;
    json value;
    if (!read_json_file(path_, value, error)) return false;
    if (value.is_null()) return true;
    try {
    if (!value.is_object() || value.value("version", 0) != 1 || !value.contains("overrides") ||
        !value.at("overrides").is_object() || !value.contains("revision") ||
        !value.at("revision").is_number_unsigned()) {
        if (error) *error = "invalid hotkey configuration";
        return false;
    }
    for (auto it = value.at("overrides").begin(); it != value.at("overrides").end(); ++it) {
        if (it.value().is_object() && it.value().value("disabled", false)) continue;
        if (!it.value().is_object() || it.value().value("id", "") != it.key()) {
            if (error) *error = "invalid hotkey override: " + it.key();
            return false;
        }
        const auto checked = validate_binding(it.value(), it.key(), false, false);
        if (checked.code != OVL_OK) {
            if (error) *error = "invalid hotkey override " + it.key() + ": " + checked.error;
            return false;
        }
    }
    std::lock_guard lock(mutex_);
    overrides_ = value.at("overrides");
    revision_ = value.at("revision").get<uint64_t>();
    return true;
    } catch (const json::exception& exception) {
        if (error) *error = std::string("invalid hotkey configuration: ") + exception.what();
        return false;
    }
}

bool HotkeyManager::save_locked(std::string* error) {
    return path_.empty() || write_json_file(path_, json{{"version", 1}, {"revision", revision_},
                                              {"overrides", overrides_}}, error);
}

const json& HotkeyManager::effective_locked() const {
    if (cached_revision_ == revision_ && cached_availability_ == availability_generation_) return cached_effective_;
    json result = defaults_;
    for (auto it = overrides_.begin(); it != overrides_.end(); ++it) {
        if (it.value().is_object() && it.value().value("disabled", false)) {
            if (defaults_.contains(it.key())) {
                result[it.key()]["enabled"] = false;
                result[it.key()]["source"] = "user-disabled-default";
            }
        } else result[it.key()] = it.value();
    }
    cached_effective_ = std::move(result);
    cached_revision_ = revision_;
    cached_availability_ = availability_generation_;
    return cached_effective_;
}

json HotkeyManager::status_locked() const {
    json result = json::array();
    const auto effective = effective_locked();
    for (auto it = effective.begin(); it != effective.end(); ++it) {
        json item = it.value();
        item["id"] = it.key();
        const bool commands_available = item.contains("command") ? commands_.contains(item.value("command", "")) &&
            (item.value("mode", "press") != "toggle" || commands_.contains(item.value("stateCommand", ""))) :
            std::all_of(item.at("steps").begin(), item.at("steps").end(), [this](const json& step) {
                return commands_.contains(step.value("command", "")) &&
                    (!step.contains("onError") || std::all_of(step.at("onError").begin(), step.at("onError").end(),
                        [this](const json& action) { return commands_.contains(action.value("command", "")); }));
            });
        const bool provider_available = (!item.contains("provider") || item.value("provider", "") == active_provider_) &&
            (!item.contains("schema") || item.value("schema", "") == active_schema_);
        const bool available = commands_available && provider_available;
        item["available"] = available;
        if (!commands_available) item["unavailableReason"] = "command is not registered";
        else if (!provider_available) item["unavailableReason"] = "input provider or schema is not active";
        item["effective"] = item.value("enabled", true) && available;
        item["captureAvailable"] = capture_error_ == 0;
        if (item.at("effective").get<bool>()) {
            for (auto other = effective.begin(); other != effective.end(); ++other) {
                if (other.key() == it.key() || !other.value().value("enabled", true) ||
                    !binding_keys_overlap(other.value().value("key", 0u), item.value("key", 0u)) ||
                    other.value().value("modifiers", 0u) != item.value("modifiers", 0u) ||
                    !contexts_overlap(other.value().value("context", "global"), item.value("context", "global")) ||
                    !scopes_overlap(other.value(), item)) continue;
                const bool other_available = other.value().contains("command") ?
                    commands_.contains(other.value().value("command", "")) &&
                    (other.value().value("mode", "press") != "toggle" ||
                     commands_.contains(other.value().value("stateCommand", ""))) :
                    std::all_of(other.value().at("steps").begin(), other.value().at("steps").end(),
                        [this](const json& step) { return commands_.contains(step.value("command", "")) &&
                            (!step.contains("onError") || std::all_of(step.at("onError").begin(), step.at("onError").end(),
                                [this](const json& action) { return commands_.contains(action.value("command", "")); })); });
                if (!other_available ||
                    (other.value().contains("provider") && other.value().value("provider", "") != active_provider_) ||
                    (other.value().contains("schema") && other.value().value("schema", "") != active_schema_)) continue;
                const int this_rank = item.value("source", "default") == "default" ? 0 : 1;
                const int other_rank = other.value().value("source", "default") == "default" ? 0 : 1;
                if (other_rank > this_rank || (other_rank == this_rank && other.key() < it.key())) {
                    item["effective"] = false;
                    item["conflictWith"] = other.key();
                    break;
                }
            }
        }
        if (capture_error_ != 0 && item.at("effective").get<bool>()) {
            item["effective"] = false;
            item["unavailableReason"] = "keyboard capture hook failed: " + std::to_string(capture_error_);
        }
        result.push_back(std::move(item));
    }
    return json{{"version", 1}, {"revision", revision_}, {"availabilityGeneration", availability_generation_},
                {"captureError", capture_error_}, {"bindings", result},
                {"lastExecution", last_execution_}};
}

bool HotkeyManager::contexts_overlap(const std::string& a, const std::string& b) {
    if (a == b || a == "global" || b == "global") return true;
    if (a == "focus" || b == "focus") return true;
    if (a == "overlay" || b == "overlay") return true;
    if (a == "text" || b == "text") return true;
    return a == "composing" || b == "composing" || a == "candidates" || b == "candidates";
}

bool HotkeyManager::context_matches(const std::string& context, const RoutedInputEvent& event) {
    if (context == "global") return true;
    if (context == "focus") return event.view != 0;
    if (context == "overlay") return event.domain == OVL_INPUT_DOMAIN_DESKTOP_OVERLAY;
    if (context == "text") return (event.flags & OVL_INPUT_FLAG_TEXT_TARGET) != 0;
    if (context == "composing") return (event.flags & OVL_INPUT_FLAG_COMPOSING) != 0;
    return context == "candidates" && (event.flags & OVL_INPUT_FLAG_CANDIDATES) != 0;
}

CommandResult HotkeyManager::validate_binding(const json& binding, const std::string& except,
                                               bool require_commands, bool check_conflicts) const {
    try {
    if (!binding.is_object() || !binding.contains("id") || !binding.at("id").is_string() ||
        binding.at("id").get<std::string>().empty() || !binding.contains("key") ||
        !binding.at("key").is_number_integer()) return invalid("binding needs id and key");
    const auto key_number = binding.at("key").get<int64_t>();
    if (key_number < 1 || key_number > 255) return invalid("key must be a virtual key between 1 and 255");
    const auto key = static_cast<uint32_t>(key_number);
    const auto modifiers = binding.value("modifiers", uint32_t{0});
    if (modifiers > 15) return invalid("invalid modifiers");
    // Winlogon owns the secure attention sequence; Win+L switches to the
    // lock screen. Neither is a usable application shortcut.
    if ((key == 0x2e && (modifiers & 0x6u) == 0x6u) ||
        (key == 'L' && (modifiers & 0x8u)))
        return invalid("key combination is reserved by Windows");
    const auto mode = binding.value("mode", "press");
    const auto context = binding.value("context", "global");
    if (binding.contains("provider") && !binding.at("provider").is_string()) return invalid("provider must be a string");
    if (binding.contains("schema") && !binding.at("schema").is_string()) return invalid("schema must be a string");
    if (mode != "press" && mode != "toggle" && mode != "hold") return invalid("invalid binding mode");
    const auto hold_modifiers = binding.value("holdModifiers", 0u);
    if (hold_modifiers && (mode != "hold" || (hold_modifiers & modifiers) != hold_modifiers))
        return invalid("holdModifiers must select modifiers from a hold binding's chord");
    if (context != "global" && context != "focus" && context != "overlay" && context != "text" &&
        context != "composing" && context != "candidates")
        return invalid("invalid binding context");
    if (mode == "press") {
        if (!binding.contains("steps")) return invalid("press binding needs steps");
        const auto checked = validate_steps(binding.at("steps"), commands_, require_commands);
        if (checked.code != OVL_OK) return checked;
    } else {
        if (!binding.contains("command") || !binding.at("command").is_string() ||
            (require_commands && !commands_.contains(binding.at("command").get<std::string>()))) return invalid("bool command is unavailable");
        const auto name = binding.at("command").get<std::string>();
        const auto descriptions = commands_.list();
        const auto it = std::find_if(descriptions.begin(), descriptions.end(), [&](const auto& item) { return item.name == name; });
        if (require_commands && (it == descriptions.end() || !(it->flags & OVL_COMMAND_ARGUMENT_BOOL)))
            return invalid("toggle and hold require a boolean command");
        if (mode == "toggle" && (!binding.contains("stateCommand") || !binding.at("stateCommand").is_string() ||
            (require_commands && !commands_.contains(binding.at("stateCommand").get<std::string>()))))
            return invalid("toggle requires an available stateCommand");
        if (mode == "hold" && (!binding.contains("down") || !binding.at("down").is_boolean() ||
            !binding.contains("up") || !binding.at("up").is_boolean() || binding.at("down") == binding.at("up")))
            return invalid("hold requires opposite boolean down and up values");
    }
    if (!check_conflicts || !binding.value("enabled", true)) return ok(json{{"valid", true}});
    std::lock_guard lock(mutex_);
    const auto effective = effective_locked();
    for (auto it = effective.begin(); it != effective.end(); ++it) {
        if (it.key() == except || !it.value().value("enabled", true)) continue;
        if (binding_keys_overlap(it.value().value("key", 0u), key) && it.value().value("modifiers", 0u) == modifiers &&
            contexts_overlap(context, it.value().value("context", "global")) && scopes_overlap(binding, it.value()))
            return {OVL_ALREADY_EXISTS, {}, "hotkey conflicts with binding: " + it.key()};
    }
    return ok(json{{"valid", true}});
    } catch (const json::exception& exception) {
        return invalid(std::string("invalid binding field: ") + exception.what());
    }
}

bool HotkeyManager::register_default(const json& binding, std::string* error) {
    const std::string id = binding.value("id", "");
    const auto result = validate_binding(binding, id, false);
    if (result.code != OVL_OK && result.code != OVL_ALREADY_EXISTS) {
        if (error) *error = result.error;
        return false;
    }
    std::lock_guard lock(mutex_);
    json next = binding;
    next["source"] = "default";
    if (!defaults_.contains(id) || defaults_.at(id) != next) {
        defaults_[id] = std::move(next);
        ++availability_generation_;
    }
    return true;
}

void HotkeyManager::remove_defaults(const std::string& owner) {
    std::lock_guard lock(mutex_);
    const auto prefix = owner + ".";
    for (auto it = defaults_.begin(); it != defaults_.end();) {
        if (it.key().starts_with(prefix)) { it = defaults_.erase(it); ++availability_generation_; }
        else ++it;
    }
    for (auto it = held_.begin(); it != held_.end();) {
        if (it->second.value("id", "").starts_with(prefix)) {
            if (!it->second.value("holdModifiers", 0u) || hold_keys_down_.erase(it->first))
                canceled_keys_.insert(it->first);
            modifier_used_.erase(it->first);
            captured_holds_.erase(it->first);
            it = held_.erase(it);
        } else ++it;
    }
}

CommandResult HotkeyManager::invoke(const std::string& name, const json& arguments,
                                     std::stop_token stop, const std::string& caller) {
    if (execute_on_main_) return execute_on_main_(name, arguments.dump(), stop,
        caller.empty() && caller_lookup_ ? caller_lookup_() : caller);
    return commands_.execute(name, arguments.dump());
}

CommandResult HotkeyManager::run_sequence(const json& steps, std::stop_token stop,
    OperationManager::Progress progress, const std::string& caller, const json& inputs) {
    if (!steps.is_array() || steps.empty() || steps.size() > 64) return invalid("sequence needs 1 to 64 steps");
    static thread_local unsigned depth = 0;
    if (depth >= 8) return invalid("command sequence nesting limit reached");
    struct Guard { unsigned& depth; ~Guard() { --depth; } } guard{depth};
    ++depth;
    // Both ordinary and failure steps use the same scoped dispatcher and await
    // nested operations. Failure cleanup deliberately gets a fresh stop token.
    const auto execute = [&](const std::string& name, const json& args, std::stop_token token) -> CommandResult {
        if(token.stop_requested())return {OVL_BUSY,{},"sequence canceled"};
        // Once a command starts, collect its result even if cancellation
        // arrives. Otherwise a completed acquisition could lose its cleanup.
        auto response=invoke(name,args,{},caller);
        if(response.code!=OVL_OK)return response;
        const auto value=response.json.empty()?json():json::parse(response.json);
        if(!operations_||!value.is_object()||value.size()!=1||!value.contains("operation")||!value.at("operation").is_number_unsigned())return response;
        const auto id=value.at("operation").get<uint64_t>();
        const auto deadline=std::chrono::steady_clock::now()+std::chrono::seconds(60);
        for(;;) {
            if(token.stop_requested()){operations_->cancel(id);return {OVL_BUSY,{},"sequence canceled"};}
            const auto nested=operations_->query(id);
            if(!nested)return {OVL_NOT_FOUND,{},"nested operation disappeared"};
            if(nested->state==OperationManager::State::Succeeded)return nested->result;
            if(nested->state==OperationManager::State::Failed||nested->state==OperationManager::State::Canceled)
                return {nested->result.code==OVL_OK?OVL_BUSY:nested->result.code,{},nested->result.error.empty()?"nested operation canceled":nested->result.error};
            if(std::chrono::steady_clock::now()>=deadline){operations_->cancel(id);return {OVL_BUSY,{},"nested operation timed out"};}
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
    };
    json results=json::object(),completed=json::array();
    std::vector<json> rollback;
    size_t index=0;
    const auto fail = [&](uint32_t code, const std::string& message) -> CommandResult {
        json cleanup_errors=json::array();
        for(auto group=rollback.rbegin();group!=rollback.rend();++group)for(const auto& action:*group) {
            try {
                const auto response=execute(action.at("command").get<std::string>(),action.at("args"),{});
                if(response.code!=OVL_OK)cleanup_errors.push_back({{"command",action.at("command")},{"error",response.error}});
            } catch(const std::exception& error) {cleanup_errors.push_back({{"command",action.at("command")},{"error",error.what()}});}
        }
        rollback.clear();
        json detail{{"failedStep",index},{"completed",completed},{"results",results}};
        if(!cleanup_errors.empty())detail["cleanupErrors"]=std::move(cleanup_errors);
        return {code,detail.dump(),message};
    };
    try {
        for(;index<steps.size();++index) {
            if(stop.stop_requested())return fail(OVL_BUSY,"sequence canceled");
            const auto& step=steps.at(index);
            if(!step.is_object()||!step.contains("command")||!step.at("command").is_string())return fail(OVL_INVALID_ARGUMENT,"invalid sequence step");
            const int repeat=step.value("repeat",1);
            if(repeat<1||repeat>32)return fail(OVL_INVALID_ARGUMENT,"repeat must be between 1 and 32");
            for(int count=0;count<repeat;++count) {
                if(stop.stop_requested())return fail(OVL_BUSY,"sequence canceled");
                if(progress)progress(json{{"step",index},{"repeat",count},{"completed",completed}}.dump());
                const auto args=resolve_arguments(step.value("args",json::object()),results,inputs);
                const auto response=execute(step.at("command").get<std::string>(),args,stop);
                if(response.code!=OVL_OK)return fail(response.code,response.error);
                const auto value=response.json.empty()?json():json::parse(response.json);
                if(step.contains("saveAs")&&!step.at("saveAs").get<std::string>().empty())results[step.at("saveAs").get<std::string>()]=value;
                if(step.contains("onError")) {
                    // Bind now so repeated saveAs names cannot redirect cleanup
                    // to a later acquisition. Only successful steps arm cleanup.
                    json group=json::array();
                    for(const auto& action:step.at("onError"))group.push_back({{"command",action.at("command")},{"args",resolve_arguments(action.value("args",json::object()),results,inputs)}});
                    rollback.push_back(std::move(group));
                }
                completed.push_back({{"step",index},{"result",value}});
            }
        }
        if(progress)progress(json{{"step",steps.size()},{"completed",completed}}.dump());
        return ok(json{{"completed",completed},{"results",results}});
    } catch(const std::exception& error) {return fail(OVL_INVALID_ARGUMENT,error.what());}
}

CommandResult HotkeyManager::schedule_sequence(const json& steps, const std::string& binding_id, const json& inputs) {
    const auto checked = validate_steps(steps, commands_, true);
    if (checked.code != OVL_OK) return checked;
    if (!operations_) return run_sequence(steps, {}, {}, {}, inputs);
    // Keep the in-flight check and reservation atomic for a single binding.
    std::unique_lock lock(mutex_, std::defer_lock);
    if (!binding_id.empty()) {
        lock.lock();
        if (const auto previous = running_.find(binding_id); previous != running_.end()) {
            const auto snapshot = operations_->query(previous->second);
            if (snapshot && (snapshot->state == OperationManager::State::Pending ||
                             snapshot->state == OperationManager::State::Running))
                return {OVL_BUSY, {}, "binding is already running"};
        }
    }
    const auto caller = caller_lookup_ ? caller_lookup_() : std::string{};
    const auto id = operations_->schedule_progress(binding_id.empty() ? "hotkey.sequence" : binding_id,
        std::chrono::milliseconds(0), [this, steps, caller, inputs](std::stop_token stop, OperationManager::Progress progress) {
            return run_sequence(steps, stop, std::move(progress), caller, inputs);
    });
    if (!id) return {OVL_BUSY, {}, "operation queue is full"};
    if (!binding_id.empty()) running_[binding_id] = id;
    return ok(json{{"operation", id}});
}

CommandResult HotkeyManager::run_binding(const json& binding) {
    const std::string mode = binding.value("mode", "press");
    if (mode == "press") {
        const auto& steps = binding.at("steps");
        // Ordinary key commands execute in input order, including before a
        // subsequent hold release. Only multi-step workflows need an Operation.
        if (steps.size() == 1 && steps[0].value("repeat", 1) == 1 && !steps[0].contains("saveAs") && !steps[0].contains("onError"))
            return invoke(steps[0].at("command").get<std::string>(), steps[0].value("args", json::object()));
        return schedule_sequence(steps, binding.value("id", ""));
    }
    const std::string name = binding.at("command").get<std::string>();
    if (mode == "hold") return invoke(name, binding.at("down"));
    const auto state = invoke(binding.at("stateCommand").get<std::string>(), json::object());
    if (state.code != OVL_OK) return state;
    const json actual = json::parse(state.json, nullptr, false);
    if (!actual.is_boolean()) return invalid("stateCommand must return a JSON boolean");
    return invoke(name, !actual.get<bool>());
}

void HotkeyManager::release_modifier_holds(uint32_t modifiers, bool unordered) {
    std::vector<json> releases;
    {
        std::lock_guard lock(mutex_);
        for (auto held = held_.begin(); held != held_.end();) {
            const auto mask = held->second.value("holdModifiers", 0u);
            if (!mask || (modifiers & mask) == mask || (unordered && captured_holds_.contains(held->first))) {
                ++held; continue;
            }
            releases.push_back(held->second);
            if (hold_keys_down_.erase(held->first)) canceled_keys_.insert(held->first);
            captured_holds_.erase(held->first);
            held = held_.erase(held);
        }
    }
    for (const auto& binding : releases)
        if (commands_.contains(binding.at("command").get<std::string>()))
            invoke(binding.at("command").get<std::string>(), binding.at("up"));
}

bool HotkeyManager::dispatch(const RoutedInputEvent& event) {
    if (event.kind != RoutedInputKind::Keyboard) return false;
    // Hook observations share the captured-key queue. Native WM_KEY messages
    // may arrive before that queue drains, so they must not release a later chord.
    // A hold started on the raw/native path must also finish on that path;
    // merely having a hook handle does not prove this press came from it.
    if (!event.pressed)
        release_modifier_holds(event.modifiers, (event.flags & InputFlagUnorderedModifiers) != 0);
    if (event.flags & InputFlagObserved) return false;
    const uint32_t key = physical_keyboard_key(event.code, static_cast<uint32_t>(event.value_x));
    const bool modifier = key == 0x10 || key == 0x11 || key == 0x12 ||
        (key >= 0xa0 && key <= 0xa5) || key == 0x5b || key == 0x5c;
    uint32_t match_modifiers = event.modifiers;
    if (key == 0x10 || key == 0xa0 || key == 0xa1) match_modifiers &= ~1u;
    else if (key == 0x11 || key == 0xa2 || key == 0xa3) match_modifiers &= ~2u;
    else if (key == 0x12 || key == 0xa4 || key == 0xa5) match_modifiers &= ~4u;
    else if (key == 0x5b || key == 0x5c) match_modifiers &= ~8u;
    json binding;
    bool release = false;
    bool delayed_modifier = false;
    bool used_modifier = false;
    {
        std::lock_guard lock(mutex_);
        if (event.pressed && !(event.flags & OVL_INPUT_FLAG_REPEAT))
            for (auto& [key, used] : modifier_used_) { (void)key; used = true; }
        if (capture_id_ && std::chrono::steady_clock::now() - capture_started_ > std::chrono::seconds(15)) {
            capture_id_ = 0;
            capture_pending_key_ = 0;
        }
        if (capture_id_) {
            if (event.pressed) {
                capture_pressed_.insert(key);
                if (capture_value_.is_null() && !(event.flags & OVL_INPUT_FLAG_REPEAT)) {
                    if (modifier) {
                        capture_pending_key_ = key;
                        capture_pending_modifiers_ = match_modifiers;
                    } else {
                        capture_value_ = json{{"key", key}, {"modifiers", match_modifiers}};
                        capture_pending_key_ = 0;
                    }
                }
            } else {
                capture_pressed_.erase(key);
                if (capture_value_.is_null() && key == capture_pending_key_)
                    capture_value_ = json{{"key", key}, {"modifiers", capture_pending_modifiers_}};
                if (key == capture_pending_key_) capture_pending_key_ = 0;
            }
            return true;
        }
        if (capture_pressed_.contains(key)) {
            if (!event.pressed) capture_pressed_.erase(key);
            return true;
        }
        if (canceled_keys_.contains(key)) {
            if (!event.pressed) canceled_keys_.erase(key);
            return true;
        }
        const auto held = held_.find(key);
        if (!event.pressed) {
            if (held == held_.end()) return false;
            if (held->second.value("holdModifiers", 0u)) {
                hold_keys_down_.erase(key);
                return true;
            }
            binding = held->second;
            held_.erase(held);
            if (binding.value("mode", "press") == "hold" && std::any_of(held_.begin(), held_.end(),
                [&](const auto& item) { return item.second.value("id", "") == binding.value("id", ""); }))
                return !(modifier && binding.value("context", "global") == "global");
            release = true;
            if (const auto used = modifier_used_.find(key); used != modifier_used_.end()) {
                delayed_modifier = true;
                used_modifier = used->second;
                modifier_used_.erase(used);
            }
        } else {
            if (held != held_.end() && !held->second.value("holdModifiers", 0u))
                return !(modifier && held->second.value("context", "global") == "global");
            if (event.flags & OVL_INPUT_FLAG_REPEAT) return held != held_.end();
            const auto& effective = effective_locked();
            for (auto it = effective.begin(); it != effective.end(); ++it) {
                const auto& candidate = it.value();
                if (candidate.value("enabled", true) && binding_key_matches(candidate.value("key", 0u), key) &&
                    candidate.value("modifiers", 0u) == match_modifiers &&
                    (!candidate.contains("provider") || candidate.value("provider", "") == active_provider_) &&
                    (!candidate.contains("schema") || candidate.value("schema", "") == active_schema_) &&
                    context_matches(candidate.value("context", "global"), event)) {
                    const bool available = candidate.contains("command") ? commands_.contains(candidate.value("command", "")) :
                        std::all_of(candidate.at("steps").begin(), candidate.at("steps").end(), [this](const json& step) {
                            return commands_.contains(step.value("command", "")) &&
                                (!step.contains("onError") || std::all_of(step.at("onError").begin(), step.at("onError").end(),
                                    [this](const json& action) { return commands_.contains(action.value("command", "")); }));
                        });
                    if (!available) continue;
                    const int candidate_rank = candidate.value("source", "default") == "default" ? 0 : 1;
                    const int current_rank = binding.is_null() || binding.value("source", "default") == "default" ? 0 : 1;
                    if (binding.is_null() || candidate_rank > current_rank) binding = candidate;
                }
            }
            if (binding.is_null()) return false;
            const bool already_held = binding.value("mode", "press") == "hold" &&
                std::any_of(held_.begin(), held_.end(), [&](const auto& item) {
                    return item.second.value("id", "") == binding.value("id", ""); });
            held_[key] = binding;
            if (binding.value("holdModifiers", 0u)) {
                hold_keys_down_.insert(key);
                if (event.flags & InputFlagCaptured) captured_holds_.insert(key);
                else captured_holds_.erase(key);
            }
            if (already_held && !binding.value("holdModifiers", 0u))
                return !(modifier && binding.value("context", "global") == "global");
            if (modifier &&
                binding.value("mode", "press") != "hold") {
                modifier_used_[key] = modifier_used_.size() != 0;
                delayed_modifier = true;
            }
        }
    }
    if (delayed_modifier && !release) return false;
    if (delayed_modifier && used_modifier) return false;
    CommandResult result{OVL_OK, "null", {}};
    if (release) {
        if (binding.value("mode", "press") == "hold")
            result = invoke(binding.at("command").get<std::string>(), binding.at("up"));
        else if (delayed_modifier) result = run_binding(binding);
    } else result = run_binding(binding);
    if (result.code != OVL_OK) {
        std::lock_guard lock(mutex_);
        last_execution_ = json{{"id", binding.value("id", "")}, {"code", result.code}, {"error", result.error}};
    }
    // A tap-only modifier's keydown was deliberately delivered to the text
    // target. Deliver its matching keyup too, even when the tap runs a command.
    // Global modifier holds (for example Ctrl-to-edit) observe the chord;
    // native/CEF targets must still receive the modifier for copy/paste.
    return !delayed_modifier && !(modifier && binding.value("context", "global") == "global");
}

CommandResult HotkeyManager::commit_overrides(json next, const json& request) {
    if (!next.is_object()) return invalid("overrides must be an object");
    for (auto it = next.begin(); it != next.end(); ++it) {
        if (it.value().is_object() && it.value().value("disabled", false)) continue;
        if (!it.value().is_object() || it.value().value("id", "") != it.key())
            return invalid("invalid hotkey override: " + it.key());
        it.value()["source"] = "user";
        const auto checked = validate_binding(it.value(), it.key(), false, false);
        if (checked.code != OVL_OK) return checked;
    }
    std::unique_lock lock(mutex_);
    if (request.contains("expectedRevision") && request.at("expectedRevision").get<uint64_t>() != revision_)
        return {OVL_BUSY, {}, "hotkey configuration revision changed"};
    json effective = defaults_;
    for (auto it = next.begin(); it != next.end(); ++it) {
        if (it.value().is_object() && it.value().value("disabled", false)) {
            if (effective.contains(it.key())) effective[it.key()]["enabled"] = false;
        } else effective[it.key()] = it.value();
    }
    for (auto it = effective.begin(); it != effective.end(); ++it) {
        if (!it.value().value("enabled", true)) continue;
        for (auto other = effective.begin(); other != it; ++other) {
            if (!other.value().value("enabled", true) ||
                !binding_keys_overlap(it.value().value("key", 0u), other.value().value("key", 0u)) ||
                it.value().value("modifiers", 0u) != other.value().value("modifiers", 0u) ||
                !contexts_overlap(it.value().value("context", "global"), other.value().value("context", "global")) ||
                !scopes_overlap(it.value(), other.value())) continue;
            if (it.value().value("source", "default") != "default" ||
                other.value().value("source", "default") != "default")
                return {OVL_ALREADY_EXISTS, {}, "hotkey conflicts with binding: " + other.key()};
        }
    }
    if (next == overrides_) return ok(status_locked());
    const auto before = std::move(overrides_);
    overrides_ = std::move(next);
    ++revision_;
    std::string error;
    if (!save_locked(&error)) {
        overrides_ = before;
        --revision_;
        return {OVL_INTERNAL_ERROR, {}, error};
    }
    const auto effective_after = effective_locked();
    std::vector<json> releases;
    for (auto held = held_.begin(); held != held_.end();) {
        const auto id = held->second.value("id", "");
        if (effective_after.contains(id) && effective_after.at(id) == held->second &&
            effective_after.at(id).value("enabled", true)) { ++held; continue; }
        if (held->second.value("mode", "press") == "hold" &&
            std::none_of(releases.begin(), releases.end(), [&](const auto& other) { return other.at("id") == held->second.at("id"); }))
            releases.push_back(held->second);
        if (!held->second.value("holdModifiers", 0u) || hold_keys_down_.erase(held->first))
            canceled_keys_.insert(held->first);
        modifier_used_.erase(held->first);
        captured_holds_.erase(held->first);
        held = held_.erase(held);
    }
    const auto status = ok(status_locked());
    lock.unlock();
    for (const auto& binding : releases)
        if (commands_.contains(binding.at("command").get<std::string>()))
            invoke(binding.at("command").get<std::string>(), binding.at("up"));
    return status;
}

CommandResult HotkeyManager::edit(const json& request, const std::string& action) {
    if (!request.is_object()) return invalid("hotkey edit needs an object");
    json next;
    json defaults;
    { std::lock_guard lock(mutex_); next = overrides_; defaults = defaults_; }
    const auto id = request.value("id", "");
    if (action == "reset" && request.value("all", false)) next = json::object();
    else {
        if (id.empty()) return invalid("binding id is required");
        if (action == "put") {
            if (!request.contains("binding") || !request.at("binding").is_object()) return invalid("binding is required");
            json binding = request.at("binding");
            binding["id"] = id;
            binding["source"] = "user";
            const auto checked = validate_binding(binding, id, true, false);
            if (checked.code != OVL_OK) return checked;
            next[id] = std::move(binding);
        } else if (action == "remove") {
            if (defaults.contains(id)) next[id] = json{{"disabled", true}};
            else next.erase(id);
        } else if (action == "reset") next.erase(id);
        else if (action == "enable") {
            if (!request.contains("enabled") || !request.at("enabled").is_boolean()) return invalid("enabled must be boolean");
            json binding = next.contains(id) && !next.at(id).value("disabled", false) ? next.at(id) :
                defaults.value(id, json());
            if (!binding.is_object()) return {OVL_NOT_FOUND, {}, "binding not found"};
            binding["enabled"] = request.at("enabled");
            binding["source"] = "user";
            next[id] = std::move(binding);
        } else return invalid("unknown hotkey edit action");
    }
    return commit_overrides(std::move(next), request);
}

namespace {
nlohmann::json hotkey_edit_schema(const std::string& action) {
    if (action == "put") return nlohmann::json::parse(R"({"type":"object","properties":{"id":{"type":"string","description":"Stable shortcut binding identifier; plugin defaults use the calling plugin ID followed by a period.","minLength":1},"expectedRevision":{"type":"integer","description":"Optional optimistic concurrency revision from overlay.hotkey.list; a stale value rejects the whole edit.","minimum":0},"binding":{"type":"object","properties":{"id":{"type":"string","description":"Stable shortcut binding identifier; plugin defaults use the calling plugin ID followed by a period.","minLength":1},"name":{"type":"string","description":"Display label for the shortcut."},"key":{"type":"integer","description":"Windows virtual-key code of the trigger key (1\u2013255).","minimum":1,"maximum":255},"modifiers":{"type":"integer","description":"Required modifier bit mask: Shift=1, Control=2, Alt=4, Meta=8; defaults to 0.","minimum":0,"maximum":15},"mode":{"description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press.","enum":["press","toggle","hold"]},"context":{"description":"Required input context; defaults to global.","enum":["global","focus","overlay","text","composing","candidates"]},"enabled":{"type":"boolean","description":"Whether the binding is enabled; defaults to true."},"provider":{"type":"string","description":"Optional input-provider plugin ID that must be active."},"schema":{"type":"string","description":"Optional input-method schema ID that must be active."},"holdModifiers":{"type":"integer","description":"Modifier bits whose release ends a hold binding; must be a subset of modifiers.","minimum":0,"maximum":15},"command":{"type":"string","description":"Boolean command invoked by toggle or hold mode.","minLength":1},"stateCommand":{"type":"string","description":"Command returning the current boolean state for toggle mode.","minLength":1},"down":{"type":"boolean","description":"Boolean value sent when a hold binding starts; must differ from up."},"up":{"type":"boolean","description":"Boolean value sent when a hold binding ends; must differ from down."},"steps":{"type":"array","description":"Ordered sequence of 1 to 64 command steps. Each target remains subject to the caller execution scope.","items":{"type":"object","properties":{"command":{"type":"string","description":"Registered command to execute for this step.","minLength":1},"args":{"description":"Target command arguments, validated against that command after resolving nested {\"$result\":\"savedName.field\"} references. Omitted means {}."},"repeat":{"type":"integer","description":"Number of times to execute this step; defaults to 1.","minimum":1,"maximum":32},"saveAs":{"type":"string","description":"Optional name for this step result. Later steps can reference it with $result; periods are not allowed.","pattern":"^[^.]*$"},"onError":{"type":"array","description":"After this step succeeds, retain these commands for failure/cancellation of the sequence. Args bind to this step result immediately. Successful sequences discard them; failed sequences run successful-step groups in reverse order.","minItems":1,"maxItems":16,"items":{"type":"object","properties":{"command":{"type":"string","minLength":1,"description":"Cleanup command, subject to the original execution scope."},"args":{"description":"Cleanup arguments, bound after the owning step succeeds."}},"required":["command"],"additionalProperties":false}}},"additionalProperties":false,"required":["command"]},"minItems":1,"maxItems":64},"source":{"type":"string","description":"Stored origin label; writes through the user override API normalize it to user."}},"additionalProperties":false,"required":["key"],"allOf":[{"if":{"properties":{"mode":{"const":"hold","description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press."}},"required":["mode"]},"then":{"required":["command","down","up"],"oneOf":[{"properties":{"down":{"const":true,"description":"Boolean value sent when a hold binding starts; must differ from up."},"up":{"const":false,"description":"Boolean value sent when a hold binding ends; must differ from down."}}},{"properties":{"down":{"const":false,"description":"Boolean value sent when a hold binding starts; must differ from up."},"up":{"const":true,"description":"Boolean value sent when a hold binding ends; must differ from down."}}}]}},{"if":{"properties":{"mode":{"const":"toggle","description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press."}},"required":["mode"]},"then":{"required":["command","stateCommand"]}},{"if":{"anyOf":[{"not":{"required":["mode"]}},{"properties":{"mode":{"const":"press","description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press."}},"required":["mode"]}]},"then":{"required":["steps"]}}],"description":"Complete shortcut binding; its id is supplied by the outer id field."}},"additionalProperties":false,"required":["id","binding"]})");
    if (action == "remove") return nlohmann::json::parse(R"({"type":"object","properties":{"id":{"type":"string","description":"Stable shortcut binding identifier; plugin defaults use the calling plugin ID followed by a period.","minLength":1},"expectedRevision":{"type":"integer","description":"Optional optimistic concurrency revision from overlay.hotkey.list; a stale value rejects the whole edit.","minimum":0}},"additionalProperties":false,"required":["id"]})");
    if (action == "reset") return nlohmann::json::parse(R"({"type":"object","properties":{"id":{"type":"string","description":"Stable shortcut binding identifier; plugin defaults use the calling plugin ID followed by a period.","minLength":1},"expectedRevision":{"type":"integer","description":"Optional optimistic concurrency revision from overlay.hotkey.list; a stale value rejects the whole edit.","minimum":0},"all":{"type":"boolean","description":"True resets every user override; otherwise reset only id."}},"additionalProperties":false,"anyOf":[{"required":["id"]},{"properties":{"all":{"const":true,"description":"Whether to apply the operation to every stored override."}},"required":["all"]}]})");
    if (action == "enable") return nlohmann::json::parse(R"({"type":"object","properties":{"id":{"type":"string","description":"Stable shortcut binding identifier; plugin defaults use the calling plugin ID followed by a period.","minLength":1},"expectedRevision":{"type":"integer","description":"Optional optimistic concurrency revision from overlay.hotkey.list; a stale value rejects the whole edit.","minimum":0},"enabled":{"type":"boolean","description":"New enabled state for the selected binding."}},"additionalProperties":false,"required":["id","enabled"]})");
    throw std::invalid_argument("unknown shortcut edit");
}
}

void HotkeyManager::register_commands() {
    commands_.register_command({"overlay.hotkey.list", "List host-managed shortcut bindings", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) { std::lock_guard lock(mutex_); return ok(status_locked()); }, 0);
    commands_.register_command({"overlay.hotkey.get", "Get one shortcut binding", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"id":{"type":"string","description":"Identifier of the shortcut binding to address."}},"required":["id"],"type":"object"})"},
        [this](const std::string& args) {
            const auto id = json::parse(args).at("id").get<std::string>();
            std::lock_guard lock(mutex_);
            const auto effective = effective_locked();
            return effective.contains(id) ? ok(effective.at(id)) : CommandResult{OVL_NOT_FOUND, {}, "binding not found"};
        }, 0);
    commands_.register_command({"overlay.hotkey.validate", "Validate a shortcut binding", 0, {}, {}, {}, {},
        R"({"type":"object","properties":{"id":{"type":"string","description":"Stable shortcut binding identifier; plugin defaults use the calling plugin ID followed by a period.","minLength":1},"name":{"type":"string","description":"Display label for the shortcut."},"key":{"type":"integer","description":"Windows virtual-key code of the trigger key (1\u2013255).","minimum":1,"maximum":255},"modifiers":{"type":"integer","description":"Required modifier bit mask: Shift=1, Control=2, Alt=4, Meta=8; defaults to 0.","minimum":0,"maximum":15},"mode":{"description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press.","enum":["press","toggle","hold"]},"context":{"description":"Required input context; defaults to global.","enum":["global","focus","overlay","text","composing","candidates"]},"enabled":{"type":"boolean","description":"Whether the binding is enabled; defaults to true."},"provider":{"type":"string","description":"Optional input-provider plugin ID that must be active."},"schema":{"type":"string","description":"Optional input-method schema ID that must be active."},"holdModifiers":{"type":"integer","description":"Modifier bits whose release ends a hold binding; must be a subset of modifiers.","minimum":0,"maximum":15},"command":{"type":"string","description":"Boolean command invoked by toggle or hold mode.","minLength":1},"stateCommand":{"type":"string","description":"Command returning the current boolean state for toggle mode.","minLength":1},"down":{"type":"boolean","description":"Boolean value sent when a hold binding starts; must differ from up."},"up":{"type":"boolean","description":"Boolean value sent when a hold binding ends; must differ from down."},"steps":{"type":"array","description":"Ordered sequence of 1 to 64 command steps. Each target remains subject to the caller execution scope.","items":{"type":"object","properties":{"command":{"type":"string","description":"Registered command to execute for this step.","minLength":1},"args":{"description":"Target command arguments, validated against that command after resolving nested {\"$result\":\"savedName.field\"} references. Omitted means {}."},"repeat":{"type":"integer","description":"Number of times to execute this step; defaults to 1.","minimum":1,"maximum":32},"saveAs":{"type":"string","description":"Optional name for this step result. Later steps can reference it with $result; periods are not allowed.","pattern":"^[^.]*$"},"onError":{"type":"array","description":"After this step succeeds, retain these commands for failure/cancellation of the sequence. Args bind to this step result immediately. Successful sequences discard them; failed sequences run successful-step groups in reverse order.","minItems":1,"maxItems":16,"items":{"type":"object","properties":{"command":{"type":"string","minLength":1,"description":"Cleanup command, subject to the original execution scope."},"args":{"description":"Cleanup arguments, bound after the owning step succeeds."}},"required":["command"],"additionalProperties":false}}},"additionalProperties":false,"required":["command"]},"minItems":1,"maxItems":64},"source":{"type":"string","description":"Stored origin label; writes through the user override API normalize it to user."}},"additionalProperties":false,"required":["id","key"],"allOf":[{"if":{"properties":{"mode":{"const":"hold","description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press."}},"required":["mode"]},"then":{"required":["command","down","up"],"oneOf":[{"properties":{"down":{"const":true,"description":"Boolean value sent when a hold binding starts; must differ from up."},"up":{"const":false,"description":"Boolean value sent when a hold binding ends; must differ from down."}}},{"properties":{"down":{"const":false,"description":"Boolean value sent when a hold binding starts; must differ from up."},"up":{"const":true,"description":"Boolean value sent when a hold binding ends; must differ from down."}}}]}},{"if":{"properties":{"mode":{"const":"toggle","description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press."}},"required":["mode"]},"then":{"required":["command","stateCommand"]}},{"if":{"anyOf":[{"not":{"required":["mode"]}},{"properties":{"mode":{"const":"press","description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press."}},"required":["mode"]}]},"then":{"required":["steps"]}}]})"},
        [this](const std::string& args) {
            const auto value = json::parse(args);
            return validate_binding(value, value.value("id", ""));
        }, 0);
    for (const std::string action : {"put", "remove", "reset", "enable"})
        commands_.register_command({"overlay.hotkey." + action, "Edit a host-managed shortcut binding", 0, {}, {}, {}, {},
            hotkey_edit_schema(action).dump()},
            [this, action](const std::string& args) { return edit(json::parse(args), action); }, 0);
    commands_.register_command({"overlay.hotkey.default.register", "Register a plugin default shortcut", 0, {}, {}, {}, {},
        R"({"type":"object","properties":{"id":{"type":"string","description":"Stable shortcut binding identifier; plugin defaults use the calling plugin ID followed by a period.","minLength":1},"name":{"type":"string","description":"Display label for the shortcut."},"key":{"type":"integer","description":"Windows virtual-key code of the trigger key (1\u2013255).","minimum":1,"maximum":255},"modifiers":{"type":"integer","description":"Required modifier bit mask: Shift=1, Control=2, Alt=4, Meta=8; defaults to 0.","minimum":0,"maximum":15},"mode":{"description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press.","enum":["press","toggle","hold"]},"context":{"description":"Required input context; defaults to global.","enum":["global","focus","overlay","text","composing","candidates"]},"enabled":{"type":"boolean","description":"Whether the binding is enabled; defaults to true."},"provider":{"type":"string","description":"Optional input-provider plugin ID that must be active."},"schema":{"type":"string","description":"Optional input-method schema ID that must be active."},"holdModifiers":{"type":"integer","description":"Modifier bits whose release ends a hold binding; must be a subset of modifiers.","minimum":0,"maximum":15},"command":{"type":"string","description":"Boolean command invoked by toggle or hold mode.","minLength":1},"stateCommand":{"type":"string","description":"Command returning the current boolean state for toggle mode.","minLength":1},"down":{"type":"boolean","description":"Boolean value sent when a hold binding starts; must differ from up."},"up":{"type":"boolean","description":"Boolean value sent when a hold binding ends; must differ from down."},"steps":{"type":"array","description":"Ordered sequence of 1 to 64 command steps. Each target remains subject to the caller execution scope.","items":{"type":"object","properties":{"command":{"type":"string","description":"Registered command to execute for this step.","minLength":1},"args":{"description":"Target command arguments, validated against that command after resolving nested {\"$result\":\"savedName.field\"} references. Omitted means {}."},"repeat":{"type":"integer","description":"Number of times to execute this step; defaults to 1.","minimum":1,"maximum":32},"saveAs":{"type":"string","description":"Optional name for this step result. Later steps can reference it with $result; periods are not allowed.","pattern":"^[^.]*$"},"onError":{"type":"array","description":"After this step succeeds, retain these commands for failure/cancellation of the sequence. Args bind to this step result immediately. Successful sequences discard them; failed sequences run successful-step groups in reverse order.","minItems":1,"maxItems":16,"items":{"type":"object","properties":{"command":{"type":"string","minLength":1,"description":"Cleanup command, subject to the original execution scope."},"args":{"description":"Cleanup arguments, bound after the owning step succeeds."}},"required":["command"],"additionalProperties":false}}},"additionalProperties":false,"required":["command"]},"minItems":1,"maxItems":64},"source":{"type":"string","description":"Stored origin label; writes through the user override API normalize it to user."}},"additionalProperties":false,"required":["id","key"],"allOf":[{"if":{"properties":{"mode":{"const":"hold","description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press."}},"required":["mode"]},"then":{"required":["command","down","up"],"oneOf":[{"properties":{"down":{"const":true,"description":"Boolean value sent when a hold binding starts; must differ from up."},"up":{"const":false,"description":"Boolean value sent when a hold binding ends; must differ from down."}}},{"properties":{"down":{"const":false,"description":"Boolean value sent when a hold binding starts; must differ from up."},"up":{"const":true,"description":"Boolean value sent when a hold binding ends; must differ from down."}}}]}},{"if":{"properties":{"mode":{"const":"toggle","description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press."}},"required":["mode"]},"then":{"required":["command","stateCommand"]}},{"if":{"anyOf":[{"not":{"required":["mode"]}},{"properties":{"mode":{"const":"press","description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press."}},"required":["mode"]}]},"then":{"required":["steps"]}}]})"},
        [this](const std::string& args) {
            const auto owner = owner_lookup_ ? owner_lookup_() : std::string{};
            const auto binding = json::parse(args);
            if (owner.empty() || !binding.contains("id") || !binding.at("id").is_string() ||
                !binding.at("id").get<std::string>().starts_with(owner + "."))
                return invalid("plugin default binding id must belong to the calling plugin");
            if (binding.contains("provider") &&
                (!binding.at("provider").is_string() || binding.at("provider").get<std::string>() != owner))
                return invalid("plugin default provider must be the calling plugin");
            // Ownership applies to the binding, not its target commands.
            // Presets may compose other providers and remain registered while
            // a provider is absent; availability is evaluated by the host.
            // Restricted callers must not persist a chain for later execution
            // from the unrestricted keyboard context.
            if (CommandScope::current()) return invalid("restricted callers cannot register default shortcuts");
            std::string error;
            if (!register_default(binding, &error)) return invalid(error);
            std::lock_guard lock(mutex_);
            return ok(status_locked());
        }, 0);
    commands_.register_command({"overlay.hotkey.default.remove", "Remove a plugin default shortcut", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"id":{"type":"string","description":"Identifier of the shortcut binding to address."}},"required":["id"],"type":"object"})"},
        [this](const std::string& args) {
            const auto owner = owner_lookup_ ? owner_lookup_() : std::string{};
            const auto id = json::parse(args).at("id").get<std::string>();
            if (owner.empty() || !id.starts_with(owner + ".")) return invalid("default binding does not belong to plugin");
            std::lock_guard lock(mutex_);
            if (defaults_.erase(id)) ++availability_generation_;
            return ok(status_locked());
        }, 0);
    commands_.register_command({"overlay.hotkey.capture.begin", "Capture one shortcut in the host", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) {
            std::lock_guard lock(mutex_);
            if (capture_error_) return CommandResult{OVL_BUSY, {},
                "keyboard capture hook failed: " + std::to_string(capture_error_)};
            if (capture_id_ && std::chrono::steady_clock::now() - capture_started_ <= std::chrono::seconds(15))
                return CommandResult{OVL_BUSY, {}, "a shortcut capture is already active"};
            capture_id_ = next_capture_++;
            capture_started_ = std::chrono::steady_clock::now();
            capture_value_ = nullptr;
            capture_pending_key_ = 0;
            return ok(json{{"capture", capture_id_}});
        }, 0);
    commands_.register_command({"overlay.hotkey.capture.get", "Read a host key capture", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"capture":{"type":"integer","description":"Shortcut capture session ID returned by overlay.hotkey.capture.begin.","minimum":0}},"required":["capture"],"type":"object"})"},
        [this](const std::string& args) {
            const uint64_t id = json::parse(args).at("capture").get<uint64_t>();
            std::lock_guard lock(mutex_);
            if (id != capture_id_) return CommandResult{OVL_NOT_FOUND, {}, "capture session expired"};
            if (std::chrono::steady_clock::now() - capture_started_ > std::chrono::seconds(15)) {
                capture_id_ = 0;
                capture_pending_key_ = 0;
                return CommandResult{OVL_NOT_FOUND, {}, "capture session expired"};
            }
            return ok(json{{"capture", id}, {"key", capture_value_}});
        }, 0);
    commands_.register_command({"overlay.hotkey.capture.end", "End a host key capture", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"capture":{"type":"integer","description":"Shortcut capture session ID returned by overlay.hotkey.capture.begin.","minimum":0}},"required":["capture"],"type":"object"})"},
        [this](const std::string& args) {
            const uint64_t id = json::parse(args).at("capture").get<uint64_t>();
            std::lock_guard lock(mutex_);
            if (id != capture_id_) return CommandResult{OVL_NOT_FOUND, {}, "capture session expired"};
            const auto value = capture_value_;
            capture_id_ = 0;
            capture_value_ = nullptr;
            capture_pending_key_ = 0;
            return ok(value);
        }, 0);
    commands_.register_command({"overlay.hotkey.export", "Export host shortcut configuration", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) {
            std::lock_guard lock(mutex_);
            return ok(json{{"version", 1}, {"revision", revision_}, {"overrides", overrides_}});
        }, 0);
    commands_.register_command({"overlay.hotkey.import", "Import host shortcut configuration", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"expectedRevision":{"type":"integer","description":"Optional optimistic concurrency revision from overlay.hotkey.list; a stale value rejects the whole edit.","minimum":0},"overrides":{"type":"object","additionalProperties":{"anyOf":[{"type":"object","properties":{"id":{"type":"string","description":"Stable shortcut binding identifier; plugin defaults use the calling plugin ID followed by a period.","minLength":1},"name":{"type":"string","description":"Display label for the shortcut."},"key":{"type":"integer","description":"Windows virtual-key code of the trigger key (1\u2013255).","minimum":1,"maximum":255},"modifiers":{"type":"integer","description":"Required modifier bit mask: Shift=1, Control=2, Alt=4, Meta=8; defaults to 0.","minimum":0,"maximum":15},"mode":{"description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press.","enum":["press","toggle","hold"]},"context":{"description":"Required input context; defaults to global.","enum":["global","focus","overlay","text","composing","candidates"]},"enabled":{"type":"boolean","description":"Whether the binding is enabled; defaults to true."},"provider":{"type":"string","description":"Optional input-provider plugin ID that must be active."},"schema":{"type":"string","description":"Optional input-method schema ID that must be active."},"holdModifiers":{"type":"integer","description":"Modifier bits whose release ends a hold binding; must be a subset of modifiers.","minimum":0,"maximum":15},"command":{"type":"string","description":"Boolean command invoked by toggle or hold mode.","minLength":1},"stateCommand":{"type":"string","description":"Command returning the current boolean state for toggle mode.","minLength":1},"down":{"type":"boolean","description":"Boolean value sent when a hold binding starts; must differ from up."},"up":{"type":"boolean","description":"Boolean value sent when a hold binding ends; must differ from down."},"steps":{"type":"array","description":"Ordered sequence of 1 to 64 command steps. Each target remains subject to the caller execution scope.","items":{"type":"object","properties":{"command":{"type":"string","description":"Registered command to execute for this step.","minLength":1},"args":{"description":"Target command arguments, validated against that command after resolving nested {\"$result\":\"savedName.field\"} references. Omitted means {}."},"repeat":{"type":"integer","description":"Number of times to execute this step; defaults to 1.","minimum":1,"maximum":32},"saveAs":{"type":"string","description":"Optional name for this step result. Later steps can reference it with $result; periods are not allowed.","pattern":"^[^.]*$"},"onError":{"type":"array","description":"After this step succeeds, retain these commands for failure/cancellation of the sequence. Args bind to this step result immediately. Successful sequences discard them; failed sequences run successful-step groups in reverse order.","minItems":1,"maxItems":16,"items":{"type":"object","properties":{"command":{"type":"string","minLength":1,"description":"Cleanup command, subject to the original execution scope."},"args":{"description":"Cleanup arguments, bound after the owning step succeeds."}},"required":["command"],"additionalProperties":false}}},"additionalProperties":false,"required":["command"]},"minItems":1,"maxItems":64},"source":{"type":"string","description":"Stored origin label; writes through the user override API normalize it to user."}},"additionalProperties":false,"required":["id","key"],"allOf":[{"if":{"properties":{"mode":{"const":"hold","description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press."}},"required":["mode"]},"then":{"required":["command","down","up"],"oneOf":[{"properties":{"down":{"const":true,"description":"Boolean value sent when a hold binding starts; must differ from up."},"up":{"const":false,"description":"Boolean value sent when a hold binding ends; must differ from down."}}},{"properties":{"down":{"const":false,"description":"Boolean value sent when a hold binding starts; must differ from up."},"up":{"const":true,"description":"Boolean value sent when a hold binding ends; must differ from down."}}}]}},{"if":{"properties":{"mode":{"const":"toggle","description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press."}},"required":["mode"]},"then":{"required":["command","stateCommand"]}},{"if":{"anyOf":[{"not":{"required":["mode"]}},{"properties":{"mode":{"const":"press","description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press."}},"required":["mode"]}]},"then":{"required":["steps"]}}]},{"type":"object","properties":{"disabled":{"const":true,"description":"True disables the built-in binding without deleting its default definition."}},"additionalProperties":false,"required":["disabled"]}]},"description":"Dictionary keyed by shortcut binding ID, containing full user bindings or disabled tombstones."},"revision":{"type":"integer","description":"Revision recorded by the exported hotkey configuration; use expectedRevision for write conflict checking."},"version":{"const":1,"description":"Package version label; optional for selecting an installed package version."}},"required":["version","overrides"],"type":"object"})"},
        [this](const std::string& args) {
            const auto value = json::parse(args);
            if (!value.is_object() || value.value("version", 0) != 1 ||
                !value.contains("overrides") || !value.at("overrides").is_object()) return invalid("invalid hotkey import");
            return commit_overrides(value.at("overrides"), value);
        }, 0);
    commands_.register_command({"overlay.hotkey.apply", "Apply shortcut changes atomically", 0, {}, {}, {}, {},
        R"({"type":"object","properties":{"changes":{"type":"array","items":{"oneOf":[{"type":"object","properties":{"id":{"type":"string","description":"Stable shortcut binding identifier; plugin defaults use the calling plugin ID followed by a period.","minLength":1},"binding":{"type":"object","properties":{"id":{"type":"string","description":"Stable shortcut binding identifier; plugin defaults use the calling plugin ID followed by a period.","minLength":1},"name":{"type":"string","description":"Display label for the shortcut."},"key":{"type":"integer","description":"Windows virtual-key code of the trigger key (1\u2013255).","minimum":1,"maximum":255},"modifiers":{"type":"integer","description":"Required modifier bit mask: Shift=1, Control=2, Alt=4, Meta=8; defaults to 0.","minimum":0,"maximum":15},"mode":{"description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press.","enum":["press","toggle","hold"]},"context":{"description":"Required input context; defaults to global.","enum":["global","focus","overlay","text","composing","candidates"]},"enabled":{"type":"boolean","description":"Whether the binding is enabled; defaults to true."},"provider":{"type":"string","description":"Optional input-provider plugin ID that must be active."},"schema":{"type":"string","description":"Optional input-method schema ID that must be active."},"holdModifiers":{"type":"integer","description":"Modifier bits whose release ends a hold binding; must be a subset of modifiers.","minimum":0,"maximum":15},"command":{"type":"string","description":"Boolean command invoked by toggle or hold mode.","minLength":1},"stateCommand":{"type":"string","description":"Command returning the current boolean state for toggle mode.","minLength":1},"down":{"type":"boolean","description":"Boolean value sent when a hold binding starts; must differ from up."},"up":{"type":"boolean","description":"Boolean value sent when a hold binding ends; must differ from down."},"steps":{"type":"array","description":"Ordered sequence of 1 to 64 command steps. Each target remains subject to the caller execution scope.","items":{"type":"object","properties":{"command":{"type":"string","description":"Registered command to execute for this step.","minLength":1},"args":{"description":"Target command arguments, validated against that command after resolving nested {\"$result\":\"savedName.field\"} references. Omitted means {}."},"repeat":{"type":"integer","description":"Number of times to execute this step; defaults to 1.","minimum":1,"maximum":32},"saveAs":{"type":"string","description":"Optional name for this step result. Later steps can reference it with $result; periods are not allowed.","pattern":"^[^.]*$"},"onError":{"type":"array","description":"After this step succeeds, retain these commands for failure/cancellation of the sequence. Args bind to this step result immediately. Successful sequences discard them; failed sequences run successful-step groups in reverse order.","minItems":1,"maxItems":16,"items":{"type":"object","properties":{"command":{"type":"string","minLength":1,"description":"Cleanup command, subject to the original execution scope."},"args":{"description":"Cleanup arguments, bound after the owning step succeeds."}},"required":["command"],"additionalProperties":false}}},"additionalProperties":false,"required":["command"]},"minItems":1,"maxItems":64},"source":{"type":"string","description":"Stored origin label; writes through the user override API normalize it to user."}},"additionalProperties":false,"required":["key"],"allOf":[{"if":{"properties":{"mode":{"const":"hold","description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press."}},"required":["mode"]},"then":{"required":["command","down","up"],"oneOf":[{"properties":{"down":{"const":true,"description":"Boolean value sent when a hold binding starts; must differ from up."},"up":{"const":false,"description":"Boolean value sent when a hold binding ends; must differ from down."}}},{"properties":{"down":{"const":false,"description":"Boolean value sent when a hold binding starts; must differ from up."},"up":{"const":true,"description":"Boolean value sent when a hold binding ends; must differ from down."}}}]}},{"if":{"properties":{"mode":{"const":"toggle","description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press."}},"required":["mode"]},"then":{"required":["command","stateCommand"]}},{"if":{"anyOf":[{"not":{"required":["mode"]}},{"properties":{"mode":{"const":"press","description":"press runs steps; toggle negates stateCommand; hold sends down/up on press/release. Defaults to press."}},"required":["mode"]}]},"then":{"required":["steps"]}}],"description":"Complete shortcut binding; its id is supplied by the outer id field."},"action":{"const":"put","description":"Shortcut edit operation."}},"additionalProperties":false,"required":["id","binding","action"]},{"type":"object","properties":{"id":{"type":"string","description":"Stable shortcut binding identifier; plugin defaults use the calling plugin ID followed by a period.","minLength":1},"action":{"const":"remove","description":"Shortcut edit operation."}},"additionalProperties":false,"required":["id","action"]},{"type":"object","properties":{"id":{"type":"string","description":"Stable shortcut binding identifier; plugin defaults use the calling plugin ID followed by a period.","minLength":1},"all":{"type":"boolean","description":"True resets every user override; otherwise reset only id."},"action":{"const":"reset","description":"Shortcut edit operation."}},"additionalProperties":false,"anyOf":[{"required":["id"]},{"properties":{"all":{"const":true,"description":"Whether to apply the operation to every stored override."}},"required":["all"]}],"required":["action"]},{"type":"object","properties":{"id":{"type":"string","description":"Stable shortcut binding identifier; plugin defaults use the calling plugin ID followed by a period.","minLength":1},"enabled":{"type":"boolean","description":"New enabled state for the selected binding."},"action":{"const":"enable","description":"Shortcut edit operation."}},"additionalProperties":false,"required":["id","enabled","action"]}]},"maxItems":128,"description":"Atomic list of shortcut edits; either the complete list succeeds or no configuration change is saved."},"expectedRevision":{"type":"integer","description":"Optional optimistic concurrency revision from overlay.hotkey.list; a stale value rejects the whole edit.","minimum":0}},"additionalProperties":false,"required":["changes"]})"},
        [this](const std::string& args) {
            const auto request = json::parse(args);
            if (!request.is_object() || !request.contains("changes") || !request.at("changes").is_array() ||
                request.at("changes").size() > 128) return invalid("changes must be an array of at most 128 edits");
            json next, defaults;
            { std::lock_guard lock(mutex_); next = overrides_; defaults = defaults_; }
            for (const auto& change : request.at("changes")) {
                if (!change.is_object()) return invalid("invalid shortcut change");
                const auto action = change.value("action", "");
                const auto id = change.value("id", "");
                if (action == "reset" && change.value("all", false)) { next = json::object(); continue; }
                if (id.empty()) return invalid("shortcut change needs id");
                if (action == "put") {
                    if (!change.contains("binding") || !change.at("binding").is_object()) return invalid("binding is required");
                    json binding = change.at("binding");
                    binding["id"] = id;
                    binding["source"] = "user";
                    const auto checked = validate_binding(binding, id, true, false);
                    if (checked.code != OVL_OK) return checked;
                    next[id] = std::move(binding);
                } else if (action == "remove") {
                    if (defaults.contains(id)) next[id] = json{{"disabled", true}};
                    else next.erase(id);
                } else if (action == "reset") next.erase(id);
                else if (action == "enable") {
                    if (!change.contains("enabled") || !change.at("enabled").is_boolean()) return invalid("enabled must be boolean");
                    json binding = next.contains(id) && !next.at(id).value("disabled", false) ? next.at(id) : defaults.value(id, json());
                    if (!binding.is_object()) return CommandResult{OVL_NOT_FOUND, {}, "binding not found: " + id};
                    binding["enabled"] = change.at("enabled");
                    binding["source"] = "user";
                    next[id] = std::move(binding);
                } else return invalid("invalid shortcut change action");
            }
            return commit_overrides(std::move(next), request);
        }, 0);
    commands_.register_command({"overlay.hotkey.run", "Run a binding without generating a key event", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"id":{"type":"string","description":"Identifier of the shortcut binding to address."},"targetView":{"type":"integer","description":"Optional View to focus before running the binding."}},"required":["id"],"type":"object"})"},
        [this](const std::string& args) {
            const auto request = json::parse(args);
            const auto id = request.at("id").get<std::string>();
            if (request.contains("targetView")) {
                if (!request.at("targetView").is_number_unsigned()) return invalid("targetView must be a View ID");
                const auto target = invoke("overlay.focus.set", json{{"view", request.at("targetView")}});
                if (target.code != OVL_OK) return target;
            }
            json binding;
            { std::lock_guard lock(mutex_); const auto effective = effective_locked();
              if (!effective.contains(id)) return CommandResult{OVL_NOT_FOUND, {}, "binding not found"};
              binding = effective.at(id); }
            if (binding.value("mode", "press") != "hold") return run_binding(binding);
            const auto down = invoke(binding.at("command").get<std::string>(), binding.at("down"));
            if (down.code != OVL_OK) return down;
            const auto up = invoke(binding.at("command").get<std::string>(), binding.at("up"));
            if (up.code != OVL_OK) return up;
            return ok(json{{"down", json::parse(down.json, nullptr, false)},
                           {"up", json::parse(up.json, nullptr, false)}});
        }, 0);
    commands_.register_command({"overlay.command.sequence.run", "Run commands in order with result references", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"steps":{"type":"array","description":"Ordered sequence of 1 to 64 command steps. Each target remains subject to the caller execution scope.","items":{"type":"object","properties":{"command":{"type":"string","description":"Registered command to execute for this step.","minLength":1},"args":{"description":"Arguments resolved with $result (saved step), $input (execution inputs), or $literal (uninterpreted nested template). Arrays support numeric path segments. Target Schema is checked after resolution."},"repeat":{"type":"integer","description":"Number of times to execute this step; defaults to 1.","minimum":1,"maximum":32},"saveAs":{"type":"string","description":"Optional name for this step result. Later steps can reference it with $result; periods are not allowed.","pattern":"^[^.]*$"},"onError":{"type":"array","description":"After this step succeeds, retain these commands for failure/cancellation of the sequence. Args bind to this step result immediately. Successful sequences discard them; failed sequences run successful-step groups in reverse order.","minItems":1,"maxItems":16,"items":{"type":"object","properties":{"command":{"type":"string","minLength":1,"description":"Cleanup command, subject to the original execution scope."},"args":{"description":"Cleanup arguments, bound after the owning step succeeds."}},"required":["command"],"additionalProperties":false}}},"additionalProperties":false,"required":["command"]},"minItems":1,"maxItems":64},"inputs":{"type":"object","description":"Execution input variables. Nested {\"$input\":\"path.0.field\"} references preserve JSON types; $literal protects nested templates.","additionalProperties":true},"allowedCommands":{"type":"array","description":"Optional saved command scope, intersected with the current scope; can only narrow permissions.","items":{"type":"string"},"uniqueItems":true}},"required":["steps"],"type":"object"})"},
        [this](const std::string& args) {
            const auto request = json::parse(args);
            if (!request.is_object() || !request.contains("steps")) return invalid("steps are required");
            auto allowed = CommandScope::current();
            if (request.contains("allowedCommands")) {
                auto narrowed = std::make_shared<std::unordered_set<std::string>>();
                for (const auto& name : request.at("allowedCommands")) {
                    const auto command = name.get<std::string>();
                    if (!allowed || allowed->contains(command)) narrowed->insert(command);
                }
                allowed = narrowed;
            }
            CommandScope scope(allowed);
            return schedule_sequence(request.at("steps"), {}, request.value("inputs", json::object()));
        }, 0);
}

} // namespace overlay
