#include <overlay/command_registry.h>

#include <nlohmann/json.hpp>
#include <nlohmann/json-schema.hpp>

#include <algorithm>
#include <unordered_set>
#include <vector>

namespace overlay {

namespace {
std::shared_ptr<nlohmann::json_schema::json_validator> compile_schema(const std::string& text) {
    if (text.empty()) return {};
    auto validator = std::make_shared<nlohmann::json_schema::json_validator>(nullptr,
        nlohmann::json_schema::default_string_format_check);
    const auto schema = nlohmann::json::parse(text);
    // Compiling a schema alone does not reject all malformed keyword values.
    // Validate the contract itself before registering any handler.
    thread_local nlohmann::json_schema::json_validator meta(nlohmann::json_schema::draft7_schema_builtin,
        nullptr, nlohmann::json_schema::default_string_format_check);
    meta.validate(schema);
    if (schema.is_object() && schema.contains("$schema") &&
        schema.at("$schema") != "http://json-schema.org/draft-07/schema#" &&
        schema.at("$schema") != "https://json-schema.org/draft-07/schema#")
        throw std::invalid_argument("command schemas use JSON Schema Draft 7");
    validator->set_root_schema(schema);
    return validator;
}
}

CommandRegistry::RegistrationId CommandRegistry::register_command(
    CommandDescription description, CommandHandler handler, ovl_id owner, std::string* error) {
    if (description.name.empty() || !handler) {
        if (error) *error = "command name and handler are required";
        return 0;
    }

    // The command owner supplies its contract at registration. Legacy callers
    // retain only generic ABI compatibility; never infer schemas from names.
    if (description.input_schema_json.empty()) {
        description.input_schema_json = description.flags & OVL_COMMAND_ARGUMENT_BOOL
            ? R"({"type":"boolean"})" : R"({})";
    }
    std::shared_ptr<nlohmann::json_schema::json_validator> input_validator, output_validator;
    try {
        input_validator = compile_schema(description.input_schema_json);
        output_validator = compile_schema(description.output_schema_json);
    } catch (const std::exception& exception) {
        if (error) *error = "invalid schema for " + description.name + ": " + exception.what();
        return 0;
    }
    std::unique_lock lock(mutex_);
    const auto duplicate = std::find_if(entries_.begin(), entries_.end(),
        [&](const Entry& entry) { return entry.description.name == description.name; });
    if (duplicate != entries_.end()) {
        if (error) *error = "command already registered: " + description.name;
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
    entries_.push_back(Entry{registration, std::move(description), std::move(handler), owner,
        std::move(input_validator), std::move(output_validator)});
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

CommandResult CommandRegistry::execute(const std::string& name, const std::string& arguments_json, bool check_scope) const {
    if (const auto allowed = CommandScope::current(); check_scope && allowed && !allowed->contains(name))
        return {OVL_UNSUPPORTED, {}, "command is outside the caller's selected tool scope: " + name};
    CommandHandler handler;
    uint32_t flags{};
    std::shared_ptr<nlohmann::json_schema::json_validator> input_validator, output_validator;
    {
        std::shared_lock lock(mutex_);
        const auto it = std::find_if(entries_.begin(), entries_.end(),
            [&](const Entry& entry) { return entry.description.name == name; });
        if (it == entries_.end()) {
            return {OVL_NOT_FOUND, {}, "command not found: " + name};
        }
        handler = it->handler;
        flags = it->description.flags;
        input_validator = it->input_validator;
        output_validator = it->output_validator;
    }
    const auto parsed = nlohmann::json::parse(arguments_json, nullptr, false);
    if (parsed.is_discarded()) return {OVL_INVALID_ARGUMENT, {}, "command arguments are not valid JSON"};
    if ((flags & OVL_COMMAND_ARGUMENT_BOOL) && !parsed.is_boolean())
        return {OVL_INVALID_ARGUMENT, {}, "command expects a JSON boolean: true or false"};
    try { if (input_validator) input_validator->validate(parsed); }
    catch (const std::exception& error) { return {OVL_INVALID_ARGUMENT, {}, error.what()}; }
    try {
        auto result = handler(arguments_json);
        if (result.code == OVL_OK && output_validator) {
            try { output_validator->validate(nlohmann::json::parse(result.json)); }
            catch (const std::exception& error) {
                return {OVL_INTERNAL_ERROR, {}, "command output schema mismatch: " + std::string(error.what())};
            }
        }
        return result;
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
