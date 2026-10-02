#include <overlay/builtin_plugins.h>
#include <overlay/control_plane.h>
#include <iostream>

namespace overlay {
std::thread start_builtin_script_plugins(ControlPlane& control_plane,
                                         const std::filesystem::path& executable_directory) {
    return std::thread([&control_plane, executable_directory] {
        std::string error;
        if (!control_plane.script_plugins().load(executable_directory / "workspace_manager",
                "workspace-manager", "0.1.0", &error))
            std::cerr << "workspace manager plugin not loaded: " << error << '\n';
        error.clear();
        if (!control_plane.script_plugins().load(executable_directory / "view_switcher",
                "view-switcher", "0.1.0", &error))
            std::cerr << "view switcher plugin not loaded: " << error << '\n';
        error.clear();
        if (!control_plane.script_plugins().load(executable_directory / "view_editor",
                "view-editor", "0.1.0", &error))
            std::cerr << "view editor plugin not loaded: " << error << '\n';
        error.clear();
        if (!control_plane.script_plugins().load(executable_directory / "markdown_container",
                "markdown-container", "0.1.0", &error))
            std::cerr << "markdown container plugin not loaded: " << error << '\n';
    });
}
}
