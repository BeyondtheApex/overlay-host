#pragma once
#include <nlohmann/json.hpp>
#include <string>

namespace overlay {
struct PluginPolicy {
    std::string role{"plugin"};
    bool user_transform{true};
    bool user_stop{true};
    bool input_method{};
    static PluginPolicy from_manifest(const nlohmann::json& manifest) {
        const auto value = manifest.value("runtime", nlohmann::json::object());
        PluginPolicy policy;
        policy.role = value.value("role", std::string{"plugin"});
        if (policy.role != "plugin" && policy.role != "shell") throw std::invalid_argument("runtime.role must be plugin or shell");
        policy.user_transform = value.value("userTransform", true);
        policy.user_stop = value.value("userStop", true);
        policy.input_method = value.value("inputMethod", false);
        return policy;
    }
};
}
