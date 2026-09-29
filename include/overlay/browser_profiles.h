#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace overlay {
class CommandRegistry;

struct BrowserProfile {
    std::string id;
    std::string name;
};

// Plain paths at the engine boundary; no CEF types escape into the profile model.
struct BrowserStoragePaths {
    std::filesystem::path root;
    std::filesystem::path browsing;
    std::filesystem::path manager;
    std::filesystem::path database;
};

// One active profile per host lifetime. Selection changes are durable but only
// applied at the next launch. Called on the host thread, like browser commands.
class BrowserProfiles final {
public:
    bool open(std::filesystem::path data_root, const std::string& requested, std::string* error);
    bool create(std::string id, std::string name, std::string* error);
    bool select(const std::string& id, std::string* error);
    const std::vector<BrowserProfile>& list() const { return profiles_; }
    const std::string& active() const { return active_; }
    const std::string& selected() const { return selected_; }
    const std::filesystem::path& data_root() const { return root_; }
    BrowserStoragePaths storage_paths() const;
    std::filesystem::path database_path() const;
    void register_commands(CommandRegistry& commands);

private:
    bool save(std::string* error) const;
    std::filesystem::path root_;
    std::vector<BrowserProfile> profiles_;
    std::string active_;
    std::string selected_;
    bool opened_{};
};
} // namespace overlay
