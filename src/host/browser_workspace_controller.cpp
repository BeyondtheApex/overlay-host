#include <overlay/browser_workspace_controller.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <iostream>

namespace overlay {
using nlohmann::json;

BrowserWorkspaceController::BrowserWorkspaceController(ControlPlane& control_plane, CefRuntime& cef,
                                                       std::unordered_map<uint64_t, ovl_id>& tab_pages)
    : control_plane_(control_plane), cef_(cef), tab_pages_(tab_pages) {
    cef_.set_navigation_callback([this](int64_t page, const std::string& url, const std::string& title,
                                        bool, const std::string&) {
        std::lock_guard lock(tab_pages_mutex_);
        const auto found = std::find_if(tab_pages_.begin(), tab_pages_.end(),
            [page](const auto& item) { return item.second == static_cast<ovl_id>(page); });
        if (found != tab_pages_.end() && !url.empty())
            control_plane_.workspaces().update_tab(found->first, url, title, true);
    });
}

ovl_id BrowserWorkspaceController::ensure_page(uint64_t tab_id, uint32_t width, uint32_t height, std::string* error) {
    {
        std::lock_guard lock(tab_pages_mutex_);
        if (const auto running = tab_pages_.find(tab_id); running != tab_pages_.end()) return running->second;
    }
    const auto tab = control_plane_.workspaces().tab(tab_id);
    if (!tab || tab->url.empty()) { if (error) *error = "tab has no restorable URL"; return 0; }
    const auto created = control_plane_.execute("overlay.page.create", json{
        {"url", tab->url}, {"width", width}, {"height", height}, {"x", 0.0f}, {"y", 0.0f},
        {"z", 100.0f}, {"scaleX", static_cast<float>(width)}, {"scaleY", static_cast<float>(height)}}.dump());
    if (created.code != OVL_OK) { if (error) *error = created.error; return 0; }
    const ovl_id page = json::parse(created.json).at("page").get<ovl_id>();
    control_plane_.execute("overlay.page.detach", json{{"page", page}}.dump());
    {
        std::lock_guard lock(tab_pages_mutex_);
        tab_pages_.emplace(tab_id, page);
    }
    return page;
}

std::string BrowserWorkspaceController::workspace_json() const {
    json result = json::array();
    for (const auto& workspace : control_plane_.workspaces().workspaces()) {
        json tabs = json::array();
        for (const auto& tab : control_plane_.workspaces().tabs(workspace.id)) {
            ovl_id page = 0;
            { std::lock_guard lock(tab_pages_mutex_); if (const auto found = tab_pages_.find(tab.id); found != tab_pages_.end()) page = found->second; }
            tabs.push_back({{"id", tab.id}, {"url", tab.url}, {"title", tab.title}, {"order", tab.order}, {"page", page}});
        }
        result.push_back({{"id", workspace.id}, {"name", workspace.name}, {"order", workspace.order},
                          {"activeTab", workspace.active_tab}, {"tabs", std::move(tabs)}});
    }
    return result.dump();
}

void BrowserWorkspaceController::restore_pages() {
    for (const auto& workspace : control_plane_.workspaces().workspaces()) {
        if (workspace.id != control_plane_.workspaces().active_workspace() || !workspace.active_tab) continue;
        std::string error;
        if (!ensure_page(workspace.active_tab, 948u, 672u, &error))
            std::cerr << "active tab restore failed: " << error << '\n';
    }
}

void BrowserWorkspaceController::register_commands() {
    const auto list = [this] { return workspace_json(); };
    control_plane_.commands().register_command(
        {"overlay.browser.session", "Get the active profile's browser selection", 0},
        [this](const std::string&) {
            return CommandResult{OVL_OK, json{{"activeWorkspace", control_plane_.workspaces().active_workspace()}}.dump(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.workspace.select", "Persist the selected workspace (including an empty workspace)", 0},
        [this, list](const std::string& arguments) {
            std::string error;
            if (!control_plane_.workspaces().select_workspace(json::parse(arguments).at("workspace").get<uint64_t>(), &error))
                return CommandResult{OVL_INVALID_ARGUMENT, {}, error};
            std::vector<ovl_id> pages;
            { std::lock_guard lock(tab_pages_mutex_); for (const auto& [tab, page] : tab_pages_) pages.push_back(page); }
            for (const auto page : pages) control_plane_.execute("overlay.page.detach", json{{"page", page}}.dump());
            return CommandResult{OVL_OK, list(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.workspace.list", "List host-owned workspaces and browser tabs", 0},
        [list](const std::string&) { return CommandResult{OVL_OK, list(), {}}; }, 0);
    control_plane_.commands().register_command(
        {"overlay.workspace.create", "Create a browser workspace", 0},
        [this, list](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            const auto item = control_plane_.workspaces().create_workspace(value.value("name", std::string("Workspace")), &error);
            if (!item) return CommandResult{OVL_INTERNAL_ERROR, {}, error.empty() ? "workspace could not be saved" : error};
            return CommandResult{OVL_OK, json{{"workspace", item->id}, {"workspaces", json::parse(list())}}.dump(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.workspace.rename", "Rename a browser workspace", 0},
        [this, list](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!control_plane_.workspaces().rename_workspace(value.at("workspace").get<uint64_t>(), value.at("name").get<std::string>(), &error))
                return CommandResult{OVL_INVALID_ARGUMENT, {}, error};
            return CommandResult{OVL_OK, list(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.workspace.remove", "Remove a browser workspace and its tabs", 0},
        [this, list](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::vector<TabRecord> removed;
            std::string error;
            if (!control_plane_.workspaces().remove_workspace(value.at("workspace").get<uint64_t>(), &removed, &error))
                return CommandResult{OVL_INVALID_ARGUMENT, {}, error};
            for (const auto& tab : removed) {
                ovl_id page = 0;
                { std::lock_guard lock(tab_pages_mutex_); if (const auto found = tab_pages_.find(tab.id); found != tab_pages_.end()) { page = found->second; tab_pages_.erase(found); } }
                if (page) control_plane_.execute("overlay.page.destroy", json{{"page", page}}.dump());
            }
            return CommandResult{OVL_OK, list(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.tab.create", "Create a browser Page in a workspace", 0},
        [this, list](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const uint64_t workspace = value.at("workspace").get<uint64_t>();
            if (!control_plane_.workspaces().workspace(workspace)) return CommandResult{OVL_NOT_FOUND, {}, "workspace was not found"};
            const std::string url = value.at("url").get<std::string>();
            const uint32_t width = value.value("width", 1000u), height = value.value("height", 700u);
            // CefBrowserHost::CreateBrowser is asynchronous. Do not create a
            // browser until the tab record has committed: a storage failure
            // must not result in an immediate close of a pending browser.
            std::string error;
            const auto tab = control_plane_.workspaces().create_tab(
                workspace, url, value.value("title", std::string{}), &error);
            if (!tab) {
                return CommandResult{OVL_INTERNAL_ERROR, {},
                                     error.empty() ? "tab could not be saved" : error};
            }
            const auto created = control_plane_.execute("overlay.page.create", json{
                {"url", url}, {"width", width}, {"height", height}, {"x", 0}, {"y", 0},
                {"z", 100}, {"scaleX", width}, {"scaleY", height}}.dump());
            if (created.code != OVL_OK) {
                // Best effort only. A failed rollback leaves a restorable tab,
                // but never creates a pending CEF browser and then closes it.
                control_plane_.workspaces().remove_tab(tab->id);
                return created;
            }
            const ovl_id page = json::parse(created.json).at("page").get<ovl_id>();
            control_plane_.execute("overlay.page.detach", json{{"page", page}}.dump());
            { std::lock_guard lock(tab_pages_mutex_); tab_pages_[tab->id] = page; }
            return CommandResult{OVL_OK, json{{"tab", tab->id}, {"page", page}, {"workspaces", json::parse(list())}}.dump(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.tab.select", "Select a browser tab", 0},
        [this, list](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const uint64_t workspace = value.at("workspace").get<uint64_t>(), tab = value.at("tab").get<uint64_t>();
            if (!control_plane_.workspaces().select_tab(workspace, tab)) return CommandResult{OVL_NOT_FOUND, {}, "tab was not found or could not be saved"};
            std::string error;
            const ovl_id selected_page = ensure_page(tab, value.value("width", 948u), value.value("height", 672u), &error);
            if (!selected_page) return CommandResult{OVL_INTERNAL_ERROR, {}, error.empty() ? "tab page could not be restored" : error};
            std::vector<std::pair<uint64_t, ovl_id>> pages;
            { std::lock_guard lock(tab_pages_mutex_); pages.assign(tab_pages_.begin(), tab_pages_.end()); }
            for (const auto& [tab_id, page] : pages) {
                if (tab_id != tab) control_plane_.execute("overlay.page.detach", json{{"page", page}}.dump());
            }
            return CommandResult{OVL_OK, json{{"tab", tab}, {"page", selected_page},
                                              {"workspaces", json::parse(list())}}.dump(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.tab.navigate", "Navigate a browser tab", 0},
        [this](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const uint64_t tab = value.at("tab").get<uint64_t>();
            ovl_id page = 0;
            { std::lock_guard lock(tab_pages_mutex_); const auto it = tab_pages_.find(tab); if (it != tab_pages_.end()) page = it->second; }
            if (!page) return CommandResult{OVL_NOT_FOUND, {}, "tab page is not running"};
            const std::string url = value.at("url").get<std::string>();
            const auto result = control_plane_.execute("overlay.page.navigate", json{{"page", page}, {"url", url}}.dump());
            // URL/title notifications commit the actual navigation, not the
            // requested address before CEF has accepted it.
            return result;
        }, 0);
    const auto navigation = [this](const std::string& arguments, int operation) {
        const uint64_t tab = json::parse(arguments).at("tab").get<uint64_t>();
        ovl_id page = 0;
        { std::lock_guard lock(tab_pages_mutex_); const auto it = tab_pages_.find(tab); if (it != tab_pages_.end()) page = it->second; }
        if (!page) return CommandResult{OVL_NOT_FOUND, {}, "tab page is not running"};
        const bool ok = operation < 0 ? cef_.go_back(page) : operation > 0 ? cef_.go_forward(page) : cef_.reload_page(page);
        return ok ? CommandResult{OVL_OK, json{{"tab", tab}}.dump(), {}} : CommandResult{OVL_NOT_FOUND, {}, "tab page is not available"};
    };
    control_plane_.commands().register_command({"overlay.tab.back", "Go back in a browser tab", 0}, [navigation](const std::string& a) { return navigation(a, -1); }, 0);
    control_plane_.commands().register_command({"overlay.tab.forward", "Go forward in a browser tab", 0}, [navigation](const std::string& a) { return navigation(a, 1); }, 0);
    control_plane_.commands().register_command({"overlay.tab.reload", "Reload a browser tab", 0}, [navigation](const std::string& a) { return navigation(a, 0); }, 0);
    control_plane_.commands().register_command(
        {"overlay.tab.close", "Close a browser tab", 0},
        [this, list](const std::string& arguments) {
            const uint64_t tab = json::parse(arguments).at("tab").get<uint64_t>();
            const auto record = control_plane_.workspaces().tab(tab);
            if (!record) return CommandResult{OVL_NOT_FOUND, {}, "tab was not found"};
            ovl_id page = 0;
            { std::lock_guard lock(tab_pages_mutex_); if (const auto it = tab_pages_.find(tab); it != tab_pages_.end()) { page = it->second; tab_pages_.erase(it); } }
            if (page) {
                const auto destroyed = control_plane_.execute("overlay.page.destroy", json{{"page", page}}.dump());
                if (destroyed.code != OVL_OK) { std::lock_guard lock(tab_pages_mutex_); tab_pages_[tab] = page; return destroyed; }
            }
            if (!control_plane_.workspaces().remove_tab(tab)) {
                const auto recreated = control_plane_.execute("overlay.page.create", json{{"url", record->url}, {"width", 1000u}, {"height", 700u},
                    {"x", 0}, {"y", 0}, {"z", 100}, {"scaleX", 1000.0f}, {"scaleY", 700.0f}}.dump());
                if (recreated.code == OVL_OK) { const auto recreated_page = json::parse(recreated.json).at("page").get<ovl_id>(); control_plane_.execute("overlay.page.detach", json{{"page", recreated_page}}.dump()); std::lock_guard lock(tab_pages_mutex_); tab_pages_[tab] = recreated_page; }
                return CommandResult{OVL_INTERNAL_ERROR, {}, "tab could not be removed from storage"};
            }
            return CommandResult{OVL_OK, list(), {}};
        }, 0);
}

} // namespace overlay
