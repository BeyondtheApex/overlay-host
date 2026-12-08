#include <overlay/keyboard_capture_hook.h>
#include <overlay/input_router.h>
#include <overlay/overlay_window.h>

#if defined(_WIN32)

#include <algorithm>
#include <string>
#include <future>

namespace overlay::platform {

namespace {
constexpr UINT kRefreshHook = WM_APP + 34;
uint32_t modifiers(const std::bitset<256>& keys) {
    return (keys.test(VK_SHIFT) || keys.test(VK_LSHIFT) || keys.test(VK_RSHIFT) ? 1u : 0u) |
           (keys.test(VK_CONTROL) || keys.test(VK_LCONTROL) || keys.test(VK_RCONTROL) ? 2u : 0u) |
           (keys.test(VK_MENU) || keys.test(VK_LMENU) || keys.test(VK_RMENU) ? 4u : 0u) |
           (keys.test(VK_LWIN) || keys.test(VK_RWIN) ? 8u : 0u);
}
}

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
    if (enabled && !thread_.joinable() && sink_) install(sink_);
    request_refresh();
}

void KeyboardCaptureHook::set_global_bindings(const std::vector<std::pair<uint32_t, uint32_t>>& bindings) {
    std::array<uint16_t, 256> masks{};
    bool any = false;
    for (const auto& [key, mods] : bindings) {
        if (!key || key >= global_masks_.size() || mods > 15) continue;
        masks[key] |= static_cast<uint16_t>(1u << mods);
        any = true;
    }
    { std::lock_guard lock(refresh_mutex_); pending_global_masks_ = masks; }
    has_global_.store(any, std::memory_order_release);
    if (any && !thread_.joinable() && sink_) install(sink_);
    request_refresh();
}

void KeyboardCaptureHook::request_refresh() {
    if (!thread_.joinable()) return;
    if (GetCurrentThreadId() == thread_id_) { refresh_hook(); return; }
    std::unique_lock lock(refresh_mutex_);
    const uint64_t request = ++requested_refresh_;
    if (!PostThreadMessageW(thread_id_, kRefreshHook, static_cast<WPARAM>(request), 0)) {
        last_error_.store(GetLastError(), std::memory_order_relaxed);
        return;
    }
    refresh_done_.wait(lock, [&] { return completed_refresh_ >= request; });
}

void KeyboardCaptureHook::refresh_hook() {
    { std::lock_guard lock(refresh_mutex_); global_masks_ = pending_global_masks_; }
    const bool needed = enabled_.load(std::memory_order_relaxed) ||
        has_global_.load(std::memory_order_acquire) || swallowed_keys_.any();
    if (needed && !hook_) {
        // A key pressed while the hook was physically removed belongs to
        // Windows until its release, even if Overlay gains focus meanwhile.
        forwarded_keys_.reset();
        modifier_keys_.reset();
        for (int key = 1; key < 256; ++key)
            if (GetAsyncKeyState(key) & 0x8000) forwarded_keys_.set(key);
        for (const int key : {VK_LSHIFT, VK_RSHIFT, VK_LCONTROL, VK_RCONTROL, VK_LMENU, VK_RMENU, VK_LWIN, VK_RWIN})
            modifier_keys_.set(key, (GetAsyncKeyState(key) & 0x8000) != 0);
        hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, hook_proc, GetModuleHandleW(nullptr), 0);
        last_error_.store(hook_ ? ERROR_SUCCESS : GetLastError(), std::memory_order_relaxed);
    } else if (!needed && hook_) {
        UnhookWindowsHookEx(hook_);
        hook_ = nullptr;
    }
    observing_.store(hook_ != nullptr, std::memory_order_relaxed);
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
        // Check installation now; normal idle state then physically unhooks.
        hook_ = SetWindowsHookExW(WH_KEYBOARD_LL, hook_proc, GetModuleHandleW(nullptr), 0);
        const DWORD failure = hook_ ? ERROR_SUCCESS : GetLastError();
        last_error_.store(failure, std::memory_order_relaxed);
        startup.set_value(failure);
        if (hook_) {
            refresh_hook();
            while (GetMessageW(&message, nullptr, 0, 0) > 0) {
                if (message.message == kRefreshHook) {
                    refresh_hook();
                    if (message.wParam) {
                        { std::lock_guard lock(refresh_mutex_);
                          completed_refresh_ = std::max(completed_refresh_, static_cast<uint64_t>(message.wParam)); }
                        refresh_done_.notify_all();
                    }
                }
                else DispatchMessageW(&message);
            }
            if (hook_) { UnhookWindowsHookEx(hook_); hook_ = nullptr; }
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
    if (is_menu_mask_key(key.vkCode, key.dwExtraInfo))
        return CallNextHookEx(hook_, HC_ACTION, message, reinterpret_cast<LPARAM>(&key));
    const bool down = message == WM_KEYDOWN || message == WM_SYSKEYDOWN;
    const bool up = message == WM_KEYUP || message == WM_SYSKEYUP;
    if (!down && !up) return CallNextHookEx(hook_, HC_ACTION, message, reinterpret_cast<LPARAM>(&key));

    const uint32_t scan_code = (key.scanCode & 0xffu) | ((key.flags & LLKHF_EXTENDED) ? 0xe000u : 0u);
    const uint32_t physical = physical_keyboard_key(key.vkCode, scan_code);
    if (physical < 256) modifier_keys_.set(physical, down);

    const uint32_t identity = physical | ((key.flags & LLKHF_EXTENDED) ? 0x100u : 0u);
    const bool paired = swallowed_keys_.test(identity);
    const bool forwarded = forwarded_keys_.test(identity) || forwarded_keys_.test(physical);
    // Keep repeats/release with the recipient of the initial press,
    // even when focus changes while a key is held.
    const uint32_t snapshot_modifiers = modifiers(modifier_keys_);
    uint32_t mods = snapshot_modifiers;
    if (physical == VK_SHIFT || physical == VK_LSHIFT || physical == VK_RSHIFT) mods &= ~1u;
    else if (physical == VK_CONTROL || physical == VK_LCONTROL || physical == VK_RCONTROL) mods &= ~2u;
    else if (physical == VK_MENU || physical == VK_LMENU || physical == VK_RMENU) mods &= ~4u;
    else if (physical == VK_LWIN || physical == VK_RWIN) mods &= ~8u;
    const bool global = physical < 256 &&
        (global_masks_[physical] & (1u << mods)) != 0;
    const bool alt = physical == VK_MENU || physical == VK_LMENU || physical == VK_RMENU;
    const bool modifier = physical == VK_SHIFT || physical == VK_CONTROL || alt ||
        (physical >= VK_LSHIFT && physical <= VK_RMENU) || physical == VK_LWIN || physical == VK_RWIN;
    const bool system_switch = physical == VK_TAB && (mods & 4u) && !(mods & ~5u);
    const auto queue_key = [&](uint32_t source) {
        InputEvent event{};
        event.kind = InputEventKind::Keyboard;
        event.flags = source | (up ? RI_KEY_BREAK : RI_KEY_MAKE) | ((key.flags & LLKHF_EXTENDED) ? RI_KEY_E0 : 0);
        event.code = key.vkCode;
        // Match RAWKEYBOARD's generic modifier virtual keys across sources.
        if (event.code == VK_LSHIFT || event.code == VK_RSHIFT) event.code = VK_SHIFT;
        else if (event.code == VK_LCONTROL || event.code == VK_RCONTROL) event.code = VK_CONTROL;
        else if (event.code == VK_LMENU || event.code == VK_RMENU) event.code = VK_MENU;
        event.value_x = static_cast<int32_t>(scan_code);
        event.value_y = static_cast<int32_t>(snapshot_modifiers);
        event.extra_information = key.dwExtraInfo;
        const auto now = GetTickCount64();
        event.timestamp = now - static_cast<DWORD>(static_cast<DWORD>(now) - key.time);
        try { return sink_(event); } catch (...) { return false; }
    };
    // Alt and Windows' Alt+Tab keep their system path unless explicitly bound.
    // Observing Alt is enough to finish Alt+letter holds without swallowing it.
    // A global modifier-only binding observes a key that still belongs to
    // Windows. Swallowing Ctrl here breaks every unrelated Ctrl+C/V chord.
    // Its ordinary Raw Input / native path still triggers the binding.
    if (paired || (down && !forwarded && ((global && !modifier) || (enabled() && !alt && !system_switch)))) {
        const bool queued = queue_key(InputFlagCaptured);
        if (queued || paired) {
            if (down && !paired && !modifier && (snapshot_modifiers & 4u) && !(snapshot_modifiers & 2u)) {
                // Alt itself belongs to Windows. Once we swallow its chord's
                // main key, mark Alt as used so releasing it is not a menu tap.
                INPUT mask[2]{};
                for (auto& event : mask) {
                    event.type = INPUT_KEYBOARD;
                    event.ki.wVk = kMenuMaskKey;
                    event.ki.dwExtraInfo = kMenuMaskTag;
                }
                mask[1].ki.dwFlags = KEYEVENTF_KEYUP;
                const UINT sent = SendInput(2, mask, sizeof(INPUT));
                if (sent != 2) {
                    const DWORD failure = GetLastError();
                    if (sent == 1) SendInput(1, &mask[1], sizeof(INPUT));
                    last_error_.store(failure ? failure : ERROR_ACCESS_DENIED, std::memory_order_relaxed);
                }
            }
            swallowed_keys_.set(identity, down);
            if (up && !enabled() && !has_global_.load(std::memory_order_relaxed))
                PostThreadMessageW(thread_id_, kRefreshHook, 0, 0);
            return 1;
        }
    }
    if (physical == VK_SHIFT || physical == VK_CONTROL || alt ||
        (physical >= VK_LSHIFT && physical <= VK_RMENU) || physical == VK_LWIN || physical == VK_RWIN)
        queue_key(InputFlagObserved);
    forwarded_keys_.set(identity, down);
    if (up) forwarded_keys_.reset(physical);
    return CallNextHookEx(hook_, HC_ACTION, message, reinterpret_cast<LPARAM>(&key));
}

} // namespace overlay::platform

#endif
