#include <overlay/input_coordinator.h>
#include <overlay/keyboard_capture_hook.h>
#include <overlay/overlay_window.h>

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <atomic>

namespace {
int downstream_f24{};
LRESULT CALLBACK observer(int code, WPARAM message, LPARAM data) {
    if (code == HC_ACTION && reinterpret_cast<KBDLLHOOKSTRUCT*>(data)->vkCode == VK_F24) ++downstream_f24;
    return CallNextHookEx(nullptr, code, message, data);
}
void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
INPUT key(WORD vk, bool pressed = true) {
    INPUT event{};
    event.type = INPUT_KEYBOARD;
    event.ki.wVk = vk;
    event.ki.wScan = static_cast<WORD>(MapVirtualKeyW(vk, MAPVK_VK_TO_VSC));
    event.ki.dwFlags = pressed ? 0 : KEYEVENTF_KEYUP;
    return event;
}
void send(std::initializer_list<INPUT> events) {
    std::vector<INPUT> copy(events);
    require(SendInput(static_cast<UINT>(copy.size()), copy.data(), sizeof(INPUT)) == copy.size(), "SendInput failed");
}
}

int main() {
    // This test uses the real Windows hook/Raw Input path. Only F24 is passed
    // through; ordinary text keys are sent while capture is active.
    overlay::platform::OverlayWindow window;
    if (!window.create(L"Overlay keyboard regression", 0, 0, 32, 32)) return 77;
    HHOOK watch = SetWindowsHookExW(WH_KEYBOARD_LL, observer, GetModuleHandleW(nullptr), 0);
    if (!watch) return 77;
    int result = 0;
    try {
        overlay::InputRouter router;
        overlay::CefRuntime cef;
        overlay::InputCoordinator input(router, cef);
        overlay::platform::KeyboardCaptureHook capture;
        std::atomic_bool accept{true};
        std::atomic_int captured{};
        std::string error;
        require(capture.install([&](const auto& event) {
            if (!accept) return false;
            if (!window.enqueue_captured_key(event)) return false;
            ++captured;
            return true;
        }, &error), error.c_str());
        input.set_desktop_focus_handler([&](bool enabled) { capture.set_enabled(enabled); });
        const overlay::InputTarget desktop{1, 2, 3, overlay::InputDomain::DesktopOverlay};
        const overlay::InputTarget native{4, 5, 6, overlay::InputDomain::NativeWindow};
        std::vector<overlay::RoutedInputEvent> routed;
        router.subscribe(overlay::input_kind_mask(overlay::RoutedInputKind::Keyboard), 0, true,
            [&](const auto& event) { routed.push_back(event); return true; });
        auto pump = [&] {
            const auto end = GetTickCount64() + 100;
            do { window.pump_messages(); Sleep(1); } while (GetTickCount64() < end);
            for (const auto& event : window.drain_input_events()) {
                if (event.kind != overlay::platform::InputEventKind::Keyboard) continue;
                input.dispatch_raw({overlay::RoutedInputKind::Keyboard, event.flags, event.code,
                    event.value_x, event.value_y, event.timestamp, 0, !(event.flags & RI_KEY_BREAK)});
            }
        };
        auto reset = [&] { routed.clear(); captured = 0; downstream_f24 = 0; };

        send({key(VK_F24), key(VK_F24, false)}); pump();
        require(routed.size() == 2 && captured == 0 && downstream_f24 == 2, "unfocused Raw Input must pass through exactly once");
        require(routed.front().page == 0, "unfocused events must have no view destination");
        std::cout << "PASS unfocused: 2 raw events, 0 captured, 2 downstream\n";

        reset(); input.activate_overlay(desktop);
        send({key(VK_F24), key(VK_F24, false)}); pump();
        require(routed.size() == 2 && captured == 2 && downstream_f24 == 0, "captured keys must reach the router once and never leak downstream");
        require(routed.front().page == desktop.page && !(routed.front().flags & OVL_INPUT_FLAG_TEXT_TARGET), "view focus must not imply text focus");
        std::cout << "PASS view: 2 queued events, 0 downstream, no IME text flag\n";

        reset();
        std::thread stalled_sender([] {
            Sleep(10);
            send({key(VK_F24), key(VK_F24, false)});
        });
        Sleep(100); // no UI message pumping: callback must still complete
        const bool queued_while_stalled = captured.load() == 2 && downstream_f24 == 0;
        pump(); stalled_sender.join();
        require(queued_while_stalled, "UI stall must not block capture/queueing");
        require(routed.size() == 2, "captured keys must survive a UI stall exactly once");
        std::cout << "PASS dedicated hook queues while UI thread is stalled\n";

        reset(); input.set_shared_input(true);
        require(!capture.enabled() && input.active_target() == desktop, "shared input must keep the View target and disable capture");
        send({key(VK_F24), key(VK_F24, false)}); pump();
        require(routed.size() == 2 && routed.front().page == desktop.page && captured == 0 && downstream_f24 == 2,
            "shared input must deliver Raw Input to the View and forward both keys downstream");
        input.note_overlay_pointer(false);
        require(input.active_target() == desktop, "outside click must retain the View target in shared mode");
        reset(); send({key(VK_F24), key(VK_F24, false)}); pump();
        require(routed.size() == 2 && routed.front().page == desktop.page && captured == 0 && downstream_f24 == 2,
            "shared input must remain dual-routed after an outside click");
        input.set_shared_input(false);
        require(!input.active_target() && !capture.enabled(), "disabling after an outside click must restore outside blur");
        reset(); input.activate_overlay(desktop); input.set_shared_input(true);
        input.note_overlay_pointer(false); input.note_overlay_pointer(true);
        input.set_shared_input(false);
        require(input.active_target() == desktop && capture.enabled(), "returning to the View before disabling must restore exclusive capture");
        std::cout << "PASS boolean shared input, outside click and restored exclusive focus\n";

        reset(); input.set_page_text_focus(desktop.page, true);
        send({key('A'), key('A', false)}); pump();
        require(routed.size() == 2 && captured == 2 && (routed.front().flags & OVL_INPUT_FLAG_TEXT_TARGET), "text field must receive exactly one IME-targeted press/release");
        const std::string plain = routed.front().text;
        require(plain == "a" || plain == "A", "text translation missing");
        reset(); send({key(VK_LSHIFT), key('A'), key('A', false), key(VK_LSHIFT, false)}); pump();
        require(routed.size() == 4 && routed[1].text != plain && !routed[1].text.empty(), "captured Shift must affect text");
        require((routed[1].modifiers & overlay::InputModifierShift) && router.current_modifiers() == 0, "Shift press/release state must balance");
        reset(); send({key(VK_LCONTROL), key('A'), key('A', false), key(VK_LCONTROL, false)}); pump();
        require(routed.size() == 4 && routed[1].text.empty() && (routed[1].modifiers & overlay::InputModifierControl), "Ctrl+A must not insert text");
        reset(); send({key(VK_CAPITAL), key(VK_CAPITAL, false), key('A'), key('A', false)}); pump();
        require(routed.size() == 4 && routed[2].text != plain && !routed[2].text.empty(), "captured CapsLock must affect text");
        send({key(VK_CAPITAL), key(VK_CAPITAL, false)}); pump();
        std::cout << "PASS text target, Shift, Ctrl shortcut, CapsLock\n";

        reset(); input.clear_overlay();
        send({key(VK_F24), key(VK_F24, false)}); pump();
        require(!capture.enabled() && routed.size() == 2 && captured == 0 && downstream_f24 == 2 && !routed.front().page, "blur must restore pass-through and remove the view target");
        require(!input.text_focused(desktop.page), "blur must clear text focus");

        reset(); input.activate_overlay(desktop);
        send({key(VK_F24)}); pump(); input.clear_overlay();
        send({key(VK_F24), key(VK_F24, false)}); pump();
        require(routed.size() == 3 && captured == 3 && downstream_f24 == 0, "held captured key repeats/release must remain suppressed across blur");
        reset(); send({key(VK_F24)}); pump(); input.activate_overlay(desktop);
        send({key(VK_F24), key(VK_F24, false)}); pump();
        require(routed.size() == 3 && captured == 0 && downstream_f24 == 3, "held pass-through key repeats/release must not be stolen on focus");
        std::cout << "PASS blur and held-key pairing across focus changes\n";

        reset(); send({key(VK_LCONTROL)}); pump();
        input.activate_native(native);
        send({key(VK_LCONTROL, false)}); pump();
        require(router.current_modifiers() == 0, "captured Ctrl release after native focus must not leave modifiers stuck");
        input.native_window_lost_focus(native.output);

        reset(); input.activate_overlay(desktop); accept = false;
        send({key(VK_F24), key(VK_F24, false)}); pump();
        require(routed.size() == 2 && captured == 0 && downstream_f24 == 2, "queue rejection must leave new keys on the Raw Input path");
        input.clear_overlay();
        std::cout << "PASS native focus release and queue-rejection pass-through\n";
    } catch (const std::exception& error) {
        std::cerr << "FAIL: " << error.what() << '\n';
        result = 1;
    }
    UnhookWindowsHookEx(watch);
    return result;
}
