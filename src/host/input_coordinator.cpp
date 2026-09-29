#include <overlay/input_coordinator.h>

#if defined(_WIN32)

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
    cef_input_.handle_native_message(page, hwnd, message, wparam, lparam, caret_rect);
}

InputDispatchResult InputCoordinator::dispatch_raw(RoutedInputEvent event) {
    return router_.dispatch(std::move(event));
}

} // namespace overlay

#endif
