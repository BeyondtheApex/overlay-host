#include <overlay/cef_input_adapter.h>

#if defined(_WIN32)

#include <cstdlib>
#include <iostream>

namespace overlay {

std::string CefInputAdapter::utf8_from_wide(const std::wstring& value) {
    if (value.empty()) return {};
    const int size = WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (size <= 0) return {};
    std::string result(static_cast<size_t>(size), '\0');
    WideCharToMultiByte(CP_UTF8, 0, value.data(), static_cast<int>(value.size()), result.data(), size, nullptr, nullptr);
    return result;
}

uint32_t CefInputAdapter::cef_modifiers() {
    uint32_t modifiers = 0;
    if (GetKeyState(VK_SHIFT) & 0x8000) modifiers |= 1u << 1;
    if (GetKeyState(VK_CONTROL) & 0x8000) modifiers |= 1u << 2;
    if (GetKeyState(VK_MENU) & 0x8000) modifiers |= 1u << 3;
    if ((GetKeyState(VK_LWIN) & 0x8000) || (GetKeyState(VK_RWIN) & 0x8000)) modifiers |= 1u << 7;
    return modifiers;
}

void CefInputAdapter::transition_focus(std::optional<ovl_id> previous, std::optional<ovl_id> next) {
    if (previous && (!next || *previous != *next)) {
        cef_.cancel_ime_composition(*previous);
        cef_.set_focus(*previous, false);
    }
    if (next && (!previous || *previous != *next)) cef_.set_focus(*next, true);
}

void CefInputAdapter::place_ime_windows(HWND hwnd, const RECT& caret) const {
    HIMC context = ImmGetContext(hwnd);
    if (!context) return;
    COMPOSITIONFORM composition{};
    composition.dwStyle = CFS_POINT;
    composition.ptCurrentPos = {caret.left, caret.bottom};
    ImmSetCompositionWindow(context, &composition);
    CANDIDATEFORM candidate{};
    candidate.dwIndex = 0;
    candidate.dwStyle = CFS_CANDIDATEPOS;
    candidate.ptCurrentPos = {caret.left, caret.bottom};
    ImmSetCandidateWindow(context, &candidate);
    ImmReleaseContext(hwnd, context);
}

void CefInputAdapter::handle_native_message(ovl_id page, HWND hwnd, uint32_t message, uintptr_t wparam,
                                            intptr_t lparam, std::optional<RECT> caret_rect) {
    if (!page || !hwnd) return;
    if (std::getenv("OVERLAY_INPUT_TRACE")) {
        const HIMC ime_context = ImmGetContext(hwnd);
        std::cerr << "cef-native-input page=" << page << " message=" << message
                  << " wparam=" << wparam << " lparam=" << lparam
                  << " ime-context=" << ime_context << '\n';
        if (ime_context) ImmReleaseContext(hwnd, ime_context);
    }
    ImeState& state = ime_[hwnd];
    if (message == WM_IME_STARTCOMPOSITION) {
        state.composing = true;
        if (caret_rect) place_ime_windows(hwnd, *caret_rect);
        return;
    }
    if (message == WM_IME_COMPOSITION) {
        if (caret_rect) place_ime_windows(hwnd, *caret_rect);
        HIMC context = ImmGetContext(hwnd);
        if (!context) return;
        const auto composition_text = [&](DWORD kind) {
            const LONG bytes = ImmGetCompositionStringW(context, kind, nullptr, 0);
            if (bytes <= 0) return std::wstring{};
            std::wstring value(static_cast<size_t>(bytes) / sizeof(wchar_t), L'\0');
            ImmGetCompositionStringW(context, kind, value.data(), bytes);
            return value;
        };
        const LONG cursor = ImmGetCompositionStringW(context, GCS_CURSORPOS, nullptr, 0);
        const int position = cursor < 0 ? 0 : static_cast<int>(cursor);
        if (lparam & GCS_COMPSTR) {
            cef_.send_ime_composition(page, utf8_from_wide(composition_text(GCS_COMPSTR)), position, position, false);
        }
        if (lparam & GCS_RESULTSTR) {
            const std::wstring committed = composition_text(GCS_RESULTSTR);
            cef_.send_ime_composition(page, utf8_from_wide(committed), 0, 0, true);
            state.pending_commit_chars += committed;
        }
        ImmReleaseContext(hwnd, context);
        return;
    }
    if (message == WM_IME_ENDCOMPOSITION) {
        cef_.send_ime_composition(page, {}, 0, 0, false);
        state.composing = false;
        return;
    }
    if (message == WM_CHAR || message == WM_SYSCHAR) {
        const wchar_t character = static_cast<wchar_t>(wparam);
        if (message == WM_CHAR && !state.pending_commit_chars.empty()) {
            if (state.pending_commit_chars.front() == character) {
                state.pending_commit_chars.erase(state.pending_commit_chars.begin());
                return;
            }
            state.pending_commit_chars.clear();
        }
        cef_.send_key_event(page, 0, 0, false, cef_modifiers(), static_cast<uint32_t>(wparam),
                            message == WM_SYSCHAR);
        return;
    }
    const bool key_up = message == WM_KEYUP || message == WM_SYSKEYUP;
    const uint32_t scan_code = static_cast<uint32_t>((lparam >> 16) & 0xff) |
        ((lparam & (1 << 24)) ? 0xe000u : 0u);
    cef_.send_key_event(page, static_cast<uint32_t>(wparam), scan_code, key_up, cef_modifiers(), 0,
                        message == WM_SYSKEYDOWN || message == WM_SYSKEYUP);
}

} // namespace overlay

#endif
