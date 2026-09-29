#pragma once

#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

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
    void update_mouse_passthrough();
    std::vector<InputEvent> drain_input_events();
    void set_hit_test_callback(std::function<bool(int, int)> callback);
    void set_mouse_callback(std::function<void(uint32_t, uintptr_t, intptr_t)> callback);
    intptr_t handle_message(void* window, uint32_t message, uintptr_t wparam, intptr_t lparam);
    bool should_close() const { return should_close_; }
    void* native_handle() const { return window_; }

private:
    void* window_{nullptr};
    bool should_close_{false};
    std::mutex input_mutex_;
    std::vector<InputEvent> input_events_;
    std::function<bool(int, int)> hit_test_callback_;
    std::function<void(uint32_t, uintptr_t, intptr_t)> mouse_callback_;
    bool mouse_passthrough_{false};
    bool capture_protected_{false};
};

}
