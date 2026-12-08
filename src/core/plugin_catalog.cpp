#include <overlay/plugin_catalog.h>
#include <overlay/json_file.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <fstream>
#include <stdexcept>
#include <unordered_set>
#include <vector>
#include <system_error>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace overlay {

using nlohmann::json;

namespace {

// Catalog readers remain available while activation calls back into the host.
// Mutators reject reentry until the current transaction has regained its lock.
struct LifecycleUnlock {
    std::mutex& mutex;
    bool& active;
    LifecycleUnlock(std::mutex& mutex, bool& active) : mutex(mutex), active(active) { active = true; mutex.unlock(); }
    ~LifecycleUnlock() { mutex.lock(); active = false; }
};

bool valid_component(const std::string& value) {
    const std::filesystem::path path(value);
    return !value.empty() && value != "." && value != ".." && path.filename() == path;
}

bool extract_zip_archive(const std::filesystem::path& source, const std::filesystem::path& destination,
                         std::string* error) {
#if defined(_WIN32)
    std::error_code ignored;
    std::filesystem::create_directories(destination, ignored);
    if (ignored) {
        if (error) *error = "failed to create archive staging directory: " + ignored.message();
        return false;
    }
    auto quote = [](std::wstring value) {
        std::wstring result;
        result.reserve(value.size() + 8);
        for (const wchar_t character : value) {
            if (character == L'\'') result += L"''";
            else result += character;
        }
        return result;
    };
    const std::wstring command = L"powershell.exe -NoLogo -NoProfile -NonInteractive -ExecutionPolicy Bypass -Command \"Expand-Archive -LiteralPath '" +
        quote(std::filesystem::absolute(source).wstring()) + L"' -DestinationPath '" +
        quote(std::filesystem::absolute(destination).wstring()) + L"' -Force\"";
    if (_wsystem(command.c_str()) != 0) {
        if (error) *error = "failed to extract ZIP archive";
        std::filesystem::remove_all(destination, ignored);
        return false;
    }
    return true;
#else
    (void)source; (void)destination;
    if (error) *error = "ZIP package installation is currently implemented on Windows only";
    return false;
#endif
}

std::filesystem::path find_archive_package_root(const std::filesystem::path& staging, std::string* error) {
    if (std::filesystem::exists(staging / "plugin.json")) return staging;
    std::filesystem::path candidate;
    for (const auto& entry : std::filesystem::directory_iterator(staging)) {
        if (!entry.is_directory()) continue;
        if (std::filesystem::exists(entry.path() / "plugin.json")) {
            if (!candidate.empty()) {
                if (error) *error = "ZIP package must contain one root plugin.json";
                return {};
            }
            candidate = entry.path();
        }
    }
    if (candidate.empty() && error) *error = "ZIP package does not contain plugin.json";
    return candidate;
}

} // namespace

PluginCatalog::PluginCatalog(PluginManager& native_plugins, ScriptPluginManager& script_plugins)
    : native_plugins_(native_plugins), script_plugins_(script_plugins) {}

bool PluginCatalog::sync_distribution(const std::filesystem::path& file, std::string* error) {
    std::lock_guard lock(mutex_);
    if (lifecycle_active_) { if (error) *error = "plugin lifecycle transaction is busy"; return false; }
    const auto before = packages_;
    try {
        json distribution;
        if (!read_json_file(file, distribution, error)) return false;
        const auto root = std::filesystem::weakly_canonical(file.parent_path());
        std::unordered_set<std::string> distributed_ids;
        for (const auto& item : distribution.at("packages")) {
            const auto relative = std::filesystem::path(item.at("path").get<std::string>());
            const auto path = std::filesystem::weakly_canonical(root / relative);
            if (relative.is_absolute() || path.lexically_relative(root).generic_string().starts_with(".."))
                throw std::runtime_error("bundled package path escapes distribution");
            if (!std::filesystem::exists(path / "plugin.json") && item.value("optional", false)) continue;
            json manifest;
            if (!read_json_file(path / "plugin.json", manifest, error)) { packages_ = before; return false; }
            const auto id = manifest.at("id").get<std::string>();
            const auto version = manifest.at("version").get<std::string>();
            const auto kind = manifest.at("kind").get<std::string>();
            if (!valid_component(id) || !valid_component(version) || (kind != "native" && kind != "script"))
                throw std::runtime_error("invalid bundled plugin manifest");
            distributed_ids.insert(id);
            if (std::find(removed_bundles_.begin(), removed_bundles_.end(), id) != removed_bundles_.end()) continue;
            auto found = std::find_if(packages_.begin(), packages_.end(), [&](const Package& package) {
                return package.scope == "global" && package.id == id;
            });
            if (found == packages_.end()) {
                packages_.push_back({id, version, kind, path, item.value("enabled", true), true,
                    manifest.value("backgroundService", false), "global", true});
            } else if (found->bundled) {
                // Preserve enabled state and all user-installed overrides.
                found->version = version;
                found->kind = kind;
                found->path = path;
                found->background_service = manifest.value("backgroundService", false);
            }
        }
        // Startup synchronization also retires packages removed from the
        // distribution. User-installed packages and their data are untouched.
        std::erase_if(packages_, [&](const Package& package) {
            return package.bundled && package.scope == "global" && !distributed_ids.contains(package.id);
        });
        if (save_registry("global", error)) return true;
    } catch (const std::exception& exception) { if (error) *error = exception.what(); }
    packages_ = before;
    return false;
}

void PluginCatalog::set_root(std::filesystem::path root) {
    std::lock_guard lock(mutex_);
    root_ = std::move(root);
    std::error_code ignored;
    std::filesystem::create_directories(root_ / "packages", ignored);
    std::filesystem::create_directories(root_ / "data", ignored);
    std::filesystem::create_directories(root_ / "cache", ignored);
    native_plugins_.set_storage_root(root_);
    std::string error;
    load_registry("global", &error);
    initialization_error_ = std::move(error);
}

void PluginCatalog::set_profile_root(std::filesystem::path root) {
    std::lock_guard lock(mutex_);
    profile_root_ = std::move(root);
    std::error_code ignored;
    std::filesystem::create_directories(profile_root_ / "packages", ignored);
    std::filesystem::create_directories(profile_root_ / "data", ignored);
    std::filesystem::create_directories(profile_root_ / "cache", ignored);
    std::string error;
    load_registry("profile", &error);
    if (!error.empty()) initialization_error_ = std::move(error);
}

void PluginCatalog::reserve_global_id(std::string id) {
    std::lock_guard lock(mutex_);
    if (std::find(reserved_global_ids_.begin(), reserved_global_ids_.end(), id) == reserved_global_ids_.end())
        reserved_global_ids_.push_back(std::move(id));
}

const std::filesystem::path& PluginCatalog::root_for(const std::string& scope) const {
    return scope == "profile" ? profile_root_ : root_;
}

bool PluginCatalog::shadowed(const Package& package) const {
    if (std::find(reserved_global_ids_.begin(), reserved_global_ids_.end(), package.id) != reserved_global_ids_.end())
        return true;
    return package.scope == "profile" && std::any_of(packages_.begin(), packages_.end(),
        [&](const Package& other) { return other.scope == "global" && other.id == package.id && other.enabled; });
}

std::string PluginCatalog::initialization_error() const {
    std::lock_guard lock(mutex_);
    return initialization_error_;
}

bool PluginCatalog::load_registry(const std::string& scope, std::string* error) {
    bool& corrupt = scope == "profile" ? profile_registry_corrupt_ : registry_corrupt_;
    corrupt = false;
    const auto& root = root_for(scope);
    if (root.empty()) return true;
    const auto registry = root / "registry.json";
    try {
        json value;
        if (!read_json_file(registry, value, error)) { corrupt = true; return false; }
        if (value.is_null()) {
            std::erase_if(packages_, [&](const Package& package) { return package.scope == scope; });
            return true;
        }
        if (value.at("version") != 1) throw std::runtime_error("unsupported plugin registry schema version");
        if (scope == "global") removed_bundles_ = value.value("removedBundles", std::vector<std::string>{});
        std::vector<Package> loaded;
        for (const auto& item : value.value("packages", json::array())) {
            Package package;
            package.id = item.at("id").get<std::string>();
            package.version = item.at("version").get<std::string>();
            package.kind = item.at("kind").get<std::string>();
            if (!valid_component(package.id) || !valid_component(package.version)) {
                throw std::runtime_error("plugin registry contains an invalid path component");
            }
            package.linked = item.value("linked", false);
            package.path = package.linked ? std::filesystem::path(item.value("path", ""))
                                          : root / "packages" / package.id / package.version;
            if (package.path.empty()) throw std::runtime_error("linked plugin has no source path");
            package.enabled = item.value("enabled", false);
            package.background_service = item.value("backgroundService", false);
            package.scope = scope;
            package.bundled = item.value("bundled", false);
            if (package.kind != "native" && package.kind != "script") throw std::runtime_error("unsupported package kind");
            loaded.push_back(std::move(package));
        }
        std::erase_if(packages_, [&](const Package& package) { return package.scope == scope; });
        packages_.insert(packages_.end(), loaded.begin(), loaded.end());
        return true;
    } catch (const std::exception& exception) {
        corrupt = true;
        if (error) *error = "invalid plugin registry: " + std::string(exception.what());
        return false;
    }
}

bool PluginCatalog::save_registry(const std::string& scope, std::string* error) const {
    const auto& root = root_for(scope);
    if (root.empty()) {
        if (error) *error = "plugin catalog root is not configured";
        return false;
    }
    if (scope == "profile" ? profile_registry_corrupt_ : registry_corrupt_) {
        if (error) *error = "plugin registry is invalid; repair or replace it before writing";
        return false;
    }
    try {
        json packages = json::array();
        for (const Package& package : packages_) if (package.scope == scope) packages.push_back({{"id", package.id}, {"version", package.version},
            {"kind", package.kind}, {"enabled", package.enabled}, {"linked", package.linked},
            {"backgroundService", package.background_service}, {"bundled", package.bundled},
            {"path", package.path.string()}});
        json registry{{"version", 1}, {"packages", packages}};
        if (scope == "global") registry["removedBundles"] = removed_bundles_;
        return write_json_file(root / "registry.json", registry, error);
    } catch (const std::exception& exception) {
        if (error) *error = "failed to save plugin registry: " + std::string(exception.what());
        return false;
    }
}

bool PluginCatalog::activate(Package& package, std::string* error) {
    const auto running = package.kind == "native" ? native_plugins_.list() : script_plugins_.list();
    if (std::find(running.begin(), running.end(), package.id) != running.end()) {
        if (package.kind != "script" || script_plugins_.failure(package.id).empty()) return true;
        if (!deactivate(package.id, error)) return false;
    }
    if (std::find(activation_stack_.begin(), activation_stack_.end(), package.id) != activation_stack_.end()) {
        if (error) *error = "plugin dependency cycle at " + package.id;
        return false;
    }
    activation_stack_.push_back(package.id);
    struct Pop { std::vector<std::string>& stack; ~Pop() { stack.pop_back(); } } pop{activation_stack_};
    json manifest;
    if (!read_json_file(package.path / "plugin.json", manifest, error) || !manifest.is_object()) return false;
    for (const auto key : {"dependencies", "optionalDependencies"}) {
        if (!manifest.contains(key)) continue;
        if (!manifest.at(key).is_array()) { if (error) *error = std::string(key) + " must be an array of plugin IDs"; return false; }
        for (const auto& dependency : manifest.at(key)) {
            if (!dependency.is_string()) { if (error) *error = "plugin dependency must be an ID string"; return false; }
            const auto found = std::find_if(packages_.begin(), packages_.end(), [&](const Package& other) {
                return other.id == dependency.get<std::string>() && other.enabled && !shadowed(other);
            });
            if (found == packages_.end()) {
                if (std::string_view(key) == "optionalDependencies") continue;
                if (error) *error = "required plugin is absent or disabled: " + dependency.get<std::string>();
                return false;
            }
            std::string dependency_error;
            if (!activate(*found, &dependency_error) && std::string_view(key) == "dependencies") {
                if (error) *error = dependency_error;
                return false;
            }
        }
    }
    const auto snapshot = package;
    const auto storage_root = root_for(package.scope);
    LifecycleUnlock unlock(mutex_, lifecycle_active_);
    if (package.kind == "native") {
        native_plugins_.set_storage_root(storage_root);
        return native_plugins_.load(snapshot.path, snapshot.id, snapshot.version, error);
    }
    return script_plugins_.load(snapshot.path, snapshot.id, snapshot.version, error);
}

bool PluginCatalog::deactivate(const std::string& id, std::string* error) {
    LifecycleUnlock unlock(mutex_, lifecycle_active_);
    const auto native_ids = native_plugins_.list();
    if (std::find(native_ids.begin(), native_ids.end(), id) != native_ids.end()) {
        return native_plugins_.stop(id, error);
    }
    const auto script_ids = script_plugins_.list();
    if (std::find(script_ids.begin(), script_ids.end(), id) != script_ids.end()) {
        return script_plugins_.stop(id, error);
    }
    return true;
}

bool PluginCatalog::has_running_dependents(const std::string& id, std::string* error) const {
    const auto native = native_plugins_.runtime_info();
    for (const auto& package : packages_) {
        if (package.id == id || !package.enabled || shadowed(package)) continue;
        const bool active = package.kind == "script" ? script_plugins_.running(package.id) :
            std::any_of(native.begin(), native.end(), [&](const auto& runtime) { return runtime.id == package.id; });
        if (!active) continue;
        json manifest;
        if (!read_json_file(package.path / "plugin.json", manifest, error)) return true;
        const auto dependencies = manifest.value("dependencies", json::array());
        if (std::find(dependencies.begin(), dependencies.end(), json(id)) != dependencies.end()) {
            if (error) *error = "plugin is required by running package: " + package.id;
            return true;
        }
    }
    return false;
}

bool PluginCatalog::install(const std::filesystem::path& source, std::string id, std::string version,
                            std::string kind, bool enable, std::string* error, const std::string& scope) {
    std::lock_guard lock(mutex_);
    if (lifecycle_active_) { if (error) *error = "plugin lifecycle transaction is busy"; return false; }
    if (scope != "global" && scope != "profile") { if (error) *error = "invalid plugin scope"; return false; }
    const auto& root = root_for(scope);
    if (std::filesystem::is_regular_file(source) && source.extension() == ".zip") {
        if (root.empty() || !valid_component(id) || !valid_component(version) ||
            (kind != "native" && kind != "script")) {
            if (error) *error = "invalid ZIP plugin package";
            return false;
        }
        const auto staging = root / ".staging" / id / version;
        std::error_code ignored;
        std::filesystem::remove_all(staging, ignored);
        if (!extract_zip_archive(source, staging, error)) return false;
        const auto package_root = find_archive_package_root(staging, error);
        if (package_root.empty()) {
            std::filesystem::remove_all(staging, ignored);
            return false;
        }
        const bool installed = install_locked(package_root, std::move(id), std::move(version),
                                               std::move(kind), enable, false, error, scope);
        std::filesystem::remove_all(staging, ignored);
        return installed;
    }
    return install_locked(source, std::move(id), std::move(version), std::move(kind), enable, false, error, scope);
}

bool PluginCatalog::link(const std::filesystem::path& source, std::string id, std::string version,
                         std::string kind, bool enable, std::string* error, const std::string& scope) {
    std::lock_guard lock(mutex_);
    if (lifecycle_active_) { if (error) *error = "plugin lifecycle transaction is busy"; return false; }
    if (scope != "global" && scope != "profile") { if (error) *error = "invalid plugin scope"; return false; }
    return install_locked(source, std::move(id), std::move(version), std::move(kind), enable, true, error, scope);
}

bool PluginCatalog::install_locked(const std::filesystem::path& source, std::string id, std::string version,
                                   std::string kind, bool enable, bool linked, std::string* error, const std::string& scope) {
    const auto& root = root_for(scope);
    if (root.empty() || !valid_component(id) || !valid_component(version) || (kind != "native" && kind != "script") ||
        !std::filesystem::is_directory(source) || !std::filesystem::exists(source / "plugin.json")) {
        if (error) *error = linked ? "invalid development link package" : "invalid directory plugin package";
        return false;
    }
    if (std::find(reserved_global_ids_.begin(), reserved_global_ids_.end(), id) != reserved_global_ids_.end()) {
        if (error) *error = "plugin id is reserved by a global built-in";
        return false;
    }
    const auto destination = root / "packages" / id / version;
    auto staging = destination;
    staging += linked ? ".linking" : ".installing";
    if ((!linked && (std::filesystem::exists(destination) || std::filesystem::exists(staging))) ||
        (linked && std::any_of(packages_.begin(), packages_.end(), [&](const Package& package) {
            return package.scope == scope && package.id == id && package.version == version;
        }))) {
        if (error) *error = "plugin version is already installed";
        return false;
    }
    json manifest;
    if (!read_json_file(source / "plugin.json", manifest, error) || !manifest.is_object()) {
        if (error && error->empty()) *error = "plugin manifest must be a JSON object";
        return false;
    }
    if (manifest.contains("backgroundService") && !manifest.at("backgroundService").is_boolean()) {
        if (error) *error = "plugin backgroundService must be a boolean";
        return false;
    }
    if (!linked) {
        try {
            std::filesystem::create_directories(destination.parent_path());
            std::filesystem::copy(source, staging, std::filesystem::copy_options::recursive);
            std::filesystem::rename(staging, destination);
        } catch (const std::exception& exception) {
            std::error_code ignored;
            std::filesystem::remove_all(staging, ignored);
            if (error) *error = "package copy failed: " + std::string(exception.what());
            return false;
        }
    }
    const auto packages_before = packages_;
    Package package{std::move(id), std::move(version), std::move(kind), linked ? source : destination, false, linked,
                    manifest.value("backgroundService", false), scope};
    packages_.push_back(package);
    if (enable) {
        const size_t new_index = packages_.size() - 1;
        size_t previous_index = packages_.size();
        for (size_t index = 0; index < new_index; ++index) {
            if (packages_[index].scope == scope && packages_[index].id == packages_[new_index].id && packages_[index].enabled) {
                previous_index = index;
                break;
            }
        }
        const auto running_profile = std::find_if(packages_.begin(), packages_.end() - 1, [&](const Package& item) {
            return scope == "global" && item.scope == "profile" && item.id == package.id && item.enabled;
        });
        const size_t profile_index = static_cast<size_t>(std::distance(packages_.begin(), running_profile));
        if ((previous_index != packages_.size() && !shadowed(packages_[new_index])) ||
            profile_index != packages_.size() - 1) {
            std::string stop_error;
            if (!deactivate(packages_[new_index].id, &stop_error)) {
                packages_.pop_back();
                if (!linked) { std::error_code ignored; std::filesystem::remove_all(destination, ignored); }
                if (error) *error = stop_error;
                return false;
            }
        }
        if (previous_index != packages_.size()) packages_[previous_index].enabled = false;
        std::string activation_error;
        if (!shadowed(packages_[new_index]) && !activate(packages_[new_index], &activation_error)) {
            bool restored = false;
            std::string recovery_error;
            if (previous_index != packages_.size()) {
                restored = activate(packages_[previous_index], &recovery_error);
                packages_[previous_index].enabled = restored;
            } else if (profile_index != packages_.size() - 1) {
                activate(packages_[profile_index], &recovery_error);
            }
            packages_[new_index].enabled = false;
            std::string save_error;
            save_registry(scope, &save_error);
            if (error) {
                *error = activation_error;
                if (previous_index != packages_.size()) {
                    *error += restored ? "; previous version restored" : "; previous version stopped; recovery failed: " + recovery_error;
                }
                if (!save_error.empty()) *error += "; failed to persist state: " + save_error;
            }
            return false;
        }
        packages_[new_index].enabled = true;
    }
    if (save_registry(scope, error)) return true;
    if (enable && !shadowed(package)) {
        std::string recovery_error;
        if (!deactivate(package.id, &recovery_error) && error)
            *error += "; failed to stop new version: " + recovery_error;
    }
    packages_ = packages_before;
    if (enable) {
        auto previous = std::find_if(packages_.begin(), packages_.end(),
            [&](const Package& item) { return item.scope == scope && item.id == package.id && item.enabled; });
        if (previous == packages_.end() && scope == "global") previous = std::find_if(packages_.begin(), packages_.end(),
            [&](const Package& item) { return item.scope == "profile" && item.id == package.id && item.enabled; });
        if (previous != packages_.end() && !shadowed(*previous)) {
            std::string recovery_error;
            if (!activate(*previous, &recovery_error) && error)
                *error += "; failed to restore previous version: " + recovery_error;
        }
    }
    if (!linked) {
        std::error_code cleanup_error;
        std::filesystem::remove_all(destination, cleanup_error);
        if (cleanup_error && error) *error += "; failed to clean new package: " + cleanup_error.message();
    }
    return false;
}

bool PluginCatalog::enable(const std::string& id, const std::string& version, std::string* error, const std::string& scope) {
    std::lock_guard lock(mutex_);
    if (lifecycle_active_) { if (error) *error = "plugin lifecycle transaction is busy"; return false; }
    if (scope != "global" && scope != "profile") { if (error) *error = "invalid plugin scope"; return false; }
    const auto found = std::find_if(packages_.begin(), packages_.end(), [&](const Package& package) {
        return package.scope == scope && package.id == id && (version.empty() || package.version == version);
    });
    if (found == packages_.end()) {
        if (error) *error = "installed plugin version not found";
        return false;
    }
    const auto packages_before = packages_;
    const size_t selected_index = static_cast<size_t>(std::distance(packages_.begin(), found));
    auto running_profile = std::find_if(packages_.begin(), packages_.end(), [&](const Package& package) {
        return scope == "global" && package.scope == "profile" && package.id == id && package.enabled;
    });
    const bool profile_was_running = running_profile != packages_.end() && !shadowed(*running_profile);
    std::string stop_error;
    if (!shadowed(packages_[selected_index]) && !deactivate(id, &stop_error)) {
        if (error) *error = stop_error;
        return false;
    }
    for (Package& package : packages_) if (package.scope == scope && package.id == id) package.enabled = false;
    if (!shadowed(packages_[selected_index]) && !activate(packages_[selected_index], error)) {
        packages_ = packages_before;
        auto previous = std::find_if(packages_.begin(), packages_.end(), [&](const Package& package) {
            return package.scope == scope && package.id == id && package.enabled;
        });
        if (previous == packages_.end() && profile_was_running) previous = std::find_if(packages_.begin(), packages_.end(),
            [&](const Package& package) { return package.scope == "profile" && package.id == id && package.enabled; });
        if (previous != packages_.end()) {
            std::string recovery_error;
            if (!activate(*previous, &recovery_error) && error) *error += "; failed to restore previous version: " + recovery_error;
        }
        return false;
    }
    packages_[selected_index].enabled = true;
    if (save_registry(scope, error)) return true;
    std::string recovery_error;
    if (!shadowed(packages_[selected_index]) && !deactivate(id, &recovery_error) && error)
        *error += "; failed to stop selected version: " + recovery_error;
    packages_ = packages_before;
    auto previous = std::find_if(packages_.begin(), packages_.end(), [&](const Package& package) {
        return package.scope == scope && package.id == id && package.enabled;
    });
    if (previous == packages_.end() && profile_was_running) previous = std::find_if(packages_.begin(), packages_.end(),
        [&](const Package& package) { return package.scope == "profile" && package.id == id && package.enabled; });
    if (previous != packages_.end() && !shadowed(*previous) && !activate(*previous, &recovery_error) && error)
        *error += "; failed to restore previous version: " + recovery_error;
    return false;
}

bool PluginCatalog::disable(const std::string& id, std::string* error, const std::string& scope) {
    std::lock_guard lock(mutex_);
    if (lifecycle_active_) { if (error) *error = "plugin lifecycle transaction is busy"; return false; }
    if (scope != "global" && scope != "profile") { if (error) *error = "invalid plugin scope"; return false; }
    auto previous = std::find_if(packages_.begin(), packages_.end(), [&](const Package& package) {
        return package.scope == scope && package.id == id && package.enabled;
    });
    if (std::none_of(packages_.begin(), packages_.end(), [&](const Package& package) { return package.scope == scope && package.id == id; })) {
        if (error) *error = "installed plugin not found";
        return false;
    }
    const auto previous_index = static_cast<size_t>(std::distance(packages_.begin(), previous));
    std::string stop_error;
    if (previous != packages_.end() && !shadowed(*previous) && has_running_dependents(id, error)) return false;
    if (previous != packages_.end() && !shadowed(*previous) && !deactivate(id, &stop_error)) {
        if (error) *error = stop_error;
        return false;
    }
    for (Package& package : packages_) if (package.scope == scope && package.id == id) package.enabled = false;
    auto profile = std::find_if(packages_.begin(), packages_.end(), [&](const Package& package) {
        return scope == "global" && previous_index != packages_.size() &&
            package.scope == "profile" && package.id == id && package.enabled;
    });
    bool profile_started = false;
    if (profile != packages_.end() && !shadowed(*profile)) {
        if (!activate(*profile, error)) {
            packages_[previous_index].enabled = true;
            std::string recovery_error;
            if (!activate(packages_[previous_index], &recovery_error) && error)
                *error += "; failed to restore global plugin: " + recovery_error;
            return false;
        }
        profile_started = true;
    }
    if (save_registry(scope, error)) return true;
    if (profile_started) {
        std::string stop_profile_error;
        if (!deactivate(id, &stop_profile_error) && error)
            *error += "; failed to stop profile plugin: " + stop_profile_error;
    }
    if (previous_index != packages_.size()) {
        packages_[previous_index].enabled = true;
        std::string recovery_error;
        if (!shadowed(packages_[previous_index]) && !activate(packages_[previous_index], &recovery_error) && error)
            *error += "; failed to restore previous version: " + recovery_error;
    }
    return false;
}

bool PluginCatalog::start_runtime(const std::string& id, const std::string& version, std::string* error, const std::string& scope) {
    std::lock_guard lock(mutex_);
    if (lifecycle_active_) { if (error) *error = "plugin lifecycle transaction is busy"; return false; }
    if (scope != "global" && scope != "profile") { if (error) *error = "invalid plugin scope"; return false; }
    auto found = std::find_if(packages_.begin(), packages_.end(), [&](const Package& package) {
        return package.scope == scope && package.id == id && (version.empty() ? package.enabled : package.version == version);
    });
    if (found == packages_.end()) { if (error) *error = "installed plugin version not found"; return false; }
    if (!found->enabled) { if (error) *error = "plugin is disabled"; return false; }
    if (shadowed(*found)) { if (error) *error = "profile plugin is shadowed by a global plugin"; return false; }
    const auto native = native_plugins_.list();
    if ((found->kind == "native" && std::find(native.begin(), native.end(), id) != native.end()) ||
        (found->kind == "script" && script_plugins_.running(id))) return true;
    return activate(*found, error);
}

bool PluginCatalog::stop_runtime(const std::string& id, std::string* error, const std::string& scope) {
    std::lock_guard lock(mutex_);
    if (lifecycle_active_) { if (error) *error = "plugin lifecycle transaction is busy"; return false; }
    if (scope != "global" && scope != "profile") { if (error) *error = "invalid plugin scope"; return false; }
    const auto found = std::find_if(packages_.begin(), packages_.end(), [&](const Package& package) {
        return package.scope == scope && package.id == id && package.enabled;
    });
    if (found == packages_.end()) { if (error) *error = "installed plugin not found"; return false; }
    if (!found->enabled) { if (error) *error = "plugin is disabled"; return false; }
    if (shadowed(*found)) return true;
    if (has_running_dependents(id, error)) return false;
    return deactivate(id, error);
}

bool PluginCatalog::remove(const std::string& id, const std::string& version, std::string* error, const std::string& scope) {
    std::lock_guard lock(mutex_);
    if (lifecycle_active_) { if (error) *error = "plugin lifecycle transaction is busy"; return false; }
    if (scope != "global" && scope != "profile") { if (error) *error = "invalid plugin scope"; return false; }
    const auto found = std::find_if(packages_.begin(), packages_.end(), [&](const Package& package) {
        return package.scope == scope && package.id == id && (version.empty() || package.version == version);
    });
    if (found == packages_.end()) {
        if (error) *error = "installed plugin version not found";
        return false;
    }
    const Package removed = *found;
    const size_t removed_index = static_cast<size_t>(std::distance(packages_.begin(), found));
    if (removed.enabled && !shadowed(removed)) {
        if (has_running_dependents(id, error)) return false;
        std::string stop_error;
        if (!deactivate(id, &stop_error)) { if (error) *error = stop_error; return false; }
    }
    auto profile = std::find_if(packages_.begin(), packages_.end(), [&](const Package& package) {
        return scope == "global" && removed.enabled && package.scope == "profile" &&
            package.id == id && package.enabled;
    });
    bool profile_started = false;
    if (profile != packages_.end()) {
        if (!activate(*profile, error)) {
            std::string recovery_error;
            if (!activate(packages_[removed_index], &recovery_error) && error)
                *error += "; failed to restore global plugin: " + recovery_error;
            return false;
        }
        profile_started = true;
    }
    auto staged = removed.path;
    staged += ".removing";
    const auto restore_active = [&] {
        if (profile_started) {
            std::string stop_error;
            if (!deactivate(id, &stop_error) && error)
                *error += "; failed to stop profile plugin: " + stop_error;
        }
        if (!removed.enabled || shadowed(removed)) return;
        std::string recovery_error;
        if (!activate(packages_[removed_index], &recovery_error) && error)
            *error += "; failed to restore plugin: " + recovery_error;
    };
    if (!removed.linked) {
        std::error_code move_error;
        if (std::filesystem::exists(staged, move_error)) {
            if (error) *error = "package removal staging path already exists";
            restore_active();
            return false;
        }
        std::filesystem::rename(removed.path, staged, move_error);
        if (move_error) {
            if (error) *error = "failed to stage package removal: " + move_error.message();
            restore_active();
            return false;
        }
    }
    if (removed.bundled) removed_bundles_.push_back(removed.id);
    packages_.erase(packages_.begin() + removed_index);
    if (!save_registry(scope, error)) {
        if (removed.bundled) removed_bundles_.pop_back();
        packages_.insert(packages_.begin() + removed_index, removed);
        if (!removed.linked) {
            std::error_code move_error;
            std::filesystem::rename(staged, removed.path, move_error);
            if (move_error && error) *error += "; failed to restore package files: " + move_error.message();
        }
        restore_active();
        return false;
    }
    if (!removed.linked) {
        std::error_code cleanup_error;
        std::filesystem::remove_all(staged, cleanup_error);
        if (cleanup_error && error) *error = "plugin removed; failed to clean staged package: " + cleanup_error.message();
    }
    return true;
}

bool PluginCatalog::restore(std::string* error) {
    std::lock_guard lock(mutex_);
    if (lifecycle_active_) { if (error) *error = "plugin lifecycle transaction is busy"; return false; }
    bool ok = true;
    std::string failures;
    for (Package& package : packages_) if (package.enabled && !shadowed(package)) {
        std::string failure;
        if (!std::filesystem::is_directory(package.path) || !std::filesystem::exists(package.path / "plugin.json") ||
            !activate(package, &failure)) {
            ok = false;
            failures += package.id + ": " + (failure.empty() ? "package files missing" : failure) + "; ";
        }
    }
    if (error) *error = failures;
    return ok;
}

std::string PluginCatalog::to_json() const {
    std::unordered_set<std::string> active_native;
    for (const auto& item : native_plugins_.runtime_info()) active_native.insert(item.id);
    std::lock_guard lock(mutex_);
    json value = json::array();
    for (const Package& package : packages_) {
        const bool active = package.enabled && !shadowed(package) && (package.kind == "native"
            ? active_native.contains(package.id)
            : script_plugins_.running(package.id));
        value.push_back({{"id", package.id}, {"version", package.version},
            {"kind", package.kind}, {"enabled", package.enabled}, {"active", active},
            {"linked", package.linked}, {"backgroundService", package.background_service}, {"bundled", package.bundled},
            {"path", package.path.string()}, {"scope", package.scope}, {"shadowed", shadowed(package)}});
    }
    return value.dump();
}

} // namespace overlay
