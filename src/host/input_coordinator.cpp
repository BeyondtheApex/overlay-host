#include <overlay/input_coordinator.h>


#if defined(_WIN32)
namespace {
std::string raw_key_text(uint32_t virtual_key, uint32_t scan_code, bool pressed) {
    if (!pressed || !virtual_key) return {};
    BYTE keys[256]{};
    GetKeyboardState(keys);
    for (const int modifier : {VK_SHIFT, VK_CONTROL, VK_MENU, VK_LWIN, VK_RWIN})
        keys[modifier] = (keys[modifier] & 1u) | ((GetAsyncKeyState(modifier) & 0x8000) ? 0x80u : 0u);
    keys[virtual_key & 0xffu] |= 0x80u;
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
    focus_.set_transition_handler([this](std::optional<InputTarget> previous, std::optional<InputTarget> next) {
        cef_input_.transition_focus(previous ? std::optional<ovl_id>(previous->page) : std::nullopt,
                                    next ? std::optional<ovl_id>(next->page) : std::nullopt);
    });
}

void InputCoordinator::activate_native(InputTarget target) { focus_.activate_native(std::move(target)); }
void InputCoordinator::activate_overlay(InputTarget target) { focus_.activate_overlay(std::move(target)); }
void InputCoordinator::native_window_lost_focus(ovl_id output) { focus_.native_window_lost_focus(output); }
void InputCoordinator::remove_page(ovl_id page) { focus_.remove_page(page); }
void InputCoordinator::set_page_text_focus(ovl_id page, bool focused) { focus_.set_page_text_focus(page, focused); }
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
        if (focus_.page_text_focused(page)) event.flags |= OVL_INPUT_FLAG_TEXT_TARGET;
        if (pressed && (lparam & (static_cast<intptr_t>(1) << 30))) event.flags |= OVL_INPUT_FLAG_REPEAT;
        const bool consumed = router_.dispatch(event).consumed;
        if (pressed) suppress_native_char_ = consumed;
        if (consumed) return;
    }
    cef_input_.handle_native_message(page, hwnd, message, wparam, lparam, caret_rect);
}

InputDispatchResult InputCoordinator::dispatch_raw(RoutedInputEvent event) {
    const auto snapshot = focus_.snapshot();
    // Focused native windows dispatch WM_KEY* synchronously. Their Raw Input
    // copies are only observations and must not execute hotkeys a second time.
    if (event.kind == RoutedInputKind::Keyboard && !event.page && snapshot.active &&
        snapshot.active->domain == InputDomain::NativeWindow) return {};
    if (!event.page && snapshot.active) {
        event.output = snapshot.active->output;
        event.view = snapshot.active->view;
        event.page = snapshot.active->page;
        event.domain = static_cast<uint32_t>(snapshot.active->domain);
    }
    if (event.kind == RoutedInputKind::Keyboard &&
        event.domain == static_cast<uint32_t>(InputDomain::DesktopOverlay)) {
        event.text = raw_key_text(event.code, static_cast<uint32_t>(event.value_x), event.pressed);
    }
    if (event.page && focus_.page_text_focused(event.page)) event.flags |= OVL_INPUT_FLAG_TEXT_TARGET;
    const InputDispatchResult routed = router_.dispatch(event);
    if (event.kind == RoutedInputKind::Keyboard) event.modifiers = router_.current_modifiers();
    // Overlay windows receive raw input without activating a HWND. If no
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
