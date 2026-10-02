#pragma once

#if defined(_WIN32)

#include <overlay/cef_input_adapter.h>
#include <overlay/focus_controller.h>
#include <overlay/input_router.h>

#include <Windows.h>

#include <optional>
#include <functional>
#include <array>

namespace overlay {

class InputCoordinator final {
public:
    InputCoordinator(InputRouter& router, CefRuntime& cef);

    void activate_native(InputTarget target);
    void activate_overlay(InputTarget target);
    // Auxiliary text fields borrow keyboard input without becoming the
    // logical View selected by Switcher, View Edit or scene stacking.
    void note_auxiliary_pointer(InputTarget target, InputTarget owner);
    std::optional<InputTarget> keyboard_target() const;
    void clear_overlay();
    void set_desktop_enabled(bool enabled);
    bool desktop_enabled() const { return desktop_enabled_; }
    void set_shared_input(bool enabled);
    bool shared_input() const { return shared_input_; }
    void note_overlay_pointer(bool inside);
    void set_desktop_focus_handler(std::function<void(bool)> handler);
    void set_focus_transition_handler(std::function<void()> handler);
    void set_modifier_observation(std::function<bool()> active) { modifier_observation_ = std::move(active); }
    void native_window_lost_focus(ovl_id output);
    void remove_page(ovl_id page);
    void set_page_text_focus(ovl_id page, bool focused);
    void set_ime_context(ovl_id page, bool composing, bool candidates);
    bool native_target_active(ovl_id output, ovl_id page) const;
    FocusSnapshot focus_snapshot() const { return focus_.snapshot(); }

    void route_native_message(ovl_id output, ovl_id page, HWND hwnd, uint32_t message,
                              uintptr_t wparam, intptr_t lparam, std::optional<RECT> caret_rect);
    InputDispatchResult dispatch_raw(RoutedInputEvent event);
    bool text_focused(ovl_id page) const { return focus_.page_text_focused(page); }
    FocusSnapshot input_focus() const { return focus_.snapshot(); }
    std::optional<InputTarget> active_target() const { return focus_.snapshot().active; }

private:
    void clear_auxiliary(bool forget_pointer = true);
    InputRouter& router_;
    CefInputAdapter cef_input_;
    FocusController focus_;
    std::optional<InputTarget> auxiliary_candidate_;
    std::optional<InputTarget> auxiliary_owner_;
    std::optional<InputTarget> auxiliary_keyboard_;
    ovl_id auxiliary_browser_focus_{};
    std::function<void(bool)> desktop_focus_handler_;
    std::function<void()> focus_transition_handler_;
    std::function<bool()> modifier_observation_;
    bool shared_input_{};
    bool desktop_enabled_{true};
    bool outside_click_{};
    std::array<BYTE, 256> keyboard_state_{};
    bool suppress_native_char_{};
    ovl_id ime_target_page_{};
    bool ime_composing_{};
    bool ime_candidates_{};
};

} // namespace overlay

#endif
