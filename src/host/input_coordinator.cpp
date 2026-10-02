#include <overlay/input_coordinator.h>


#if defined(_WIN32)
namespace {
void update_keyboard_state(std::array<BYTE, 256>& keys, uint32_t virtual_key, uint32_t scan_code, bool pressed) {
    if (virtual_key >= keys.size()) return;
    if (virtual_key == VK_SHIFT) virtual_key = (scan_code & 0xffu) == 0x36 ? VK_RSHIFT : VK_LSHIFT;
    else if (virtual_key == VK_CONTROL) virtual_key = (scan_code & 0xff00u) == 0xe000u ? VK_RCONTROL : VK_LCONTROL;
    else if (virtual_key == VK_MENU) virtual_key = (scan_code & 0xff00u) == 0xe000u ? VK_RMENU : VK_LMENU;
    BYTE& key = keys[virtual_key];
    if (pressed && !(key & 0x80u) &&
        (virtual_key == VK_CAPITAL || virtual_key == VK_NUMLOCK || virtual_key == VK_SCROLL)) key ^= 1u;
    key = (key & 1u) | (pressed ? 0x80u : 0u);
    keys[VK_SHIFT] = (keys[VK_LSHIFT] | keys[VK_RSHIFT]) & 0x80u;
    keys[VK_CONTROL] = (keys[VK_LCONTROL] | keys[VK_RCONTROL]) & 0x80u;
    keys[VK_MENU] = (keys[VK_LMENU] | keys[VK_RMENU]) & 0x80u;
}

std::string raw_key_text(uint32_t virtual_key, uint32_t scan_code, bool pressed, const BYTE* keys) {
    if (!pressed || !virtual_key) return {};
    if ((keys[VK_LWIN] & 0x80u) || (keys[VK_RWIN] & 0x80u) ||
        ((keys[VK_CONTROL] & 0x80u) != (keys[VK_MENU] & 0x80u))) return {};
    const DWORD foreground_thread = GetWindowThreadProcessId(GetForegroundWindow(), nullptr);
    const HKL layout = GetKeyboardLayout(foreground_thread);
    wchar_t characters[8]{};
    // Bit 2 leaves the system dead-key state unchanged. The returned text is
    // used only when no input method consumes the raw key.
    const int count = ToUnicodeEx(virtual_key, scan_code & 0xffu, keys, characters, 8, 4, layout);
    if (count <= 0 || characters[0] < L' ') return {};
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, characters, count, nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) return {};
    std::string text(static_cast<size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, characters, count, text.data(), bytes, nullptr, nullptr);
    return text;
}

constexpr uint32_t cef_event_flags(uint32_t modifiers) {
    uint32_t flags = 0;
    if (modifiers & overlay::InputModifierShift) flags |= 1u << 1;
    if (modifiers & overlay::InputModifierControl) flags |= 1u << 2;
    if (modifiers & overlay::InputModifierAlt) flags |= 1u << 3;
    if (modifiers & overlay::InputModifierMeta) flags |= 1u << 7;
    return flags;
}
}


namespace overlay {

InputCoordinator::InputCoordinator(InputRouter& router, CefRuntime& cef)
    : router_(router), cef_input_(cef) {
    GetKeyboardState(keyboard_state_.data());
    for (size_t key = 0; key < keyboard_state_.size(); ++key)
        keyboard_state_[key] = (keyboard_state_[key] & 1u) | ((GetAsyncKeyState(static_cast<int>(key)) & 0x8000) ? 0x80u : 0u);
    focus_.set_transition_handler([this](std::optional<InputTarget> previous, std::optional<InputTarget> next) {
        if (focus_transition_handler_) focus_transition_handler_();
        if (!next || next->page != ime_target_page_) set_ime_context(0, false, false);
        cef_input_.transition_focus(previous ? std::optional<ovl_id>(previous->page) : std::nullopt,
                                    next ? std::optional<ovl_id>(next->page) : std::nullopt);
        if (desktop_focus_handler_)
            desktop_focus_handler_(desktop_enabled_ && !shared_input_ && next && next->domain == InputDomain::DesktopOverlay);
    });
}
void InputCoordinator::set_focus_transition_handler(std::function<void()> handler) {
    focus_transition_handler_ = std::move(handler);
}

void InputCoordinator::activate_native(InputTarget target) { clear_auxiliary(); focus_.activate_native(std::move(target)); }
void InputCoordinator::activate_overlay(InputTarget target) {
    if (!desktop_enabled_) return;
    clear_auxiliary();
    outside_click_ = false;
    focus_.activate_overlay(std::move(target));
}
void InputCoordinator::clear_overlay() { clear_auxiliary(); focus_.clear_overlay(); }
std::optional<InputTarget> InputCoordinator::keyboard_target() const {
    return auxiliary_keyboard_ ? auxiliary_keyboard_ : focus_.snapshot().active;
}
void InputCoordinator::note_auxiliary_pointer(InputTarget target, InputTarget owner) {
    if (!desktop_enabled_ || !target.valid() || !owner.valid()) return;
    if (auxiliary_keyboard_ && auxiliary_keyboard_->page != target.page) clear_auxiliary();
    auxiliary_candidate_ = target;
    auxiliary_owner_ = owner;
    // CEF only emits reliable focusin notifications when its browser has
    // focus, including when clicking an input that retained activeElement.
    const auto previous = keyboard_target();
    cef_input_.transition_focus(previous ? std::optional<ovl_id>(previous->page) : std::nullopt, target.page);
    auxiliary_browser_focus_ = target.page;
}
void InputCoordinator::clear_auxiliary(bool forget_pointer) {
    const auto previous = auxiliary_browser_focus_;
    if (forget_pointer) {
        auxiliary_candidate_.reset();
        auxiliary_owner_.reset();
    }
    auxiliary_keyboard_.reset();
    auxiliary_browser_focus_ = 0;
    if (!previous) return;
    focus_.set_page_text_focus(previous, false);
    const auto next = focus_.snapshot().active;
    set_ime_context(0, false, false);
    cef_input_.transition_focus(previous, next ? std::optional<ovl_id>(next->page) : std::nullopt);
    if (focus_transition_handler_) focus_transition_handler_();
}
void InputCoordinator::set_desktop_enabled(bool enabled) {
    if (desktop_enabled_ == enabled) return;
    desktop_enabled_ = enabled;
    if (!enabled) clear_overlay();
    const auto active = focus_.snapshot().active;
    if (desktop_focus_handler_)
        desktop_focus_handler_(enabled && !shared_input_ && active && active->domain == InputDomain::DesktopOverlay);
}
void InputCoordinator::set_shared_input(bool enabled) {
    if (shared_input_ == enabled) return;
    if (!enabled && outside_click_) clear_overlay();
    shared_input_ = enabled;
    outside_click_ = false;
    const auto active = focus_.snapshot().active;
    if (desktop_focus_handler_)
        desktop_focus_handler_(desktop_enabled_ && !enabled && active && active->domain == InputDomain::DesktopOverlay);
}
void InputCoordinator::note_overlay_pointer(bool inside) {
    if (shared_input_) outside_click_ = !inside;
}
void InputCoordinator::set_desktop_focus_handler(std::function<void(bool)> handler) {
    desktop_focus_handler_ = std::move(handler);
    const auto active = focus_.snapshot().active;
    if (desktop_focus_handler_)
        desktop_focus_handler_(desktop_enabled_ && !shared_input_ && active && active->domain == InputDomain::DesktopOverlay);
}
void InputCoordinator::native_window_lost_focus(ovl_id output) { focus_.native_window_lost_focus(output); }
void InputCoordinator::remove_page(ovl_id page) {
    if ((auxiliary_candidate_ && auxiliary_candidate_->page == page) ||
        (auxiliary_owner_ && auxiliary_owner_->page == page)) clear_auxiliary();
    focus_.remove_page(page);
}
void InputCoordinator::set_page_text_focus(ovl_id page, bool focused) {
    focus_.set_page_text_focus(page, focused);
    if (!focused && auxiliary_browser_focus_ == page) {
        // mousedown may report the previous non-text element before focusin
        // reports the newly clicked field. Keep this pointer's owner for it.
        clear_auxiliary(false);
    } else if (focused && auxiliary_candidate_ && auxiliary_candidate_->page == page &&
               auxiliary_owner_ && !auxiliary_keyboard_) {
        const auto target = *auxiliary_candidate_;
        const auto owner = *auxiliary_owner_;
        outside_click_ = false;
        focus_.activate_overlay(owner);
        auxiliary_keyboard_ = target;
        auxiliary_browser_focus_ = page;
        set_ime_context(0, false, false);
        cef_input_.transition_focus(owner.page, target.page);
        if (focus_transition_handler_) focus_transition_handler_();
    }
}
void InputCoordinator::set_ime_context(ovl_id page, bool composing, bool candidates) {
    ime_target_page_ = page;
    ime_composing_ = composing;
    ime_candidates_ = candidates;
}
bool InputCoordinator::native_target_active(ovl_id output, ovl_id page) const { return focus_.is_native_active(output, page); }

void InputCoordinator::route_native_message(ovl_id output, ovl_id page, HWND hwnd, uint32_t message,
                                             uintptr_t wparam, intptr_t lparam, std::optional<RECT> caret_rect) {
    if (!focus_.is_native_active(output, page)) return;
    if ((message == WM_CHAR || message == WM_SYSCHAR) && suppress_native_char_) return;
    if (message == WM_KEYDOWN || message == WM_SYSKEYDOWN || message == WM_KEYUP || message == WM_SYSKEYUP) {
        const bool pressed = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
        // WM_*KEY messages carry the hardware make code in bits 16..23 of
        // lParam. Preserve the extended-key marker as an E0-prefixed scan
        // code so native and raw-input paths expose the same key identity to
        // input-method plugins (especially left/right modifiers).
        const uint32_t scan_code = static_cast<uint32_t>((lparam >> 16) & 0xff) |
            ((lparam & (static_cast<intptr_t>(1) << 24)) ? 0xe000u : 0u);
        RoutedInputEvent event{RoutedInputKind::Keyboard, 0, static_cast<uint32_t>(wparam),
                               static_cast<int32_t>(scan_code), 0,
                               GetTickCount64(), 0, pressed, output, focus_.snapshot().active->view, page,
                               static_cast<uint32_t>(InputDomain::NativeWindow), {}};
        if (modifier_observation_ && modifier_observation_()) event.flags |= InputFlagUnorderedModifiers;
        if (focus_.page_text_focused(page)) event.flags |= OVL_INPUT_FLAG_TEXT_TARGET;
        if (page == ime_target_page_) {
            if (ime_composing_) event.flags |= OVL_INPUT_FLAG_COMPOSING;
            if (ime_candidates_) event.flags |= OVL_INPUT_FLAG_CANDIDATES;
        }
        if (pressed && (lparam & (static_cast<intptr_t>(1) << 30))) event.flags |= OVL_INPUT_FLAG_REPEAT;
        const bool consumed = router_.dispatch(event).consumed;
        if (pressed) suppress_native_char_ = consumed;
        if (consumed) return;
    }
    cef_input_.handle_native_message(page, hwnd, message, wparam, lparam, caret_rect);
}

InputDispatchResult InputCoordinator::dispatch_raw(RoutedInputEvent event) {
    if (event.flags & InputFlagObserved) return router_.dispatch(event);
    if (event.kind == RoutedInputKind::Keyboard && !(event.flags & InputFlagCaptured) &&
        modifier_observation_ && modifier_observation_()) event.flags |= InputFlagUnorderedModifiers;
    // Swallowed keys do not update Windows' async state. Track both event
    // sources in queue order for modifiers and lock-key text translation.
    if (event.kind == RoutedInputKind::Keyboard)
        update_keyboard_state(keyboard_state_, event.code, static_cast<uint32_t>(event.value_x), event.pressed);
    // A system window switch also relinquishes exclusive logical Overlay
    // focus; otherwise subsequent typing would still be captured for its View.
    if (event.kind == RoutedInputKind::Keyboard && event.pressed && event.code == VK_TAB &&
        !(event.flags & InputFlagCaptured) && (keyboard_state_[VK_MENU] & 0x80) && !shared_input_)
        clear_overlay();
    const auto snapshot = focus_.snapshot();
    // Focused native windows dispatch WM_KEY* synchronously. Their Raw Input
    // copies are only observations and must not execute hotkeys a second time.
    if (event.kind == RoutedInputKind::Keyboard && !event.page && snapshot.active &&
        snapshot.active->domain == InputDomain::NativeWindow && !(event.flags & InputFlagCaptured)) {
        router_.observe_keyboard(event);
        return {};
    }
    const auto target = keyboard_target();
    if (!event.page && target) {
        event.output = target->output;
        event.view = target->view;
        event.page = target->page;
        event.domain = static_cast<uint32_t>(target->domain);
    }
    if (event.kind == RoutedInputKind::Keyboard &&
        event.domain == static_cast<uint32_t>(InputDomain::DesktopOverlay)) {
        event.text = raw_key_text(event.code, static_cast<uint32_t>(event.value_x), event.pressed, keyboard_state_.data());
    }
    if (event.page && focus_.page_text_focused(event.page)) event.flags |= OVL_INPUT_FLAG_TEXT_TARGET;
    if (event.page && event.page == ime_target_page_) {
        if (ime_composing_) event.flags |= OVL_INPUT_FLAG_COMPOSING;
        if (ime_candidates_) event.flags |= OVL_INPUT_FLAG_CANDIDATES;
    }
    const InputDispatchResult routed = router_.dispatch(event);
    if (event.kind == RoutedInputKind::Keyboard)
        event.modifiers = event.flags & InputFlagCaptured ? static_cast<uint32_t>(event.value_y) : router_.current_modifiers();
    // Overlay windows receive raw/captured input without activating a HWND. If no
    // input method consumed the key, deliver it exactly once to the focused
    // CEF page. A consumed event never reaches the DOM view a second time.
    if (!routed.consumed && event.kind == RoutedInputKind::Keyboard && event.page &&
        event.domain == static_cast<uint32_t>(InputDomain::DesktopOverlay)) {
        cef_input_.runtime().send_key_event(event.page, event.code,
                                            static_cast<uint32_t>(event.value_x),
                                            !event.pressed, cef_event_flags(event.modifiers));
        if (event.pressed && !event.text.empty())
            cef_input_.runtime().send_ime_composition(event.page, event.text, 0, 0, true);
    }
    return routed;
}

} // namespace overlay

#endif
