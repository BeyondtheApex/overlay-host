#pragma once

#include <overlay/abi.h>

#include <functional>
#include <shared_mutex>
#include <string>
#include <vector>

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
    bool user_action{true};
};

using CommandHandler = std::function<CommandResult(const std::string& arguments_json)>;

class CommandRegistry final {
public:
    using RegistrationId = uint64_t;

    RegistrationId register_command(CommandDescription description, CommandHandler handler, ovl_id owner);
    bool unregister(RegistrationId registration);
    CommandResult execute(const std::string& name, const std::string& arguments_json) const;
    std::vector<CommandDescription> list() const;
    bool contains(const std::string& name) const;
    uint64_t generation() const;

private:
    struct Entry {
        RegistrationId registration{};
        CommandDescription description;
        CommandHandler handler;
        ovl_id owner{};
    };

    mutable std::shared_mutex mutex_;
    std::vector<Entry> entries_;
    RegistrationId next_registration_{1};
    uint64_t generation_{1};
};

}
