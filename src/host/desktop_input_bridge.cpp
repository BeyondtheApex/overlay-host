#include <overlay/desktop_input_bridge.h>

#include <windowsx.h>

#include <algorithm>
#include <cstdlib>

namespace overlay {

DesktopInputBridge::DesktopInputBridge(ControlPlane& control_plane, CefRuntime& cef, InputCoordinator& input, platform::OverlayWindow& window,
                                       ovl_id camera, ovl_id output, int origin_x, int origin_y,
                                       uint32_t width, uint32_t height,
                                       std::unordered_map<ovl_id, DomSnapshot>& dom_regions,
                                       std::mutex& dom_regions_mutex,
                                       std::unordered_map<ovl_id, std::pair<uint32_t, uint32_t>>& page_sizes,
                                       std::unordered_map<ovl_id, ovl_id>& view_pages,
                                       std::unordered_map<ovl_id, ovl_id>& surface_pages,
                                       std::unordered_map<ovl_id, PopupSurface>& popup_surfaces)
    : control_plane_(control_plane), cef_(cef), input_(input), window_(window), camera_(camera), output_(output),
      origin_x_(origin_x), origin_y_(origin_y), width_(width), height_(height), dom_regions_(dom_regions),
      dom_regions_mutex_(dom_regions_mutex), page_sizes_(page_sizes), view_pages_(view_pages), surface_pages_(surface_pages), popup_surfaces_(popup_surfaces) {}

std::optional<ovl_id> DesktopInputBridge::page_for_view_locked(ovl_id view_id) const {
    if (const auto direct = view_pages_.find(view_id); direct != view_pages_.end()) return direct->second;
    // A browser tab shown inside the manager is rendered through a consumer
    // View.  Consumer Views share the tab's Surface but are not page-owned
    // Views, so resolve them through the canonical Surface -> Page mapping.
    const auto snapshot = control_plane_.scene().snapshot();
    const auto view = std::find_if(snapshot.views.begin(), snapshot.views.end(),
        [view_id](const View& item) { return item.id == view_id; });
    if (view != snapshot.views.end()) {
        if (const auto page = surface_pages_.find(view->surface); page != surface_pages_.end())
            return page->second;
    }
    return std::nullopt;
}

bool DesktopInputBridge::view_has_frame(ovl_id view_id) const {
    const auto snapshot = control_plane_.scene().snapshot();
    const auto view = std::find_if(snapshot.views.begin(), snapshot.views.end(),
        [view_id](const View& item) { return item.id == view_id; });
    if (view == snapshot.views.end()) return false;
    const auto surface = std::find_if(snapshot.surfaces.begin(), snapshot.surfaces.end(),
        [surface_id = view->surface](const Surface& item) { return item.id == surface_id; });
    // A visible Scene View with no imported CEF frame is visually transparent
    // and must not turn the full-screen overlay into a mouse shield.
    return surface != snapshot.surfaces.end() && surface->generation != 0;
}

bool DesktopInputBridge::capture_is_live() const {
    if (!capture_.page || !capture_.view) return false;
    if (!page_has_browser(capture_.page)) return false;
    const auto snapshot = control_plane_.scene().snapshot();
    const auto view = std::find_if(snapshot.views.begin(), snapshot.views.end(),
        [view = capture_.view](const View& item) { return item.id == view; });
    if (view == snapshot.views.end() || view->output != output_ || !view->visible ||
        !view->interactive || view->opacity <= 0.0f) return false;
    const auto node = std::find_if(snapshot.nodes.begin(), snapshot.nodes.end(),
        [node = view->node](const Node& item) { return item.id == node; });
    if (node == snapshot.nodes.end() || !node->visible) return false;
    for (ovl_id parent = node->parent; parent;) {
        const auto ancestor = std::find_if(snapshot.nodes.begin(), snapshot.nodes.end(),
            [parent](const Node& item) { return item.id == parent; });
        if (ancestor == snapshot.nodes.end() || !ancestor->visible) return false;
        parent = ancestor->parent;
    }
    std::lock_guard lock(dom_regions_mutex_);
    const auto page = page_for_view_locked(capture_.view);
    return page && *page == capture_.page;
}

bool DesktopInputBridge::page_has_browser(ovl_id page) const {
    CefRuntime::PageStatus status;
    return page != 0 && cef_.query_page(static_cast<int64_t>(page), &status) && status.browser_created;
}

std::optional<PickResult> DesktopInputBridge::pick_input(int x, int y) {
    const auto focus = input_.active_target();
    std::vector<ovl_id> excluded;
    for (;;) {
        const auto hit = control_plane_.scene().pick(camera_, static_cast<float>(x), static_cast<float>(y),
            width_, height_, output_, 0, focus && focus->domain == InputDomain::DesktopOverlay ? focus->view : 0, excluded);
        if (!hit) return std::nullopt;
        std::lock_guard lock(dom_regions_mutex_);
        const auto page = page_for_view_locked(hit->view);
        if (!page || !page_has_browser(*page) || !view_has_frame(hit->view)) {
            excluded.push_back(hit->view);
            continue;
        }
        // DOM passthrough controls Windows interception, not the independent
        // pointer stream delivered to an interactive View in shared mode.
        if (shared_mouse_) return hit;
        if (const auto popup = popup_surfaces_.find(*page); popup != popup_surfaces_.end() && popup->second.view == hit->view) return hit;
        const auto found = dom_regions_.find(*page);
        if (found == dom_regions_.end() || found->second.width <= 0.0f || found->second.height <= 0.0f) return hit;
        const float page_width = found->second.width;
        const float page_height = found->second.height;
        const float px = hit->u * page_width, py = hit->v * page_height;
        std::optional<std::pair<int, bool>> selected;
        for (const auto& region : compose_dom_regions(found->second)) {
            if (!region.input_declared) continue;
            if (px >= region.x && py >= region.y && px <= region.x + region.width &&
                py <= region.y + region.height && (!selected || region.order >= selected->first)) selected = {region.order, region.capture};
        }
        if (!selected || selected->second) return hit;
        const auto scene = control_plane_.scene().snapshot();
        const auto view = std::find_if(scene.views.begin(), scene.views.end(), [&](const View& v) { return v.id == hit->view; });
        // Auxiliary chrome passes through to scene content; a regular Page's
        // explicit passthrough region still passes through to the desktop.
        if (view == scene.views.end() || !view->overlay_parent) return std::nullopt;
        excluded.push_back(hit->view);
    }
}

bool DesktopInputBridge::hit_test(int screen_x, int screen_y) {
    if (!enabled_) return false;
    const int x = screen_x - origin_x_, y = screen_y - origin_y_;
    if (!control_plane_.scene().output_contains(output_, static_cast<float>(x), static_cast<float>(y))) {
        if (capture_.page) {
            // Leaving the allowed rectangle must also end a drag. Otherwise
            // Win32 capture keeps the transparent margin blocking the desktop.
            reset_pointer();
        }
        return false;
    }
    if (capture_.page && !capture_is_live()) {
        reset_pointer();
    }
    if (capture_.page) return true;
    return pick_input(x, y).has_value();
}

void DesktopInputBridge::mouse(uint32_t message, uintptr_t wparam, intptr_t lparam) {
    if (!enabled_ && message != WM_CAPTURECHANGED) return;
    if (message == WM_CAPTURECHANGED) {
        // The system capture belongs to the underlay in shared mode.
        if (shared_mouse_) return;
        if (capture_.page) cef_.send_mouse_click(capture_.page, capture_.page_x, capture_.page_y, capture_.button, true, 1);
        capture_ = {};
        return;
    }
    POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
    if (message == WM_MOUSEWHEEL || message == WM_MOUSEHWHEEL) GetCursorPos(&point);
    else { point.x += origin_x_; point.y += origin_y_; }
    mouse_at(message, wparam, point.x, point.y);
}

void DesktopInputBridge::leave_hover() {
    if (hovered_page_) cef_.send_mouse_move(hovered_page_, -1, -1, true);
    hovered_page_ = 0;
}

void DesktopInputBridge::reset_pointer() {
    // Release outside the Page so mode changes do not click the last hovered
    // control. Chromium may still emit a document-level click for the release.
    if (capture_.page) {
        cef_.send_mouse_move(capture_.page, -1, -1, false, capture_.button);
        cef_.send_mouse_click(capture_.page, -1, -1, capture_.button, true, capture_.click_count);
    }
    capture_ = {};
    leave_hover();
    if (GetCapture() == static_cast<HWND>(window_.native_handle())) ReleaseCapture();
}

void DesktopInputBridge::mouse_at(uint32_t message, uintptr_t wparam, int screen_x, int screen_y, uint64_t timestamp) {
    if (!enabled_) return;
    const POINT point{screen_x, screen_y};
    const int x = point.x - origin_x_, y = point.y - origin_y_;
    if (!control_plane_.scene().output_contains(output_, static_cast<float>(x), static_cast<float>(y))) {
        hit_test(point.x, point.y);
        leave_hover();
        return;
    }
    if (capture_.page && !capture_is_live()) reset_pointer();
    const auto hit = pick_input(x, y);
    if (!hit && !capture_.page) { leave_hover(); return; }
    std::lock_guard lock(dom_regions_mutex_);
    ovl_id page = capture_.page;
    std::optional<PickResult> selected_hit = hit;
    // Drag/release belongs to the press target, even across another View.
    if (capture_.page && selected_hit && selected_hit->view != capture_.view) selected_hit.reset();
    if (selected_hit) {
        const auto view_page = page_for_view_locked(selected_hit->view);
        if (!view_page) return;
        if (!page_has_browser(*view_page)) return;
        if (!capture_.page && !view_has_frame(selected_hit->view)) return;
        page = *view_page;
    }
    const auto found = dom_regions_.find(page);
    const auto size = page_sizes_.find(page);
    if (found == dom_regions_.end() && size == page_sizes_.end()) return;
    int page_x = capture_.page_x, page_y = capture_.page_y;
    if (selected_hit) {
        const auto popup = popup_surfaces_.find(page);
        if (popup != popup_surfaces_.end() && popup->second.view == selected_hit->view) {
            page_x = popup->second.x + static_cast<int>(selected_hit->u * popup->second.width);
            page_y = popup->second.y + static_cast<int>(selected_hit->v * popup->second.height);
        } else {
            const float page_width = size != page_sizes_.end() ? static_cast<float>(size->second.first) : found->second.width;
            const float page_height = size != page_sizes_.end() ? static_cast<float>(size->second.second) : found->second.height;
            page_x = static_cast<int>(selected_hit->u * page_width);
            page_y = static_cast<int>(selected_hit->v * page_height);
        }
    } else {
        page_x += x - capture_.screen_x;
        page_y += y - capture_.screen_y;
    }
    if (hovered_page_ != page) leave_hover();
    hovered_page_ = page;
    if (message == WM_MOUSEMOVE)
        cef_.send_mouse_move(page, page_x, page_y, false, capture_.page ? capture_.button : -1);
    else if (message == WM_MOUSEWHEEL) cef_.send_mouse_wheel(page, page_x, page_y, 0, GET_WHEEL_DELTA_WPARAM(wparam));
    else if (message == WM_MOUSEHWHEEL) cef_.send_mouse_wheel(page, page_x, page_y, GET_WHEEL_DELTA_WPARAM(wparam), 0);
    else {
        const int button = (message == WM_RBUTTONDOWN || message == WM_RBUTTONUP) ? 1 :
            (message == WM_MBUTTONDOWN || message == WM_MBUTTONUP) ? 2 : 0;
        const bool up = message == WM_LBUTTONUP || message == WM_RBUTTONUP || message == WM_MBUTTONUP;
        const bool double_click = message == WM_LBUTTONDBLCLK;
        int click_count = up ? (capture_.page ? capture_.click_count : 1) : (double_click ? 2 : 1);
        if (!up && timestamp) {
            if (last_click_.page == page && last_click_.view == (selected_hit ? selected_hit->view : 0) &&
                last_click_.button == button && last_click_.click_count == 1 &&
                timestamp - last_click_time_ <= GetDoubleClickTime() &&
                std::abs(x - last_click_.screen_x) <= GetSystemMetrics(SM_CXDOUBLECLK) / 2 &&
                std::abs(y - last_click_.screen_y) <= GetSystemMetrics(SM_CYDOUBLECLK) / 2)
                click_count = 2;
            last_click_ = {page, selected_hit ? selected_hit->view : 0, page_x, page_y, x, y, button, click_count};
            last_click_time_ = timestamp;
        }
        const int held_button = capture_.page ? capture_.button : (up ? -1 : button);
        if (!up) {
            const auto popup = popup_surfaces_.find(page);
            const ovl_id focus_view = selected_hit && popup != popup_surfaces_.end() &&
                popup->second.view == selected_hit->view ? popup->second.owner_view :
                selected_hit ? selected_hit->view : 0;
            const auto scene = control_plane_.scene().snapshot();
            const auto auxiliary = std::find_if(scene.views.begin(), scene.views.end(),
                [focus_view](const View& v) { return v.id == focus_view && v.overlay_parent; });
            if (auxiliary == scene.views.end() && !control_plane_.plugins().is_input_method_page(page))
                input_.activate_overlay({output_, focus_view, page, InputDomain::DesktopOverlay});
            else if (auxiliary != scene.views.end() && !control_plane_.plugins().is_input_method_page(page)) {
                const auto owner_page = page_for_view_locked(auxiliary->overlay_parent);
                if (owner_page) input_.note_auxiliary_pointer(
                    {output_, focus_view, page, InputDomain::DesktopOverlay},
                    {output_, auxiliary->overlay_parent, *owner_page, InputDomain::DesktopOverlay});
            }
            capture_ = {page, selected_hit ? selected_hit->view : 0, page_x, page_y, x, y, button, click_count};
            if (!shared_mouse_) SetCapture(static_cast<HWND>(window_.native_handle()));
        } else if (capture_.page && capture_.button == button) {
            capture_ = {};
            if (GetCapture() == static_cast<HWND>(window_.native_handle())) ReleaseCapture();
        }
        cef_.send_mouse_move(page, page_x, page_y, false, held_button);
        cef_.send_mouse_click(page, page_x, page_y, button, up, click_count);
    }
    if (capture_.page) {
        capture_.page_x = page_x;
        capture_.page_y = page_y;
        capture_.screen_x = x;
        capture_.screen_y = y;
    }
}

void DesktopInputBridge::raw_mouse(const platform::InputEvent& event) {
    if (!enabled_) return;
    if (event.flags & (RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_RIGHT_BUTTON_DOWN |
        RI_MOUSE_MIDDLE_BUTTON_DOWN | RI_MOUSE_BUTTON_4_DOWN | RI_MOUSE_BUTTON_5_DOWN))
        raw_mouse_button(event.flags, event.screen_x, event.screen_y);
    if (!shared_mouse_) return;
    // A RAWMOUSE packet may contain motion, several button changes and a
    // wheel delta together. Deliver every component, never just its kind.
    mouse_at(WM_MOUSEMOVE, 0, event.screen_x, event.screen_y);
    for (const auto [flag, message] : {
        std::pair{RI_MOUSE_LEFT_BUTTON_DOWN, WM_LBUTTONDOWN},
        std::pair{RI_MOUSE_LEFT_BUTTON_UP, WM_LBUTTONUP},
        std::pair{RI_MOUSE_RIGHT_BUTTON_DOWN, WM_RBUTTONDOWN},
        std::pair{RI_MOUSE_RIGHT_BUTTON_UP, WM_RBUTTONUP},
        std::pair{RI_MOUSE_MIDDLE_BUTTON_DOWN, WM_MBUTTONDOWN},
        std::pair{RI_MOUSE_MIDDLE_BUTTON_UP, WM_MBUTTONUP}}) {
        if (event.flags & flag) mouse_at(message, 0, event.screen_x, event.screen_y, event.timestamp);
    }
    const auto wheel = MAKEWPARAM(0, static_cast<WORD>(event.code));
    if (event.flags & RI_MOUSE_WHEEL) mouse_at(WM_MOUSEWHEEL, wheel, event.screen_x, event.screen_y);
    if (event.flags & RI_MOUSE_HWHEEL) mouse_at(WM_MOUSEHWHEEL, wheel, event.screen_x, event.screen_y);
}

void DesktopInputBridge::raw_mouse_button(uint32_t flags, int screen_x, int screen_y) {
    if (!enabled_) return;
    constexpr uint32_t kButtonDown = RI_MOUSE_LEFT_BUTTON_DOWN | RI_MOUSE_RIGHT_BUTTON_DOWN |
        RI_MOUSE_MIDDLE_BUTTON_DOWN | RI_MOUSE_BUTTON_4_DOWN | RI_MOUSE_BUTTON_5_DOWN;
    if (!(flags & kButtonDown)) return;
    if (shared_mouse_) {
        // Mouse sharing leaves system capture alone. Keyboard focus still
        // follows its own policy, including exclusive focus loss outside.
        const int x = screen_x - origin_x_, y = screen_y - origin_y_;
        const bool inside = control_plane_.scene().output_contains(output_, static_cast<float>(x), static_cast<float>(y)) &&
            pick_input(x, y).has_value();
        input_.note_overlay_pointer(inside);
        if (!inside && !input_.shared_input()) input_.clear_overlay();
        return;
    }
    const auto saved_capture = capture_;
    capture_ = {};
    const bool captured = hit_test(screen_x, screen_y);
    input_.note_overlay_pointer(captured);
    if (captured) {
        capture_ = saved_capture;
        return;
    }
    if (!input_.shared_input()) input_.clear_overlay();
}

void DesktopInputBridge::install() {
    window_.set_hit_test_callback([this](int x, int y) { return hit_test(x, y); });
    window_.set_mouse_callback([this](uint32_t message, uintptr_t wparam, intptr_t lparam) { mouse(message, wparam, lparam); });
}

void DesktopInputBridge::set_enabled(bool enabled) {
    if (enabled_ == enabled) return;
    enabled_ = enabled;
    if (!enabled) reset_pointer();
}

void DesktopInputBridge::set_shared_mouse(bool enabled) {
    if (shared_mouse_ == enabled) return;
    reset_pointer();
    last_click_ = {};
    last_click_time_ = 0;
    shared_mouse_ = enabled;
    window_.set_shared_mouse(enabled);
}

} // namespace overlay
