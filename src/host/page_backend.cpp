#include <overlay/page_backend.h>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <cstddef>
#include <nlohmann/json.hpp>
namespace overlay {
void PageBackend::bind() {
    control_plane.commands().register_command({"overlay.page.zoom.set", "Set Page zoom level (-10 to 10; factor = 1.2^level)", 0, {}, {}, {}, {},
        R"({"type":"object","required":["page","level"],"properties":{"page":{"type":"integer","minimum":1,"description":"Live Page ID returned by Page creation or runtime inventory."},"level":{"type":"number","minimum":-10,"maximum":10,"description":"CEF zoom level, from -10 to 10; zero is the default zoom."}},"additionalProperties":false})"},
        [this](const std::string& args) {
            const auto value = nlohmann::json::parse(args);
            const auto level = value.at("level").get<double>();
            if (!std::isfinite(level) || level < -10 || level > 10)
                return CommandResult{OVL_INVALID_ARGUMENT, {}, "zoom level must be between -10 and 10"};
            if (!cef.set_page_zoom(value.at("page").get<ovl_id>(), level))
                return CommandResult{OVL_NOT_FOUND, {}, "Page browser is unavailable"};
            const auto saved = control_plane.execute("overlay.view.state.save", nlohmann::json{{"page", value.at("page")}, {"zoomLevel", level}}.dump());
            if (saved.code != OVL_OK) return saved;
            return CommandResult{OVL_OK, "true", {}};
        }, 0);
    const auto page_navigation = [this](const std::string& arguments, int direction) {
        const auto value = nlohmann::json::parse(arguments);
        const auto page = value.at("page").get<ovl_id>();
        const auto owner = control_plane.current_caller();
        if (owner.empty() || !page_owners.contains(page) || page_owners.at(page) != owner)
            return CommandResult{OVL_NOT_FOUND, {}, "owned Page not found"};
        const bool ok = direction < 0 ? cef.go_back(page) : direction > 0 ? cef.go_forward(page) :
            cef.reload_page(page, value.value("ignoreCache", false));
        return ok ? CommandResult{OVL_OK, nlohmann::json{{"page", page}}.dump(), {}} :
            CommandResult{OVL_NOT_FOUND, {}, "Page browser is unavailable"};
    };
    control_plane.commands().register_command({"overlay.page.back", "Go back in a managed Page", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"page":{"type":"integer","description":"Live Page ID returned by Page creation or runtime inventory.","minimum":0}},"required":["page"],"type":"object"})"},
        [page_navigation](const std::string& arguments) { return page_navigation(arguments, -1); }, 0);
    control_plane.commands().register_command({"overlay.page.forward", "Go forward in a managed Page", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"page":{"type":"integer","description":"Live Page ID returned by Page creation or runtime inventory.","minimum":0}},"required":["page"],"type":"object"})"},
        [page_navigation](const std::string& arguments) { return page_navigation(arguments, 1); }, 0);
    control_plane.commands().register_command({"overlay.page.event", "Send an event to an owned Page", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"method":{"type":"string","description":"Page-defined method or event name; the target page owns the payload contract."},"page":{"type":"integer","description":"Live Page ID returned by Page creation or runtime inventory.","minimum":0},"payload":{"type":"object","description":"Arbitrary JSON value interpreted by the target page method; its contract belongs to that page."}},"required":["page","method"],"type":"object"})"},
        [this](const std::string& arguments) {
            const auto request = nlohmann::json::parse(arguments);
            const auto page = request.at("page").get<ovl_id>();
            const auto owner = control_plane.current_caller();
            if (owner.empty() || !page_owners.contains(page) || page_owners.at(page) != owner)
                return CommandResult{OVL_NOT_FOUND, {}, "owned Page not found"};
            const auto method = request.at("method").get<std::string>();
            if (method.empty()) return CommandResult{OVL_INVALID_ARGUMENT, {}, "event method is required"};
            const auto event = nlohmann::json{{"method", method}, {"payload", request.value("payload", nlohmann::json::object())}};
            if (!cef.send_host_event(page, event.dump()))
                return CommandResult{OVL_NOT_FOUND, {}, "Page is unavailable"};
            return CommandResult{OVL_OK, "true", {}};
        }, 0);
    control_plane.commands().register_command(
        {"overlay.page.devtools.show", "Open CEF DevTools for a managed Page", 0, {}, {}, {}, {},
            R"({"type":"object","properties":{"page":{"type":"integer","description":"Live Page ID returned by Page creation or runtime inventory.","minimum":0}},"additionalProperties":false,"required":["page"]})"},
        [this](const std::string& arguments) {
            const auto value = nlohmann::json::parse(arguments);
            std::string command_error;
            if (!cef.show_devtools(value.at("page").get<ovl_id>(), &command_error))
                return overlay::CommandResult{OVL_NOT_FOUND, {}, command_error};
            return overlay::CommandResult{OVL_OK, nlohmann::json{{"page", value.at("page")}, {"open", true},
                {"endpoint", "http://127.0.0.1:9222"}}.dump(), {}};
        }, 0);
    control_plane.commands().register_command(
        {"overlay.page.devtools.close", "Close CEF DevTools for a managed Page", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"page":{"type":"integer","description":"Live Page ID returned by Page creation or runtime inventory.","minimum":0}},"required":["page"],"type":"object"})"},
        [this](const std::string& arguments) {
            const auto value = nlohmann::json::parse(arguments);
            std::string command_error;
            if (!cef.close_devtools(value.at("page").get<ovl_id>(), &command_error))
                return overlay::CommandResult{OVL_NOT_FOUND, {}, command_error};
            return overlay::CommandResult{OVL_OK, nlohmann::json{{"page", value.at("page")}, {"open", false}}.dump(), {}};
        }, 0);
    control_plane.commands().register_command(
        {"overlay.page.status", "Query CEF browser and DevTools state for a Page", 0, {}, {}, {}, {},
            R"({"type":"object","properties":{"page":{"type":"integer","description":"Live Page ID returned by Page creation or runtime inventory.","minimum":0}},"additionalProperties":false,"required":["page"]})"},
        [this](const std::string& arguments) {
            const auto value = nlohmann::json::parse(arguments);
            overlay::CefRuntime::PageStatus status;
            std::string command_error;
            if (!cef.query_page(value.at("page").get<ovl_id>(), &status, &command_error))
                return overlay::CommandResult{OVL_NOT_FOUND, {}, command_error};
            return overlay::CommandResult{OVL_OK, nlohmann::json{
                {"page", status.page_id}, {"browserId", status.browser_id},
                {"browserCreated", status.browser_created}, {"loading", status.loading},
                {"devtools", status.devtools}, {"rendererCrashed", status.renderer_crashed},
                {"url", status.url}, {"zoomLevel", status.zoom_level}}.dump(), {}};
        }, 0);
    control_plane.commands().register_command(
        {"overlay.page.input.regions", "Query composed DOM input regions for a managed Page", 0, {}, {}, {}, {},
            R"({"type":"object","properties":{"page":{"type":"integer","description":"Live Page ID returned by Page creation or runtime inventory.","minimum":0}},"additionalProperties":false,"required":["page"]})"},
        [this](const std::string& arguments) {
            const auto value = nlohmann::json::parse(arguments);
            const ovl_id page = value.at("page").get<ovl_id>();
            std::lock_guard lock(dom_regions_mutex);
            const auto found = dom_regions.find(page);
            if (found == dom_regions.end()) return overlay::CommandResult{OVL_NOT_FOUND, {}, "DOM input regions are unavailable"};
            nlohmann::json regions = nlohmann::json::array();
            for (const DomRegion& region : compose_dom_regions(found->second)) {
                regions.push_back({{"x", region.x}, {"y", region.y}, {"width", region.width},
                                   {"height", region.height}, {"capture", region.capture}, {"order", region.order}});
            }
            return overlay::CommandResult{OVL_OK, nlohmann::json{{"page", page}, {"width", found->second.width},
                {"height", found->second.height}, {"regions", std::move(regions)}}.dump(), {}};
        }, 0);
    auto page_creator =
        [this](const ovl_page_create_request* request,
                                                        ovl_page_create_response* response, const std::string& owner) {
            if (!request || !response || !request->url.data || request->url.size == 0 || request->width == 0 ||
                request->height == 0 || !std::isfinite(request->x) || !std::isfinite(request->y) ||
                !std::isfinite(request->z) || !std::isfinite(request->scale_x) ||
                !std::isfinite(request->scale_y) || !std::isfinite(request->opacity) ||
                request->opacity < 0.0f || request->opacity > 1.0f) {
                return ovl_result{OVL_INVALID_ARGUMENT, {"invalid page parameters", 23}};
            }
            const std::string page_url(request->url.data, request->url.size);
            const std::string plugin_origin = "ovl-plugin://" + owner + "/";
            const auto script_root = control_plane.script_plugins().package_root(owner);
            const bool script_page = !script_root.empty() && page_url.starts_with(plugin_origin);
            if (script_page && !cef.register_plugin_resources(owner, script_root))
                return ovl_result{OVL_INVALID_ARGUMENT, {"invalid plugin resource origin", 30}};
            const bool background = request->size >= offsetof(ovl_page_create_request, flags) + sizeof(request->flags) &&
                (request->flags & OVL_PAGE_BACKGROUND) != 0;
            const bool topmost = request->size >= offsetof(ovl_page_create_request, flags) + sizeof(request->flags) &&
                (request->flags & OVL_PAGE_TOPMOST) != 0;
            const ovl_id parent = request->parent_node ? request->parent_node : camera_node;
            const ovl_id node = background ? 0 : control_plane.scene().create_node(parent, "page");
            const ovl_id surface = control_plane.scene().create_surface("cef", request->width, request->height);
            if ((!background && !node) || !surface) {
                if (node) control_plane.scene().destroy(node);
                if (surface) control_plane.scene().destroy(surface);
                return ovl_result{OVL_INTERNAL_ERROR, {"scene allocation failed", 23}};
            }
            ovl_id view = 0;
            if (!background) {
            overlay::Transform transform = overlay::Transform::identity();
            transform.matrix[0] = request->scale_x > 0.0f ? request->scale_x : static_cast<float>(request->width);
            transform.matrix[5] = request->scale_y > 0.0f ? request->scale_y : static_cast<float>(request->height);
            transform.matrix[12] = request->x;
            transform.matrix[13] = request->y;
            transform.matrix[14] = request->z;
            if (!control_plane.scene().update_node(node, transform, 0, true)) {
                control_plane.scene().destroy(node);
                control_plane.scene().destroy(surface);
                return ovl_result{OVL_INTERNAL_ERROR, {"node initialization failed", 25}};
            }
            view = control_plane.scene().create_view(node, surface);
            if (!view || !control_plane.scene().update_view(view, request->opacity, true, true, topmost)) {
                control_plane.scene().destroy(node);
                control_plane.scene().destroy(surface);
                return ovl_result{OVL_INTERNAL_ERROR, {"view allocation failed", 22}};
            }
            // Native plugin pages retain the historical desktop default. Script
            // pages are unplaced until their owner explicitly attaches them;
            // this keeps a manager page from briefly becoming a desktop overlay
            // while it is being attached to its native window.
            if (control_plane.plugins().is_plugin_caller(owner) &&
                !control_plane.scene().bind_view_output(view, desktop_output_id)) {
                if (view) control_plane.scene().destroy(view);
                if (node) control_plane.scene().destroy(node);
                control_plane.scene().destroy(surface);
                return ovl_result{OVL_INTERNAL_ERROR, {"IME view binding failed", 23}};
            }
            }
            std::string url(request->url.data, request->url.size);
            const bool expose_host_api = (control_plane.plugins().is_plugin_caller(owner) || script_page) && url.starts_with(plugin_origin);
            const auto page_host_api_policy = [expose_host_api, plugin_origin](const std::string& candidate) {
                return expose_host_api && candidate.starts_with(plugin_origin);
            };
            int64_t browser_id = 0;
            std::string page_error;
            const bool created = cef.create_page(
                url, request->width, request->height,
                [this](const overlay::CefAcceleratedFrame& frame) {
                    ovl_id target_surface{};
                    // Keep the lookup and import together: Page destruction
                    // removes the mapping and releases the GPU surface under
                    // this same lock, so a late CEF frame cannot recreate it.
                    std::lock_guard lock(dom_regions_mutex);
                    if (frame.element_type == 0) {
                        const auto found = page_surfaces.find(static_cast<ovl_id>(frame.browser_id));
                        if (found != page_surfaces.end()) target_surface = found->second;
                    } else {
                        const auto found = popup_surfaces.find(static_cast<ovl_id>(frame.browser_id));
                        if (found != popup_surfaces.end()) target_surface = found->second.surface;
                    }
                    if (!target_surface || frame.width == 0 || frame.height == 0) return false;
                    std::string frame_error;
                    if (!renderer.copy_cef_shared_texture(target_surface, frame.shared_texture_handle,
                                                          frame.width, frame.height, &frame_error, frame.dirty_rects)) {
                        std::cerr << "CEF surface import failed (page " << frame.browser_id << ", element " << frame.element_type << "): " << frame_error << "\n";
                        return false;
                    }
                    return control_plane.scene().update_surface(target_surface, frame.width, frame.height, frame.sequence);
                },
                [this](int64_t page, const std::string& payload) {
                    try {
                        const auto value = nlohmann::json::parse(payload);
                        DomSnapshot::Frame frame;
                        frame.id = value.value("frameId", std::string{});
                        if (value.value("detached", false)) {
                            if (!frame.id.empty()) {
                                std::lock_guard lock(dom_regions_mutex);
                                if (const auto snapshot = dom_regions.find(static_cast<ovl_id>(page));
                                    snapshot != dom_regions.end()) {
                                    snapshot->second.frames.erase(frame.id);
                                }
                            }
                            return;
                        }
                        frame.parent = value.value("parentFrameId", std::string{});
                        frame.embed_x = value.value("embedX", 0.0f);
                        frame.embed_y = value.value("embedY", 0.0f);
                        if (frame.id.empty()) return;
                        for (const auto& region : value.value("regions", nlohmann::json::array())) {
                            const std::string mode = region.value("mode", "inherit");
                            const bool input_declared = region.value("inputDeclared", mode != "inherit");
                            const std::string window_action = region.value("windowAction", region.value("window", std::string{}));
                            if (!input_declared && window_action.empty()) continue;
                            frame.regions.push_back(DomRegion{
                                region.value("x", 0.0f), region.value("y", 0.0f),
                                region.value("w", 0.0f), region.value("h", 0.0f),
                                mode == "capture", input_declared, region.value("order", 0), window_action});
                        }
                        std::lock_guard lock(dom_regions_mutex);
                        DomSnapshot& snapshot = dom_regions[static_cast<ovl_id>(page)];
                        if (const auto previous = snapshot.frames.find(frame.id); previous != snapshot.frames.end())
                            frame.sequence = previous->second.sequence;
                        else
                            frame.sequence = snapshot.next_sequence++;
                        if (value.value("mainFrame", false)) {
                            snapshot.width = value.value("width", 0.0f);
                            snapshot.height = value.value("height", 0.0f);
                        }
                        snapshot.frames[frame.id] = std::move(frame);
                    } catch (const std::exception& exception) {
                        std::cerr << "invalid DOM input region snapshot: " << exception.what() << "\n";
                    }
                }, [this](int64_t page, bool focused) {
                    input_coordinator.set_page_text_focus(static_cast<ovl_id>(page), focused);
                }, [this](int64_t page, int x, int y, int width, int height) {
                    std::lock_guard lock(ime_ranges_mutex);
                    ime_ranges[static_cast<ovl_id>(page)] = RECT{x, y, x + width, y + height};
                }, [this](int64_t raw_page, bool show, int x, int y, uint32_t width, uint32_t height) {
                    const ovl_id page = static_cast<ovl_id>(raw_page);
                    std::lock_guard lock(dom_regions_mutex);
                    const auto focused = input_coordinator.active_target();
                    const auto owner_view = focused && focused->page == page ? focused->view :
                        (page_views.contains(page) ? page_views.at(page) : 0);
                    const auto size = page_sizes.find(page);
                    if (size == page_sizes.end()) return;
                    overlay::update_popup_surface(control_plane.scene(), popup_surfaces[page], view_pages,
                        page, owner_view, size->second.first, size->second.second, show, x, y, width, height);
                }, &browser_id, &page_error,
                expose_host_api,
                [this, owner](int64_t page, const std::string& command, const std::string& arguments) {
                    return plugin_pages.host_call(static_cast<ovl_id>(page), owner, command, arguments);
                },
                 page_host_api_policy);
            if (!created) {
                if (view) control_plane.scene().destroy(view);
                if (node) control_plane.scene().destroy(node);
                control_plane.scene().destroy(surface);
                return ovl_result{OVL_INTERNAL_ERROR, {"CEF page creation failed", 25}};
            }
            response->page = static_cast<ovl_id>(browser_id);
            response->surface = surface;
            response->node = node;
            response->view = view;
            if (response->size >= offsetof(ovl_page_create_response, output) + sizeof(response->output))
                response->output = background ? 0 : (owner.empty() ? 0 : desktop_output_id);
            {
                std::lock_guard lock(dom_regions_mutex);
                if (view) page_views[response->page] = view;
                if (node) page_nodes[response->page] = node;
                page_surfaces[response->page] = surface;
                surface_pages[surface] = response->page;
                page_owners[response->page] = owner;
                page_sizes[response->page] = {request->width, request->height};
                if (view) view_pages[view] = response->page;
            }
            plugin_pages.created(response->page, background, topmost);
            return ovl_result{OVL_OK, {nullptr, 0}};
        };
    auto page_destroyer =
        [this](const ovl_page_destroy_request* request) {
            if (!request) return ovl_result{OVL_INVALID_ARGUMENT, {"invalid page destroy request", 28}};
            std::string error;
            overlay::CefRuntime::PageStatus existing;
            if (cef.query_page(static_cast<int64_t>(request->page), &existing) &&
                !cef.close_page(static_cast<int64_t>(request->page), &error)) {
                return ovl_result{OVL_NOT_FOUND, {"CEF page close failed", 21}};
            }
            input_coordinator.remove_page(request->page);
            const auto live_view = page_views.find(request->page);
            const auto live_node = page_nodes.find(request->page);
            if (live_view != page_views.end()) {
                control_plane.scene().destroy(live_view->second);
                view_pages.erase(live_view->second);
            }
            if (live_node != page_nodes.end()) control_plane.scene().destroy(live_node->second);
            plugin_pages.removed(request->page);
            control_plane.scene().destroy(request->surface);
            {
                std::lock_guard lock(dom_regions_mutex);
                const auto popup = popup_surfaces.find(request->page);
                if (popup != popup_surfaces.end()) {
                    control_plane.scene().destroy(popup->second.view);
                    control_plane.scene().destroy(popup->second.node);
                    control_plane.scene().destroy(popup->second.surface);
                    renderer.release_surface(popup->second.surface);
                    view_pages.erase(popup->second.view);
                    popup_surfaces.erase(popup);
                }
                page_views.erase(request->page);
                page_owners.erase(request->page);
                page_nodes.erase(request->page);
                page_surfaces.erase(request->page);
                surface_pages.erase(request->surface);
                renderer.release_surface(request->surface);
                page_sizes.erase(request->page);
                view_pages.erase(request->view);
                dom_regions.erase(request->page);
            }
            {
                std::lock_guard lock(ime_ranges_mutex);
                ime_ranges.erase(request->page);
            }
            return ovl_result{OVL_OK, {nullptr, 0}};
        };
    auto page_resizer =
        [this](const ovl_page_resize_request* request) {
            if (!request || request->width == 0 || request->height == 0) {
                return ovl_result{OVL_INVALID_ARGUMENT, {"invalid page resize request", 27}};
            }
            uint32_t width = request->width, height = request->height;
            // A desktop overlay is the authoritative renderer for a Page. The
            // manager or another native consumer may request a different
            // viewport, but changing that consumer must never stretch a Page
            // that is currently pinned into the overlay.
            ovl_id surface{};
            ovl_id primary_view{};
            {
                std::lock_guard lock(dom_regions_mutex);
                const auto found = page_surfaces.find(request->page);
                if (found == page_surfaces.end()) return ovl_result{OVL_NOT_FOUND, {"page not found", 14}};
                surface = found->second;
                if (const auto view = page_views.find(request->page); view != page_views.end()) primary_view = view->second;
            }
            const auto scene = control_plane.scene().snapshot();
            const overlay::View* overlay_view = nullptr;
            for (const auto& view : scene.views) {
                // Auxiliary children use normalized local transforms; their
                // owner supplies an explicit viewport in pixels.
                if (view.surface != surface || !view.output || view.overlay_parent) continue;
                const auto output = std::find_if(scene.outputs.begin(), scene.outputs.end(),
                    [id = view.output](const auto& item) { return item.id == id && item.kind == "desktop.overlay"; });
                if (output == scene.outputs.end()) continue;
                if (view.id == primary_view) { overlay_view = &view; break; }
                if (!overlay_view) overlay_view = &view;
            }
            if (overlay_view) {
                const auto node = std::find_if(scene.nodes.begin(), scene.nodes.end(),
                    [id = overlay_view->node](const auto& item) { return item.id == id; });
                if (node != scene.nodes.end()) {
                    const float overlay_width = std::hypot(node->local_transform.matrix[0], node->local_transform.matrix[1], node->local_transform.matrix[2]);
                    const float overlay_height = std::hypot(node->local_transform.matrix[4], node->local_transform.matrix[5], node->local_transform.matrix[6]);
                    if (std::isfinite(overlay_width) && std::isfinite(overlay_height) && overlay_width >= 1.0f && overlay_height >= 1.0f) {
                        width = static_cast<uint32_t>(std::lround(overlay_width));
                        height = static_cast<uint32_t>(std::lround(overlay_height));
                    }
                }
            }
            {
                std::lock_guard lock(dom_regions_mutex);
                const auto current = page_sizes.find(request->page);
                if (current != page_sizes.end() && current->second == std::pair{width, height})
                    return ovl_result{OVL_OK, {nullptr, 0}};
            }
            if (!cef.resize_page(static_cast<int64_t>(request->page), width, height)) {
                return ovl_result{OVL_NOT_FOUND, {"CEF page not found", 18}};
            }
            control_plane.scene().update_surface(surface, width, height, 0);
            std::lock_guard lock(dom_regions_mutex);
            page_sizes[request->page] = {width, height};
            if (const auto popup = popup_surfaces.find(request->page); popup != popup_surfaces.end()) {
                control_plane.scene().update_view(popup->second.view, 1.0f, true, false);
            }
            return ovl_result{OVL_OK, {nullptr, 0}};
        };
    auto page_navigator =
        [this](const ovl_page_navigate_request* request) {
            if (!request || !request->url.data || request->url.size == 0) {
                return ovl_result{OVL_INVALID_ARGUMENT, {"invalid page navigation request", 32}};
            }
            {
                std::lock_guard lock(dom_regions_mutex);
                if (!page_surfaces.contains(request->page)) return ovl_result{OVL_NOT_FOUND, {"page not found", 14}};
            }
            const std::string url(request->url.data, request->url.size);
            return cef.navigate_page(static_cast<int64_t>(request->page), url)
                ? ovl_result{OVL_OK, {nullptr, 0}}
                : ovl_result{OVL_NOT_FOUND, {"CEF page not found", 18}};
        };
    control_plane.set_page_backend(page_creator, page_destroyer, page_resizer, page_navigator);
    control_plane.plugins().set_page_creator(page_creator);
    control_plane.plugins().set_page_destroyer(page_destroyer);
    control_plane.plugins().set_page_resizer(page_resizer);
    control_plane.plugins().set_page_navigator(page_navigator);
    control_plane.plugins().set_resource_registrar([this](const std::string& id, const std::filesystem::path& root) {
        if (!cef.register_plugin_resources(id, root)) std::cerr << "plugin resource origin registration failed: " << id << "\n";
    });
}
}
