#pragma once

#if defined(_WIN32)

#include <overlay/abi.h>
#include <overlay/cef_runtime.h>

#include <Windows.h>

#include <optional>
#include <string>
#include <unordered_map>

namespace overlay {

// The only host component that translates real Windows keyboard/IME messages
// into CEF input. Raw Input is deliberately not accepted here.
class CefInputAdapter final {
public:
    explicit CefInputAdapter(CefRuntime& cef) : cef_(cef) {}

    // Expose the underlying runtime for host-side routing that must inject a
    // key exactly once after an overlay input method declines it.
    CefRuntime& runtime() { return cef_; }
    const CefRuntime& runtime() const { return cef_; }

    void transition_focus(std::optional<ovl_id> previous, std::optional<ovl_id> next);
    void handle_native_message(ovl_id page, HWND hwnd, uint32_t message, uintptr_t wparam,
                               intptr_t lparam, std::optional<RECT> caret_rect);

private:
    struct ImeState {
        bool composing{};
        std::wstring pending_commit_chars;
    };

    static std::string utf8_from_wide(const std::wstring& value);
    static uint32_t cef_modifiers();
    void place_ime_windows(HWND hwnd, const RECT& caret) const;

    CefRuntime& cef_;
    std::unordered_map<HWND, ImeState> ime_;
};

} // namespace overlay

#endif
