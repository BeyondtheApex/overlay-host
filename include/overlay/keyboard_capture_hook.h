#pragma once

#if defined(_WIN32)

#include <Windows.h>

#include <cstdint>
#include <string>
#include <bitset>
#include <functional>
#include <atomic>
#include <thread>

namespace overlay::platform {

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
    bool enabled() const { return enabled_.load(std::memory_order_relaxed); }

private:
    static LRESULT CALLBACK hook_proc(int code, WPARAM wparam, LPARAM lparam);
    LRESULT handle_key(WPARAM message, const KBDLLHOOKSTRUCT& key);

    HHOOK hook_{};
    std::atomic_bool enabled_{};
    std::thread thread_;
    DWORD thread_id_{};
    KeySink sink_;
    std::bitset<512> swallowed_keys_;
    std::bitset<512> forwarded_keys_;
    static thread_local KeyboardCaptureHook* instance_;
};

} // namespace overlay::platform

#endif
