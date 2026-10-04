#include <overlay/control_server.h>
#include <nlohmann/json.hpp>
#include <nlohmann/json-schema.hpp>
#include <iostream>
int main() {
    overlay::ControlPlane control;
    control.commands().register_command({"test.schema.validate", "Validate converted contracts", 0},
        [](const std::string& arguments) {
            const auto value = nlohmann::json::parse(arguments);
            nlohmann::json_schema::json_validator validator(value.at("schema"));
            validator.validate(value.at("value"));
            return overlay::CommandResult{OVL_OK, "true", {}};
        }, 0);
    control.commands().register_command({"test.move", "Test schema transport", 0, {}, {}, {}, {},
        R"({"type":"object","required":["x"],"properties":{"x":{"type":"number"}},"additionalProperties":false})",
        R"({"type":"object","required":["x"],"properties":{"x":{"type":"number"}}})"},
        [](const std::string& arguments) { return overlay::CommandResult{OVL_OK, arguments, {}}; }, 0);
    control.commands().register_command({"overlay.ime.provider.set", "Input method command", 0, {}, {}, {}, {},
        R"({"type":"object","properties":{"id":{"type":"string"}},"additionalProperties":false})", {}, true, false, true},
        [](const std::string& arguments) { return overlay::CommandResult{OVL_OK, arguments, {}}; }, 0);
    overlay::ControlServer server(control);
    std::string error;
    if (!server.start(0, &error)) { std::cerr << error; return 1; }
    std::cout << server.port() << std::endl;
    std::string line;
    std::getline(std::cin, line);
    server.stop();
}
