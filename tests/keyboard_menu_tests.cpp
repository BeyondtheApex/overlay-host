#include <overlay/keyboard_capture_hook.h>
#include <overlay/input_router.h>
#include <overlay/overlay_window.h>
#include <overlay/surface_window.h>

#include <atomic>
#include <iostream>
#include <stdexcept>
#include <vector>

namespace {
constexpr ULONG_PTR kInputTag = 0x4f564d54;
int menu_requests{};
int system_characters{};
LRESULT CALLBACK foreground_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    if (message == WM_SYSCOMMAND && (wparam & 0xfff0) == SC_KEYMENU) {
        ++menu_requests;
        return 0; // Observe without entering a modal menu loop or making sound.
    }
    if (message == WM_SYSCHAR) { ++system_characters; return 0; }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}
void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
void pump() {
    const auto until = GetTickCount64() + 80;
    do {
        MSG message;
        while (PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
        Sleep(1);
    } while (GetTickCount64() < until);
}
INPUT key(WORD vk, bool up = false) {
    INPUT event{};
    event.type = INPUT_KEYBOARD;
    event.ki.wVk = vk;
    event.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    event.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
    if (vk == VK_RMENU) event.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
    event.ki.dwExtraInfo = kInputTag;
    return event;
}
void send(std::initializer_list<INPUT> events) {
    std::vector<INPUT> input(events);
    require(SendInput(static_cast<UINT>(input.size()), input.data(), sizeof(INPUT)) == input.size(), "SendInput failed");
    pump();
}
}

int main() {
    const HWND previous = GetForegroundWindow();
    WNDCLASSW cls{};
    cls.lpfnWndProc = foreground_proc;
    cls.hInstance = GetModuleHandleW(nullptr);
    cls.lpszClassName = L"Overlay.KeyboardMenuRegression";
    if (!RegisterClassW(&cls)) return 77;
    HWND foreground = CreateWindowW(cls.lpszClassName, L"Keyboard menu regression", WS_OVERLAPPEDWINDOW,
                                    30, 30, 320, 160, nullptr, nullptr, cls.hInstance, nullptr);
    if (!foreground) return 77;
    int result = 0;
    try {
        overlay::platform::SurfaceWindow native;
        require(native.create(L"Native message regression", 0, 0, 64, 64), "create native fixture");
        std::vector<uint32_t> messages;
        native.set_keyboard_callback([&](uint32_t message, uintptr_t, intptr_t) { messages.push_back(message); });
        SendMessageW(static_cast<HWND>(native.native_handle()), WM_SYSKEYDOWN, 'S', 1 | (1 << 29));
        SendMessageW(static_cast<HWND>(native.native_handle()), WM_SYSCHAR, 's', 1 | (1 << 29));
        SendMessageW(static_cast<HWND>(native.native_handle()), WM_SYSKEYUP, 'S', 1 | (1 << 29));
        require(messages == std::vector<uint32_t>{WM_SYSKEYDOWN, WM_SYSCHAR, WM_SYSKEYUP},
                "native system characters must reach the same input path as system keys");
        std::cout << "PASS native WM_SYSCHAR routing\n";

        messages.clear();
        const auto previous_extra = SetMessageExtraInfo(static_cast<LPARAM>(overlay::platform::kMenuMaskTag));
        for (const UINT message : {WM_KEYDOWN, WM_KEYUP, WM_SYSKEYDOWN, WM_SYSKEYUP})
            SendMessageW(static_cast<HWND>(native.native_handle()), message, overlay::platform::kMenuMaskKey, 1);
        SetMessageExtraInfo(previous_extra);
        require(messages.empty(), "private menu masking must not reach the native input callback");
        std::cout << "PASS native private menu-mask filtering\n";

        ShowWindow(foreground, SW_SHOWNORMAL);
        SetForegroundWindow(foreground);
        pump();
        if (GetForegroundWindow() != foreground) result = 77;
        else {
            std::atomic_int captured{}, masks_routed{};
            std::atomic_bool accept{true};
            overlay::platform::KeyboardCaptureHook capture;
            require(capture.install([&](const auto& event) {
                if (overlay::platform::is_menu_mask_key(event.code, event.extra_information)) ++masks_routed;
                if (event.extra_information != kInputTag) return false;
                if (!accept) return false;
                if (event.flags & overlay::InputFlagCaptured) ++captured;
                return true;
            }), "install capture hook");
            send({key(VK_LMENU), key(VK_LMENU, true)});
            require(menu_requests > 0, "fixture must reproduce a bare Alt menu request");
            capture.set_global_bindings({{'S', 4}});
            for (WORD alt : {VK_LMENU, VK_RMENU}) {
                captured = menu_requests = system_characters = 0;
                send({key(alt), key('S'), key('S', true), key(alt, true)});
                std::cout << "alt=" << alt << " captured=" << captured.load() << " menu=" << menu_requests
                          << " syschar=" << system_characters << '\n';
                require(captured == 2 && !system_characters, "global hotkey must capture the S pair");
                require(menu_requests == 0, "captured Alt hotkey must not activate the foreground menu on Alt release");
                menu_requests = 0;
                send({key(alt), key(alt, true)});
                require(menu_requests > 0, "an ordinary Alt tap must retain its menu behavior");
            }
            menu_requests = system_characters = 0;
            send({key(VK_LMENU), key('S'), key('S')});
            send({key('S', true), key('S'), key('S', true), key(VK_LMENU, true)});
            require(!menu_requests && !system_characters, "repeats and repeated chords during one Alt hold must stay masked");
            require(!masks_routed, "the hook must not route its own menu masking");
            system_characters = 0;
            send({key(VK_LMENU), key('Q'), key('Q', true), key(VK_LMENU, true)});
            require(system_characters > 0, "unbound Alt chords must retain their system-character path");
            accept = false;
            system_characters = 0;
            send({key(VK_LMENU), key('S'), key('S', true), key(VK_LMENU, true)});
            require(system_characters > 0, "a rejected shortcut must retain its original system path");
            std::cout << "PASS captured Alt shortcut does not leak menu activation\n";
            std::cout << "PASS plain Alt, unbound chords, queue rejection, repeats and private mask filtering\n";
        }
    } catch (const std::exception& error) { std::cerr << error.what() << '\n'; result = 1; }
    DestroyWindow(foreground);
    if (previous && IsWindow(previous)) SetForegroundWindow(previous);
    UnregisterClassW(cls.lpszClassName, cls.hInstance);
    return result;
}
