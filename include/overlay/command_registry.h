#pragma once

#include <overlay/abi.h>
#include <overlay/command_scope.h>

#include <functional>
#include <memory>
#include <shared_mutex>
#include <string>
#include <vector>

namespace nlohmann::json_schema { class json_validator; }

namespace overlay {

struct CommandResult {
    uint32_t code{OVL_OK};
    std::string json;
    std::string error;
};

struct CommandDescription {
    std::string name;
    std::string summary;
    uint32_t flags{};
    std::string owner;
    std::string category;
    std::string parameters;
    std::string returns;
    std::string input_schema_json;
    std::string output_schema_json;
    bool user_action{true};
    bool tool_visible{true};
    bool input_method{};
};

using CommandHandler = std::function<CommandResult(const std::string& arguments_json)>;

class CommandRegistry final {
public:
    using RegistrationId = uint64_t;

    RegistrationId register_command(CommandDescription description, CommandHandler handler, ovl_id owner,
                                    std::string* error = nullptr);
    bool unregister(RegistrationId registration);
    CommandResult execute(const std::string& name, const std::string& arguments_json, bool check_scope = true) const;
    std::vector<CommandDescription> list() const;
    bool contains(const std::string& name) const;
    uint64_t generation() const;

private:
    struct Entry {
        RegistrationId registration{};
        CommandDescription description;
        CommandHandler handler;
        ovl_id owner{};
        std::shared_ptr<nlohmann::json_schema::json_validator> input_validator;
        std::shared_ptr<nlohmann::json_schema::json_validator> output_validator;
    };

    mutable std::shared_mutex mutex_;
    std::vector<Entry> entries_;
    RegistrationId next_registration_{1};
    uint64_t generation_{1};
};

}
