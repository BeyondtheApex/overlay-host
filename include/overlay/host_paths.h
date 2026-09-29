#pragma once

#include <filesystem>
#include <string>

namespace overlay::platform {
struct HostPaths {
    std::filesystem::path executable;
    std::filesystem::path data;
    std::string profile;
};

// OS startup adapter: executable/user-data discovery and native command line.
// --data-dir overrides; --portable or an existing exe/data preserve portable
// installs; otherwise use the current user's local application data directory.
bool resolve_host_paths(HostPaths& paths, std::string* error);
} // namespace overlay::platform
