#pragma once
#include <filesystem>
#include <thread>
namespace overlay {
class ControlPlane;
std::thread start_builtin_script_plugins(ControlPlane&, const std::filesystem::path& executable_directory);
}
