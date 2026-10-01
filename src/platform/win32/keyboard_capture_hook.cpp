#include <overlay/keyboard_capture_hook.h>
#include <overlay/overlay_window.h>

#if defined(_WIN32)

#include <string>
#include <future>

namespace overlay::platform {

thread_local KeyboardCaptureHook* KeyboardCaptureHook::instance_{};

KeyboardCaptureHook::~KeyboardCaptureHook() {
    if (thread_.joinable()) {
        set_enabled(false);
        PostThreadMessageW(thread_id_, WM_QUIT, 0, 0);
        thread_.join();
    }
}

void KeyboardCaptureHook::set_enabled(bool enabled) {
    enabled_.store(enabled, std::memory_order_relaxed);
}

bool KeyboardCaptureHook::install(KeySink sink, std::string* error) {
    if (thread_.joinable()) return true;
    if (!sink) {
        if (error) *error = "keyboard capture requires an input queue";
        return false;
    }
    sink_ = std::move(sink);
    std::promise<DWORD> startup;
    auto ready = startup.get_future();
    thread_ = std::thread([this, startup = std::move(startup)]() mutable {
        // Establish the queue before publishing readiness so shutdown can
        // always post WM_QUIT. This thread never renders or waits for the UI.
        MSG message{};
        PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
        thread_id_ = GetCurrentThreadId();
        instance_ = this;
        hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, hook_proc, GetModuleHandleW(nullptr), 0);
        const DWORD failure = hook_ ? ERROR_SUCCESS : GetLastError();
        startup.set_value(failure);
        if (hook_) {
            while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
            UnhookWindowsHookEx(hook_);
            hook_ = nullptr;
        }
        instance_ = nullptr;
    });
    const DWORD failure = ready.get();
    if (failure != ERROR_SUCCESS) {
        thread_.join();
        if (error) *error = "failed to install the low-level keyboard hook: " + std::to_string(failure);
        return false;
    }
    return true;
}

LRESULT CALLBACK KeyboardCaptureHook::hook_proc(int code, WPARAM wparam, LPARAM lparam) {
    if (code == HC_ACTION && instance_ && lparam)
        return instance_->handle_key(wparam, *reinterpret_cast<const KBDLLHOOKSTRUCT*>(lparam));
    return CallNextHookEx(instance_ ? instance_->hook_ : nullptr, code, wparam, lparam);
}

LRESULT KeyboardCaptureHook::handle_key(WPARAM message, const KBDLLHOOKSTRUCT& key) {
    const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
    const bool up = message == WM_KEYUP || message == WM_SYSKEYUP;
    if (!down && !up) return CallNextHookEx(hook_, HC_ACTION, message, reinterpret_cast<LPARAM>(&key));

    const uint32_t identity = (key.vkCode & 0xffu) | ((key.flags & LLKHF_EXTENDED) ? 0x100u : 0u);
    const bool paired = swallowed_keys_.test(identity);
    // Keep repeats/release with the recipient of the initial press,
    // even when focus changes while a key is held.
    if (paired || (enabled() && down && !forwarded_keys_.test(identity))) {
        InputEvent event{};
        event.kind = InputEventKind::Keyboard;
        event.flags = (up ? RI_KEY_BREAK : RI_KEY_MAKE) | ((key.flags & LLKHF_EXTENDED) ? RI_KEY_E0 : 0);
        event.code = key.vkCode;
        // Match RAWKEYBOARD's generic modifier virtual keys across sources.
        if (event.code == VK_LSHIFT || event.code == VK_RSHIFT) event.code = VK_SHIFT;
        else if (event.code == VK_LCONTROL || event.code == VK_RCONTROL) event.code = VK_CONTROL;
        else if (event.code == VK_LMENU || event.code == VK_RMENU) event.code = VK_MENU;
        event.value_x = (key.scanCode & 0xffu) | ((key.flags & LLKHF_EXTENDED) ? 0xe000u : 0u);
        const auto now = GetTickCount64();
        event.timestamp = now - static_cast<DWORD>(static_cast<DWORD>(now) - key.time);
        // Suppression prevents WM_INPUT too. Preserve our copy first, and
        // leave a new press on the Windows path if the queue rejects it.
        bool queued = false;
        try { queued = sink_(event); } catch (...) {}
        if (queued || paired) {
            swallowed_keys_.set(identity, down);
            return 1;
        }
    }
    forwarded_keys_.set(identity, down);
    return CallNextHookEx(hook_, HC_ACTION, message, reinterpret_cast<LPARAM>(&key));
}

} // namespace overlay::platform

#endif
