#include <overlay/native_output_manager.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <iostream>
#include <windowsx.h>

namespace overlay {
NativeOutputManager::NativeOutputManager(ControlPlane& control_plane, CefRuntime& cef, InputCoordinator& input, RenderCore& renderer,
                                         std::unordered_map<ovl_id, DomSnapshot>& dom_regions,
                                         std::mutex& dom_regions_mutex,
                                         std::unordered_map<ovl_id, ovl_id>& page_views,
                                         std::unordered_map<ovl_id, ovl_id>& view_pages,
                                         std::unordered_map<ovl_id, ovl_id>& surface_pages,
                                         std::unordered_map<ovl_id, std::pair<uint32_t, uint32_t>>& page_sizes,
                                         std::unordered_map<ovl_id, PopupSurface>& popup_surfaces,
                                         std::mutex& ime_ranges_mutex,
                                         std::unordered_map<ovl_id, RECT>& ime_ranges,
                                         bool capture_protected)
    : control_plane_(control_plane), cef_(cef), input_(input), renderer_(renderer),
       dom_regions_(dom_regions), dom_regions_mutex_(dom_regions_mutex), page_views_(page_views), view_pages_(view_pages), surface_pages_(surface_pages),
      page_sizes_(page_sizes), popup_surfaces_(popup_surfaces), ime_ranges_mutex_(ime_ranges_mutex),
      ime_ranges_(ime_ranges), capture_protected_(capture_protected) {}

bool NativeOutputManager::set_capture_protection(bool enabled, std::string* error) {
    if (capture_protected_ == enabled) return true;
    std::vector<NativeOutput*> changed;
    for (auto& [id, item] : outputs_) {
        std::string local_error;
        if (!item->window.set_capture_protection(enabled, &local_error) ||
            !item->composition.set_capture_protection(renderer_, enabled, &local_error)) {
            item->composition.set_capture_protection(renderer_, capture_protected_, nullptr);
            item->window.set_capture_protection(capture_protected_, nullptr);
            for (auto* previous : changed) {
                previous->composition.set_capture_protection(renderer_, capture_protected_, nullptr);
                previous->window.set_capture_protection(capture_protected_, nullptr);
            }
            if (error) *error = local_error.empty() ? "failed to update native window capture protection" : local_error;
            return false;
        }
        changed.push_back(item.get());
    }
    capture_protected_ = enabled;
    return true;
}

bool NativeOutputManager::output_visible(ovl_id output) const {
    for (const auto& [id, item] : outputs_) {
        (void)id;
        if (item->output != output) continue;
        const HWND hwnd = static_cast<HWND>(item->window.native_handle());
        return !item->closed && hwnd && IsWindowVisible(hwnd) && !IsIconic(hwnd);
    }
    return true;
}

std::optional<ovl_id> NativeOutputManager::page_for_view_locked(ovl_id view_id) const {
    if (const auto direct = view_pages_.find(view_id); direct != view_pages_.end()) return direct->second;
    const auto snapshot = control_plane_.scene().snapshot();
    const auto view = std::find_if(snapshot.views.begin(), snapshot.views.end(),
        [view_id](const View& item) { return item.id == view_id; });
    if (view != snapshot.views.end()) {
        if (const auto page = surface_pages_.find(view->surface); page != surface_pages_.end()) return page->second;
    }
    return std::nullopt;
}

ovl_id NativeOutputManager::output_at(POINT& point, void* desktop_window) const {
    HWND hit = GetAncestor(WindowFromPoint(point), GA_ROOT);
    // WindowFromPoint can report the full-screen composition HWND even over
    // its transparent pixels. Resolve the actual window beneath that layer.
    if (hit == static_cast<HWND>(desktop_window)) {
        for (hit = GetWindow(hit, GW_HWNDNEXT); hit; hit = GetWindow(hit, GW_HWNDNEXT)) {
            RECT rect{};
            if (IsWindowVisible(hit) && !IsIconic(hit) &&
                !(GetWindowLongPtrW(hit, GWL_EXSTYLE) & WS_EX_TRANSPARENT) &&
                GetWindowRect(hit, &rect) && PtInRect(&rect, point)) break;
        }
    }
    for (const auto& [id, item] : outputs_) {
        const HWND hwnd = static_cast<HWND>(item->window.native_handle());
        if (item->closed || hwnd != hit || !IsWindowVisible(hwnd) || IsIconic(hwnd)) continue;
        POINT client = point;
        RECT rect{};
        if (ScreenToClient(hwnd, &client) && GetClientRect(hwnd, &rect) && PtInRect(&rect, client)) {
            point = client;
            return item->output;
        }
    }
    return 0;
}

NativeOutputManager::~NativeOutputManager() {
    std::vector<ovl_id> ids;
    ids.reserve(outputs_.size());
    for (const auto& [id, output] : outputs_) ids.push_back(id);
    for (const ovl_id id : ids) destroy(id);
}

bool NativeOutputManager::destroy(ovl_id id) {
    const auto found = outputs_.find(id);
    if (found == outputs_.end()) return false;
    // Remove the Output first. Destroying an attached settings Page closes its
    // owning window through the same command and must not recurse here.
    auto output = std::move(found->second);
    outputs_.erase(found);
    if (focused_output_ == id) focused_output_ = 0;
    input_.native_window_lost_focus(id);
    const auto snapshot = control_plane_.scene().snapshot();
    std::vector<ovl_id> owned_pages, consumers;
    for (const auto& view : snapshot.views) {
        const auto node = std::find_if(snapshot.nodes.begin(), snapshot.nodes.end(),
            [id = view.node](const auto& item) { return item.id == id; });
        if (node == snapshot.nodes.end() || node->parent != output->camera_node) continue;
        if (node->name == "page") {
            if (const auto page = page_for_view_locked(view.id)) owned_pages.push_back(*page);
        } else if (node->name == "page-consumer") consumers.push_back(node->id);
    }
    for (const auto page : owned_pages)
        control_plane_.execute("overlay.page.destroy", nlohmann::json{{"page", page}}.dump());
    for (const auto node : consumers)
        control_plane_.execute("overlay.scene.destroy", nlohmann::json{{"id", node}}.dump());
    {
        std::lock_guard popup_lock(dom_regions_mutex_);
        for (auto it = popup_surfaces_.begin(); it != popup_surfaces_.end();) {
            const auto popup_view = std::find_if(snapshot.views.begin(), snapshot.views.end(),
                [id = it->second.view](const auto& view) { return view.id == id; });
            if (popup_view == snapshot.views.end() || popup_view->output != id) { ++it; continue; }
            control_plane_.scene().destroy(it->second.view);
            control_plane_.scene().destroy(it->second.node);
            control_plane_.scene().destroy(it->second.surface);
            renderer_.release_surface(it->second.surface);
            view_pages_.erase(it->second.view);
            it = popup_surfaces_.erase(it);
        }
    }
    output->window.destroy();
    control_plane_.scene().destroy(output->output);
    control_plane_.scene().destroy(output->camera);
    control_plane_.scene().destroy(output->camera_node);
    return true;
}

void NativeOutputManager::create_callbacks(NativeOutput& item, ovl_id id) {
    item.window.set_close_callback([this, id] {
        if (const auto found = outputs_.find(id); found != outputs_.end()) found->second->closed = true;
    });
    item.window.set_resize_callback([this, id](uint32_t width, uint32_t height) {
        const auto found = outputs_.find(id);
        if (found == outputs_.end() || !width || !height) return;
        resize_output(*found->second, width, height);
    });
    item.window.set_mouse_callback([this, id](uint32_t message, uintptr_t wparam, intptr_t lparam) {
        const auto found = outputs_.find(id);
        if (found != outputs_.end()) handle_mouse(*found->second, message, wparam, lparam);
    });
    item.window.set_hit_test_callback([this, id](int screen_x, int screen_y) {
        const auto found = outputs_.find(id);
        if (found == outputs_.end()) return static_cast<intptr_t>(HTCLIENT);
        return hit_test(*found->second, screen_x, screen_y);
    });
    item.window.set_keyboard_callback([this, id](uint32_t message, uintptr_t wparam, intptr_t lparam) {
        const auto found = outputs_.find(id);
        if (found != outputs_.end()) handle_keyboard(*found->second, message, wparam, lparam);
    });
}

void NativeOutputManager::resize_output(NativeOutput& output, uint32_t width, uint32_t height) {
    if (!width || !height || (output.width == width && output.height == height)) return;
    if (output.resize_in_progress) {
        output.pending_width = width;
        output.pending_height = height;
        return;
    }
    output.resize_in_progress = true;
    std::string error;
    if (output.composition.resize(renderer_, width, height, &error)) {
        resize_output_pages(output, output.width, output.height, width, height);
        output.width = width;
        output.height = height;
        control_plane_.scene().resize_output(output.output, width, height);
        control_plane_.scene().update_camera(output.camera, ProjectionKind::Orthographic, 1.0471975512f,
                                             static_cast<float>(height), static_cast<float>(width) / static_cast<float>(height),
                                             0.01f, 10000.0f);
    } else {
        std::cerr << "native output resize failed: " << error << '\n';
    }
    output.resize_in_progress = false;
    if (output.pending_width && output.pending_height &&
        (output.pending_width != output.width || output.pending_height != output.height)) {
        const auto next_width = output.pending_width;
        const auto next_height = output.pending_height;
        output.pending_width = output.pending_height = 0;
        resize_output(output, next_width, next_height);
    } else {
        output.pending_width = output.pending_height = 0;
    }
}

void NativeOutputManager::resize_output_pages(const NativeOutput& output, uint32_t old_width, uint32_t old_height,
                                              uint32_t new_width, uint32_t new_height) {
    if (!old_width || !old_height || old_width == new_width && old_height == new_height) return;
    const auto snapshot = control_plane_.scene().snapshot();
    struct AttachedPage { ovl_id page; ovl_id node; int32_t order; bool visible; float z; float x; float y; float right; float bottom; };
    std::vector<AttachedPage> pages;
    {
        std::lock_guard lock(dom_regions_mutex_);
        // Consumer Views share a Page Surface but are not its primary View.
        // Resize the View on this Output without moving its desktop sibling.
        for (const auto& view : snapshot.views) {
            if (view.output != output.output) continue;
            const auto owner = surface_pages_.find(view.surface);
            if (owner == surface_pages_.end()) continue;
            const auto node = std::find_if(snapshot.nodes.begin(), snapshot.nodes.end(),
                                           [&](const Node& item) { return item.id == view.node; });
            if (node == snapshot.nodes.end() || node->parent != output.camera_node) continue;
            const auto& matrix = node->local_transform.matrix;
            const float page_width = matrix[0], page_height = matrix[5];
            const float x = matrix[12] - page_width * 0.5f + static_cast<float>(old_width) * 0.5f;
            const float y = static_cast<float>(old_height) * 0.5f - matrix[13] - page_height * 0.5f;
            pages.push_back({owner->second, view.node, node->order, node->visible, matrix[14], x, y,
                static_cast<float>(old_width) - x - page_width,
                static_cast<float>(old_height) - y - page_height});
        }
    }
    for (const auto& page : pages) {
        const uint32_t page_width = static_cast<uint32_t>(std::max(1.0f, static_cast<float>(new_width) - page.x - page.right));
        const uint32_t page_height = static_cast<uint32_t>(std::max(1.0f, static_cast<float>(new_height) - page.y - page.bottom));
        const auto resized = control_plane_.execute("overlay.page.resize",
            nlohmann::json{{"page", page.page}, {"width", page_width}, {"height", page_height}}.dump());
        if (resized.code != OVL_OK) continue;
        Transform transform = Transform::identity();
        transform.matrix[0] = static_cast<float>(page_width);
        transform.matrix[5] = static_cast<float>(page_height);
        transform.matrix[12] = page.x + static_cast<float>(page_width) * 0.5f - static_cast<float>(new_width) * 0.5f;
        transform.matrix[13] = static_cast<float>(new_height) * 0.5f - page.y - static_cast<float>(page_height) * 0.5f;
        transform.matrix[14] = page.z;
        control_plane_.scene().update_node(page.node, transform, page.order, page.visible);
    }
}

std::string NativeOutputManager::window_action_at(const NativeOutput& output, int client_x, int client_y) const {
    const auto hit = control_plane_.scene().pick(output.camera, static_cast<float>(client_x), static_cast<float>(client_y),
                                                  output.width, output.height, output.output);
    if (!hit) return {};
    std::lock_guard lock(dom_regions_mutex_);
    const auto page = page_for_view_locked(hit->view);
    if (!page) return {};
    // CEF menus are separate input surfaces, not the owner's titlebar/DOM.
    if (const auto popup = popup_surfaces_.find(*page);
        popup != popup_surfaces_.end() && popup->second.view == hit->view) return {};
    const auto snapshot_it = dom_regions_.find(*page);
    if (snapshot_it == dom_regions_.end() || snapshot_it->second.width <= 0.0f || snapshot_it->second.height <= 0.0f)
        return {};
    const auto size = page_sizes_.find(*page);
    const float page_width = size != page_sizes_.end() ? static_cast<float>(size->second.first) : snapshot_it->second.width;
    const float page_height = size != page_sizes_.end() ? static_cast<float>(size->second.second) : snapshot_it->second.height;
    if (std::abs(snapshot_it->second.width - page_width) > 0.5f ||
        std::abs(snapshot_it->second.height - page_height) > 0.5f) return {};
    float page_x = hit->u * page_width;
    float page_y = hit->v * page_height;
    std::string selected_action;
    int selected_order = -1;
    for (const auto& region : compose_dom_regions(snapshot_it->second)) {
        if (region.window_action.empty() || page_x < region.x || page_y < region.y ||
            page_x > region.x + region.width || page_y > region.y + region.height) continue;
        if (region.order >= selected_order) {
            selected_order = region.order;
            selected_action = region.window_action;
        }
    }
    return selected_action;
}

intptr_t NativeOutputManager::hit_test(NativeOutput& output, int screen_x, int screen_y) {
    POINT point{screen_x, screen_y};
    ScreenToClient(static_cast<HWND>(output.window.native_handle()), &point);
    const std::string action = window_action_at(output, point.x, point.y);
    output.hovered_point = point;
    output.hovered_action = action;
    output.hovered_action_valid = true;
    const intptr_t result = action == "move" ? HTCAPTION :
        action == "resize-n" ? HTTOP : action == "resize-ne" ? HTTOPRIGHT :
        action == "resize-e" ? HTRIGHT : action == "resize-se" ? HTBOTTOMRIGHT :
        action == "resize-s" ? HTBOTTOM : action == "resize-sw" ? HTBOTTOMLEFT :
        action == "resize-w" ? HTLEFT : action == "resize-nw" ? HTTOPLEFT : HTCLIENT;
    if (std::getenv("OVERLAY_INPUT_TRACE"))
        std::cerr << "hit-test window=" << output.output << " client=" << point.x << ',' << point.y
                  << " action=" << action << " result=" << result << '\n';
    return result;
}

void NativeOutputManager::handle_mouse(NativeOutput& output, uint32_t message, uintptr_t wparam, intptr_t lparam) {
    const bool trace = std::getenv("OVERLAY_INPUT_TRACE") != nullptr;
    const auto log = [&](const char* result, ovl_id page = 0, ovl_id view = 0) {
        if (trace) std::cerr << "input window=" << output.output << " message=" << message
                             << " x=" << GET_X_LPARAM(lparam) << " y=" << GET_Y_LPARAM(lparam)
                             << " page=" << page << " view=" << view
                             << " capture=" << output.pointer_capture.page << " result=" << result << '\n';
    };
    if (message == WM_CAPTURECHANGED) {
        const auto capture = output.pointer_capture;
        output.pointer_capture = {};
        if (capture.page) {
            cef_.send_mouse_click(capture.page, capture.x, capture.y, capture.button, true, capture.click_count);
            cef_.send_mouse_move(capture.page, capture.x, capture.y, true);
            if (output.hovered_page == capture.page) output.hovered_page = 0;
        }
        log("capture-lost", capture.page, capture.view);
        return;
    }
    if (message == WM_MOUSELEAVE) {
        if (!output.pointer_capture.page && output.hovered_page) {
            cef_.send_mouse_move(output.hovered_page, output.hovered_x, output.hovered_y, true);
            output.hovered_page = 0;
        }
        log("window-leave");
        return;
    }
    POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
    if (message == WM_MOUSEWHEEL) {
        GetCursorPos(&point);
        ScreenToClient(static_cast<HWND>(output.window.native_handle()), &point);
    }
    if (message == WM_LBUTTONDOWN) {
        std::string action = window_action_at(output, point.x, point.y);
        if (action.empty() && output.hovered_action_valid &&
            std::abs(output.hovered_point.x - point.x) <= 2 &&
            std::abs(output.hovered_point.y - point.y) <= 2) {
            action = output.hovered_action;
        }
        output.hovered_action_valid = false;
        if (action == "close") {
            output.closed = true;
            output.suppress_mouse_up = true;
            return;
        }
        if (action == "minimize") {
            output.window.minimize();
            output.suppress_mouse_up = true;
            return;
        }
        if (action == "maximize") {
            if (output.window.maximized()) output.window.restore();
            else output.window.maximize();
            output.suppress_mouse_up = true;
            return;
        }
    }
    if (message == WM_LBUTTONUP && output.suppress_mouse_up) {
        output.suppress_mouse_up = false;
        log("window-action-up");
        return;
    }
    const bool pressed = message == WM_LBUTTONDOWN || message == WM_LBUTTONDBLCLK ||
                         message == WM_RBUTTONDOWN || message == WM_MBUTTONDOWN;
    const bool released = message == WM_LBUTTONUP || message == WM_RBUTTONUP || message == WM_MBUTTONUP;
    auto hit = control_plane_.scene().pick(output.camera, static_cast<float>(point.x), static_cast<float>(point.y),
                                           output.width, output.height, output.output);
    std::lock_guard lock(dom_regions_mutex_);
    auto page = hit ? page_for_view_locked(hit->view) : std::nullopt;
    const ovl_id picked_view = hit ? hit->view : 0;
    const ovl_id picked_page = page.value_or(0);
    const char* region_result = "no-snapshot";
    const auto popup_hit = page ? popup_surfaces_.find(*page) : popup_surfaces_.end();
    const bool is_popup = hit && popup_hit != popup_surfaces_.end() && popup_hit->second.view == hit->view;
    if (!output.pointer_capture.page && hit && page && !is_popup) {
        const auto regions = dom_regions_.find(*page);
        if (regions != dom_regions_.end() && regions->second.width > 0 && regions->second.height > 0) {
            const auto size = page_sizes_.find(*page);
            const float page_width = size != page_sizes_.end() ? static_cast<float>(size->second.first) : regions->second.width;
            const float page_height = size != page_sizes_.end() ? static_cast<float>(size->second.second) : regions->second.height;
            const bool dimensions_match = std::abs(regions->second.width - page_width) <= 0.5f &&
                                          std::abs(regions->second.height - page_height) <= 0.5f;
            region_result = dimensions_match ? "no-region" : "dimensions-mismatch";
            const float px = hit->u * regions->second.width, py = hit->v * regions->second.height;
            bool selected_capture = true;
            int selected_order = -1;
            if (dimensions_match) {
                for (const auto& region : compose_dom_regions(regions->second)) {
                    if (!region.input_declared || px < region.x || py < region.y ||
                        px > region.x + region.width || py > region.y + region.height) continue;
                    if (region.order >= selected_order) {
                        selected_order = region.order;
                        selected_capture = region.capture;
                    }
                }
            }
            if (selected_order >= 0 && !selected_capture) {
                region_result = "passthrough";
                hit = control_plane_.scene().pick(output.camera, static_cast<float>(point.x), static_cast<float>(point.y),
                                                  output.width, output.height, output.output, hit->view);
                page = hit ? page_for_view_locked(hit->view) : std::nullopt;
            } else if (selected_order >= 0) {
                region_result = "capture";
            }
        }
    }
    if (trace)
        std::cerr << "route window=" << output.output << " message=" << message
                  << " client=" << point.x << ',' << point.y
                  << " picked-page=" << picked_page << " picked-view=" << picked_view
                  << " region=" << region_result << " routed-page=" << page.value_or(0)
                  << " routed-view=" << (hit ? hit->view : 0) << '\n';
    const auto capture = output.pointer_capture;
    const int event_button = (message == WM_RBUTTONDOWN || message == WM_RBUTTONUP) ? 1 :
        (message == WM_MBUTTONDOWN || message == WM_MBUTTONUP) ? 2 : 0;
    if ((released && capture.page && event_button != capture.button) || (pressed && capture.page)) {
        log("button-mismatch", capture.page, capture.view);
        return;
    }
    const ovl_id target_page = capture.page ? capture.page : page.value_or(0);
    const ovl_id target_view = capture.page ? capture.view : (hit ? hit->view : 0);
    if (!target_page || (released && !capture.page)) {
        if (output.hovered_page) {
            cef_.send_mouse_move(output.hovered_page, output.hovered_x, output.hovered_y, true);
            output.hovered_page = 0;
        }
        log(released ? "orphan-up" : "no-hit");
        return;
    }
    const auto size = page_sizes_.find(target_page);
    if (size == page_sizes_.end()) {
        if (released && capture.page) {
            output.pointer_capture = {};
            ReleaseCapture();
        }
        log("missing-page", target_page, target_view);
        return;
    }
    int x = capture.x, y = capture.y;
    if (hit && hit->view == target_view) {
        const auto popup = popup_surfaces_.find(target_page);
        if (popup != popup_surfaces_.end() && popup->second.view == target_view) {
            x = popup->second.x + static_cast<int>(hit->u * popup->second.width);
            y = popup->second.y + static_cast<int>(hit->v * popup->second.height);
        } else {
            x = static_cast<int>(hit->u * size->second.first);
            y = static_cast<int>(hit->v * size->second.second);
        }
    } else if (capture.page) {
        x += point.x - capture.client_x;
        y += point.y - capture.client_y;
    }
    if (output.hovered_page && output.hovered_page != target_page)
        cef_.send_mouse_move(output.hovered_page, output.hovered_x, output.hovered_y, true);
    output.hovered_page = target_page;
    output.hovered_x = x;
    output.hovered_y = y;
    bool delivered = false;
    if (message == WM_MOUSEMOVE) {
        delivered = cef_.send_mouse_move(target_page, x, y, false, capture.page ? capture.button : -1);
    } else if (message == WM_MOUSEWHEEL) {
        delivered = cef_.send_mouse_wheel(target_page, x, y, 0, GET_WHEEL_DELTA_WPARAM(wparam));
    } else {
        const int button = event_button;
        const int click_count = released ? capture.click_count : (message == WM_LBUTTONDBLCLK ? 2 : 1);
        if (pressed && !capture.page) {
            const auto popup = popup_surfaces_.find(target_page);
            const auto focus_view = popup != popup_surfaces_.end() && popup->second.view == target_view ?
                popup->second.owner_view : target_view;
            const InputTarget target{output.output, focus_view, target_page, InputDomain::NativeWindow};
            const auto scene = control_plane_.scene().snapshot();
            const auto auxiliary = std::find_if(scene.views.begin(), scene.views.end(),
                [focus_view](const View& v) { return v.id == focus_view && v.overlay_parent; });
            if (auxiliary == scene.views.end() && !control_plane_.plugins().is_input_method_page(target_page)) {
                output.input_target = target;
                input_.activate_native(target);
            }
            SetFocus(static_cast<HWND>(output.window.native_handle()));
            output.pointer_capture = {target_page, target_view, x, y, point.x, point.y, button, click_count};
            SetCapture(static_cast<HWND>(output.window.native_handle()));
        }
        const bool moved = cef_.send_mouse_move(target_page, x, y, false, capture.page ? capture.button : button);
        delivered = cef_.send_mouse_click(target_page, x, y, button, released, click_count);
        if (trace && !moved) std::cerr << "input page=" << target_page << " move-delivery=failed\n";
        if (released && capture.button == button) {
            output.pointer_capture = {};
            ReleaseCapture();
            if (point.x < 0 || point.y < 0 || point.x >= static_cast<int>(output.width) ||
                point.y >= static_cast<int>(output.height)) {
                cef_.send_mouse_move(target_page, x, y, true);
                output.hovered_page = 0;
            }
        }
    }
    if (output.pointer_capture.page) {
        output.pointer_capture.x = x;
        output.pointer_capture.y = y;
        output.pointer_capture.client_x = point.x;
        output.pointer_capture.client_y = point.y;
    }
    log(delivered ? "cef-sent" : "cef-missing", target_page, target_view);
}

std::optional<RECT> NativeOutputManager::ime_rect(const InputTarget& target, const NativeOutput& output) const {
    RECT caret{};
    {
        std::lock_guard lock(ime_ranges_mutex_);
        if (const auto found = ime_ranges_.find(target.page); found != ime_ranges_.end()) caret = found->second;
    }
    const auto snapshot = control_plane_.scene().snapshot();
    const auto view = std::find_if(snapshot.views.begin(), snapshot.views.end(),
        [&](const View& value) { return value.id == target.view; });
    if (view == snapshot.views.end()) return caret;
    const auto node = std::find_if(snapshot.nodes.begin(), snapshot.nodes.end(),
        [&](const Node& value) { return value.id == view->node; });
    if (node == snapshot.nodes.end()) return caret;
    const float page_width = node->local_transform.matrix[0];
    const float page_height = node->local_transform.matrix[5];
    const LONG offset_x = static_cast<LONG>(output.width * 0.5f + node->local_transform.matrix[12] - page_width * 0.5f);
    const LONG offset_y = static_cast<LONG>(output.height * 0.5f - node->local_transform.matrix[13] - page_height * 0.5f);
    caret.left += offset_x; caret.right += offset_x;
    caret.top += offset_y; caret.bottom += offset_y;
    return caret;
}

void NativeOutputManager::handle_keyboard(NativeOutput& output, uint32_t message, uintptr_t wparam, intptr_t lparam) {
    const HWND hwnd = static_cast<HWND>(output.window.native_handle());
    if (message == WM_SETFOCUS) { focused_output_ = output.output; return; }
    if (message == WM_KILLFOCUS) {
        if (focused_output_ == output.output) focused_output_ = 0;
        input_.native_window_lost_focus(output.output);
        return;
    }
    if (!output.input_target || !input_.native_target_active(output.output, output.input_target->page)) return;
    input_.route_native_message(output.output, output.input_target->page, hwnd, message, wparam, lparam,
                                ime_rect(*output.input_target, output));
}

void NativeOutputManager::register_commands() {
    const auto state_command = [this](const std::string& name, auto action) {
        control_plane_.commands().register_command({name, "Change native window state", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"window":{"type":"integer","minimum":1,"description":"Native window ID returned by overlay.window.create."}},"required":["window"],"type":"object"})"},
            [this, action](const std::string& arguments) {
                const auto id = nlohmann::json::parse(arguments).at("window").get<ovl_id>();
                const auto found = outputs_.find(id);
                if (found == outputs_.end()) return CommandResult{OVL_NOT_FOUND, {}, "window was not found"};
                (found->second->window.*action)();
                return CommandResult{OVL_OK, "{}", {}};
            }, 0);
    };
    state_command("overlay.window.minimize", &platform::SurfaceWindow::minimize);
    state_command("overlay.window.maximize", &platform::SurfaceWindow::maximize);
    state_command("overlay.window.restore", &platform::SurfaceWindow::restore);
    control_plane_.commands().register_command(
        {"overlay.window.create", "Create a borderless native Output backed by the shared CEF Surface renderer", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"height":{"type":"integer","description":"Height of the target rectangle or viewport in pixels."},"title":{"type":"string","description":"Display title for the new window, tab or session."},"width":{"type":"integer","description":"Width of the target rectangle or viewport in pixels."},"x":{"type":"integer","description":"Window left edge in desktop screen pixels."},"y":{"type":"integer","description":"Window top edge in desktop screen pixels."}},"required":["width","height"],"type":"object"})"},
        [this](const std::string& arguments) {
            const auto value = nlohmann::json::parse(arguments);
            const uint32_t width = value.at("width").get<uint32_t>(), height = value.at("height").get<uint32_t>();
            if (!width || !height) return CommandResult{OVL_INVALID_ARGUMENT, {}, "window dimensions must be non-zero"};
            auto item = std::make_unique<NativeOutput>();
            item->width = width; item->height = height;
            const std::string title_utf8 = value.value("title", std::string("Overlay"));
            const std::wstring title(title_utf8.begin(), title_utf8.end());
            if (!item->window.create(title.c_str(), value.value("x", 100), value.value("y", 100), width, height))
                return CommandResult{OVL_INTERNAL_ERROR, {}, "native window creation failed"};
            item->camera_node = control_plane_.scene().create_node(0, "native-window-camera");
            item->camera = control_plane_.scene().create_camera(item->camera_node, ProjectionKind::Orthographic,
                static_cast<float>(width) / static_cast<float>(height));
            control_plane_.scene().update_camera(item->camera, ProjectionKind::Orthographic, 1.0471975512f,
                static_cast<float>(height), static_cast<float>(width) / static_cast<float>(height), 0.01f, 10000.0f);
            item->output = control_plane_.scene().create_output("native.window", width, height, false, item->camera);
            std::string error;
            if (!item->camera_node || !item->camera || !item->output ||
                !item->window.set_capture_protection(capture_protected_, &error) ||
                !item->composition.initialize(item->window.native_handle(), renderer_, width, height,
                                               capture_protected_, &error) ||
                !item->composition.begin_frame(renderer_, &error) ||
                !renderer_.render(control_plane_.scene().snapshot(), item->camera, item->output, &error) ||
                !item->composition.present(&error)) {
                item->window.destroy();
                if (item->output) control_plane_.scene().destroy(item->output);
                if (item->camera) control_plane_.scene().destroy(item->camera);
                if (item->camera_node) control_plane_.scene().destroy(item->camera_node);
                return CommandResult{OVL_INTERNAL_ERROR, {}, error.empty() ? "native Output initialization failed" : error};
            }
            const ovl_id id = item->output;
            create_callbacks(*item, id);
            item->window.show();
            outputs_.emplace(id, std::move(item));
            return CommandResult{OVL_OK, nlohmann::json{{"window", id}, {"output", id}, {"camera", outputs_.at(id)->camera}}.dump(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.window.list", "List independent native Outputs", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{},"type":"object"})"},
        [this](const std::string&) {
            nlohmann::json items = nlohmann::json::array();
            for (const auto& [id, item] : outputs_) items.push_back({{"window", id}, {"output", item->output}, {"camera", item->camera},
                {"width", item->width}, {"height", item->height}, {"visible", item->window.visible()},
                {"maximized", item->window.maximized()}, {"minimized", item->window.minimized()}});
            return CommandResult{OVL_OK, items.dump(), {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.window.show", "Show an existing native Output", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"window":{"type":"integer","description":"Native window ID returned by overlay.window.create.","minimum":0}},"required":["window"],"type":"object"})"},
        [this](const std::string& arguments) {
            const auto id = nlohmann::json::parse(arguments).at("window").get<ovl_id>();
            const auto found = outputs_.find(id);
            if (found == outputs_.end()) return CommandResult{OVL_NOT_FOUND, {}, "window was not found"};
            ShowWindow(static_cast<HWND>(found->second->window.native_handle()), SW_RESTORE);
            SetForegroundWindow(static_cast<HWND>(found->second->window.native_handle()));
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.window.hide", "Hide an existing native Output without closing its Page", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"window":{"type":"integer","description":"Native window ID returned by overlay.window.create.","minimum":0}},"required":["window"],"type":"object"})"},
        [this](const std::string& arguments) {
            const auto id = nlohmann::json::parse(arguments).at("window").get<ovl_id>();
            const auto found = outputs_.find(id);
            if (found == outputs_.end()) return CommandResult{OVL_NOT_FOUND, {}, "window was not found"};
            found->second->window.hide();
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.window.close", "Close an independent native Output", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"window":{"type":"integer","description":"Native window ID returned by overlay.window.create.","minimum":0}},"required":["window"],"type":"object"})"},
        [this](const std::string& arguments) {
            const auto id = nlohmann::json::parse(arguments).at("window").get<ovl_id>();
            return destroy(id) ? CommandResult{OVL_OK, "{}", {}} : CommandResult{OVL_NOT_FOUND, {}, "window was not found"};
        }, 0);
    control_plane_.commands().register_command(
        {"overlay.window.resize", "Move or resize an independent native Output", 0, {}, {}, {}, {},
            R"({"additionalProperties":false,"properties":{"height":{"type":"integer","description":"Height of the target rectangle or viewport in pixels."},"width":{"type":"integer","description":"Width of the target rectangle or viewport in pixels."},"window":{"type":"integer","description":"Native window ID returned by overlay.window.create.","minimum":0},"x":{"type":"integer","description":"Window left edge in desktop screen pixels."},"y":{"type":"integer","description":"Window top edge in desktop screen pixels."}},"required":["window"],"type":"object"})"},
        [this](const std::string& arguments) {
            const auto value = nlohmann::json::parse(arguments);
            const auto found = outputs_.find(value.at("window").get<ovl_id>());
            if (found == outputs_.end()) return CommandResult{OVL_NOT_FOUND, {}, "window was not found"};
            RECT rect{};
            if (!GetWindowRect(static_cast<HWND>(found->second->window.native_handle()), &rect))
                return CommandResult{OVL_INTERNAL_ERROR, {}, "window geometry is unavailable"};
            const int width = value.value("width", rect.right - rect.left);
            const int height = value.value("height", rect.bottom - rect.top);
            if (width < 1 || height < 1 || width > 8192 || height > 8192)
                return CommandResult{OVL_INVALID_ARGUMENT, {}, "window dimensions must be between 1 and 8192"};
            found->second->window.resize(value.value("x", rect.left), value.value("y", rect.top), width, height);
            return CommandResult{OVL_OK, "{}", {}};
        }, 0);
}

void NativeOutputManager::collect_closed() {
    std::vector<ovl_id> closed;
    for (const auto& [id, item] : outputs_) if (item->closed || item->window.should_close()) closed.push_back(id);
    for (const ovl_id id : closed) destroy(id);
}

bool NativeOutputManager::render(const SceneSnapshot& snapshot) {
    bool rendered = false;
    for (const auto& destination : snapshot.outputs) {
        const auto found = outputs_.find(destination.id);
        if (found == outputs_.end()) continue;
        auto& output = found->second;
        if (!output->composition.needs_present() && output->presented_surface_revision == destination.surface_revision &&
            output->presented_layout_revision == destination.layout_revision &&
            output->presented_opacity == renderer_.global_opacity()) continue;
        if (!output->window.visible() || output->window.minimized()) continue;
        std::string error;
        if (output->composition.begin_frame(renderer_, &error) &&
            renderer_.render(snapshot, destination.camera, output->output, &error) &&
            output->composition.present(&error)) {
            output->presented_surface_revision = destination.surface_revision;
            output->presented_layout_revision = destination.layout_revision;
            output->presented_opacity = renderer_.global_opacity();
            rendered = true;
        }
    }
    return rendered;
}

} // namespace overlay
