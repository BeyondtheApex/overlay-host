#include <overlay/overlay_window.h>
#include <overlay/keyboard_capture_hook.h>
#include <overlay/window_capture_protection.h>
#include <algorithm>

#if defined(_WIN32)
#include <windows.h>
#include <windowsx.h>
#include <hidusage.h>
#include <chrono>
#include <iostream>

namespace {

constexpr wchar_t kWindowClass[] = L"OverlayHost.SurfaceWindow";

LRESULT CALLBACK window_proc(HWND window, UINT message, WPARAM wparam, LPARAM lparam) {
    auto* owner = reinterpret_cast<overlay::platform::OverlayWindow*>(
        GetWindowLongPtrW(window, GWLP_USERDATA));
    if (message == WM_NCCREATE) {
        const auto* create = reinterpret_cast<const CREATESTRUCTW*>(lparam);
        owner = static_cast<overlay::platform::OverlayWindow*>(create->lpCreateParams);
        SetWindowLongPtrW(window, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(owner));
    }
    if (owner) return static_cast<LRESULT>(owner->handle_message(window, message, wparam, lparam));
    return DefWindowProcW(window, message, wparam, lparam);
}

bool register_class(HINSTANCE instance) {
    static bool registered = false;
    if (registered) return true;
    WNDCLASSEXW descriptor{sizeof(WNDCLASSEXW)};
    descriptor.hInstance = instance;
    descriptor.lpfnWndProc = window_proc;
    descriptor.lpszClassName = kWindowClass;
    descriptor.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    descriptor.hbrBackground = nullptr;
    registered = RegisterClassExW(&descriptor) != 0 || GetLastError() == ERROR_CLASS_ALREADY_EXISTS;
    return registered;
}

}
#endif

namespace overlay::platform {

OverlayWindow::~OverlayWindow() {
    destroy();
#if defined(_WIN32)
    if (wake_event_) CloseHandle(static_cast<HANDLE>(wake_event_));
#endif
}

bool OverlayWindow::create(const wchar_t* title, int x, int y, int width, int height) {
#if defined(_WIN32)
    HINSTANCE instance = GetModuleHandleW(nullptr);
    if (!register_class(instance)) return false;
    if (!wake_event_) wake_event_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!wake_event_) return false;
    HWND window = CreateWindowExW(
        // Do not set WS_EX_TRANSPARENT here.  That style makes the HWND
        // effectively skip hit testing before our per-DOM WM_NCHITTEST
        // policy can decide whether this point is captured or passed through.
        WS_EX_NOREDIRECTIONBITMAP | WS_EX_LAYERED |
            WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        kWindowClass, title, WS_POPUP,
        x, y, width, height, nullptr, nullptr, instance, this);
    if (!window) return false;
    window_ = window;
    should_close_ = false;
    // Keep the DirectComposition surface fully opaque to the compositor.
    SetLayeredWindowAttributes(window, 0, 255, LWA_ALPHA);
    RAWINPUTDEVICE devices[2]{};
    devices[0].usUsagePage = HID_USAGE_PAGE_GENERIC;
    devices[0].usUsage = HID_USAGE_GENERIC_MOUSE;
    devices[0].dwFlags = RIDEV_INPUTSINK;
    devices[0].hwndTarget = window;
    devices[1].usUsagePage = HID_USAGE_PAGE_GENERIC;
    devices[1].usUsage = HID_USAGE_GENERIC_KEYBOARD;
    devices[1].dwFlags = RIDEV_INPUTSINK;
    devices[1].hwndTarget = window;
    if (!RegisterRawInputDevices(devices, 2, sizeof(RAWINPUTDEVICE))) {
        DestroyWindow(window);
        window_ = nullptr;
        return false;
    }
    return true;
#else
    (void)title; (void)x; (void)y; (void)width; (void)height;
    return false;
#endif
}

void OverlayWindow::destroy() {
#if defined(_WIN32)
    if (window_) {
        RAWINPUTDEVICE devices[2]{};
        devices[0].usUsagePage = HID_USAGE_PAGE_GENERIC;
        devices[0].usUsage = HID_USAGE_GENERIC_MOUSE;
        devices[0].dwFlags = RIDEV_REMOVE;
        devices[1].usUsagePage = HID_USAGE_PAGE_GENERIC;
        devices[1].usUsage = HID_USAGE_GENERIC_KEYBOARD;
        devices[1].dwFlags = RIDEV_REMOVE;
        RegisterRawInputDevices(devices, 2, sizeof(RAWINPUTDEVICE));
        DestroyWindow(static_cast<HWND>(window_));
    }
#endif
    window_ = nullptr;
    capture_protected_ = false;
}

std::vector<InputEvent> OverlayWindow::drain_input_events() {
    std::vector<InputEvent> result;
    {
        std::lock_guard lock(input_mutex_);
        result.swap(input_events_);
    }
    auto read = captured_read_.load(std::memory_order_relaxed);
    const auto write = captured_write_.load(std::memory_order_acquire);
    for (; read != write; read = (read + 1) % kCapturedKeyCapacity)
        result.push_back(captured_keys_[read]);
    captured_read_.store(read, std::memory_order_release);
    // WM_INPUT may wait on the UI thread while captured keys arrive on the
    // dedicated thread. Merge by input time, not by time of message handling.
    std::stable_sort(result.begin(), result.end(), [](const auto& a, const auto& b) {
        return a.timestamp < b.timestamp;
    });
    return result;
}

bool OverlayWindow::enqueue_captured_key(const InputEvent& event) {
    const auto write = captured_write_.load(std::memory_order_relaxed);
    const auto next = (write + 1) % kCapturedKeyCapacity;
    if (next == captured_read_.load(std::memory_order_acquire)) return false;
    captured_keys_[write] = event;
    captured_write_.store(next, std::memory_order_release);
    wake();
    return true;
}

bool OverlayWindow::enqueue_input_event(const InputEvent& event) {
    std::lock_guard lock(input_mutex_);
    constexpr size_t kMaxQueuedInputEvents = 4096;
    if (input_events_.size() >= kMaxQueuedInputEvents) return false;
    input_events_.push_back(event);
    return true;
}

intptr_t OverlayWindow::handle_message(void* native_window, uint32_t message,
                                        uintptr_t wparam, intptr_t lparam) {
#if defined(_WIN32)
    try {
    const HWND window = static_cast<HWND>(native_window);
    switch (message) {
    case WM_CLIPBOARDUPDATE:
        if (clipboard_callback_) clipboard_callback_();
        return 0;
    case WM_CLOSE:
        DestroyWindow(window);
        return 0;
    case WM_NCHITTEST:
        if (shared_mouse_) return HTTRANSPARENT;
        if (hit_test_callback_) {
            POINT point{GET_X_LPARAM(lparam), GET_Y_LPARAM(lparam)};
            if (hit_test_callback_(point.x, point.y)) return HTCLIENT;
        }
        return HTTRANSPARENT;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_SETCURSOR:
        return TRUE;
    case WM_NCACTIVATE:
        return FALSE;
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    case WM_LBUTTONUP:
    case WM_RBUTTONDOWN:
    case WM_RBUTTONUP:
    case WM_MBUTTONDOWN:
    case WM_MBUTTONUP:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL:
    case WM_CAPTURECHANGED:
        // Shared mouse events arrive through Raw Input only. Legacy messages
        // queued before a mode change must not deliver the same click twice.
        if (mouse_callback_ && (!shared_mouse_ || message == WM_CAPTURECHANGED))
            mouse_callback_(message, wparam, lparam);
        return 0;
    case WM_INPUT: {
        // Only the fixed-size keyboard and mouse classes are registered.
        RAWINPUT packet{};
        UINT size = sizeof(packet);
        if (GetRawInputData(reinterpret_cast<HRAWINPUT>(lparam), RID_INPUT, &packet, &size,
                            sizeof(RAWINPUTHEADER)) == static_cast<UINT>(-1))
            return DefWindowProcW(window, message, wparam, lparam);
        const auto* raw = &packet;
        InputEvent event{};
        const auto now = GetTickCount64();
        event.timestamp = now - static_cast<DWORD>(static_cast<DWORD>(now) - static_cast<DWORD>(GetMessageTime()));
        if (raw->header.dwType == RIM_TYPEMOUSE) {
            POINT cursor{};
            if (GetCursorPos(&cursor)) {
                event.screen_x = cursor.x;
                event.screen_y = cursor.y;
            }
            const RAWMOUSE& mouse = raw->data.mouse;
            event.kind = (mouse.usButtonFlags != 0 || mouse.usButtonData != 0)
                ? (mouse.usButtonFlags & (RI_MOUSE_WHEEL | RI_MOUSE_HWHEEL) ? InputEventKind::MouseWheel : InputEventKind::MouseButton)
                : InputEventKind::MouseMove;
            event.flags = mouse.usButtonFlags;
            event.code = mouse.usButtonData;
            event.value_x = mouse.lLastX;
            event.value_y = mouse.lLastY;
        } else if (raw->header.dwType == RIM_TYPEKEYBOARD) {
            const RAWKEYBOARD& keyboard = raw->data.keyboard;
            if (is_menu_mask_key(keyboard.VKey, keyboard.ExtraInformation))
                return DefWindowProcW(window, message, wparam, lparam);
            event.kind = InputEventKind::Keyboard;
            event.flags = keyboard.Flags;
            event.code = keyboard.VKey;
            event.value_x = keyboard.MakeCode | ((keyboard.Flags & RI_KEY_E0) ? 0xe000 : 0);
            event.extra_information = keyboard.ExtraInformation;
        } else return DefWindowProcW(window, message, wparam, lparam);
        enqueue_input_event(event);
        return DefWindowProcW(window, message, wparam, lparam);
    }
    case WM_DESTROY:
        should_close_ = true;
        PostQuitMessage(0);
        return 0;
    default:
        return DefWindowProcW(window, message, wparam, lparam);
    }
    } catch (const std::exception& exception) {
        std::cerr << "overlay window callback failed: " << exception.what() << "\n";
        return 0;
    } catch (...) {
        std::cerr << "overlay window callback failed with unknown exception\n";
        return 0;
    }
#else
    (void)native_window; (void)message; (void)wparam; (void)lparam;
    return 0;
#endif
}

void OverlayWindow::set_hit_test_callback(std::function<bool(int, int)> callback) {
    hit_test_callback_ = std::move(callback);
}

void OverlayWindow::set_mouse_callback(std::function<void(uint32_t, uintptr_t, intptr_t)> callback) {
    mouse_callback_ = std::move(callback);
}

void OverlayWindow::set_clipboard_callback(std::function<void()> callback) {
    clipboard_callback_ = std::move(callback);
}

void OverlayWindow::show() {
#if defined(_WIN32)
    if (window_ && !IsWindowVisible(static_cast<HWND>(window_))) {
        ShowWindow(static_cast<HWND>(window_), SW_SHOWNOACTIVATE);
        update_mouse_passthrough();
    }
#endif
}

void OverlayWindow::hide() {
#if defined(_WIN32)
    if (window_ && IsWindowVisible(static_cast<HWND>(window_))) ShowWindow(static_cast<HWND>(window_), SW_HIDE);
#endif
}

void OverlayWindow::resize(int x, int y, int width, int height) {
#if defined(_WIN32)
    if (window_) SetWindowPos(static_cast<HWND>(window_), HWND_TOPMOST, x, y, width, height,
                              SWP_NOACTIVATE | SWP_SHOWWINDOW);
#else
    (void)x; (void)y; (void)width; (void)height;
#endif
}

bool OverlayWindow::set_capture_protection(bool enabled, std::string* error) {
    if (!window_) {
        if (error) *error = "overlay window is not created";
        return false;
    }
    if (!set_window_capture_protection(window_, enabled, error)) return false;
    capture_protected_ = enabled;
    return true;
}

void OverlayWindow::pump_messages() {
#if defined(_WIN32)
    update_mouse_passthrough();
    MSG message;
    while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
        if (message.message == WM_QUIT) should_close_ = true;
        TranslateMessage(&message);
        DispatchMessageW(&message);
    }
#endif
}

void OverlayWindow::wake() {
#if defined(_WIN32)
    if (wake_event_) SetEvent(static_cast<HANDLE>(wake_event_));
#endif
}

void OverlayWindow::wait_for_work(uint32_t milliseconds) {
#if defined(_WIN32)
    const HANDLE event = static_cast<HANDLE>(wake_event_);
    MsgWaitForMultipleObjectsEx(event ? 1 : 0, event ? &event : nullptr,
        milliseconds, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
#endif
}

void OverlayWindow::update_mouse_passthrough() {
#if defined(_WIN32)
    if (!window_ || !IsWindowVisible(static_cast<HWND>(window_))) return;
    POINT point{};
    if (!GetCursorPos(&point)) return;
    const bool should_passthrough = shared_mouse_ || !hit_test_callback_ || !hit_test_callback_(point.x, point.y);
    if (should_passthrough == mouse_passthrough_) return;
    HWND window = static_cast<HWND>(window_);
    LONG_PTR style = GetWindowLongPtrW(window, GWL_EXSTYLE);
    if (should_passthrough) style |= WS_EX_TRANSPARENT;
    else style &= ~static_cast<LONG_PTR>(WS_EX_TRANSPARENT);
    SetWindowLongPtrW(window, GWL_EXSTYLE, style);
    SetWindowPos(window, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    mouse_passthrough_ = should_passthrough;
#endif
}

void OverlayWindow::set_shared_mouse(bool enabled) {
    shared_mouse_ = enabled;
    update_mouse_passthrough();
}

}
