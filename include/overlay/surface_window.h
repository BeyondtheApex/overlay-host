#pragma once

#include <cstdint>
#include <functional>
#include <string>

namespace overlay::platform {

// An activatable, borderless HWND used as an Output consumer. It deliberately
// owns no rendering state: its DirectComposition target is supplied by host.
class SurfaceWindow final {
public:
    SurfaceWindow() = default;
    ~SurfaceWindow();
    SurfaceWindow(const SurfaceWindow&) = delete;
    SurfaceWindow& operator=(const SurfaceWindow&) = delete;

    bool create(const wchar_t* title, int x, int y, int width, int height);
    void destroy();
    void show();
    void hide();
    void minimize();
    void maximize();
    void restore();
    bool maximized() const;
    void resize(int x, int y, int width, int height);
    bool set_capture_protection(bool enabled, std::string* error = nullptr);
    bool capture_protected() const { return capture_protected_; }
    void pump_messages();
    bool should_close() const { return should_close_; }
    bool visible() const { return visible_; }
    bool minimized() const { return minimized_; }
    void* native_handle() const { return window_; }

    void set_mouse_callback(std::function<void(uint32_t, uintptr_t, intptr_t)> callback);
    void set_keyboard_callback(std::function<void(uint32_t, uintptr_t, intptr_t)> callback);
    void set_resize_callback(std::function<void(uint32_t, uint32_t)> callback);
    void set_close_callback(std::function<void()> callback);
    void set_hit_test_callback(std::function<intptr_t(int, int)> callback);

    intptr_t handle_message(void* native_window, uint32_t message, uintptr_t wparam, intptr_t lparam);

private:
    void* window_{};
    bool should_close_{};
    bool visible_{};
    bool minimized_{};
    std::function<void(uint32_t, uintptr_t, intptr_t)> mouse_callback_;
    std::function<void(uint32_t, uintptr_t, intptr_t)> keyboard_callback_;
    std::function<void(uint32_t, uint32_t)> resize_callback_;
    std::function<void()> close_callback_;
    std::function<intptr_t(int, int)> hit_test_callback_;
    bool capture_protected_{};
};

} // namespace overlay::platform
