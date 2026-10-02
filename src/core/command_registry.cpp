#include <overlay/command_registry.h>

#include <nlohmann/json.hpp>

#include <algorithm>

namespace overlay {

CommandRegistry::RegistrationId CommandRegistry::register_command(
    CommandDescription description, CommandHandler handler, ovl_id owner) {
    if (description.name.empty() || !handler) {
        return 0;
    }

    std::unique_lock lock(mutex_);
    const auto duplicate = std::find_if(entries_.begin(), entries_.end(),
        [&](const Entry& entry) { return entry.description.name == description.name; });
    if (duplicate != entries_.end()) {
        return 0;
    }

    if (description.owner.empty()) description.owner = owner ? "plugin" : "host";
    if (description.category.empty()) {
        const auto first = description.name.find('.');
        const auto second = first == std::string::npos ? std::string::npos : description.name.find('.', first + 1);
        description.category = first == std::string::npos ? description.name :
            description.name.substr(first + 1, second == std::string::npos ? second : second - first - 1);
    }
    if (description.parameters.empty()) description.parameters = description.flags & OVL_COMMAND_ARGUMENT_BOOL ?
        "JSON boolean" : "JSON value (see command description)";
    if (description.returns.empty()) description.returns = "JSON result";

    const RegistrationId registration = next_registration_++;
    entries_.push_back(Entry{registration, std::move(description), std::move(handler), owner});
    ++generation_;
    return registration;
}

bool CommandRegistry::unregister(RegistrationId registration) {
    std::unique_lock lock(mutex_);
    const auto it = std::find_if(entries_.begin(), entries_.end(),
        [&](const Entry& entry) { return entry.registration == registration; });
    if (it == entries_.end()) {
        return false;
    }
    entries_.erase(it);
    ++generation_;
    return true;
}

CommandResult CommandRegistry::execute(const std::string& name, const std::string& arguments_json) const {
    CommandHandler handler;
    uint32_t flags{};
    {
        std::shared_lock lock(mutex_);
        const auto it = std::find_if(entries_.begin(), entries_.end(),
            [&](const Entry& entry) { return entry.description.name == name; });
        if (it == entries_.end()) {
            return {OVL_NOT_FOUND, {}, "command not found: " + name};
        }
        handler = it->handler;
        flags = it->description.flags;
    }
    if ((flags & OVL_COMMAND_ARGUMENT_BOOL) && !nlohmann::json::parse(arguments_json, nullptr, false).is_boolean())
        return {OVL_INVALID_ARGUMENT, {}, "command expects a JSON boolean: true or false"};
    try {
        return handler(arguments_json);
    } catch (const nlohmann::json::exception&) {
        return {OVL_INVALID_ARGUMENT, {}, "command arguments are not valid JSON for this command"};
    } catch (const std::exception& error) {
        return {OVL_INTERNAL_ERROR, {}, error.what()};
    } catch (...) {
        return {OVL_INTERNAL_ERROR, {}, "command handler threw an unknown exception"};
    }
}

std::vector<CommandDescription> CommandRegistry::list() const {
    std::shared_lock lock(mutex_);
    std::vector<CommandDescription> result;
    result.reserve(entries_.size());
    for (const Entry& entry : entries_) {
        result.push_back(entry.description);
    }
    std::sort(result.begin(), result.end(),
        [](const CommandDescription& lhs, const CommandDescription& rhs) {
            return lhs.name < rhs.name;
        });
    return result;
}

bool CommandRegistry::contains(const std::string& name) const {
    std::shared_lock lock(mutex_);
    return std::any_of(entries_.begin(), entries_.end(),
        [&](const Entry& entry) { return entry.description.name == name; });
}

uint64_t CommandRegistry::generation() const {
    std::shared_lock lock(mutex_);
    return generation_;
}

}
