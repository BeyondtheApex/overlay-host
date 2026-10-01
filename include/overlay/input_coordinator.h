#pragma once

#if defined(_WIN32)

#include <overlay/cef_input_adapter.h>
#include <overlay/focus_controller.h>
#include <overlay/input_router.h>

#include <Windows.h>

#include <optional>

namespace overlay {

class InputCoordinator final {
public:
    InputCoordinator(InputRouter& router, CefRuntime& cef);

    void activate_native(InputTarget target);
    void activate_overlay(InputTarget target);
    void native_window_lost_focus(ovl_id output);
    void remove_page(ovl_id page);
    void set_page_text_focus(ovl_id page, bool focused);
    bool native_target_active(ovl_id output, ovl_id page) const;
    FocusSnapshot focus_snapshot() const { return focus_.snapshot(); }

    void route_native_message(ovl_id output, ovl_id page, HWND hwnd, uint32_t message,
                              uintptr_t wparam, intptr_t lparam, std::optional<RECT> caret_rect);
    InputDispatchResult dispatch_raw(RoutedInputEvent event);
    bool text_focused(ovl_id page) const { return focus_.page_text_focused(page); }
    FocusSnapshot input_focus() const { return focus_.snapshot(); }
    std::optional<InputTarget> active_target() const { return focus_.snapshot().active; }

private:
    InputRouter& router_;
    CefInputAdapter cef_input_;
    FocusController focus_;
    bool suppress_native_char_{};
};

} // namespace overlay

#endif
