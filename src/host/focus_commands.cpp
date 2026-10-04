#include <overlay/focus_commands.h>

#include <algorithm>
#include <cmath>
#include <tuple>
#include <limits>
#include <nlohmann/json.hpp>

namespace overlay {

using json = nlohmann::json;

void register_focus_commands(ControlPlane& control, InputCoordinator& input,
                             const std::unordered_map<uint64_t, ovl_id>& tab_pages) {
    const auto inventory = [&control]() -> json {
        const auto response = control.execute("overlay.runtime.inventory", "{}");
        return response.code == OVL_OK ? json::parse(response.json) : json{{"views", json::array()}};
    };
    const auto target = [inventory](ovl_id view_id) -> json {
        const auto state = inventory();
        for (const auto& view : state.at("views"))
            if (view.at("id").get<ovl_id>() == view_id) return view;
        return {};
    };
    const auto set_focus = [&input, &control, target, &tab_pages](ovl_id view_id) -> CommandResult {
        if (!input.desktop_enabled()) return {OVL_BUSY, {}, "desktop Overlay is disabled"};
        json view = target(view_id);
        if (view.is_null() || view.empty()) return {OVL_NOT_FOUND, {}, "View not found"};
        if (!view.value("canFocus", false)) {
            const auto tab = view.value("tab", uint64_t{0});
            if (view.value("category", "") == "browser" && tab) {
                const auto shown = control.execute("overlay.tab.pin", json{{"tab", tab}, {"pinned", true}}.dump());
                if (shown.code != OVL_OK) return shown;
                view = target(view_id);
            } else if (view.value("canHide", false)) {
                const auto shown = control.execute("overlay.view.update", json{{"view", view_id}, {"visible", true}}.dump());
                if (shown.code != OVL_OK) return shown;
                view = target(view_id);
            }
        }
        if (!view.value("canFocus", false) || !view.value("output", ovl_id{0}))
            return {OVL_UNSUPPORTED, {}, "View cannot receive user focus"};
        input.activate_overlay({view.at("output").get<ovl_id>(), view_id,
                                view.at("page").get<ovl_id>(), InputDomain::DesktopOverlay});
        return {OVL_OK, json{{"view", view_id}, {"page", view.at("page")},
                             {"output", view.at("output")}}.dump(), {}};
    };
    control.commands().register_command({"overlay.focus.get", "Get the current focused View", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [&input, target](const std::string&) {
            const auto snapshot = input.input_focus();
            if (!snapshot.active) return CommandResult{OVL_OK, "null", {}};
            const auto& active = *snapshot.active;
            json result{{"view", active.view}, {"page", active.page}, {"output", active.output},
                        {"domain", active.domain == InputDomain::DesktopOverlay ? "overlay" : "native"},
                        {"generation", snapshot.generation}};
            const auto details = target(active.view);
            if (active.domain == InputDomain::DesktopOverlay &&
                (!details.is_object() || details.empty() || !details.value("drawable", false) ||
                 !details.value("interactive", false) || details.value("overlayParent", ovl_id{0}))) {
                input.clear_overlay();
                return CommandResult{OVL_OK, "null", {}};
            }
            if (details.is_object() && !details.empty()) {
                result["owner"] = details.value("owner", "");
                result["node"] = details.value("node", ovl_id{0});
                result["tab"] = details.value("tab", uint64_t{0});
                result["category"] = details.value("category", "");
                result["canFocus"] = details.value("canFocus", false);
                result["canTransform"] = details.value("canTransform", false);
                result["canHide"] = details.value("canHide", false);
                result["canClose"] = details.value("canClose", false);
            }
            return CommandResult{OVL_OK, result.dump(), {}};
        }, 0);
    control.commands().register_command({"overlay.focus.set", "Focus a user-adjustable View", 0, {}, {}, {}, {},
        R"({"type":"object","required":["view"],"properties":{"view":{"type":"integer","minimum":1,"description":"Live View ID returned by creation or runtime inventory."}},"additionalProperties":false})"},
        [set_focus](const std::string& args) {
            return set_focus(json::parse(args).at("view").get<ovl_id>());
        }, 0);
    control.commands().register_command({"overlay.input.focus", "Set focus for a user-adjustable View (legacy alias)", 0, {}, {}, {}, {},
        R"({"type":"object","required":["view"],"properties":{"view":{"type":"integer","minimum":1,"description":"Live View ID returned by creation or runtime inventory."}},"additionalProperties":false})"},
        [set_focus](const std::string& args) {
            return set_focus(json::parse(args).at("view").get<ovl_id>());
        }, 0);
    control.commands().register_command({"overlay.focus.clear", "Clear desktop Overlay focus", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [&input](const std::string&) {
            input.clear_overlay();
            return CommandResult{OVL_OK, "null", {}};
        }, 0);
    control.commands().register_command({"overlay.focus.cycle", "Cycle user-adjustable focused Views", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"direction":{"type":"integer","enum":[-1,1],"description":"Cycle direction: 1 moves forward, -1 moves backward; defaults to 1."},"order":{"type":"array","items":{"anyOf":[{"type":"integer","minimum":1},{"type":"object","properties":{"tab":{"type":"integer","minimum":0,"description":"Browser tab ID in the current profile."},"owner":{"type":"string","description":"Exact owning plugin ID to match."},"url":{"type":"string","description":"Exact page URL to match."}},"additionalProperties":false,"anyOf":[{"required":["tab"]},{"required":["owner"]},{"required":["url"]}]}]},"description":"Preferred focus order using View IDs or exact tab/owner/url selectors; only matching focusable Views participate."}},"type":"object"})"},
        [&input, &control, inventory, set_focus](const std::string& args) {
            const auto request = json::parse(args);
            const int direction = request.value("direction", 1);
            if (direction != 1 && direction != -1) return CommandResult{OVL_INVALID_ARGUMENT, {}, "direction must be 1 or -1"};
            const auto state = inventory();
            struct Candidate {
                ovl_id id;
                json view;
                std::string url;
                std::tuple<int, uint32_t, uint32_t, std::string, std::string, ovl_id> order;
            };
            std::vector<Candidate> candidates;
            for (const auto& view : state.at("views")) {
                if (!view.value("canFocus", false) && !view.value("canHide", false) && !view.value("tab", uint64_t{0})) continue;
                const auto tab_id = view.value("tab", uint64_t{0});
                const auto tab = tab_id ? control.workspaces().tab(tab_id) : std::nullopt;
                const auto workspace = tab ? control.workspaces().workspace(tab->workspace) : std::nullopt;
                std::string url;
                for (const auto& page : state.at("pages"))
                    if (page.value("id", ovl_id{0}) == view.value("page", ovl_id{0})) {
                        url = page.value("url", "");
                        break;
                    }
                const auto id = view.at("id").get<ovl_id>();
                candidates.push_back({id, view, url,
                    {tab ? 0 : 1, workspace ? workspace->order : std::numeric_limits<uint32_t>::max(),
                     tab ? tab->order : std::numeric_limits<uint32_t>::max(),
                     view.value("owner", ""), url, id}});
            }
            std::sort(candidates.begin(), candidates.end(), [](const auto& left, const auto& right) {
                return left.order < right.order;
            });
            std::vector<ovl_id> ids;
            for (const auto& candidate : candidates) ids.push_back(candidate.id);
            if (request.contains("order")) {
                if (!request.at("order").is_array()) return CommandResult{OVL_INVALID_ARGUMENT, {}, "order must be an array"};
                std::vector<ovl_id> ordered;
                for (const auto& selector : request.at("order")) {
                    if (!selector.is_number_unsigned() && !selector.is_object())
                        return CommandResult{OVL_INVALID_ARGUMENT, {}, "order entries must be View IDs or target selectors"};
                    if (selector.is_object() && !selector.contains("tab") && !selector.contains("owner") &&
                        !selector.contains("url"))
                        return CommandResult{OVL_INVALID_ARGUMENT, {}, "target selector needs tab, owner or url"};
                    for (const auto& candidate : candidates) {
                        const bool matches = selector.is_number_unsigned() ?
                            candidate.id == selector.get<ovl_id>() :
                            (!selector.contains("tab") || candidate.view.value("tab", uint64_t{0}) ==
                                selector.at("tab").get<uint64_t>()) &&
                            (!selector.contains("owner") || candidate.view.value("owner", "") ==
                                selector.at("owner").get<std::string>()) &&
                            (!selector.contains("url") || candidate.url == selector.at("url").get<std::string>());
                        if (matches && std::find(ordered.begin(), ordered.end(), candidate.id) == ordered.end())
                            ordered.push_back(candidate.id);
                    }
                }
                ids = std::move(ordered);
            }
            if (ids.empty()) return CommandResult{OVL_NOT_FOUND, "null", "no focusable View"};
            const auto current = input.active_target();
            auto it = current ? std::find(ids.begin(), ids.end(), current->view) : ids.end();
            const auto index = it == ids.end() ? (direction > 0 ? 0u : ids.size() - 1) :
                (static_cast<size_t>(it - ids.begin()) + ids.size() + direction) % ids.size();
            return set_focus(ids[index]);
        }, 0);

}

} // namespace overlay
