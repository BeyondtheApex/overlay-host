#include <overlay/builtin_plugins.h>
#include <overlay/control_plane.h>
#include <iostream>

namespace overlay {
std::thread start_builtin_script_plugins(ControlPlane& control_plane,
                                         const std::filesystem::path& executable_directory) {
    std::string error;
    if (!control_plane.plugin_catalog().sync_distribution(executable_directory / "bundled-plugins.json", &error)) {
        std::cerr << "plugin distribution sync failed: " << error << '\n';
        return {};
    }
    return std::thread([&control_plane] {
        const auto result = control_plane.invoke_on_main([&control_plane] {
            std::string error;
            if (!control_plane.plugin_catalog().restore(&error)) return CommandResult{OVL_INTERNAL_ERROR, {}, error};
            return CommandResult{};
        });
        if (result.code != OVL_OK) std::cerr << "plugin restore failed: " << result.error << '\n';
    });
}
}
