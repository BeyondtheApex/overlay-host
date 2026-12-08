#pragma once

#if defined(_WIN32)

#include <Windows.h>

#include <cstdint>
#include <string>
#include <bitset>
#include <functional>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <thread>
#include <array>
#include <vector>
#include <utility>

namespace overlay::platform {

// An unassigned VK marks a consumed Alt chord for Windows' menu state. Never
// expose these synthetic events to shortcuts, input methods or CEF Pages.
inline constexpr uint32_t kMenuMaskKey = 0xe8;
inline constexpr ULONG_PTR kMenuMaskTag = 0x4f564d4b;
inline bool is_menu_mask_key(uint32_t key, uint64_t extra_information) {
    return key == kMenuMaskKey && extra_information == kMenuMaskTag;
}

struct InputEvent;

class KeyboardCaptureHook final {
public:
    using KeySink = std::function<bool(const InputEvent&)>;
    KeyboardCaptureHook() = default;
    ~KeyboardCaptureHook();

    KeyboardCaptureHook(const KeyboardCaptureHook&) = delete;
    KeyboardCaptureHook& operator=(const KeyboardCaptureHook&) = delete;

    // Runs on the hook's message thread. The sink must be non-blocking and
    // only queue a copy; browser/plugin work belongs to the consumer thread.
    bool install(KeySink sink, std::string* error = nullptr);
    void set_enabled(bool enabled);
    void set_global_bindings(const std::vector<std::pair<uint32_t, uint32_t>>& bindings);
    bool enabled() const { return enabled_.load(std::memory_order_relaxed); }
    DWORD last_error() const { return last_error_.load(std::memory_order_relaxed); }
    bool observes_modifiers() const { return observing_.load(std::memory_order_relaxed); }

private:
    static LRESULT CALLBACK hook_proc(int code, WPARAM wparam, LPARAM lparam);
    LRESULT handle_key(WPARAM message, const KBDLLHOOKSTRUCT& key);
    void refresh_hook();
    void request_refresh();

    HHOOK hook_{};
    std::atomic_bool enabled_{};
    std::atomic_bool has_global_{};
    std::atomic_bool observing_{};
    std::atomic<DWORD> last_error_{};
    std::array<uint16_t, 256> global_masks_{}; // Hook thread only.
    std::array<uint16_t, 256> pending_global_masks_{}; // refresh_mutex_.
    std::thread thread_;
    DWORD thread_id_{};
    KeySink sink_;
    std::bitset<512> swallowed_keys_;
    std::bitset<512> forwarded_keys_;
    std::bitset<256> modifier_keys_;
    std::mutex refresh_mutex_;
    std::condition_variable refresh_done_;
    uint64_t requested_refresh_{};
    uint64_t completed_refresh_{};
    static thread_local KeyboardCaptureHook* instance_;
};

} // namespace overlay::platform

#endif
