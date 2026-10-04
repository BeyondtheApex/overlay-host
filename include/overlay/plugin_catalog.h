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
    void set_profile_root(std::filesystem::path root);
    void reserve_global_id(std::string id);
    bool sync_distribution(const std::filesystem::path& manifest, std::string* error);
    std::string initialization_error() const;
    bool install(const std::filesystem::path& source, std::string id, std::string version,
                 std::string kind, bool enable, std::string* error, const std::string& scope = "global");
    bool link(const std::filesystem::path& source, std::string id, std::string version,
              std::string kind, bool enable, std::string* error, const std::string& scope = "global");
    bool enable(const std::string& id, const std::string& version, std::string* error, const std::string& scope = "global");
    bool disable(const std::string& id, std::string* error, const std::string& scope = "global");
    bool start_runtime(const std::string& id, const std::string& version, std::string* error, const std::string& scope = "global");
    bool stop_runtime(const std::string& id, std::string* error, const std::string& scope = "global");
    bool remove(const std::string& id, const std::string& version, std::string* error, const std::string& scope = "global");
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
        bool background_service{};
        std::string scope{"global"};
        bool bundled{};
    };
    bool load_registry(const std::string& scope, std::string* error);
    bool save_registry(const std::string& scope, std::string* error) const;
    bool install_locked(const std::filesystem::path& source, std::string id, std::string version,
                        std::string kind, bool enable, bool linked, std::string* error, const std::string& scope);
    bool activate(Package& package, std::string* error);
    bool deactivate(const std::string& id, std::string* error);
    bool has_running_dependents(const std::string& id, std::string* error) const;
    bool shadowed(const Package& package) const;
    const std::filesystem::path& root_for(const std::string& scope) const;

    PluginManager& native_plugins_;
    ScriptPluginManager& script_plugins_;
    std::filesystem::path root_;
    std::filesystem::path profile_root_;
    mutable std::mutex mutex_;
    std::vector<Package> packages_;
    std::vector<std::string> reserved_global_ids_;
    bool registry_corrupt_{};
    bool profile_registry_corrupt_{};
    std::string initialization_error_;
    bool lifecycle_active_{};
    std::vector<std::string> activation_stack_;
    std::vector<std::string> removed_bundles_;
};

} // namespace overlay
