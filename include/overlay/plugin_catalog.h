#pragma once

#include <overlay/plugin_manager.h>
#include <overlay/script_plugin_manager.h>

#include <filesystem>
#include <mutex>
#include <string>
#include <vector>

namespace overlay {

// Persistent directory-package catalog shared by native and script plugins.
// Package binaries remain immutable per version; mutable plugin data is not
// deleted by removal.
class PluginCatalog final {
public:
    PluginCatalog(PluginManager& native_plugins, ScriptPluginManager& script_plugins);

    void set_root(std::filesystem::path root);
    std::string initialization_error() const;
    bool install(const std::filesystem::path& source, std::string id, std::string version,
                 std::string kind, bool enable, std::string* error);
    bool link(const std::filesystem::path& source, std::string id, std::string version,
              std::string kind, bool enable, std::string* error);
    bool enable(const std::string& id, const std::string& version, std::string* error);
    bool disable(const std::string& id, std::string* error);
    bool remove(const std::string& id, const std::string& version, std::string* error);
    bool restore(std::string* error);
    std::string to_json() const;

private:
    struct Package {
        std::string id;
        std::string version;
        std::string kind;
        std::filesystem::path path;
        bool enabled{};
        bool linked{};
    };
    bool load_registry(std::string* error);
    bool save_registry(std::string* error) const;
    bool install_locked(const std::filesystem::path& source, std::string id, std::string version,
                        std::string kind, bool enable, bool linked, std::string* error);
    bool activate(Package& package, std::string* error);
    bool deactivate(const std::string& id, std::string* error);

    PluginManager& native_plugins_;
    ScriptPluginManager& script_plugins_;
    std::filesystem::path root_;
    mutable std::mutex mutex_;
    std::vector<Package> packages_;
    bool registry_corrupt_{};
    std::string initialization_error_;
};

} // namespace overlay
