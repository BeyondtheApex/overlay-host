#include <overlay/plugin_pages.h>
#include <overlay/plugin_resources.h>
#include <algorithm>
#include <charconv>
#include <cmath>
#include <stdexcept>
#include <chrono>
#include <thread>
#include <unordered_set>

namespace overlay {
using json = nlohmann::json;
namespace {
uint32_t cef_flags(uint32_t modifiers) {
    return ((modifiers & InputModifierShift) ? 1u << 1 : 0) |
        ((modifiers & InputModifierControl) ? 1u << 2 : 0) |
        ((modifiers & InputModifierAlt) ? 1u << 3 : 0) |
        ((modifiers & InputModifierMeta) ? 1u << 7 : 0);
}
}
PluginPages::PluginPages(ControlPlane& cp, CefRuntime& runtime, InputCoordinator& input,
    ovl_id desktop, ovl_id camera, std::mutex& mutex, IdMap& views, IdMap& nodes,
    IdMap& surfaces, IdMap& reverse, Sizes& sizes, std::unordered_map<ovl_id, std::string>& owners,
    std::unordered_map<uint64_t, ovl_id>& tabs, std::mutex& ranges_mutex,
    std::unordered_map<ovl_id, RECT>& ranges, ClipboardHistory& history)
    : control_plane(cp), cef(runtime), input_coordinator(input), clipboard(history),
      desktop_output_id(desktop),
      camera_node(camera), dom_regions_mutex(mutex), page_views(views), page_nodes(nodes),
      page_surfaces(surfaces), view_pages(reverse), page_sizes(sizes), page_owners(owners),
      tab_pages(tabs), ime_ranges_mutex(ranges_mutex), ime_ranges(ranges) {}

void PluginPages::created(ovl_id page, bool background, bool topmost) {
    states[page] = {background, background ? "auto" : "shown", !background, false, {}, false, 0};
    states[page].topmost = topmost;
}
void PluginPages::removed(ovl_id page) {
    states.erase(page);
    if (control_plane.plugins().active_input_method_page() == page)
        control_plane.hotkeys().set_input_provider({}, {});
    for (auto& [owner, config] : settings) {
        (void)owner;
        if (config.page != page) continue;
        const ovl_id window = config.window;
        config.page = 0;
        config.window = 0;
        if (window) control_plane.execute("overlay.window.close", json{{"window", window}}.dump());
    }
}
void PluginPages::clipboard_changed() {
    const auto event = json{{"method", "clipboard.changed"}}.dump();
    for (const auto page : control_plane.plugins().input_method_pages())
        cef.send_host_event(page, event);
}
bool PluginPages::background(ovl_id page) const {
    const auto it = states.find(page);
    return it != states.end() && it->second.background;
}

nlohmann::json PluginPages::describe(ovl_id page) const {
    json result = json::object();
    if (const auto found = states.find(page); found != states.end()) {
        const auto& state = found->second;
        result = {{"background", state.background}, {"policy", state.policy},
                  {"requested", state.requested}, {"ready", state.ready},
                  {"opacity", state.opacity}, {"topmost", state.topmost}, {"error", state.error}};
    }
    for (const auto& [owner, config] : settings) {
        (void)owner;
        if (config.page == page) { result["role"] = "settings"; result["window"] = config.window; }
    }
    return result;
}

std::string PluginPages::settings_url(const std::string& owner) const {
    const auto found = settings.find(owner);
    return found == settings.end() ? std::string{} : found->second.url;
}

void PluginPages::present(ovl_id page, bool requested) {
    auto found = states.find(page);
    if (found == states.end()) return;
    auto& state = found->second;
    state.requested = requested;
    const auto target = input_coordinator.keyboard_target();
    const bool visible = state.policy != "hidden" && requested && target && target->domain == InputDomain::DesktopOverlay &&
        input_coordinator.text_focused(target->page);
    if (!state.background) return;
    std::lock_guard lock(dom_regions_mutex);
    if (!visible) {
        if (const auto view = page_views.find(page); view != page_views.end()) {
            control_plane.scene().destroy(view->second);
            view_pages.erase(view->second);
            page_views.erase(view);
        }
        if (const auto node = page_nodes.find(page); node != page_nodes.end()) {
            control_plane.scene().destroy(node->second);
            page_nodes.erase(node);
        }
        return;
    }
    if (!page_surfaces.contains(page)) return;
    if (!page_views.contains(page)) {
        const ovl_id node = control_plane.scene().create_node(camera_node, "plugin-presentation");
        const ovl_id view = control_plane.scene().create_view(node, page_surfaces.at(page));
        if (!node || !view) { if (node) control_plane.scene().destroy(node); throw std::runtime_error("cannot create plugin presentation"); }
        page_nodes[page] = node;
        page_views[page] = view;
        view_pages[view] = page;
        control_plane.scene().bind_view_output(view, target->output);
        control_plane.scene().update_view(view, state.opacity, true, true, state.topmost);
    }
}

std::string PluginPages::host_call(ovl_id page, const std::string& owner,
    const std::string& command, const std::string& arguments) {
    if (command == "overlay.page.complete") {
        const auto payload = json::parse(arguments);
        const auto id = payload.at("requestId").get<uint64_t>();
        std::lock_guard lock(page_requests_mutex);
        const auto found = page_requests.find(id);
        if (found == page_requests.end() || found->second.page != page || found->second.done)
            throw std::runtime_error("Page request is no longer active");
        found->second.result = payload.value("result", json());
        found->second.error = payload.value("error", std::string{});
        found->second.done = true;
        return "true";
    }
    const auto result = control_plane.invoke_on_main([=, this] {
        if (!page_owners.contains(page) || page_owners.at(page) != owner)
            return CommandResult{OVL_NOT_FOUND, {}, "page is no longer available"};
        try {
            if (!control_plane.plugins().is_plugin_caller(owner) && control_plane.script_plugins().package_root(owner).empty())
                throw std::runtime_error("plugin is not running");
            if (command.starts_with("ime.") || command.starts_with("clipboard."))
                return CommandResult{OVL_OK, ime_call(page, command, json::parse(arguments)), {}};
            return control_plane.execute_on_main(command, arguments, {}, owner);
        } catch (const std::exception& error) { return CommandResult{OVL_INVALID_ARGUMENT, {}, error.what()}; }
    });
    if (result.code != OVL_OK) throw std::runtime_error(result.error);
    return result.json;
}

std::string PluginPages::ime_call(ovl_id page, const std::string& command, const json& value) {
    if (command == "clipboard.read") return clipboard.list().dump();
    if (command == "clipboard.paste" || command == "clipboard.delete") {
        const auto id = value.at("id").get<std::string>();
        int64_t number{};
        const auto [end, code] = std::from_chars(id.data(), id.data() + id.size(), number);
        if (code != std::errc{} || end != id.data() + id.size()) return "false";
        return (command == "clipboard.paste" ? clipboard.restore(number) : clipboard.remove(number)) ? "true" : "false";
    }
    const auto owner = page_owners.at(page);
    if (!control_plane.plugins().is_input_method_page(page)) throw std::runtime_error("command is unavailable for this page");
    if (command == "ime.identity") return json(owner).dump();
    auto& state = states.at(page);
    if (command == "ime.loaded") {
        state.ready = true; state.error.clear();
        control_plane.plugins().set_input_method_page_ready(page, true);
        if (control_plane.plugins().active_input_method_page() == page)
            control_plane.hotkeys().set_input_provider(owner, state.schema);
        return "true";
    }
    if (command == "ime.error") {
        state.ready = false; state.error = value.value("error", std::string("Input method failed"));
        control_plane.plugins().set_input_method_page_ready(page, false);
        if (control_plane.plugins().active_input_method_page() == 0)
            control_plane.hotkeys().set_input_provider({}, {});
        present(page, false); return "true";
    }
    if (command == "ime.state") { state.ascii = value.value("asciiMode", false); return "true"; }
    if (command == "ime.schema") {
        state.schema = value.at("schema").get<std::string>();
        if (control_plane.plugins().active_input_method_page() == page)
            control_plane.hotkeys().set_input_provider(owner, state.schema);
        return "true";
    }
    if (command == "ime.hotkey.default.register" || command == "ime.hotkey.default.remove") {
        const auto result = control_plane.execute_on_main(command == "ime.hotkey.default.register" ?
            "overlay.hotkey.default.register" : "overlay.hotkey.default.remove", value.dump(), {}, owner);
        if (result.code != OVL_OK) throw std::runtime_error(result.error);
        return result.json;
    }
    if (command == "ime.hotkey.get" || command == "ime.hotkey.put" || command == "ime.hotkey.remove") {
        const auto id = value.at("id").get<std::string>();
        if (!id.starts_with(owner + ".")) throw std::runtime_error("shortcut does not belong to this input method");
        const auto suffix = command.substr(std::string("ime.hotkey.").size());
        const auto result = control_plane.execute_on_main("overlay.hotkey." + suffix, value.dump(), {}, owner);
        if (result.code != OVL_OK) throw std::runtime_error(result.error);
        return result.json;
    }
    if (command == "ime.settings.open" || command == "ime.options.open") {
        const auto result = open_settings(owner);
        if (result.code != OVL_OK) throw std::runtime_error(result.error);
        return result.json;
    }
    if (command == "ime.hide" || command == "ime.container.release") { present(page, false); return "{}"; }
    if (command == "ime.container.setup") {
        const auto width = value.value("width", 720u), height = value.value("height", 420u);
        if (!width || !height || width > 8192 || height > 8192) throw std::runtime_error("invalid input view size");
        if (page_sizes.at(page) != std::pair{width, height}) {
            cef.resize_page(page, width, height);
            page_sizes[page] = {width, height};
            control_plane.scene().update_surface(page_surfaces.at(page), width, height, 0);
        }
        return "{}";
    }
    if (command == "ime.placement.read") return R"({"mode":"floating","side":"right","scale":1})";
    if (command == "ime.placement.write" || command == "ime.connect") return "{}";
    if (control_plane.plugins().active_input_method_page() != page)
        throw std::runtime_error("input method is not selected");
    const auto focused = input_coordinator.keyboard_target();
    const auto destination = [&]() {
        if (!focused || focused->domain != InputDomain::DesktopOverlay || !input_coordinator.text_focused(focused->page))
            throw std::runtime_error("no focused overlay text field");
        if (value.contains("targetPage") && !value.at("targetPage").is_null() &&
            value.at("targetPage").get<ovl_id>() != focused->page) throw std::runtime_error("input target changed");
        return focused->page;
    };
    if (command == "ime.candidates") {
        const bool candidates = value.contains("candidates") && value.at("candidates").is_array() && !value.at("candidates").empty();
        if (candidates) state.target = destination();
        state.candidates = candidates;
        input_coordinator.set_ime_context(state.target, state.composing, state.candidates);
        present(page, candidates); position(); return "{}";
    }
    if (command == "ime.commit" || command == "ime.composition") {
        const bool commit = command == "ime.commit" || value.value("commit", false);
        if (!cef.send_ime_composition(destination(), value.value("text", std::string{}),
                value.value("selectionStart", 0), value.value("selectionEnd", 0), commit))
            throw std::runtime_error("input page is unavailable");
        state.target = focused->page;
        state.composing = !commit && !value.value("text", std::string{}).empty();
        if (commit) state.candidates = false;
        input_coordinator.set_ime_context(state.target, state.composing, state.candidates);
        return "true";
    }
    if (command == "ime.forward") {
        const auto target = destination();
        const bool key_up = !value.value("pressed", true) || value.value("type", std::string{}) == "keyup";
        uint32_t mods = (value.value("shiftKey", false) ? 1u : 0u) | (value.value("ctrlKey", false) ? 2u : 0u) |
            (value.value("altKey", false) ? 4u : 0u) | (value.value("metaKey", false) ? 8u : 0u);
        cef.send_key_event(target, value.value("virtualKey", 0u), value.value("scanCode", 0u), key_up, cef_flags(mods));
        const auto text = value.value("text", std::string{});
        if (!key_up && !text.empty()) cef.send_ime_composition(target, text, 0, 0, true);
        return "true";
    }
    throw std::runtime_error("command is unavailable for this page");
}

void PluginPages::tick() {
    std::erase_if(network_domains, [this](const auto& entry) {
        if (control_plane.plugins().is_plugin_caller(entry.first)) return false;
        for (const auto& domain : entry.second) set_plugin_network_access(entry.first, domain, false);
        return true;
    });
    const auto scene = control_plane.scene().snapshot();
    const auto script_plugins = control_plane.script_plugins().list();
    std::vector<std::string> stale_settings;
    for (const auto& [owner, config] : settings) {
        if (!config.page) continue;
        const bool running = control_plane.plugins().is_plugin_caller(owner) ||
            std::find(script_plugins.begin(), script_plugins.end(), owner) != script_plugins.end();
        const bool window_exists = std::any_of(scene.outputs.begin(), scene.outputs.end(),
            [&](const auto& output) { return output.id == config.window; });
        if (!running || !window_exists) stale_settings.push_back(owner);
    }
    for (const auto& owner : stale_settings) close_settings(owner);
    auto target = input_coordinator.keyboard_target();
    if (target && target->domain != InputDomain::DesktopOverlay) target.reset();
    const auto active_ime = control_plane.plugins().active_input_method_page();
    for (const auto page : control_plane.plugins().input_method_pages()) {
        if (!states.contains(page)) continue;
        if (page != active_ime) {
            present(page, false);
            continue;
        }
        if (target != previous_target || !target || !input_coordinator.text_focused(target->page)) {
            present(page, false);
            if (target != previous_target) cef.send_host_event(page, json{{"method", "ime.focus"},
                {"payload", {{"targetPage", target ? target->page : 0}}}}.dump());
        }
    }
    previous_target = target;
    position();
}

void PluginPages::position() {
        const auto target = input_coordinator.keyboard_target();
        if (!target || target->domain != InputDomain::DesktopOverlay) return;
        RECT caret{};
        {
            std::lock_guard lock(ime_ranges_mutex);
            const auto found = ime_ranges.find(target->page);
            if (found == ime_ranges.end()) return;
            caret = found->second;
        }
        std::lock_guard lock(dom_regions_mutex);
        using Matrix = std::array<float, 16>;
        const auto multiply = [](const Matrix& a, const Matrix& b) {
            Matrix result{};
            for (int column = 0; column < 4; ++column)
                for (int row = 0; row < 4; ++row)
                    for (int k = 0; k < 4; ++k)
                        result[column * 4 + row] += a[k * 4 + row] * b[column * 4 + k];
            return result;
        };
        const auto inverse = [](const Matrix& source, Matrix& output) {
            float augmented[4][8]{};
            for (int row = 0; row < 4; ++row) {
                for (int column = 0; column < 4; ++column) augmented[row][column] = source[column * 4 + row];
                augmented[row][row + 4] = 1.0f;
            }
            for (int column = 0; column < 4; ++column) {
                int pivot = column;
                for (int row = column + 1; row < 4; ++row)
                    if (std::abs(augmented[row][column]) > std::abs(augmented[pivot][column])) pivot = row;
                if (std::abs(augmented[pivot][column]) < 1e-8f) return false;
                for (int k = 0; k < 8; ++k) std::swap(augmented[column][k], augmented[pivot][k]);
                const float divisor = augmented[column][column];
                for (float& value : augmented[column]) value /= divisor;
                for (int row = 0; row < 4; ++row) if (row != column) {
                    const float factor = augmented[row][column];
                    for (int k = 0; k < 8; ++k) augmented[row][k] -= factor * augmented[column][k];
                }
            }
            for (int row = 0; row < 4; ++row)
                for (int column = 0; column < 4; ++column) output[column * 4 + row] = augmented[row][column + 4];
            return true;
        };
        const auto point = [](const Matrix& matrix, float x, float y, float z) {
            return std::array<float, 4>{
                matrix[0] * x + matrix[4] * y + matrix[8] * z + matrix[12],
                matrix[1] * x + matrix[5] * y + matrix[9] * z + matrix[13],
                matrix[2] * x + matrix[6] * y + matrix[10] * z + matrix[14],
                matrix[3] * x + matrix[7] * y + matrix[11] * z + matrix[15]};
        };
        for (const auto ime_page : control_plane.plugins().input_method_pages()) {
            const auto view_it = page_views.find(ime_page), node_it = page_nodes.find(ime_page);
            if (view_it == page_views.end() || node_it == page_nodes.end()) continue;
            const auto snapshot = control_plane.scene().snapshot();
            const auto target_view = std::find_if(snapshot.views.begin(), snapshot.views.end(),
                [&](const auto& view) { return view.id == target->view; });
            if (target_view == snapshot.views.end()) continue;
            const auto source = std::find_if(snapshot.nodes.begin(), snapshot.nodes.end(), [id = target_view->node](const auto& n) { return n.id == id; });
            const auto dest = std::find_if(snapshot.nodes.begin(), snapshot.nodes.end(), [id = node_it->second](const auto& n) { return n.id == id; });
            if (source == snapshot.nodes.end() || dest == snapshot.nodes.end()) continue;
            std::unordered_map<ovl_id, Matrix> worlds;
            std::function<Matrix(ovl_id, uint32_t)> world = [&](ovl_id id, uint32_t depth) {
                if (depth > 128) return overlay::Transform::identity().matrix;
                if (const auto found = worlds.find(id); found != worlds.end()) return found->second;
                const auto node = std::find_if(snapshot.nodes.begin(), snapshot.nodes.end(), [id](const auto& n) { return n.id == id; });
                if (node == snapshot.nodes.end()) return overlay::Transform::identity().matrix;
                Matrix result = node->local_transform.matrix;
                if (node->parent) result = multiply(world(node->parent, depth + 1), result);
                worlds.emplace(id, result);
                return result;
            };
            const auto source_world = world(source->id, 0);
            const auto dest_parent_world = dest->parent ? world(dest->parent, 0) : overlay::Transform::identity().matrix;
            Matrix dest_parent_inverse{};
            if (!inverse(dest_parent_world, dest_parent_inverse)) continue;
            const auto target_size = page_sizes.find(target->page);
            if (target_size == page_sizes.end()) continue;
            const float css_w = std::max(1.0f, static_cast<float>(target_size->second.first));
            const float css_h = std::max(1.0f, static_cast<float>(target_size->second.second));
            overlay::Transform transform = dest->local_transform;
            const auto caret_world = point(source_world,
                -0.5f + static_cast<float>(caret.left) / css_w,
                0.5f - static_cast<float>(caret.top) / css_h, 0.0f);
            const auto caret_world_bottom = point(source_world,
                -0.5f + static_cast<float>(caret.left) / css_w,
                0.5f - static_cast<float>(caret.bottom) / css_h, 0.0f);
            const float gap = 8.0f;
            const auto output = std::find_if(snapshot.outputs.begin(), snapshot.outputs.end(),
                [&](const auto& item) { return item.id == target->output; });
            const auto camera = output == snapshot.outputs.end() ? snapshot.cameras.end() :
                std::find_if(snapshot.cameras.begin(), snapshot.cameras.end(),
                    [output](const auto& item) { return item.id == output->camera; });
            if (output == snapshot.outputs.end() || camera == snapshot.cameras.end() ||
                camera->projection != overlay::ProjectionKind::Orthographic) continue;
            Matrix camera_inverse{};
            if (!inverse(world(camera->node, 0), camera_inverse)) continue;
            const auto caret_camera = point(camera_inverse, caret_world[0], caret_world[1], caret_world[2]);
            const auto caret_camera_bottom = point(camera_inverse,
                caret_world_bottom[0], caret_world_bottom[1], caret_world_bottom[2]);
            const float visible_width = camera->orthographic_height * camera->aspect_ratio;
            const float visible_height = camera->orthographic_height;
            const auto ime_size = page_sizes.find(ime_page);
            if (ime_size == page_sizes.end()) continue;
            float ime_w = static_cast<float>(ime_size->second.first);
            float ime_h = static_cast<float>(ime_size->second.second);
            const float scale = std::min({1.0f,
                visible_width / std::max(1.0f, ime_w),
                visible_height / std::max(1.0f, ime_h)});
            ime_w *= scale;
            ime_h *= scale;
            const float visible_left = -visible_width * 0.5f;
            const float visible_right = visible_width * 0.5f;
            const float visible_bottom = -visible_height * 0.5f;
            const float visible_top = visible_height * 0.5f;
            const float min_x = visible_left + ime_w * 0.5f;
            const float max_x = visible_right - ime_w * 0.5f;
            const float min_y = visible_bottom + ime_h * 0.5f;
            const float max_y = visible_top - ime_h * 0.5f;
            const float desired_x = caret_camera[0] + ime_w * 0.5f;
            const float above_y = caret_camera[1] + gap + ime_h * 0.5f;
            const float below_y = caret_camera_bottom[1] - gap - ime_h * 0.5f;
            const bool above_fits = above_y <= max_y && above_y >= min_y;
            const float desired_y = above_fits ? above_y : below_y;
            auto camera_placement = overlay::Transform::identity().matrix;
            camera_placement[0] = ime_w;
            camera_placement[5] = ime_h;
            camera_placement[12] = std::clamp(desired_x, min_x, max_x);
            camera_placement[13] = std::clamp(desired_y, min_y, max_y);
            camera_placement[14] = caret_camera[2] + 10.0f;
            transform.matrix = multiply(dest_parent_inverse,
                multiply(world(camera->node, 0), camera_placement));
            if (dest->local_transform.matrix != transform.matrix || dest->order != 2000 || !dest->visible)
                control_plane.scene().update_node(dest->id, transform, 2000, true);
        }
    }

void PluginPages::bind() {
    control_plane.commands().register_command({"overlay.ime.provider.list", "List host-registered input methods", 0, {}, {}, {}, {}, {}, {}, true, false, true},
        [this](const std::string&) {
            json result = json::array();
            for (const auto page : control_plane.plugins().input_method_pages())
                result.push_back({{"page", page}, {"ready", states.contains(page) && states.at(page).ready},
                    {"selected", control_plane.plugins().active_input_method_page() == page},
                    {"owner", page_owners.contains(page) ? page_owners.at(page) : ""}});
            return CommandResult{OVL_OK, result.dump(), {}};
        }, 0);
    control_plane.commands().register_command({"overlay.ime.provider.get", "Get the selected input method", 0, {}, {}, {}, {}, {}, {}, true, false, true},
        [this](const std::string&) {
            const auto page = control_plane.plugins().active_input_method_page();
            return CommandResult{OVL_OK, page ? json{{"page", page},
                {"owner", page_owners.contains(page) ? page_owners.at(page) : ""}}.dump() : "null", {}};
        }, 0);
    control_plane.commands().register_command({"overlay.ime.provider.set", "Select a ready input method", 0, {}, {}, {}, {}, {}, {}, true, false, true},
        [this](const std::string& args) {
            const auto page = json::parse(args).at("page").get<ovl_id>();
            if (!control_plane.plugins().select_input_method_page(page))
                return CommandResult{OVL_NOT_FOUND, {}, "input method page is not ready"};
            for (const auto other : control_plane.plugins().input_method_pages())
                if (other != page && states.contains(other)) {
                    present(other, false);
                    cef.send_host_event(other, json{{"method", "ime.focus"}, {"payload", {{"targetPage", 0}}}}.dump());
                }
            input_coordinator.set_ime_context(0, false, false);
            control_plane.hotkeys().set_input_provider(page_owners.at(page), states.at(page).schema);
            previous_target.reset();
            return CommandResult{OVL_OK, json{{"page", page}}.dump(), {}};
        }, 0);
    control_plane.commands().register_command({"overlay.plugin.page.request", "Request an action from a plugin-owned Page", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"method":{"type":"string","description":"Page-defined method or event name; the target page owns the payload contract."},"page":{"type":"integer","description":"Live Page ID returned by Page creation or runtime inventory.","minimum":0},"payload":{"type":"object","description":"Arbitrary JSON value interpreted by the target page method; its contract belongs to that page."},"requireTextFocus":{"type":"boolean","description":"Whether the target page must still have a focused text field when the request is dispatched."}},"required":["page","method"],"type":"object"})"},
        [this](const std::string& arguments) {
            const auto request = json::parse(arguments);
            const auto page = request.at("page").get<ovl_id>();
            const auto owner = control_plane.current_caller();
            if (owner.empty() || !page_owners.contains(page) || page_owners.at(page) != owner)
                return CommandResult{OVL_NOT_FOUND, {}, "owned Page not found"};
            const auto method = request.at("method").get<std::string>();
            auto payload = request.value("payload", json::object());
            if (method.empty() || !payload.is_object())
                return CommandResult{OVL_INVALID_ARGUMENT, {}, "method and object payload are required"};
            if (request.value("requireTextFocus", false)) {
                const auto target = input_coordinator.keyboard_target();
                if (!target || target->domain != InputDomain::DesktopOverlay || !input_coordinator.text_focused(target->page))
                    return CommandResult{OVL_NOT_FOUND, {}, "no focused overlay text field"};
                payload["targetPage"] = target->page;
            }
            return request_page(page, method, std::move(payload));
        }, 0);
    control_plane.plugins().set_input_focus_handler([this](const ovl_input_focus_request* request) {
        if (!request || !request->output || !request->view || !request->page)
            return ovl_result{OVL_INVALID_ARGUMENT, {"focus target is incomplete", 26}};
        const auto domain = static_cast<overlay::InputDomain>(request->domain);
        overlay::InputTarget target{request->output, request->view, request->page, domain};
        if (domain == overlay::InputDomain::NativeWindow) input_coordinator.activate_native(target);
        else if (domain == overlay::InputDomain::DesktopOverlay) input_coordinator.activate_overlay(target);
        else return ovl_result{OVL_INVALID_ARGUMENT, {"unknown input domain", 20}};
        return ovl_result{OVL_OK, {nullptr, 0}};
    });
    control_plane.plugins().set_input_text_handler([this](const ovl_input_text_request* request) {
        const auto target = input_coordinator.keyboard_target();
        if (!request || !request->page || !request->text.data || !target || target->domain != InputDomain::DesktopOverlay ||
            target->output != request->output || target->view != request->view || target->page != request->page)
            return ovl_result{OVL_INVALID_ARGUMENT, {"text target is incomplete", 26}};
        return cef.send_ime_composition(static_cast<int64_t>(request->page),
                std::string(request->text.data, request->text.size), 0, 0, true)
            ? ovl_result{OVL_OK, {nullptr, 0}}
            : ovl_result{OVL_NOT_FOUND, {"input page was not found", 24}};
    });
    control_plane.plugins().set_input_composition_handler([this](const ovl_input_composition_request* request) {
        const auto target = input_coordinator.keyboard_target();
        if (!request || !request->page || !target || target->domain != InputDomain::DesktopOverlay || target->output != request->output ||
            target->view != request->view || target->page != request->page)
            return ovl_result{OVL_INVALID_ARGUMENT, {"composition target is incomplete", 33}};
        return cef.send_ime_composition(static_cast<int64_t>(request->page),
                request->text.data ? std::string(request->text.data, request->text.size) : std::string{},
                request->selection_start, request->selection_end, request->commit != 0)
            ? ovl_result{OVL_OK, {nullptr, 0}}
            : ovl_result{OVL_NOT_FOUND, {"input page was not found", 24}};
    });
    control_plane.plugins().set_input_candidate_handler([this](const ovl_input_candidate_request* request, ovl_id ime_page) {
        if (!request || !request->candidates_json.data) return ovl_result{OVL_INVALID_ARGUMENT, {nullptr, 0}};
        const auto target = input_coordinator.keyboard_target();
        if (!target || target->domain != InputDomain::DesktopOverlay || target->page != request->page || target->view != request->view || target->output != request->output)
            return ovl_result{OVL_NOT_FOUND, {nullptr, 0}};
        try {
            auto value = json::parse(std::string(request->candidates_json.data, request->candidates_json.size));
            value["targetPage"] = request->page;
            ime_call(ime_page, "ime.candidates", value);
            cef.send_host_event(ime_page, json{{"method", "ime.candidates"}, {"payload", value}}.dump());
            return ovl_result{OVL_OK, {nullptr, 0}};
        } catch (...) { return ovl_result{OVL_INVALID_ARGUMENT, {nullptr, 0}}; }
    });
    control_plane.plugins().set_clipboard_handlers(
        [this](const ovl_clipboard_history_request* request, ovl_clipboard_history_response* response) {
            if (!request || !response ||
                response->size < offsetof(ovl_clipboard_history_response, items_json) + sizeof(response->items_json))
                return ovl_result{OVL_INVALID_ARGUMENT, {"clipboard request is incomplete", 32}};
            const std::string items = clipboard.list(request->max_items ? request->max_items : 100).dump();
            auto* data = new char[items.size()];
            std::copy(items.begin(), items.end(), data);
            response->items_json = {data, static_cast<uint32_t>(items.size())};
            return ovl_result{OVL_OK, {nullptr, 0}};
        },
        [this](const ovl_clipboard_item_request* request) {
            if (!request || !request->item_id.data) return ovl_result{OVL_INVALID_ARGUMENT, {nullptr, 0}};
            int64_t id{};
            const auto [end, code] = std::from_chars(request->item_id.data,
                request->item_id.data + request->item_id.size, id);
            if (code != std::errc{} || end != request->item_id.data + request->item_id.size)
                return ovl_result{OVL_INVALID_ARGUMENT, {nullptr, 0}};
            return clipboard.restore(id) ? ovl_result{OVL_OK, {nullptr, 0}} : ovl_result{OVL_NOT_FOUND, {nullptr, 0}};
        },
        [this](const ovl_clipboard_item_request* request) {
            if (!request || !request->item_id.data) return ovl_result{OVL_INVALID_ARGUMENT, {nullptr, 0}};
            int64_t id{};
            const auto [end, code] = std::from_chars(request->item_id.data,
                request->item_id.data + request->item_id.size, id);
            if (code != std::errc{} || end != request->item_id.data + request->item_id.size)
                return ovl_result{OVL_INVALID_ARGUMENT, {nullptr, 0}};
            return clipboard.remove(id) ? ovl_result{OVL_OK, {nullptr, 0}} : ovl_result{OVL_NOT_FOUND, {nullptr, 0}};
        });
    control_plane.plugins().set_page_message_handler([this](ovl_id page, ovl_string message) {
        if (!message.data || message.size == 0) return ovl_result{OVL_INVALID_ARGUMENT, {"empty page message", 19}};
        return cef.send_host_event(static_cast<int64_t>(page), std::string(message.data, message.size))
            ? ovl_result{OVL_OK, {nullptr, 0}}
            : ovl_result{OVL_NOT_FOUND, {"page is unavailable", 19}};
    });
    control_plane.commands().register_command({"overlay.plugin.pages.list", "Plugin page runtime and presentation state", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) { return CommandResult{OVL_OK, list().dump(), {}}; }, 0);
    control_plane.commands().register_command({"overlay.plugin.page.view.update", "Change plugin presentation policy without unloading", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"interactive":{"type":"boolean","description":"Whether this View accepts pointer hit testing and user interaction."},"matrix":{"type":"array","items":{"type":"number"},"minItems":16,"maxItems":16,"description":"Column-major 4\u00d74 local transform (16 numbers); translation is at indices 12, 13 and 14."},"opacity":{"type":"number","description":"View opacity from 0 (transparent) to 1 (opaque)."},"page":{"type":"integer","description":"Live Page ID returned by Page creation or runtime inventory.","minimum":0},"policy":{"type":"string","description":"Presentation policy: auto follows the owning input context, shown forces visible, hidden forces hidden."},"topmost":{"type":"boolean","description":"Whether the View renders in the topmost Overlay layer."},"visible":{"type":"boolean","description":"Whether this scene element participates in rendering."}},"required":["page"],"type":"object"})"},
        [this](const std::string& args) { return update(json::parse(args)); }, 0);
    control_plane.commands().register_command({"overlay.plugin.settings.register", "Register a plugin-owned settings URL", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"url":{"type":"string","description":"Plugin settings document URL."},"openCommand":{"type":"string","description":"Optional command owned by this plugin that presents its settings View."},"closeCommand":{"type":"string","description":"Optional command owned by this plugin that hides its settings View."}},"required":["url"],"type":"object"})"},
        [this](const std::string& args) {
            const auto owner = control_plane.current_caller();
            if (owner.empty()) return CommandResult{OVL_INVALID_ARGUMENT, {}, "plugin identity is required"};
            const auto value = json::parse(args);
            const auto url = value.at("url").get<std::string>();
            if (!url.starts_with("ovl-plugin://" + owner + "/") && !url.starts_with("https://"))
                return CommandResult{OVL_INVALID_ARGUMENT, {}, "settings must use the plugin origin or HTTPS"};
            const auto open = value.value("openCommand", "");
            const auto close = value.value("closeCommand", "");
            if (open.empty() != close.empty())
                return CommandResult{OVL_INVALID_ARGUMENT, {}, "settings commands must be supplied together"};
            const auto commands = control_plane.commands().list();
            for (const auto& name : {open, close}) {
                if (!name.empty() && !std::any_of(commands.begin(), commands.end(), [&](const auto& command) {
                    return command.name == name && command.owner == owner;
                })) return CommandResult{OVL_INVALID_ARGUMENT, {}, "settings command must belong to the registering plugin"};
            }
            settings[owner].url = url;
            settings[owner].open_command = open;
            settings[owner].close_command = close;
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);
    control_plane.commands().register_command({"overlay.plugin.settings.open", "Open plugin settings", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"id":{"type":"string","description":"Identifier of the native plugin to address."}},"required":["id"],"type":"object"})"},
        [this](const std::string& args) { return open_settings(json::parse(args).at("id").get<std::string>()); }, 0);
    control_plane.commands().register_command({"overlay.plugin.settings.close", "Close plugin settings and release its window", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"id":{"type":"string","description":"Identifier of the native plugin to address."}},"required":["id"],"type":"object"})"},
        [this](const std::string& args) { return close_settings(json::parse(args).at("id").get<std::string>()); }, 0);
    control_plane.commands().register_command({"overlay.plugin.network.allow", "Allow a plugin origin to fetch one HTTPS domain", 0, {}, {}, {}, {},
        R"({"additionalProperties":false,"properties":{"domain":{"type":"string","description":"HTTPS domain the calling plugin may fetch; specify a hostname without a URL path."},"enabled":{"type":"boolean","description":"Whether the binding is enabled; defaults to true."}},"required":["domain"],"type":"object"})"},
        [this](const std::string& args) {
            const auto owner = control_plane.current_caller();
            if (owner.empty()) return CommandResult{OVL_INVALID_ARGUMENT, {}, "plugin identity is required"};
            const auto value = json::parse(args);
            const auto domain = value.at("domain").get<std::string>();
            const bool enabled = value.value("enabled", true);
            if (!set_plugin_network_access(owner, domain, enabled))
                return CommandResult{OVL_INVALID_ARGUMENT, {}, "invalid domain or unavailable network policy"};
            auto& domains = network_domains[owner];
            std::erase(domains, domain);
            if (enabled) domains.push_back(domain);
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);
}

CommandResult PluginPages::request_page(ovl_id page, const std::string& method, json payload) {
    uint64_t id;
    {
        std::lock_guard lock(page_requests_mutex);
        id = next_page_request++;
        page_requests.emplace(id, PageRequest{page});
    }
    payload["requestId"] = id;
    if (!cef.send_host_event(page, json{{"method", method}, {"payload", payload}}.dump())) {
        std::lock_guard lock(page_requests_mutex);
        page_requests.erase(id);
        return {OVL_BUSY, {}, "plugin Page is unavailable"};
    }
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (std::chrono::steady_clock::now() < deadline) {
        cef.pump();
        control_plane.drain_main_thread_tasks(4);
        {
            std::lock_guard lock(page_requests_mutex);
            const auto found = page_requests.find(id);
            if (found != page_requests.end() && found->second.done) {
                PageRequest finished = std::move(found->second);
                page_requests.erase(found);
                if (!finished.error.empty()) return {OVL_INTERNAL_ERROR, {}, finished.error};
                return {OVL_OK, finished.result.dump(), {}};
            }
        }
        if (!states.contains(page)) break;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    { std::lock_guard lock(page_requests_mutex); page_requests.erase(id); }
    return {OVL_BUSY, {}, "plugin Page request timed out or stopped"};
}

CommandResult PluginPages::update(const json& value) {
    const auto id = value.at("page").get<ovl_id>();
    if (!states.contains(id)) return {OVL_NOT_FOUND, {}, "page not found"};
    auto& presentation = states.at(id);
    const auto policy = value.contains("policy") ? value.at("policy").get<std::string>() :
        value.contains("visible") ? (value.at("visible").get<bool>() ?
            (presentation.background ? std::string("auto") : std::string("shown")) : std::string("hidden")) :
        presentation.policy;
    if (policy != "hidden" && policy != (presentation.background ? "auto" : "shown"))
        return {OVL_INVALID_ARGUMENT, {}, "invalid presentation policy"};
    if (presentation.background) {
        if (value.contains("matrix") || value.contains("interactive"))
            return {OVL_UNSUPPORTED, {}, "automatic View placement and input are controlled by its owner"};
        const float opacity = value.value("opacity", presentation.opacity);
        if (!std::isfinite(opacity) || opacity < 0.0f || opacity > 1.0f)
            return {OVL_INVALID_ARGUMENT, {}, "opacity must be between 0 and 1"};
        presentation.opacity = opacity;
        presentation.policy = policy;
        presentation.topmost = value.value("topmost", presentation.topmost);
        present(id, presentation.requested);
        if (const auto found = page_views.find(id); found != page_views.end())
            control_plane.scene().update_view(found->second, opacity, true, true, presentation.topmost);
        position();
        return {OVL_OK, "{}", {}};
    }
            const ovl_id page = value.at("page").get<ovl_id>();
            ovl_id view = 0, node = 0;
            {
                std::lock_guard lock(dom_regions_mutex);
                const auto owner = page_owners.find(page);
                if (!page_views.contains(page) || !page_nodes.contains(page) ||
                    owner == page_owners.end() || owner->second.empty() ||
                    std::any_of(tab_pages.begin(), tab_pages.end(), [page](const auto& tab) { return tab.second == page; }))
                    return overlay::CommandResult{OVL_NOT_FOUND, {}, "plugin page was not found"};
                view = page_views.at(page); node = page_nodes.at(page);
            }
            const auto snapshot = control_plane.scene().snapshot();
            const auto current_view = std::find_if(snapshot.views.begin(), snapshot.views.end(),
                [view](const auto& item) { return item.id == view; });
            const auto current_node = std::find_if(snapshot.nodes.begin(), snapshot.nodes.end(),
                [node](const auto& item) { return item.id == node; });
            if (current_view == snapshot.views.end() || current_node == snapshot.nodes.end())
                return overlay::CommandResult{OVL_NOT_FOUND, {}, "plugin page scene View was not found"};
            auto& state = states.at(page);
            if (current_view->output) state.output = current_view->output;
            if (value.contains("policy")) state.policy = value.at("policy").get<std::string>();
            else if (value.contains("visible")) state.policy = value.at("visible").get<bool>() ? "shown" : "hidden";
            const bool visible = state.policy != "hidden";
            const float opacity = value.value("opacity", current_view->opacity);
            const bool interactive = value.value("interactive", current_view->interactive);
            if (!std::isfinite(opacity) || opacity < 0.0f || opacity > 1.0f)
                return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "opacity must be between 0 and 1"};
            overlay::Transform transform = current_node->local_transform;
            if (value.contains("matrix")) {
                const auto& matrix = value.at("matrix");
                if (!matrix.is_array() || matrix.size() != 16)
                    return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "matrix must contain 16 numbers"};
                for (size_t index = 0; index < transform.matrix.size(); ++index) {
                    if (!matrix.at(index).is_number())
                        return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "matrix values must be numbers"};
                    transform.matrix[index] = matrix.at(index).get<float>();
                    if (!std::isfinite(transform.matrix[index]))
                        return overlay::CommandResult{OVL_INVALID_ARGUMENT, {}, "matrix values must be finite"};
                }
            }
            if (!visible) {
                if (!control_plane.scene().update_node(node, transform, current_node->order, true) ||
                    !control_plane.scene().bind_view_output(view, 0) ||
                    !control_plane.scene().update_view(view, opacity, interactive, false, value.contains("topmost") ? std::optional<bool>(value.at("topmost").get<bool>()) : std::nullopt))
                    return overlay::CommandResult{OVL_INTERNAL_ERROR, {}, "plugin page view could not be hidden"};
                return control_plane.execute("overlay.view.state.save", json{{"view", view}}.dump());
            }
            const ovl_id destination = state.output ? state.output : desktop_output_id;
            const auto output = std::find_if(snapshot.outputs.begin(), snapshot.outputs.end(),
                [destination](const auto& item) { return item.id == destination; });
            if (output == snapshot.outputs.end()) return overlay::CommandResult{OVL_NOT_FOUND, {}, "View output no longer exists"};
            if (!control_plane.scene().update_node(node, transform, current_node->order, true) ||
                !control_plane.scene().bind_view_output(view, destination) ||
                !control_plane.scene().update_view(view, opacity, interactive, true, value.contains("topmost") ? std::optional<bool>(value.at("topmost").get<bool>()) : std::nullopt))
                return overlay::CommandResult{OVL_INTERNAL_ERROR, {}, "plugin page view could not be shown"};
            const auto width = static_cast<uint32_t>(std::max(1.0f,
                std::hypot(transform.matrix[0], transform.matrix[1], transform.matrix[2])));
            const auto height = static_cast<uint32_t>(std::max(1.0f,
                std::hypot(transform.matrix[4], transform.matrix[5], transform.matrix[6])));
            const auto resized = control_plane.execute("overlay.page.resize",
                json{{"page", page}, {"width", width}, {"height", height}}.dump());
            if (resized.code != OVL_OK) return resized;
            return control_plane.execute("overlay.view.state.save", json{{"view", view}}.dump());

}
nlohmann::json PluginPages::list() const {
    auto result = json::array();
    const auto scene = control_plane.scene().snapshot();
    for (const auto& [page, owner] : page_owners) {
        if (owner.empty() || std::any_of(tab_pages.begin(), tab_pages.end(), [page](const auto& pair) { return pair.second == page; })) continue;
        // A settings document is an auxiliary page owned by the plugin. It is
        // represented by the owning plugin row and must not appear as a second
        // runtime entry in the page list.
        if (std::any_of(settings.begin(), settings.end(), [page](const auto& item) {
                return item.second.page == page;
            })) continue;
        CefRuntime::PageStatus status;
        if (!cef.query_page(page, &status)) continue;
        const auto state = states.find(page);
        if (state == states.end()) continue;
        const auto view_id = page_views.contains(page) ? page_views.at(page) : 0;
        const auto node_id = page_nodes.contains(page) ? page_nodes.at(page) : 0;
        const auto view = std::find_if(scene.views.begin(), scene.views.end(), [view_id](const auto& item) { return item.id == view_id; });
        const auto node = std::find_if(scene.nodes.begin(), scene.nodes.end(), [node_id](const auto& item) { return item.id == node_id; });
        bool visible = view != scene.views.end() && view->visible && view->output != 0 && view->opacity > 0;
        for (auto parent = node_id; visible && parent;) {
            const auto ancestor = std::find_if(scene.nodes.begin(), scene.nodes.end(), [parent](const auto& item) { return item.id == parent; });
            visible = ancestor != scene.nodes.end() && ancestor->visible;
            parent = ancestor == scene.nodes.end() ? 0 : ancestor->parent;
        }
        const auto& presentation = state->second;
        const bool ime = control_plane.plugins().is_input_method_page(page);
        const auto configuration = settings.find(owner);
        const std::string runtime = status.renderer_crashed ? "crashed" : !presentation.error.empty() ? "error" :
            !status.browser_created || status.loading ? "loading" : ime && !presentation.ready ? "starting" : "running";
        result.push_back({{"page", page}, {"owner", owner}, {"url", status.url}, {"view", view_id}, {"node", node_id},
            {"visible", visible}, {"viewExists", view != scene.views.end()}, {"runtime", runtime},
            {"policy", presentation.policy}, {"requested", presentation.requested}, {"background", presentation.background},
            {"error", presentation.error}, {"inputMethod", ime}, {"asciiMode", presentation.ascii},
            {"shortcut", ""},
            {"settingsUrl", configuration != settings.end() ? configuration->second.url : ""},
            {"opacity", view != scene.views.end() ? view->opacity : presentation.opacity},
            {"topmost", view != scene.views.end() ? view->topmost : presentation.topmost},
            {"interactive", view != scene.views.end() && view->interactive},
            {"transform", node != scene.nodes.end() ? node->local_transform.matrix : Transform::identity().matrix}});
    }
    std::sort(result.begin(), result.end(), [](const auto& a, const auto& b) { return a.at("page") < b.at("page"); });
    return result;
}

CommandResult PluginPages::open_settings(const std::string& owner) {
    if (!settings.contains(owner)) return {OVL_NOT_FOUND, {}, "plugin has no registered settings page"};
    auto& config = settings.at(owner);
    if (!config.open_command.empty())
        return control_plane.execute_on_main(config.open_command, "{}", {}, owner);
    if (config.page) {
        CefRuntime::PageStatus status;
        if (cef.query_page(config.page, &status)) {
            const auto shown = control_plane.execute("overlay.window.show", json{{"window", config.window}, {"visible", true}}.dump());
            if (shown.code == OVL_OK) return shown;
            control_plane.execute("overlay.page.destroy", json{{"page", config.page}}.dump());
        } else {
            control_plane.execute("overlay.page.destroy", json{{"page", config.page}}.dump());
        }
        config.page = 0;
    }
    const auto window = control_plane.execute("overlay.window.create", json{{"title", owner + " settings"}, {"width", 760}, {"height", 560}}.dump());
    if (window.code != OVL_OK) return window;
    config.window = json::parse(window.json).at("window").get<ovl_id>();
    const auto created = control_plane.execute_on_main("overlay.page.create", json{{"url", config.url}, {"width", 760}, {"height", 560}}.dump(), {}, owner);
    if (created.code != OVL_OK) {
        control_plane.execute("overlay.window.close", json{{"window", config.window}}.dump());
        config.window = 0;
        return created;
    }
    config.page = json::parse(created.json).at("page").get<ovl_id>();
    const auto attached = control_plane.execute("overlay.page.attach", json{{"page", config.page}, {"output", config.window}, {"width", 760}, {"height", 560}}.dump());
    if (attached.code != OVL_OK) control_plane.execute("overlay.page.destroy", json{{"page", config.page}}.dump());
    return attached;
}

CommandResult PluginPages::close_settings(const std::string& owner) {
    const auto found = settings.find(owner);
    if (found != settings.end() && !found->second.close_command.empty())
        return control_plane.execute_on_main(found->second.close_command, "{}", {}, owner);
    if (found == settings.end() || !found->second.page) return {OVL_NOT_FOUND, {}, "settings page is not open"};
    return control_plane.execute("overlay.page.destroy", json{{"page", found->second.page}}.dump());
}
} // namespace overlay
