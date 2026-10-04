#include <overlay/runtime_inventory.h>
#include <overlay/control_plane.h>
#include <overlay/cef_runtime.h>
#include <overlay/plugin_pages.h>

#include <nlohmann/json.hpp>
#include <algorithm>
#include <cmath>

namespace overlay {
using json = nlohmann::json;

void register_runtime_inventory(ControlPlane& control, CefRuntime& cef, PluginPages& presentations,
    const std::unordered_map<ovl_id, std::string>& page_owners,
    const std::unordered_map<uint64_t, ovl_id>& tab_pages,
    const std::unordered_map<ovl_id, ovl_id>& page_views,
    const std::unordered_map<ovl_id, ovl_id>& surface_pages,
    const std::unordered_map<ovl_id, ovl_id>& view_pages) {
    control.commands().register_command(
        {"overlay.runtime.inventory", "List live Pages, real Views and managed runtime owners", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [&control, &cef, &presentations, &page_owners, &tab_pages, &page_views, &surface_pages, &view_pages](const std::string&) {
            const auto scene = control.scene().snapshot();
            const auto cef_pages = cef.list_pages();
            const auto native_plugins = control.plugins().runtime_info();
            std::unordered_set<std::string> cataloged;
            for (const auto& package : json::parse(control.plugin_catalog().to_json()))
                if (!package.value("shadowed", false)) cataloged.insert(package.at("id").get<std::string>());
            const auto scene_entity_owners = control.scene_entity_owners();
            json pages = json::array(), views = json::array(), runtimes = json::array();
            std::unordered_map<ovl_id, std::string> categories;
            std::unordered_map<ovl_id, std::string> native_entity_owners;
            for (const auto& plugin : native_plugins)
                for (const ovl_id entity : plugin.entities) native_entity_owners[entity] = plugin.id;
            std::unordered_map<ovl_id, ovl_id> tabs_by_page;
            for (const auto& [tab, page] : tab_pages) tabs_by_page[page] = tab;

            for (const auto& status : cef_pages) {
                const ovl_id id = static_cast<ovl_id>(status.page_id);
                const auto owner = page_owners.find(id);
                const std::string plugin = owner == page_owners.end() ? std::string{} : owner->second;
                const auto presentation = presentations.describe(id);
                const auto tab = tabs_by_page.find(id);
                const std::string category = tab != tabs_by_page.end() ? "browser" :
                    presentation.value("role", std::string{}) == "settings" ? "settings" :
                    (control.plugins().policy(plugin).role == "shell" || control.script_plugins().policy(plugin).role == "shell") ? "host" :
                    !plugin.empty() ? "plugin" : owner != page_owners.end() ? "independent" : "unassigned";
                categories[id] = category;
                json presented_views = json::array();
                for (const auto& view : scene.views) {
                    const auto source = surface_pages.find(view.surface);
                    const auto direct = view_pages.find(view.id);
                    const ovl_id view_page = direct != view_pages.end() ? direct->second :
                        source != surface_pages.end() ? source->second : 0;
                    if (view_page == id) presented_views.push_back(view.id);
                }
                const bool managed_independent = category == "independent" &&
                    control.execute("overlay.page.scene", json{{"page", id}}.dump()).code == OVL_OK;
                pages.push_back({{"id", id}, {"browserId", status.browser_id},
                    {"url", status.url}, {"owner", plugin}, {"category", category},
                    {"tab", tab == tabs_by_page.end() ? 0 : tab->second},
                    {"runtime", status.closing ? "closing" : status.renderer_crashed ? "crashed" :
                        !status.browser_created || status.loading ? "loading" : "running"},
                    {"viewIds", std::move(presented_views)}, {"presentation", presentation},
                    {"canClose", managed_independent}});
            }
            std::sort(pages.begin(), pages.end(), [](const json& a, const json& b) {
                return a.at("id").get<ovl_id>() < b.at("id").get<ovl_id>();
            });

            for (const auto& view : scene.views) {
                const auto direct = view_pages.find(view.id);
                const auto source = surface_pages.find(view.surface);
                const ovl_id page = direct != view_pages.end() ? direct->second :
                    source != surface_pages.end() ? source->second : 0;
                const auto category = categories.find(page);
            const auto native_owner = native_entity_owners.find(view.id);
            const auto node_owner = native_entity_owners.find(view.node);
            const auto surface_owner = native_entity_owners.find(view.surface);
            const auto scripted_owner = scene_entity_owners.find(view.id);
            const auto scripted_node_owner = scene_entity_owners.find(view.node);
            const auto scripted_surface_owner = scene_entity_owners.find(view.surface);
            const std::string owner = page ? (page_owners.contains(page) ? page_owners.at(page) : std::string{}) :
                    native_owner != native_entity_owners.end() ? native_owner->second :
                    node_owner != native_entity_owners.end() ? node_owner->second :
                    surface_owner != native_entity_owners.end() ? surface_owner->second :
                    scripted_owner != scene_entity_owners.end() ? scripted_owner->second :
                    scripted_node_owner != scene_entity_owners.end() ? scripted_node_owner->second :
                    scripted_surface_owner != scene_entity_owners.end() ? scripted_surface_owner->second : std::string{};
                const std::string role = page ? category != categories.end() ? category->second : "unassigned" :
                    !owner.empty() ? "plugin" : "unassigned";
                std::string output_kind;
                if (const auto output = std::find_if(scene.outputs.begin(), scene.outputs.end(),
                    [id = view.output](const auto& item) { return item.id == id; }); output != scene.outputs.end())
                    output_kind = output->kind;
                const auto node = std::find_if(scene.nodes.begin(), scene.nodes.end(),
                    [id = view.node](const auto& item) { return item.id == id; });
                bool drawable = view.visible && view.opacity > 0.0f && view.output != 0;
                for (ovl_id parent = view.node; drawable && parent;) {
                    const auto ancestor = std::find_if(scene.nodes.begin(), scene.nodes.end(),
                        [parent](const auto& item) { return item.id == parent; });
                    drawable = ancestor != scene.nodes.end() && ancestor->visible;
                    parent = ancestor == scene.nodes.end() ? 0 : ancestor->parent;
                }
                const bool automatic = page && presentations.background(page);
                // Only the Page's registered primary View is user placement.
                // Popups and IME presentations may share a Page or Surface,
                // but are not the primary View even if their node is renamed.
                const bool primary = page && page_views.contains(page) && page_views.at(page) == view.id;
                const bool popup = page && !primary;
                // A hidden plugin View is deliberately unbound from its Output.
                // It must keep the same controls so the user can show it again.
                const bool user_placement = primary && node != scene.nodes.end() &&
                    control.plugins().policy(owner).user_transform && control.script_plugins().policy(owner).user_transform &&
                    !automatic && !popup && !view.overlay_parent &&
                    ((!output_kind.empty() && (role == "plugin" || role == "independent")) ||
                     (role == "plugin" && view.output == 0));
                const bool browser_placement = primary && role == "browser" && node != scene.nodes.end() &&
                    output_kind == "desktop.overlay";
                views.push_back({{"id", view.id}, {"page", page}, {"owner", owner}, {"node", view.node},
                    {"tab", tabs_by_page.contains(page) ? tabs_by_page.at(page) : 0},
                    {"surface", view.surface}, {"output", view.output}, {"outputKind", output_kind},
                    {"category", role}, {"automatic", automatic || popup || view.overlay_parent != 0},
                    {"visible", view.visible}, {"bound", view.output != 0},
                    {"drawable", drawable}, {"opacity", view.opacity},
                    {"interactive", view.interactive}, {"topmost", view.topmost},
                    {"overlayParent", view.overlay_parent},
                    {"canFocus", drawable && view.interactive && output_kind == "desktop.overlay" && (user_placement || browser_placement)},
                    {"canTransform", user_placement || browser_placement}, {"canHide", user_placement},
                    {"canClose", primary && !automatic &&
                        (role == "browser" || role == "settings" || role == "independent")},
                    {"canUnpin", browser_placement},
                    {"canSetOpacity", page && !popup &&
                        (role == "plugin" || role == "browser" || (role == "independent" && !output_kind.empty()))},
                    {"canSetTopmost", user_placement},
                    {"canSetInteractive", user_placement},
                    {"transform", node != scene.nodes.end() ? json(node->local_transform.matrix) : json()}});
            }
            std::sort(views.begin(), views.end(), [](const json& a, const json& b) {
                return a.at("id").get<ovl_id>() < b.at("id").get<ovl_id>();
            });

            for (const auto& plugin : native_plugins) {
                json owned = json::array();
                for (const auto& page : pages)
                    if (page.at("owner") == plugin.id && page.at("category") != "browser") owned.push_back(page.at("id"));
                json owned_views = json::array();
                for (const auto& view : views)
                    if (view.at("owner") == plugin.id && view.at("category") != "browser") owned_views.push_back(view.at("id"));
                runtimes.push_back({{"id", plugin.id}, {"kind", "native-plugin"}, {"state", "running"},
                    {"pages", std::move(owned)}, {"views", std::move(owned_views)}, {"registeredCommands", plugin.commands},
                    {"registeredInputs", plugin.inputs}, {"inputMethod", plugin.input_method},
                    {"settingsUrl", presentations.settings_url(plugin.id)},
                    {"stopCommand", control.plugins().policy(plugin.id).user_stop ? (cataloged.contains(plugin.id) ? "overlay.package.stop" : "overlay.plugin.stop") : ""}});
            }
            for (const auto& id : control.script_plugins().list()) {
                json owned = json::array();
                for (const auto& page : pages)
                    if (page.at("owner") == id && page.at("category") != "browser") owned.push_back(page.at("id"));
                json owned_views = json::array();
                for (const auto& view : views)
                    if (view.at("owner") == id && view.at("category") != "browser") owned_views.push_back(view.at("id"));
                const auto failure = control.script_plugins().failure(id);
                runtimes.push_back({{"id", id}, {"kind", "script-plugin"}, {"state", failure.empty() ? "running" : "failed"}, {"error", failure},
                    {"pages", std::move(owned)}, {"views", std::move(owned_views)},
                    {"settingsUrl", presentations.settings_url(id)},
                    {"stopCommand", control.script_plugins().policy(id).user_stop ? (cataloged.contains(id) ? "overlay.package.stop" : "overlay.script.stop") : ""}});
            }
            for (const auto& service : control.services().list()) {
                runtimes.push_back({{"id", service.id}, {"name", service.name}, {"kind", "local-process"},
                    {"state", service.running ? "running" : "stopped"}, {"ready", service.ready},
                    {"exitCode", service.exit_code}, {"pages", json::array()},
                    {"stopCommand", service.running ? "overlay.service.stop" : ""},
                    {"startCommand", service.restartable ? "overlay.service.restart" : ""}});
            }
            std::sort(runtimes.begin(), runtimes.end(), [](const json& a, const json& b) {
                return a.at("kind").get<std::string>() < b.at("kind").get<std::string>() ||
                    (a.at("kind") == b.at("kind") && a.at("id").dump() < b.at("id").dump());
            });
            return CommandResult{OVL_OK, json{{"generation", scene.generation},
                {"pages", std::move(pages)}, {"views", std::move(views)},
                {"runtimes", std::move(runtimes)}}.dump(), {}};
        }, 0);
    control.commands().register_command(
        {"overlay.runtime.view.transform", "Update a user-managed desktop View transform", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"matrix":{"type":"array","items":{"type":"number"},"minItems":16,"maxItems":16,"description":"Column-major 4\u00d74 local transform (16 numbers); translation is at indices 12, 13 and 14."},"view":{"type":"integer","description":"Live View ID returned by creation or runtime inventory.","minimum":0}},"required":["view","matrix"],"type":"object"})"},
        [&control, &presentations, &page_owners, &tab_pages, &page_views, &surface_pages, &view_pages](const std::string& args) {
            const auto value = json::parse(args);
            const ovl_id id = value.at("view").get<ovl_id>();
            const auto& matrix = value.at("matrix");
            if (!matrix.is_array() || matrix.size() != 16)
                return CommandResult{OVL_INVALID_ARGUMENT, {}, "matrix must have 16 numbers"};
            const auto scene = control.scene().snapshot();
            const auto view = std::find_if(scene.views.begin(), scene.views.end(),
                [id](const auto& item) { return item.id == id; });
            if (view == scene.views.end()) return CommandResult{OVL_NOT_FOUND, {}, "View no longer exists"};
            const auto node = std::find_if(scene.nodes.begin(), scene.nodes.end(),
                [id = view->node](const auto& item) { return item.id == id; });
            const auto output = std::find_if(scene.outputs.begin(), scene.outputs.end(),
                [id = view->output](const auto& item) { return item.id == id; });
            const auto direct = view_pages.find(view->id);
            const auto source = surface_pages.find(view->surface);
            const ovl_id page = direct != view_pages.end() ? direct->second :
                source != surface_pages.end() ? source->second : 0;
            const auto owner = page_owners.find(page);
            const bool tab = std::any_of(tab_pages.begin(), tab_pages.end(),
                [page](const auto& item) { return item.second == page; });
            if (!page || owner == page_owners.end() || tab ||
                presentations.describe(page).value("role", std::string{}) == "settings" ||
                presentations.background(page) || node == scene.nodes.end() ||
                !page_views.contains(page) || page_views.at(page) != view->id ||
                (output == scene.outputs.end() ?
                    view->output != 0 || owner->second.empty() : false) ||
                !control.plugins().policy(owner->second).user_transform || !control.script_plugins().policy(owner->second).user_transform)
                return CommandResult{OVL_UNSUPPORTED, {}, "View placement belongs to its owner"};
            Transform transform = node->local_transform;
            for (size_t index = 0; index < transform.matrix.size(); ++index) {
                if (!matrix.at(index).is_number())
                    return CommandResult{OVL_INVALID_ARGUMENT, {}, "matrix entries must be numbers"};
                const float number = matrix.at(index).get<float>();
                if (!std::isfinite(number))
                    return CommandResult{OVL_INVALID_ARGUMENT, {}, "matrix entries must be finite"};
                transform.matrix[index] = number;
            }
            if (!control.scene().update_node(node->id, transform, node->order, node->visible))
                return CommandResult{OVL_NOT_FOUND, {}, "View node no longer exists"};
            const auto width = static_cast<uint32_t>(std::max(1.0f,
                std::hypot(transform.matrix[0], transform.matrix[1], transform.matrix[2])));
            const auto height = static_cast<uint32_t>(std::max(1.0f,
                std::hypot(transform.matrix[4], transform.matrix[5], transform.matrix[6])));
            const auto resized = control.execute("overlay.page.resize",
                json{{"page", page}, {"width", width}, {"height", height}}.dump());
            if (resized.code != OVL_OK) return resized;
            const auto saved = control.execute("overlay.view.state.save", json{{"view", id}}.dump());
            if (saved.code != OVL_OK) return saved;
            return CommandResult{OVL_OK, json{{"generation", control.scene().generation()}}.dump(), {}};
        }, 0);
}
} // namespace overlay
