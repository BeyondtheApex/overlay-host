#include <overlay/browser_workspace_controller.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <cctype>
#include <iostream>

namespace overlay {
using nlohmann::json;

namespace {
CommandResult attach_pinned_page(ControlPlane& control, ovl_id page, uint32_t width, uint32_t height,
                                 const std::array<float, 16>& transform) {
    const auto scene = control.scene().snapshot();
    const auto output = std::find_if(scene.outputs.begin(), scene.outputs.end(),
        [](const auto& item) { return item.kind == "desktop.overlay"; });
    if (output == scene.outputs.end()) return {OVL_NOT_FOUND, {}, "desktop output was not found"};
    const auto attached = control.execute("overlay.page.attach", json{{"page", page}, {"output", output->id},
        {"x", 0}, {"y", 0}, {"width", width}, {"height", height}, {"z", 100}}.dump());
    if (attached.code != OVL_OK) return attached;
    return control.execute("overlay.page.update", json{{"page", page}, {"matrix", transform}}.dump());
}
}

BrowserWorkspaceController::BrowserWorkspaceController(ControlPlane& control_plane, CefRuntime& cef,
                                                       BrowserHistory& history, RuntimeSettings& settings,
                                                       std::unordered_map<uint64_t, ovl_id>& tab_pages,
                                                       std::unordered_map<ovl_id, std::string>& page_owners)
    : control_plane_(control_plane), cef_(cef), history_(history), settings_(settings), tab_pages_(tab_pages), page_owners_(page_owners) {
    cef_.set_navigation_callback([this](int64_t page, const std::string& url, const std::string& title,
                                        bool loading, const std::string& failure) {
        std::lock_guard lock(tab_pages_mutex_);
        const auto found = std::find_if(tab_pages_.begin(), tab_pages_.end(),
            [page](const auto& item) { return item.second == static_cast<ovl_id>(page); });
        if (found != tab_pages_.end() && !url.empty()) {
            control_plane_.workspaces().update_tab(found->first, url, title, true);
            if (!loading && failure.empty()) {
                const auto now = std::chrono::system_clock::now().time_since_epoch();
                history_.record(url, title, std::chrono::duration_cast<std::chrono::seconds>(now).count());
            }
        }
    });
}

std::string BrowserWorkspaceController::resolve_address(const std::string& input) const {
    const auto first = input.find_first_not_of(" \t\r\n");
    const auto last = input.find_last_not_of(" \t\r\n");
    if (first == std::string::npos) return {};
    const std::string value = input.substr(first, last - first + 1);
    const bool explicit_scheme = value.find(':') != std::string::npos &&
        value.find(':') < value.find_first_of("/?#");
    const bool host_like = value.find('.') != std::string::npos || value.starts_with("localhost") || value.starts_with("[");
    if (explicit_scheme) return value;
    if (host_like && value.find(' ') == std::string::npos) return "https://" + value;
    std::string query;
    for (unsigned char ch : value) {
        if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') query.push_back(static_cast<char>(ch));
        else if (ch == ' ') query.push_back('+');
        else { constexpr char hex[] = "0123456789ABCDEF"; query.push_back('%'); query.push_back(hex[ch >> 4]); query.push_back(hex[ch & 15]); }
    }
    std::string target = settings_.snapshot().search_url;
    const auto marker = target.find("{query}");
    target.replace(marker, 7, query);
    return target;
}

ovl_id BrowserWorkspaceController::ensure_page(uint64_t tab_id, uint32_t width, uint32_t height, std::string* error) {
    {
        std::lock_guard lock(tab_pages_mutex_);
        if (const auto running = tab_pages_.find(tab_id); running != tab_pages_.end()) return running->second;
    }
    const auto tab = control_plane_.workspaces().tab(tab_id);
    if (!tab || tab->url.empty()) { if (error) *error = "tab has no restorable URL"; return 0; }
    const auto created = control_plane_.execute_on_main("overlay.page.create", json{
        {"url", tab->url}, {"width", width}, {"height", height}, {"x", 0.0f}, {"y", 0.0f},
        {"z", 100.0f}, {"scaleX", static_cast<float>(width)}, {"scaleY", static_cast<float>(height)}}.dump(), {}, "");
    if (created.code != OVL_OK) { if (error) *error = created.error; return 0; }
    const ovl_id page = json::parse(created.json).at("page").get<ovl_id>();
    const auto placed = tab->pinned
        ? attach_pinned_page(control_plane_, page, width, height, tab->transform)
        : control_plane_.execute("overlay.page.detach", json{{"page", page}}.dump());
    if (placed.code != OVL_OK) {
        control_plane_.execute("overlay.page.destroy", json{{"page", page}}.dump());
        if (error) *error = placed.error;
        return 0;
    }
    {
        std::lock_guard lock(tab_pages_mutex_);
        tab_pages_.emplace(tab_id, page);
    }
    if (tab->pinned) {
        const auto restored = control_plane_.execute("overlay.view.state.bind", json{{"page", page}}.dump());
        if (restored.code != OVL_OK) { if (error) *error = restored.error; return 0; }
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
            ovl_id node = 0, view = 0;
            float opacity = 1.0f;
            bool interactive = true, visible = false;
            if (page) {
                const auto info = control_plane_.execute("overlay.page.scene", json{{"page", page}}.dump());
                if (info.code == OVL_OK) {
                    const auto ids = json::parse(info.json);
                    node = ids.value("node", ovl_id{});
                    view = ids.value("view", ovl_id{});
                    const auto scene = control_plane_.scene().snapshot();
                    if (const auto found = std::find_if(scene.views.begin(), scene.views.end(),
                        [view](const auto& item) { return item.id == view; }); found != scene.views.end()) {
                        opacity = found->opacity;
                        interactive = found->interactive;
                        visible = found->visible && found->output != 0;
                    }
                }
            }
            tabs.push_back({{"id", tab.id}, {"url", tab.url}, {"homeUrl", tab.home_url}, {"title", tab.title}, {"order", tab.order},
                {"page", page}, {"node", node}, {"view", view}, {"pinned", tab.pinned},
                {"transform", tab.transform}, {"opacity", opacity}, {"interactive", interactive}, {"visible", visible}});
        }
        result.push_back({{"id", workspace.id}, {"name", workspace.name}, {"order", workspace.order},
                          {"activeTab", workspace.active_tab}, {"tabs", std::move(tabs)}});
    }
    return result.dump();
}

void BrowserWorkspaceController::restore_pages() {
    for (const auto& workspace : control_plane_.workspaces().workspaces()) {
        for (const auto& tab : control_plane_.workspaces().tabs(workspace.id)) {
            if (!tab.pinned) continue;
            std::string error;
            if (!ensure_page(tab.id, 948u, 672u, &error))
                std::cerr << "pinned tab restore failed: " << error << '\n';
        }
    }
    for (const auto& workspace : control_plane_.workspaces().workspaces()) {
        if (workspace.id != control_plane_.workspaces().active_workspace() || !workspace.active_tab) continue;
        std::string error;
        if (!ensure_page(workspace.active_tab, 948u, 672u, &error))
            std::cerr << "active tab restore failed: " << error << '\n';
    }
}

void BrowserWorkspaceController::tick(const std::unordered_set<uint64_t>& observed_pages,
                                      std::chrono::system_clock::time_point now) {
    if (next_lifecycle_check_.time_since_epoch().count() && now < next_lifecycle_check_) return;
    next_lifecycle_check_ = now + std::chrono::seconds(1);
    const auto settings = settings_.snapshot();
    const auto now_seconds = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
    const auto unload_after = std::chrono::minutes(settings.tab_idle_minutes);
    const auto archive_after = unload_after + std::chrono::hours(24 * settings.tab_archive_days);
    const auto downloading_pages_list = cef_.active_download_pages();
    const std::unordered_set<int64_t> downloading_pages(downloading_pages_list.begin(), downloading_pages_list.end());
    std::vector<std::pair<uint64_t, ovl_id>> running;
    { std::lock_guard lock(tab_pages_mutex_); running.assign(tab_pages_.begin(), tab_pages_.end()); }
    std::unordered_map<uint64_t, ovl_id> page_by_tab;
    for (const auto& [tab, page] : running) page_by_tab.emplace(tab, page);
    for (const auto& workspace : control_plane_.workspaces().workspaces()) {
        for (const auto& tab : control_plane_.workspaces().tabs(workspace.id)) {
            if (tab.pinned) continue;
            const auto page = page_by_tab.find(tab.id);
            const bool observed = page != page_by_tab.end() && observed_pages.contains(page->second);
            int64_t last_used = tab.last_used;
            if (!last_used || (observed && now_seconds - last_used >= 60)) {
                last_used = now_seconds;
                control_plane_.workspaces().update_tab_last_used(tab.id, last_used);
            }
            if (observed) continue;
            const auto idle = now - std::chrono::system_clock::time_point(std::chrono::seconds(last_used));
            bool page_running = page != page_by_tab.end();
            if (page_running && !downloading_pages.contains(static_cast<int64_t>(page->second)) && idle >= unload_after) {
                const auto destroyed = control_plane_.execute("overlay.page.destroy", json{{"page", page->second}}.dump());
                if (destroyed.code == OVL_OK) {
                    std::lock_guard lock(tab_pages_mutex_);
                    tab_pages_.erase(tab.id);
                    page_running = false;
                }
            }
            if (!page_running && idle >= archive_after) {
                std::string error;
                control_plane_.workspaces().archive_tab(tab.id, true, &error);
            }
        }
    }
    const auto packages = json::parse(control_plane_.plugin_catalog().to_json());
    std::unordered_set<std::string> tracked;
    for (const auto& package : packages) {
        if (!package.value("enabled", false) || !package.value("active", false) ||
            package.value("backgroundService", false)) continue;
        const std::string id = package.value("id", std::string{});
        if (id.empty()) continue;
        tracked.insert(id);
        const bool observed = std::any_of(page_owners_.begin(), page_owners_.end(), [&](const auto& item) {
            return item.second == id && observed_pages.contains(item.first);
        });
        if (observed) { plugin_idle_since_.erase(id); continue; }
        const auto [idle, inserted] = plugin_idle_since_.try_emplace(id, now);
        if (!inserted && now - idle->second >= std::chrono::minutes(settings.plugin_idle_minutes)) {
            std::string error;
            const std::string scope = package.value("scope", std::string("global"));
            if (!control_plane_.plugin_catalog().stop_runtime(id, &error, scope)) {
                std::cerr << "idle plugin stop failed for " << id << ": " << error << '\n';
                continue;
            }
            std::vector<ovl_id> owned_pages;
            for (const auto& [page, owner] : page_owners_) if (owner == id) owned_pages.push_back(page);
            for (const ovl_id page : owned_pages)
                control_plane_.execute("overlay.page.destroy", json{{"page", page}}.dump());
            plugin_idle_since_.erase(id);
        }
    }
    for (auto it = plugin_idle_since_.begin(); it != plugin_idle_since_.end();) {
        if (!tracked.contains(it->first)) it = plugin_idle_since_.erase(it);
        else ++it;
    }
}

void BrowserWorkspaceController::register_commands() {
    const auto list = [this] { return workspace_json(); };
    control_plane_.commands().register_command(
        {"overlay.browser.session", "Get the active profile's browser selection", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) {
            return CommandResult{OVL_OK, json{{"activeWorkspace", control_plane_.workspaces().active_workspace()}}.dump(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.workspace.select", "Persist the selected workspace (including an empty workspace)", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"workspace":{"type":"integer","description":"Workspace ID from the current profile.","minimum":0}},"required":["workspace"],"type":"object"})"},
        [this, list](const std::string& arguments) {
            std::string error;
            if (!control_plane_.workspaces().select_workspace(json::parse(arguments).at("workspace").get<uint64_t>(), &error))
                return CommandResult{OVL_INVALID_ARGUMENT, {}, error};
            std::vector<std::pair<uint64_t, ovl_id>> pages;
            { std::lock_guard lock(tab_pages_mutex_); pages.assign(tab_pages_.begin(), tab_pages_.end()); }
            for (const auto& [tab_id, page] : pages) {
                const auto tab = control_plane_.workspaces().tab(tab_id);
                if (!tab || !tab->pinned) control_plane_.execute("overlay.page.detach", json{{"page", page}}.dump());
            }
            return CommandResult{OVL_OK, list(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.workspace.list", "List host-owned workspaces and browser tabs", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [list](const std::string&) { return CommandResult{OVL_OK, list(), {}}; }, 0);
    control_plane_.commands().register_command(
        {"overlay.workspace.cycle", "Select the next or previous workspace", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"direction":{"type":"integer","description":"Cycle direction: 1 moves forward, -1 moves backward; defaults to 1."}},"type":"object"})"},
        [this](const std::string& arguments) {
            const int direction = json::parse(arguments).value("direction", 1);
            if (direction != 1 && direction != -1) return CommandResult{OVL_INVALID_ARGUMENT, {}, "direction must be 1 or -1"};
            const auto workspaces = control_plane_.workspaces().workspaces();
            if (workspaces.empty()) return CommandResult{OVL_NOT_FOUND, {}, "no workspaces"};
            const auto current = control_plane_.workspaces().active_workspace();
            const auto found = std::find_if(workspaces.begin(), workspaces.end(),
                [current](const auto& item) { return item.id == current; });
            const auto index = found == workspaces.end() ? (direction > 0 ? 0u : workspaces.size() - 1) :
                (static_cast<size_t>(found - workspaces.begin()) + workspaces.size() + direction) % workspaces.size();
            return control_plane_.execute("overlay.workspace.select", json{{"workspace", workspaces[index].id}}.dump());
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.workspace.create", "Create a browser workspace", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"name":{"type":"string","description":"Display label for the shortcut."}},"type":"object"})"},
        [this, list](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            const auto item = control_plane_.workspaces().create_workspace(value.value("name", std::string("Workspace")), &error);
            if (!item) return CommandResult{OVL_INTERNAL_ERROR, {}, error.empty() ? "workspace could not be saved" : error};
            return CommandResult{OVL_OK, json{{"workspace", item->id}, {"workspaces", json::parse(list())}}.dump(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.history.list", "List recent browser history", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) {
            json result = json::array();
            for (const auto& item : history_.recent())
                result.push_back({{"id", item.id}, {"url", item.url}, {"title", item.title}, {"visitedAt", item.visited_at}});
            return CommandResult{OVL_OK, result.dump(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.history.clear", "Clear browser history", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) {
            std::string error;
            if (!history_.clear(&error)) return CommandResult{OVL_INTERNAL_ERROR, {}, error};
            return CommandResult{OVL_OK, "[]", {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.archive.list", "List archived browser tabs", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) {
            json result = json::array();
            for (const auto& tab : control_plane_.workspaces().archived_tabs())
                result.push_back({{"id", tab.id}, {"workspace", tab.workspace}, {"url", tab.url},
                                  {"title", tab.title}, {"lastUsed", tab.last_used}});
            return CommandResult{OVL_OK, result.dump(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.archive.restore", "Restore an archived tab to its workspace", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"tab":{"type":"integer","description":"Browser tab ID in the current profile.","minimum":0}},"required":["tab"],"type":"object"})"},
        [this, list](const std::string& arguments) {
            const uint64_t tab_id = json::parse(arguments).at("tab").get<uint64_t>();
            const auto tab = control_plane_.workspaces().tab(tab_id);
            if (!tab) return CommandResult{OVL_NOT_FOUND, {}, "archived tab was not found"};
            std::string error;
            if (!control_plane_.workspaces().archive_tab(tab_id, false, &error))
                return CommandResult{OVL_INTERNAL_ERROR, {}, error};
            if (!control_plane_.workspaces().select_tab(tab->workspace, tab_id))
                return CommandResult{OVL_INTERNAL_ERROR, {}, "restored tab could not be selected"};
            return CommandResult{OVL_OK, list(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.download.list", "List recent browser downloads", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) { return CommandResult{OVL_OK, cef_.downloads_json(), {}}; }, 0);
    control_plane_.commands().register_command(
        {"overlay.download.cancel", "Cancel an active browser download", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"integer","description":"Identifier of the download to address."}},"required":["id"],"type":"object"})"},
        [this](const std::string& arguments) {
            const int64_t id = json::parse(arguments).at("id").get<int64_t>();
            return cef_.cancel_download(id) ? CommandResult{OVL_OK, "{}", {}} :
                CommandResult{OVL_NOT_FOUND, {}, "download is no longer active"};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.download.open", "Open a completed download", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"id":{"type":"integer","description":"Identifier of the download to address."}},"required":["id"],"type":"object"})"},
        [this](const std::string& arguments) {
            std::string error;
            if (!cef_.open_download(json::parse(arguments).at("id").get<int64_t>(), &error))
                return CommandResult{OVL_NOT_FOUND, {}, error};
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.workspace.rename", "Rename a browser workspace", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"name":{"type":"string","description":"Display label for the shortcut."},"workspace":{"type":"integer","description":"Workspace ID from the current profile.","minimum":0}},"required":["workspace","name"],"type":"object"})"},
        [this, list](const std::string& arguments) {
            const auto value = json::parse(arguments);
            std::string error;
            if (!control_plane_.workspaces().rename_workspace(value.at("workspace").get<uint64_t>(), value.at("name").get<std::string>(), &error))
                return CommandResult{OVL_INVALID_ARGUMENT, {}, error};
            return CommandResult{OVL_OK, list(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.workspace.remove", "Remove a browser workspace and its tabs", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"workspace":{"type":"integer","description":"Workspace ID from the current profile.","minimum":0}},"required":["workspace"],"type":"object"})"},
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
        {"overlay.tab.create", "Create a browser Page in a workspace", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"height":{"type":"integer","description":"Height of the target rectangle or viewport in pixels."},"title":{"type":"string","description":"Display title for the new window, tab or session."},"url":{"type":"string","description":"URL to load or navigate to."},"width":{"type":"integer","description":"Width of the target rectangle or viewport in pixels."},"workspace":{"type":"integer","description":"Workspace ID from the current profile.","minimum":0}},"required":["workspace","url"],"type":"object"})"},
        [this, list](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const uint64_t workspace = value.at("workspace").get<uint64_t>();
            if (!control_plane_.workspaces().workspace(workspace)) return CommandResult{OVL_NOT_FOUND, {}, "workspace was not found"};
            const std::string url = resolve_address(value.at("url").get<std::string>());
            if (url.empty()) return CommandResult{OVL_INVALID_ARGUMENT, {}, "address is empty"};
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
            auto placement = TabRecord{}.transform;
            placement[0] = static_cast<float>(width);
            placement[5] = static_cast<float>(height);
            placement[14] = 100.0f;
            if (!control_plane_.workspaces().update_tab_placement(tab->id, false, placement, &error)) {
                control_plane_.workspaces().remove_tab(tab->id);
                return CommandResult{OVL_INTERNAL_ERROR, {}, error};
            }
            control_plane_.workspaces().update_tab_last_used(tab->id,
                std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count());
            const auto created = control_plane_.execute_on_main("overlay.page.create", json{
                {"url", url}, {"width", width}, {"height", height}, {"x", 0}, {"y", 0},
                {"z", 100}, {"scaleX", width}, {"scaleY", height}}.dump(), {}, "");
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
        {"overlay.tab.select", "Select a browser tab", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"height":{"type":"integer","description":"Height of the target rectangle or viewport in pixels."},"tab":{"type":"integer","description":"Browser tab ID in the current profile.","minimum":0},"width":{"type":"integer","description":"Width of the target rectangle or viewport in pixels."},"workspace":{"type":"integer","description":"Workspace ID from the current profile.","minimum":0}},"required":["workspace","tab"],"type":"object"})"},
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
                const auto record = control_plane_.workspaces().tab(tab_id);
                if (tab_id != tab && (!record || !record->pinned))
                    control_plane_.execute("overlay.page.detach", json{{"page", page}}.dump());
            }
            return CommandResult{OVL_OK, json{{"tab", tab}, {"page", selected_page},
                                              {"workspaces", json::parse(list())}}.dump(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.tab.cycle", "Select the next or previous tab in a workspace", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"direction":{"type":"integer","description":"Cycle direction: 1 moves forward, -1 moves backward; defaults to 1."},"height":{"type":"integer","description":"Height of the target rectangle or viewport in pixels."},"width":{"type":"integer","description":"Width of the target rectangle or viewport in pixels."},"workspace":{"type":"integer","description":"Workspace ID from the current profile.","minimum":0}},"type":"object"})"},
        [this](const std::string& arguments) {
            const auto request = json::parse(arguments);
            const int direction = request.value("direction", 1);
            if (direction != 1 && direction != -1) return CommandResult{OVL_INVALID_ARGUMENT, {}, "direction must be 1 or -1"};
            const auto workspace_id = request.value("workspace", control_plane_.workspaces().active_workspace());
            const auto workspace = control_plane_.workspaces().workspace(workspace_id);
            if (!workspace) return CommandResult{OVL_NOT_FOUND, {}, "workspace not found"};
            const auto tabs = control_plane_.workspaces().tabs(workspace_id);
            if (tabs.empty()) return CommandResult{OVL_NOT_FOUND, {}, "workspace has no tabs"};
            const auto found = std::find_if(tabs.begin(), tabs.end(),
                [active = workspace->active_tab](const auto& item) { return item.id == active; });
            const auto index = found == tabs.end() ? (direction > 0 ? 0u : tabs.size() - 1) :
                (static_cast<size_t>(found - tabs.begin()) + tabs.size() + direction) % tabs.size();
            return control_plane_.execute("overlay.tab.select", json{{"workspace", workspace_id},
                {"tab", tabs[index].id}, {"width", request.value("width", 948u)},
                {"height", request.value("height", 672u)}}.dump());
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.tab.move", "Move or reorder a browser tab", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"order":{"type":"integer","description":"Sibling drawing order; larger values are ordered after lower values."},"tab":{"type":"integer","description":"Browser tab ID in the current profile.","minimum":0},"workspace":{"type":"integer","description":"Workspace ID from the current profile.","minimum":0}},"required":["tab"],"type":"object"})"},
        [this, list](const std::string& arguments) {
            const auto request = json::parse(arguments);
            const auto tab_id = request.at("tab").get<uint64_t>();
            const auto tab = control_plane_.workspaces().tab(tab_id);
            if (!tab) return CommandResult{OVL_NOT_FOUND, {}, "tab not found"};
            const auto workspace = request.value("workspace", tab->workspace);
            if (!control_plane_.workspaces().workspace(workspace))
                return CommandResult{OVL_NOT_FOUND, {}, "target workspace not found"};
            const auto order = request.value("order", static_cast<uint32_t>(control_plane_.workspaces().tabs(workspace).size()));
            if (!control_plane_.workspaces().move_tab(tab_id, workspace, order))
                return CommandResult{OVL_INTERNAL_ERROR, {}, "tab move could not be saved"};
            return CommandResult{OVL_OK, list(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.tab.archive", "Archive a browser tab and release its running Page", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"tab":{"type":"integer","description":"Browser tab ID in the current profile.","minimum":0}},"required":["tab"],"type":"object"})"},
        [this, list](const std::string& arguments) {
            const auto tab_id = json::parse(arguments).at("tab").get<uint64_t>();
            const auto tab = control_plane_.workspaces().tab(tab_id);
            if (!tab) return CommandResult{OVL_NOT_FOUND, {}, "tab not found"};
            ovl_id page = 0;
            { std::lock_guard lock(tab_pages_mutex_);
              if (const auto found = tab_pages_.find(tab_id); found != tab_pages_.end()) page = found->second; }
            std::string error;
            if (!control_plane_.workspaces().archive_tab(tab_id, true, &error))
                return CommandResult{OVL_INTERNAL_ERROR, {}, error};
            if (page) {
                const auto destroyed = control_plane_.execute("overlay.page.destroy", json{{"page", page}}.dump());
                if (destroyed.code != OVL_OK) {
                    std::string rollback_error;
                    if (!control_plane_.workspaces().archive_tab(tab_id, tab->archived, &rollback_error))
                        return CommandResult{OVL_INTERNAL_ERROR, {}, destroyed.error + "; archive rollback failed: " + rollback_error};
                    return destroyed;
                }
                std::lock_guard lock(tab_pages_mutex_);
                tab_pages_.erase(tab_id);
            }
            return CommandResult{OVL_OK, list(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.tab.pin", "Pin or unpin a Tab's primary View in the desktop scene", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"height":{"type":"integer","description":"Height of the target rectangle or viewport in pixels."},"pinned":{"type":"boolean","description":"Whether the browser tab is pinned to the desktop Overlay."},"tab":{"type":"integer","description":"Browser tab ID in the current profile.","minimum":0},"width":{"type":"integer","description":"Width of the target rectangle or viewport in pixels."}},"required":["tab","pinned"],"type":"object"})"},
        [this, list](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const uint64_t tab_id = value.at("tab").get<uint64_t>();
            const bool pinned = value.at("pinned").get<bool>();
            const auto record = control_plane_.workspaces().tab(tab_id);
            if (!record) return CommandResult{OVL_NOT_FOUND, {}, "tab was not found"};
            std::string error;
            const ovl_id page = ensure_page(tab_id, value.value("width", 948u), value.value("height", 672u), &error);
            if (!page) return CommandResult{OVL_INTERNAL_ERROR, {}, error};
            if (pinned) {
                const auto attached = attach_pinned_page(control_plane_, page,
                    value.value("width", 948u), value.value("height", 672u), record->transform);
                if (attached.code != OVL_OK) return attached;
                const auto restored = control_plane_.execute("overlay.view.state.bind", json{{"page", page}}.dump());
                if (restored.code != OVL_OK) return restored;
            } else {
                const auto detached = control_plane_.execute("overlay.page.detach", json{{"page", page}}.dump());
                if (detached.code != OVL_OK) return detached;
            }
            if (!control_plane_.workspaces().update_tab_placement(tab_id, pinned, record->transform, &error))
                return CommandResult{OVL_INTERNAL_ERROR, {}, error};
            return CommandResult{OVL_OK, json{{"tab", tab_id}, {"pinned", pinned}, {"workspaces", json::parse(list())}}.dump(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.tab.placement.update", "Update a Tab's 3D placement and persist it", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"height":{"type":"integer","description":"Height of the target rectangle or viewport in pixels."},"interactive":{"type":"boolean","description":"Whether this View accepts pointer hit testing and user interaction."},"matrix":{"items":{"type":"number"},"maxItems":16,"minItems":16,"type":"array","description":"Column-major 4\u00d74 local transform (16 numbers); translation is at indices 12, 13 and 14."},"opacity":{"type":"number","description":"View opacity from 0 (transparent) to 1 (opaque)."},"order":{"type":"integer","description":"Sibling drawing order; larger values are ordered after lower values."},"position":{"items":{"type":"number"},"maxItems":3,"minItems":3,"type":"array","description":"Local position vector [x, y, z] in scene units."},"rotation":{"items":{"type":"number"},"maxItems":3,"minItems":3,"type":"array","description":"Local Euler rotation [x, y, z] in radians, composed in Z-Y-X order; defaults to [0, 0, 0]."},"scale":{"items":{"type":"number"},"maxItems":3,"minItems":3,"type":"array","description":"Local scale factors [x, y, z]."},"tab":{"type":"integer","description":"Browser tab ID in the current profile.","minimum":0},"visible":{"type":"boolean","description":"Whether this scene element participates in rendering."},"width":{"type":"integer","description":"Width of the target rectangle or viewport in pixels."}},"required":["tab"],"type":"object"})"},
        [this, list](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const uint64_t tab_id = value.at("tab").get<uint64_t>();
            const auto record = control_plane_.workspaces().tab(tab_id);
            if (!record) return CommandResult{OVL_NOT_FOUND, {}, "tab was not found"};
            std::string error;
            const ovl_id page = ensure_page(tab_id, value.value("width", 948u), value.value("height", 672u), &error);
            if (!page) return CommandResult{OVL_INTERNAL_ERROR, {}, error};
            json update{{"page", page}};
            for (const char* field : {"matrix", "position", "rotation", "scale", "order", "visible", "opacity", "interactive"})
                if (value.contains(field)) update[field] = value.at(field);
            const auto changed = control_plane_.execute("overlay.page.update", update.dump());
            if (changed.code != OVL_OK) return changed;
            const auto info = control_plane_.execute("overlay.page.scene", json{{"page", page}}.dump());
            if (info.code != OVL_OK) return info;
            const ovl_id node = json::parse(info.json).at("node").get<ovl_id>();
            const auto scene = control_plane_.scene().snapshot();
            const auto found = std::find_if(scene.nodes.begin(), scene.nodes.end(), [node](const auto& item) { return item.id == node; });
            if (found == scene.nodes.end()) return CommandResult{OVL_NOT_FOUND, {}, "page node was not found"};
            if (!control_plane_.workspaces().update_tab_placement(tab_id, record->pinned, found->local_transform.matrix, &error))
                return CommandResult{OVL_INTERNAL_ERROR, {}, error};
            return CommandResult{OVL_OK, json{{"tab", tab_id}, {"pinned", record->pinned}, {"workspaces", json::parse(list())}}.dump(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.tab.navigate", "Navigate a browser tab", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"ignoreCache":{"type":"boolean","description":"Whether reloading bypasses the browser cache; defaults to false."},"tab":{"type":"integer","description":"Browser tab ID in the current profile.","minimum":0},"url":{"type":"string","description":"URL to load or navigate to."}},"required":["tab","url"],"type":"object"})"},
        [this](const std::string& arguments) {
            const auto value = json::parse(arguments);
            const uint64_t tab = value.at("tab").get<uint64_t>();
            ovl_id page = 0;
            { std::lock_guard lock(tab_pages_mutex_); const auto it = tab_pages_.find(tab); if (it != tab_pages_.end()) page = it->second; }
            if (!page) return CommandResult{OVL_NOT_FOUND, {}, "tab page is not running"};
            const std::string url = resolve_address(value.at("url").get<std::string>());
            if (url.empty()) return CommandResult{OVL_INVALID_ARGUMENT, {}, "address is empty"};
            const auto result = control_plane_.execute("overlay.page.navigate", json{{"page", page}, {"url", url}}.dump());
            // URL/title notifications commit the actual navigation, not the
            // requested address before CEF has accepted it.
            return result;
        }, 0);
    const auto navigation = [this](const std::string& arguments, int operation) {
        const auto request = json::parse(arguments);
        const uint64_t tab = request.at("tab").get<uint64_t>();
        ovl_id page = 0;
        { std::lock_guard lock(tab_pages_mutex_); const auto it = tab_pages_.find(tab); if (it != tab_pages_.end()) page = it->second; }
        if (!page) return CommandResult{OVL_NOT_FOUND, {}, "tab page is not running"};
        const bool ok = operation < 0 ? cef_.go_back(page) : operation > 0 ? cef_.go_forward(page) :
            cef_.reload_page(page, request.value("ignoreCache", false));
        return ok ? CommandResult{OVL_OK, json{{"tab", tab}}.dump(), {}} : CommandResult{OVL_NOT_FOUND, {}, "tab page is not available"};
    };
    control_plane_.commands().register_command({"overlay.tab.back", "Go back in a browser tab", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"ignoreCache":{"type":"boolean","description":"Whether reloading bypasses the browser cache; defaults to false."},"tab":{"type":"integer","description":"Browser tab ID in the current profile.","minimum":0}},"required":["tab"],"type":"object"})"}, [navigation](const std::string& a) { return navigation(a, -1); }, 0);
    control_plane_.commands().register_command({"overlay.tab.forward", "Go forward in a browser tab", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"ignoreCache":{"type":"boolean","description":"Whether reloading bypasses the browser cache; defaults to false."},"tab":{"type":"integer","description":"Browser tab ID in the current profile.","minimum":0}},"required":["tab"],"type":"object"})"}, [navigation](const std::string& a) { return navigation(a, 1); }, 0);
    control_plane_.commands().register_command({"overlay.tab.reload", "Reload a browser tab", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"ignoreCache":{"type":"boolean","description":"Whether reloading bypasses the browser cache; defaults to false."},"tab":{"type":"integer","description":"Browser tab ID in the current profile.","minimum":0}},"required":["tab"],"type":"object"})"}, [navigation](const std::string& a) { return navigation(a, 0); }, 0);
    control_plane_.commands().register_command({"overlay.page.reload", "Reload a managed Page", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"ignoreCache":{"type":"boolean","description":"Whether reloading bypasses the browser cache; defaults to false."},"page":{"type":"integer","description":"Live Page ID returned by Page creation or runtime inventory.","minimum":0}},"required":["page"],"type":"object"})"},
        [this](const std::string& arguments) {
            const auto request = json::parse(arguments);
            const auto page = request.at("page").get<ovl_id>();
            return cef_.reload_page(page, request.value("ignoreCache", false)) ?
                CommandResult{OVL_OK, json{{"page", page}}.dump(), {}} :
                CommandResult{OVL_NOT_FOUND, {}, "Page is not available"};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.tab.close", "Close a browser tab", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"ignoreCache":{"type":"boolean","description":"Whether reloading bypasses the browser cache; defaults to false."},"tab":{"type":"integer","description":"Browser tab ID in the current profile.","minimum":0}},"required":["tab"],"type":"object"})"},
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
                const auto recreated = control_plane_.execute_on_main("overlay.page.create", json{{"url", record->url}, {"width", 1000u}, {"height", 700u},
                    {"x", 0}, {"y", 0}, {"z", 100}, {"scaleX", 1000.0f}, {"scaleY", 700.0f}}.dump(), {}, "");
                if (recreated.code == OVL_OK) { const auto recreated_page = json::parse(recreated.json).at("page").get<ovl_id>(); control_plane_.execute("overlay.page.detach", json{{"page", recreated_page}}.dump()); std::lock_guard lock(tab_pages_mutex_); tab_pages_[tab] = recreated_page; }
                return CommandResult{OVL_INTERNAL_ERROR, {}, "tab could not be removed from storage"};
            }
            return CommandResult{OVL_OK, list(), {}};
        }, 0);
}

} // namespace overlay
