#include <overlay/browser_profiles.h>
#include <overlay/command_registry.h>
#include <overlay/json_file.h>
#include <overlay/abi.h>

#include <nlohmann/json.hpp>
#include <algorithm>
#include <unordered_set>

namespace overlay {
using nlohmann::json;
namespace {
bool valid_id(const std::string& id) {
    // IDs are durable opaque directory keys, not display names or user paths.
    return !id.empty() && id.size() <= 48 && std::all_of(id.begin(), id.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-';
    });
}
}

bool BrowserProfiles::open(std::filesystem::path data_root, const std::string& requested, std::string* error) {
    if (opened_) { if (error) *error = "profiles are already open; restart to switch"; return false; }
    try {
        if (data_root.empty() || !data_root.is_absolute()) throw std::runtime_error("data root must be absolute");
        root_ = std::filesystem::weakly_canonical(data_root);
        json value;
        if (!read_json_file(root_ / "profiles.json", value, error)) return false;
        std::vector<BrowserProfile> loaded;
        if (value.is_null()) {
            if (std::filesystem::exists(root_ / "Default") || std::filesystem::exists(root_ / "Local State") ||
                std::filesystem::exists(root_ / "cef") || std::filesystem::exists(root_ / "browser" / "workspaces.json"))
                throw std::runtime_error("legacy browser data root is unsupported; select a clean data directory");
            loaded.push_back({"default", "Default"});
            selected_ = "default";
        } else {
            if (value.at("version") != 2) throw std::runtime_error("unsupported profiles schema version");
            if (!value.at("profiles").is_array()) throw std::runtime_error("profiles must be an array");
            selected_ = value.at("selected").get<std::string>();
            std::unordered_set<std::string> ids;
            for (const auto& item : value.at("profiles")) {
                BrowserProfile profile{item.at("id").get<std::string>(), item.at("name").get<std::string>()};
                if (!valid_id(profile.id) || profile.name.empty() || profile.name.size() > 256 || !ids.insert(profile.id).second)
                    throw std::runtime_error("invalid or duplicate profile");
                loaded.push_back(std::move(profile));
            }
            if (!ids.contains("default") || !ids.contains(selected_))
                throw std::runtime_error("default or selected profile is missing");
        }
        active_ = requested.empty() ? selected_ : requested;
        if (std::none_of(loaded.begin(), loaded.end(), [&](const auto& p) { return p.id == active_; }))
            throw std::runtime_error("requested profile was not found: " + active_);
        profiles_ = std::move(loaded);
        if (value.is_null() && !save(error)) return false;
        opened_ = true;
        return true;
    } catch (const std::exception& exception) {
        if (error) *error = "cannot open browser profiles: " + std::string(exception.what());
        return false;
    }
}

bool BrowserProfiles::save(std::string* error) const {
    json items = json::array();
    for (const auto& p : profiles_) items.push_back({{"id", p.id}, {"name", p.name}});
    return write_json_file(root_ / "profiles.json", json{{"version", 2},
        {"selected", selected_}, {"profiles", std::move(items)}}, error);
}

bool BrowserProfiles::create(std::string id, std::string name, std::string* error) {
    if (!opened_ || !valid_id(id) || name.empty() || name.size() > 256 ||
        std::any_of(profiles_.begin(), profiles_.end(), [&](const auto& p) { return p.id == id; })) {
        if (error) *error = "profile requires a unique lowercase [a-z0-9-] id (1-48) and nonempty name (1-256 bytes)";
        return false;
    }
    profiles_.push_back({std::move(id), std::move(name)});
    if (save(error)) return true;
    profiles_.pop_back();
    return false;
}

bool BrowserProfiles::select(const std::string& id, std::string* error) {
    if (!opened_ || std::none_of(profiles_.begin(), profiles_.end(), [&](const auto& p) { return p.id == id; })) {
        if (error) *error = "profile was not found";
        return false;
    }
    if (selected_ == id) return true;
    const auto previous = selected_;
    selected_ = id;
    if (save(error)) return true;
    selected_ = previous;
    return false;
}

BrowserStoragePaths BrowserProfiles::storage_paths() const {
    const auto chromium = root_ / "chromium";
    return {chromium, chromium / (active_ == "default" ? "Default" : "Profile-" + active_), chromium / "manager", database_path()};
}

std::filesystem::path BrowserProfiles::database_path() const {
    return root_ / "profiles" / ("profile-" + active_) / "browser.db";
}

void BrowserProfiles::register_commands(CommandRegistry& commands) {
    const auto describe = [this] {
        json items = json::array();
        for (const auto& p : profiles_) items.push_back({{"id", p.id}, {"name", p.name}});
        const auto paths = storage_paths();
        return json{{"active", active_}, {"selected", selected_}, {"restartRequired", active_ != selected_},
            {"profiles", std::move(items)}, {"dataRoot", root_.string()}, {"browserPath", paths.browsing.string()},
            {"managerPath", paths.manager.string()}, {"databasePath", database_path().string()}}.dump();
    };
    commands.register_command({"overlay.profile.list", "List browser profiles and resolved storage paths", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [describe](const std::string&) { return CommandResult{OVL_OK, describe(), {}}; }, 0);
    commands.register_command({"overlay.profile.create", "Create an independent browser profile (does not switch live pages)", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"id":{"type":"string","description":"Identifier of the browser profile to address."},"name":{"type":"string","description":"Human-readable display name for the created or selected resource."}},"required":["id","name"],"type":"object"})"},
        [this, describe](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!create(value.at("id").get<std::string>(), value.at("name").get<std::string>(), &error))
                return CommandResult{OVL_INVALID_ARGUMENT, {}, error};
            return CommandResult{OVL_OK, describe(), {}};
        }, 0);
    commands.register_command({"overlay.profile.select", "Select the browser profile for the next host launch", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"id":{"type":"string","description":"Identifier of the browser profile to address."}},"required":["id"],"type":"object"})"},
        [this, describe](const std::string& arguments) {
            std::string error;
            if (!select(json::parse(arguments).at("id").get<std::string>(), &error))
                return CommandResult{OVL_INVALID_ARGUMENT, {}, error};
            return CommandResult{OVL_OK, describe(), {}};
        }, 0);
}
} // namespace overlay
