#include <overlay/workspace_store.h>
#include <overlay/json_file.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <limits>
#include <unordered_set>

namespace overlay {
using nlohmann::json;

void WorkspaceStore::set_path(std::filesystem::path path) {
    std::lock_guard lock(mutex_);
    path_ = std::move(path);
    load_failed_ = dirty_ = false;
    workspaces_.clear(); tabs_.clear(); next_workspace_ = next_tab_ = 1; active_workspace_ = 0;
}

bool WorkspaceStore::load(std::string* error) {
    std::lock_guard lock(mutex_);
    try {
        json value;
        if (!path_.empty() && !read_json_file(path_, value, error)) { load_failed_ = true; return false; }
        if (value.is_null()) {
            workspaces_.clear(); tabs_.clear(); next_workspace_ = next_tab_ = 1; active_workspace_ = 0;
            load_failed_ = dirty_ = false;
            return true;
        }
        const int version = value.at("version").get<int>();
        if (version != 2) throw std::runtime_error("unsupported workspace schema version");
        if (!value.at("workspaces").is_array() || !value.at("tabs").is_array())
            throw std::runtime_error("workspaces and tabs must be arrays");
        const auto number = [](const json& item, const char* key, uint64_t fallback) {
            if (!item.contains(key)) return fallback;
            if (!item.at(key).is_number_unsigned()) throw std::runtime_error(std::string("invalid ") + key);
            return item.at(key).get<uint64_t>();
        };
        std::vector<WorkspaceRecord> workspaces;
        std::vector<TabRecord> tabs;
        std::unordered_set<uint64_t> workspace_ids, tab_ids;
        uint64_t max_workspace = 0, max_tab = 0;
        for (const auto& item : value.at("workspaces")) {
            const uint64_t id = number(item, "id", 0), order = number(item, "order", 0);
            if (!id || id == UINT64_MAX || order > UINT32_MAX || !workspace_ids.insert(id).second)
                throw std::runtime_error("invalid or duplicate workspace id/order");
            max_workspace = std::max(max_workspace, id);
            workspaces.push_back({id, item.value("name", std::string{}), static_cast<uint32_t>(order), number(item, "activeTab", 0)});
        }
        for (const auto& item : value.at("tabs")) {
            const uint64_t id = number(item, "id", 0), workspace = number(item, "workspace", 0), order = number(item, "order", 0);
            if (!id || id == UINT64_MAX || order > UINT32_MAX || !tab_ids.insert(id).second || !workspace_ids.contains(workspace))
                throw std::runtime_error("invalid tab id/order or missing workspace");
            max_tab = std::max(max_tab, id);
            tabs.push_back({id, workspace, item.value("url", std::string{}), item.value("title", std::string{}), static_cast<uint32_t>(order)});
        }
        const auto next_workspace = std::max(number(value, "nextWorkspace", 1), max_workspace + 1);
        const auto next_tab = std::max(number(value, "nextTab", 1), max_tab + 1);
        if (next_workspace == UINT64_MAX || next_tab == UINT64_MAX) throw std::runtime_error("id space exhausted");
        std::stable_sort(workspaces.begin(), workspaces.end(), [](auto& a, auto& b) { return a.order < b.order; });
        auto active = number(value, "activeWorkspace", 0);
        if (active && !workspace_ids.contains(active)) throw std::runtime_error("active workspace is missing");
        if (!active && !workspaces.empty()) active = workspaces.front().id;
        // Only publish the parsed model after the entire file has validated.
        workspaces_ = std::move(workspaces); tabs_ = std::move(tabs);
        next_workspace_ = next_workspace; next_tab_ = next_tab; active_workspace_ = active;
        for (const auto& workspace : workspaces_) normalize_workspace_tabs_locked(workspace.id);
        load_failed_ = dirty_ = false;
        return true;
    } catch (const std::exception& exception) {
        load_failed_ = true;
        if (error) *error = "workspace store is invalid: " + std::string(exception.what());
        return false;
    }
}

bool WorkspaceStore::save_locked(std::string* error) const {
    if (path_.empty()) return true;
    if (load_failed_) {
        if (error) *error = "workspace store is invalid; repair or replace it before writing";
        return false;
    }
    try {
        json value{{"version", 2}, {"nextWorkspace", next_workspace_}, {"nextTab", next_tab_}, {"activeWorkspace", active_workspace_},
                   {"workspaces", json::array()}, {"tabs", json::array()}};
        for (const auto& workspace : workspaces_) value["workspaces"].push_back({{"id", workspace.id}, {"name", workspace.name}, {"order", workspace.order}, {"activeTab", workspace.active_tab}});
        for (const auto& tab : tabs_) value["tabs"].push_back({{"id", tab.id}, {"workspace", tab.workspace}, {"url", tab.url}, {"title", tab.title}, {"order", tab.order}});
        if (!write_json_file(path_, value, error)) return false;
        dirty_ = false;
        return true;
    } catch (const std::exception& exception) {
        if (error) *error = "cannot save workspace store: " + std::string(exception.what());
        return false;
    }
}
bool WorkspaceStore::save(std::string* error) const { std::lock_guard lock(mutex_); return save_locked(error); }
bool WorkspaceStore::flush(std::string* error) const { std::lock_guard lock(mutex_); return !dirty_ || save_locked(error); }
uint64_t WorkspaceStore::active_workspace() const { std::lock_guard lock(mutex_); return active_workspace_; }
bool WorkspaceStore::select_workspace(uint64_t id, std::string* error) {
    std::lock_guard lock(mutex_);
    if (!std::any_of(workspaces_.begin(), workspaces_.end(), [id](const auto& w) { return w.id == id; })) {
        if (error) *error = "workspace was not found";
        return false;
    }
    if (active_workspace_ == id) return true;
    const auto old = active_workspace_; active_workspace_ = id;
    if (save_locked(error)) return true;
    active_workspace_ = old;
    return false;
}

WorkspaceRecord WorkspaceStore::create_workspace(std::string name) {
    auto result = create_workspace(std::move(name), nullptr);
    return result.value_or(WorkspaceRecord{});
}

std::optional<WorkspaceRecord> WorkspaceStore::create_workspace(std::string name, std::string* error) {
    std::lock_guard lock(mutex_);
    if (name.empty()) name = "Workspace";
    if (next_workspace_ == UINT64_MAX) { if (error) *error = "workspace id space exhausted"; return std::nullopt; }
    const auto active_before = active_workspace_;
    WorkspaceRecord record{next_workspace_++, std::move(name), static_cast<uint32_t>(workspaces_.size()), 0};
    workspaces_.push_back(record);
    active_workspace_ = record.id;
    if (!save_locked(error)) { workspaces_.pop_back(); --next_workspace_; active_workspace_ = active_before; return std::nullopt; }
    return record;
}
bool WorkspaceStore::rename_workspace(uint64_t id, std::string name, std::string* error) { std::lock_guard lock(mutex_); for (auto& item : workspaces_) if (item.id == id) { if (name.empty()) { if(error)*error="workspace name is empty"; return false; } const auto old = item.name; item.name = std::move(name); if (save_locked(error)) return true; item.name = old; return false; } if(error)*error="workspace was not found"; return false; }
bool WorkspaceStore::remove_workspace(uint64_t id, std::vector<TabRecord>* removed, std::string* error) {
    std::lock_guard lock(mutex_);
    auto workspace = std::find_if(workspaces_.begin(), workspaces_.end(), [id](const auto& x){ return x.id == id; });
    if (workspace == workspaces_.end()) { if(error)*error="workspace was not found"; return false; }
    const auto active_before = active_workspace_;
    const auto workspaces_before = workspaces_;
    const auto tabs_before = tabs_;
    if (removed) for (const auto& tab : tabs_) if (tab.workspace == id) removed->push_back(tab);
    tabs_.erase(std::remove_if(tabs_.begin(), tabs_.end(), [id](const auto& tab){ return tab.workspace == id; }), tabs_.end());
    workspaces_.erase(workspace);
    if (active_workspace_ == id) active_workspace_ = workspaces_.empty() ? 0 : workspaces_.front().id;
    for (uint32_t index = 0; index < workspaces_.size(); ++index) workspaces_[index].order = index;
    if (save_locked(error)) return true;
    active_workspace_ = active_before;
    workspaces_ = workspaces_before;
    tabs_ = tabs_before;
    if (removed) removed->clear();
    return false;
}
std::optional<WorkspaceRecord> WorkspaceStore::workspace(uint64_t id) const { std::lock_guard lock(mutex_); for (const auto& item : workspaces_) if (item.id == id) return item; return std::nullopt; }
std::vector<WorkspaceRecord> WorkspaceStore::workspaces() const { std::lock_guard lock(mutex_); auto result = workspaces_; std::sort(result.begin(), result.end(), [](auto&a,auto&b){return a.order<b.order;}); return result; }

TabRecord WorkspaceStore::create_tab(uint64_t workspace, std::string url, std::string title) {
    auto result = create_tab(workspace, std::move(url), std::move(title), nullptr);
    return result.value_or(TabRecord{});
}

std::optional<TabRecord> WorkspaceStore::create_tab(uint64_t workspace, std::string url, std::string title,
                                                    std::string* error) {
    std::lock_guard lock(mutex_); if (!std::any_of(workspaces_.begin(), workspaces_.end(), [workspace](const auto& x){return x.id==workspace;})) { if (error) *error = "workspace was not found"; return std::nullopt; }
    const auto workspaces_before = workspaces_;
    if (next_tab_ == UINT64_MAX) { if (error) *error = "tab id space exhausted"; return std::nullopt; }
    const auto active_before = active_workspace_;
    active_workspace_ = workspace;
    uint32_t order = 0; for (const auto& tab : tabs_) if (tab.workspace == workspace) order = std::max(order, tab.order + 1);
    TabRecord record{next_tab_++, workspace, std::move(url), std::move(title), order}; tabs_.push_back(record);
    for (auto& item : workspaces_) if (item.id == workspace) item.active_tab = record.id;
    if (!save_locked(error)) { tabs_.pop_back(); --next_tab_; workspaces_ = workspaces_before; active_workspace_ = active_before; return std::nullopt; }
    return record;
}
bool WorkspaceStore::update_tab(uint64_t id, std::string url, std::string title, bool defer_save) {
    std::lock_guard lock(mutex_);
    if (load_failed_) return false;
    for (auto& item : tabs_) if (item.id == id) {
        if (item.url == url && (title.empty() || item.title == title)) return true;
        const auto old = item;
        item.url = std::move(url);
        if (!title.empty()) item.title = std::move(title);
        if (defer_save) { dirty_ = true; return true; }
        if (save_locked(nullptr)) return true;
        item = old;
        return false;
    }
    return false;
}
bool WorkspaceStore::remove_tab(uint64_t id, TabRecord* removed) { std::lock_guard lock(mutex_); auto it=std::find_if(tabs_.begin(),tabs_.end(),[id](const auto&x){return x.id==id;}); if(it==tabs_.end())return false; const auto workspaces_before=workspaces_; const auto tabs_before=tabs_; const auto workspace=it->workspace; if(removed)*removed=*it; tabs_.erase(it); normalize_workspace_tabs_locked(workspace); if(save_locked(nullptr))return true; workspaces_=workspaces_before; tabs_=tabs_before; if(removed)*removed=TabRecord{}; return false; }
bool WorkspaceStore::move_tab(uint64_t id,uint64_t workspace,uint32_t order){std::lock_guard lock(mutex_); auto item=std::find_if(tabs_.begin(),tabs_.end(),[id](const auto&x){return x.id==id;});if(item==tabs_.end()||!std::any_of(workspaces_.begin(),workspaces_.end(),[workspace](const auto&x){return x.id==workspace;}))return false;const auto workspaces_before=workspaces_;const auto tabs_before=tabs_;const auto old=item->workspace;item->workspace=workspace;item->order=order;normalize_workspace_tabs_locked(old);normalize_workspace_tabs_locked(workspace);if(save_locked(nullptr))return true;workspaces_=workspaces_before;tabs_=tabs_before;return false;}
bool WorkspaceStore::select_tab(uint64_t workspace,uint64_t tab){std::lock_guard lock(mutex_);if(!std::any_of(tabs_.begin(),tabs_.end(),[workspace,tab](const auto&x){return x.id==tab&&x.workspace==workspace;}))return false;for(auto&x:workspaces_)if(x.id==workspace){if(x.active_tab==tab&&active_workspace_==workspace)return true;const auto old=x.active_tab;const auto active_before=active_workspace_;x.active_tab=tab;active_workspace_=workspace;if(save_locked(nullptr))return true;x.active_tab=old;active_workspace_=active_before;return false;}return false;}
std::optional<TabRecord> WorkspaceStore::tab(uint64_t id) const {std::lock_guard lock(mutex_);for(const auto&x:tabs_)if(x.id==id)return x;return std::nullopt;}
std::vector<TabRecord> WorkspaceStore::tabs(uint64_t workspace) const {std::lock_guard lock(mutex_);std::vector<TabRecord> r;for(const auto&x:tabs_)if(x.workspace==workspace)r.push_back(x);std::sort(r.begin(),r.end(),[](auto&a,auto&b){return a.order<b.order;});return r;}
void WorkspaceStore::normalize_workspace_tabs_locked(uint64_t workspace) { std::vector<TabRecord*> items; for(auto& tab:tabs_)if(tab.workspace==workspace)items.push_back(&tab); std::sort(items.begin(),items.end(),[](auto*a,auto*b){return a->order<b->order;}); for(uint32_t i=0;i<items.size();++i)items[i]->order=i; for(auto& item:workspaces_)if(item.id==workspace){if(item.active_tab && !std::any_of(items.begin(),items.end(),[&](auto*t){return t->id==item.active_tab;}))item.active_tab=items.empty()?0:items.front()->id;}}
} // namespace overlay
