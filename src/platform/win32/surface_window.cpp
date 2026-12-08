#include <overlay/surface_window.h>
#include <overlay/keyboard_capture_hook.h>
#include <overlay/window_capture_protection.h>

#if defined(_WIN32)
#include <windows.h>
#include <windowsx.h>
#include <cstdlib>
#include <iostream>

namespace {
constexpr wchar_t kSurfaceWindowClass[] = L"OverlayHost.NativeSurfaceWindow";

LRESULT CALLBACK surface_window_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* owner = reinterpret_cast<overlay::platform::SurfaceWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        owner = static_cast<overlay::platform::SurfaceWindow*>(create->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(owner));
    }
    return owner ? static_cast<LRESULT>(owner->handle_message(hwnd, message, wparam, lparam))
                 : DefWindowProcW(hwnd, message, wparam, lparam);
}

bool register_surface_window_class(HINSTANCE instance) {
    static bool registered = false;
    if (registered) return true;
    WNDCLASSEXW descriptor{sizeof(descriptor)};
    descriptor.hInstance = instance;
    descriptor.lpfnWndProc = surface_window_proc;
    descriptor.lpszClassName = kSurfaceWindowClass;
    descriptor.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    registered = RegisterClassExW(&descriptor) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    return registered;
}
} // namespace

namespace overlay::platform {

SurfaceWindow::~SurfaceWindow() { destroy(); }

bool SurfaceWindow::create(const wchar_t* title, int x, int y, int width, int height) {
    HINSTANCE instance = GetModuleHandleW(nullptr);
    if (!register_surface_window_class(instance) || width <= 0 || height <= 0) return false;
    HWND hwnd = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_APPWINDOW,
        kSurfaceWindowClass, title ? title : L"Overlay",
        WS_POPUP | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU,
        x, y, width, height, nullptr, nullptr, instance, this);
    if (!hwnd) return false;
    window_ = hwnd;
    should_close_ = false;
    minimized_ = false;
    return true;
}

void SurfaceWindow::destroy() {
    if (window_) DestroyWindow(static_cast<HWND>(window_));
    window_ = nullptr;
    visible_ = false;
    minimized_ = false;
    capture_protected_ = false;
}

void SurfaceWindow::show() {
    if (window_) { ShowWindow(static_cast<HWND>(window_), SW_SHOW); visible_ = true; minimized_ = false; }
}
void SurfaceWindow::hide() {
    if (window_) { ShowWindow(static_cast<HWND>(window_), SW_HIDE); visible_ = false; }
}
void SurfaceWindow::minimize() { if (window_) ShowWindow(static_cast<HWND>(window_), SW_MINIMIZE); }
void SurfaceWindow::maximize() { if (window_) ShowWindow(static_cast<HWND>(window_), SW_MAXIMIZE); }
void SurfaceWindow::restore() { if (window_) ShowWindow(static_cast<HWND>(window_), SW_RESTORE); }
bool SurfaceWindow::maximized() const { return window_ && IsZoomed(static_cast<HWND>(window_)); }
void SurfaceWindow::resize(int x, int y, int width, int height) {
    if (window_ && width > 0 && height > 0)
        SetWindowPos(static_cast<HWND>(window_), nullptr, x, y, width, height, SWP_NOZORDER | SWP_NOACTIVATE);
}

bool SurfaceWindow::set_capture_protection(bool enabled, std::string* error) {
    if (!window_) {
        if (error) *error = "surface window is not created";
        return false;
    }
    if (!set_window_capture_protection(window_, enabled, error)) return false;
    capture_protected_ = enabled;
    return true;
}
void SurfaceWindow::pump_messages() {
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        if (message.message == WM_QUIT) should_close_ = true;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
}

intptr_t SurfaceWindow::handle_message(void* native_window, uint32_t message, uintptr_t wparam, intptr_t lparam) {
    try {
    const HWND hwnd = static_cast<HWND>(native_window);
    if ((message == WM_KEYDOWN || message == WM_KEYUP || message == WM_SYSKEYDOWN || message == WM_SYSKEYUP) &&
        is_menu_mask_key(static_cast<uint32_t>(wparam), GetMessageExtraInfo())) return 0;
    switch (message) {
    case WM_NCCALCSIZE:
        // Keep the DirectComposition target borderless while retaining the
        // sizing capability supplied by WS_THICKFRAME.
        return 0;
    case WM_GETMINMAXINFO: {
        auto* limits = reinterpret_cast<MINMAXINFO*>(lparam);
        if (!limits) return 0;
        const HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST);
        MONITORINFO info{sizeof(info)};
        if (monitor && GetMonitorInfoW(monitor, &info)) {
            limits->ptMaxPosition.x = info.rcWork.left - info.rcMonitor.left;
            limits->ptMaxPosition.y = info.rcWork.top - info.rcMonitor.top;
            limits->ptMaxSize.x = info.rcWork.right - info.rcWork.left;
            limits->ptMaxSize.y = info.rcWork.bottom - info.rcWork.top;
        }
        return 0;
    }
    case WM_CLOSE:
        should_close_ = true;
        visible_ = false;
        if (close_callback_) close_callback_();
        DestroyWindow(hwnd);
        return 0;
    case WM_DESTROY:
        if (window_ == hwnd) window_ = nullptr;
        visible_ = false;
        minimized_ = false;
        return 0;
    case WM_SIZE:
        minimized_ = wparam == SIZE_MINIMIZED;
        if (!minimized_ && resize_callback_)
            resize_callback_(static_cast<uint32_t>(LOWORD(lparam)), static_cast<uint32_t>(HIWORD(lparam)));
        return 0;
    case WM_NCHITTEST:
        if (hit_test_callback_) {
            POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            const auto result = hit_test_callback_(point.x, point.y);
            if (std::getenv("OVERLAY_INPUT_TRACE"))
                std::cerr << "surface hwnd=" << hwnd << " message=WM_NCHITTEST screen="
                          << point.x << ',' << point.y << " result=" << result
                          << " capture=" << GetCapture() << '\n';
            return result;
        }
        return HTCLIENT;
    case WM_MOUSEACTIVATE:
        return MA_ACTIVATE;
    case WM_MOUSEMOVE: {
        TRACKMOUSEEVENT tracking{sizeof(tracking), TME_LEAVE, hwnd, 0};
        TrackMouseEvent(&tracking);
        if (std::getenv("OVERLAY_INPUT_TRACE"))
            std::cerr << "surface hwnd=" << hwnd << " message=" << message << " client="
                      << GET_X_LPARAM(lparam) << ',' << GET_Y_LPARAM(lparam)
                      << " capture=" << GetCapture() << '\n';
        if (mouse_callback_) mouse_callback_(message, wparam, lparam);
        return 0;
    }
    case WM_MOUSELEAVE: case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK: case WM_LBUTTONUP: case WM_RBUTTONDOWN: case WM_RBUTTONUP:
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: case WM_MOUSEWHEEL: case WM_CAPTURECHANGED:
        if (std::getenv("OVERLAY_INPUT_TRACE"))
            std::cerr << "surface hwnd=" << hwnd << " message=" << message << " client="
                      << GET_X_LPARAM(lparam) << ',' << GET_Y_LPARAM(lparam)
                      << " capture=" << GetCapture() << '\n';
        if (mouse_callback_) mouse_callback_(message, wparam, lparam);
        return 0;
    case WM_NCMOUSEMOVE: case WM_NCLBUTTONDOWN: case WM_NCLBUTTONUP:
        if (std::getenv("OVERLAY_INPUT_TRACE"))
            std::cerr << "surface hwnd=" << hwnd << " message=" << message << " screen="
                      << GET_X_LPARAM(lparam) << ',' << GET_Y_LPARAM(lparam)
                      << " hit=" << wparam << '\n';
        return DefWindowProcW(hwnd, message, wparam, lparam);
    case WM_SYSCHAR:
        // TranslateMessage posts this even when WM_SYSKEYDOWN was consumed by
        // a shortcut. Use the same character suppression/CEF path instead of
        // letting DefWindowProc look for a nonexistent menu mnemonic.
        // Alt+Space still opens the window's real system menu.
        if (wparam == VK_SPACE) return DefWindowProcW(hwnd, message, wparam, lparam);
        if (keyboard_callback_) keyboard_callback_(message, wparam, lparam);
        return 0;
    case WM_SYSKEYDOWN:
        if (wparam == VK_F4 || wparam == VK_SPACE) return DefWindowProcW(hwnd, message, wparam, lparam);
        [[fallthrough]];
    case WM_SETFOCUS: case WM_KILLFOCUS:
    case WM_IME_STARTCOMPOSITION: case WM_IME_COMPOSITION: case WM_IME_ENDCOMPOSITION:
    case WM_KEYDOWN: case WM_KEYUP: case WM_SYSKEYUP: case WM_CHAR:
        if (keyboard_callback_) keyboard_callback_(message, wparam, lparam);
        return 0;
    default:
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }
    } catch (...) { return 0; }
}
void SurfaceWindow::set_mouse_callback(std::function<void(uint32_t, uintptr_t, intptr_t)> callback) { mouse_callback_ = std::move(callback); }
void SurfaceWindow::set_keyboard_callback(std::function<void(uint32_t, uintptr_t, intptr_t)> callback) { keyboard_callback_ = std::move(callback); }
void SurfaceWindow::set_resize_callback(std::function<void(uint32_t, uint32_t)> callback) { resize_callback_ = std::move(callback); }
void SurfaceWindow::set_close_callback(std::function<void()> callback) { close_callback_ = std::move(callback); }
void SurfaceWindow::set_hit_test_callback(std::function<intptr_t(int, int)> callback) { hit_test_callback_ = std::move(callback); }

} // namespace overlay::platform

#else
namespace overlay::platform {
SurfaceWindow::~SurfaceWindow() = default;
bool SurfaceWindow::create(const wchar_t*, int, int, int, int) { return false; }
void SurfaceWindow::destroy() {} void SurfaceWindow::show() {} void SurfaceWindow::hide() {}
void SurfaceWindow::resize(int, int, int, int) {} void SurfaceWindow::pump_messages() {}
intptr_t SurfaceWindow::handle_message(void*, uint32_t, uintptr_t, intptr_t) { return 0; }
void SurfaceWindow::set_mouse_callback(std::function<void(uint32_t, uintptr_t, intptr_t)>) {}
void SurfaceWindow::set_keyboard_callback(std::function<void(uint32_t, uintptr_t, intptr_t)>) {}
void SurfaceWindow::set_resize_callback(std::function<void(uint32_t, uint32_t)>) {}
void SurfaceWindow::set_close_callback(std::function<void()>) {}
void SurfaceWindow::set_hit_test_callback(std::function<intptr_t(int, int)>) {}
bool SurfaceWindow::set_capture_protection(bool, std::string* error) {
    if (error) *error = "capture protection is only available on Windows";
    return false;
}
}
#endif
