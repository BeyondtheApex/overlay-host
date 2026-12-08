#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>
#include <array>
#include <atomic>

namespace overlay::platform {

enum class InputEventKind : uint32_t {
    MouseMove,
    MouseButton,
    MouseWheel,
    Keyboard
};

struct InputEvent {
    InputEventKind kind{};
    uint32_t flags{};
    uint32_t code{};
    int32_t value_x{};
    int32_t value_y{};
    uint64_t timestamp{};
    int32_t screen_x{};
    int32_t screen_y{};
    // Preserve the platform's opaque input tag for source correlation.
    uint64_t extra_information{};
};

class OverlayWindow final {
public:
    OverlayWindow() = default;
    ~OverlayWindow();

    OverlayWindow(const OverlayWindow&) = delete;
    OverlayWindow& operator=(const OverlayWindow&) = delete;

    bool create(const wchar_t* title, int x, int y, int width, int height);
    void destroy();
    void show();
    void hide();
    void resize(int x, int y, int width, int height);
    bool set_capture_protection(bool enabled, std::string* error = nullptr);
    bool capture_protected() const { return capture_protected_; }
    void pump_messages();
    void wake();
    void wait_for_work(uint32_t milliseconds);
    void update_mouse_passthrough();
    void set_shared_mouse(bool enabled);
    std::vector<InputEvent> drain_input_events();
    bool enqueue_input_event(const InputEvent& event);
    // Single hook-thread producer, single main-thread consumer; never waits
    // for the UI mutex or allocates from the low-level keyboard callback.
    bool enqueue_captured_key(const InputEvent& event);
    void set_hit_test_callback(std::function<bool(int, int)> callback);
    void set_mouse_callback(std::function<void(uint32_t, uintptr_t, intptr_t)> callback);
    void set_clipboard_callback(std::function<void()> callback);
    intptr_t handle_message(void* window, uint32_t message, uintptr_t wparam, intptr_t lparam);
    bool should_close() const { return should_close_; }
    void* native_handle() const { return window_; }

private:
    void* window_{nullptr};
    void* wake_event_{nullptr};
    bool should_close_{false};
    std::mutex input_mutex_;
    std::vector<InputEvent> input_events_;
    static constexpr size_t kCapturedKeyCapacity = 4096;
    std::array<InputEvent, kCapturedKeyCapacity> captured_keys_{};
    std::atomic<size_t> captured_read_{};
    std::atomic<size_t> captured_write_{};
    std::function<bool(int, int)> hit_test_callback_;
    std::function<void(uint32_t, uintptr_t, intptr_t)> mouse_callback_;
    std::function<void()> clipboard_callback_;
    bool mouse_passthrough_{false};
    bool shared_mouse_{false};
    bool capture_protected_{false};
};

}
