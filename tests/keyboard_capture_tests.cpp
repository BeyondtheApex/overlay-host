#include <overlay/input_coordinator.h>
#include <overlay/keyboard_capture_hook.h>
#include <overlay/hotkey_manager.h>
#include <overlay/overlay_window.h>

#include <chrono>
#include <iostream>
#include <stdexcept>
#include <vector>
#include <atomic>

namespace {
constexpr ULONG_PTR kTestInputTag = 0x4f564b54;
int downstream_f24{};
int downstream_alt_tab{};
int downstream_s{};
bool block_system_chord{};
bool probe_control_chord{};
int downstream_control{};
int downstream_control_letters{};
bool letters_have_control{true};
LRESULT CALLBACK observer(int code, WPARAM message, LPARAM data) {
    if (code == HC_ACTION && reinterpret_cast<KBDLLHOOKSTRUCT*>(data)->dwExtraInfo == kTestInputTag) {
        const auto vk = reinterpret_cast<KBDLLHOOKSTRUCT*>(data)->vkCode;
        if (vk == VK_F24) ++downstream_f24;
        if (vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU || vk == VK_TAB) ++downstream_alt_tab;
        if (vk == 'S') ++downstream_s;
        if (probe_control_chord) {
            if (vk == VK_CONTROL || vk == VK_LCONTROL || vk == VK_RCONTROL) ++downstream_control;
            if (vk == 'C' || vk == 'V' || vk == 'A') {
                ++downstream_control_letters;
                if (message == WM_KEYDOWN)
                    letters_have_control = letters_have_control && (GetAsyncKeyState(VK_CONTROL) & 0x8000);
                // Observe after the production hook, without copying/pasting
                // or selecting content in the user's foreground application.
                return 1;
            }
        }
        // Observe production pass-through without switching the user's apps.
        if (block_system_chord && (vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU || vk == VK_TAB || vk == 'S')) return 1;
    }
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
    event.ki.dwExtraInfo = kTestInputTag;
    if (vk == VK_RMENU || vk == VK_RCONTROL) event.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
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
            // Ignore and pass through the user's real keyboard input while
            // this regression exercises only its explicitly tagged events.
            if (event.extra_information != kTestInputTag) return false;
            if (!accept) return false;
            if (!window.enqueue_captured_key(event)) return false;
            if (event.flags & overlay::InputFlagCaptured) ++captured;
            return true;
        }, &error), error.c_str());
        input.set_desktop_focus_handler([&](bool enabled) { capture.set_enabled(enabled); });
        input.set_modifier_observation([&] { return capture.observes_modifiers(); });
        const overlay::InputTarget desktop{1, 2, 3, overlay::InputDomain::DesktopOverlay};
        const overlay::InputTarget native{4, 5, 6, overlay::InputDomain::NativeWindow};
        std::vector<overlay::RoutedInputEvent> routed;
        router.subscribe(overlay::input_kind_mask(overlay::RoutedInputKind::Keyboard), 0, true,
            [&](const auto& event) { routed.push_back(event); return true; });
        auto pump = [&] {
            const auto end = GetTickCount64() + 100;
            do { window.pump_messages(); Sleep(1); } while (GetTickCount64() < end);
            for (const auto& event : window.drain_input_events()) {
                require(event.kind != overlay::platform::InputEventKind::Keyboard ||
                        !overlay::platform::is_menu_mask_key(event.code, event.extra_information),
                        "private menu masking must not enter the Raw Input queue");
                if (event.kind != overlay::platform::InputEventKind::Keyboard ||
                    event.extra_information != kTestInputTag) continue;
                input.dispatch_raw({overlay::RoutedInputKind::Keyboard, event.flags, event.code,
                    event.value_x, event.value_y, event.timestamp, 0, !(event.flags & RI_KEY_BREAK)});
            }
        };
        auto reset = [&] { routed.clear(); captured = 0; downstream_f24 = 0; downstream_alt_tab = 0; downstream_s = 0; };

        // Unrelated input must not inflate the exact-once assertions.
        auto unrelated_down = key(VK_F23), unrelated_up = key(VK_F23, false);
        unrelated_down.ki.dwExtraInfo = unrelated_up.ki.dwExtraInfo = 0;
        send({unrelated_down, unrelated_up, key(VK_F24), key(VK_F24, false)}); pump();
        if (routed.size() != 2 || captured != 0 || downstream_f24 != 2) {
            std::cerr << "unfocused diagnostics: routed=" << routed.size() << " captured=" << captured
                      << " downstream=" << downstream_f24 << '\n';
            for (const auto& event : routed)
                std::cerr << "key=" << event.code << " pressed=" << event.pressed << " flags=" << event.flags << '\n';
        }
        require(routed.size() == 2 && captured == 0 && downstream_f24 == 2, "unfocused Raw Input must pass through exactly once");
        require(routed.front().page == 0, "unfocused events must have no view destination");
        std::cout << "PASS unfocused: 2 raw events, 0 captured, 2 downstream\n";

        reset(); input.activate_overlay(desktop);
        send({key(VK_F24), key(VK_F24, false)}); pump();
        if (routed.size() != 2 || captured != 2 || downstream_f24 != 0)
        {
            std::cerr << "capture diagnostics: routed=" << routed.size() << " captured=" << captured
                      << " downstream=" << downstream_f24 << " enabled=" << capture.enabled()
                      << " hook_error=" << capture.last_error() << '\n';
            for (const auto& event : routed) std::cerr << "key=" << event.code << " pressed=" << event.pressed << '\n';
        }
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
        if (routed.size() != 3 || captured != 0 || downstream_f24 != 3)
            std::cerr << "pass-through diagnostics: routed=" << routed.size() << " captured=" << captured
                      << " downstream=" << downstream_f24 << " enabled=" << capture.enabled() << '\n';
        require(routed.size() == 3 && captured == 0 && downstream_f24 == 3, "held pass-through key repeats/release must not be stolen on focus");
        std::cout << "PASS blur and held-key pairing across focus changes\n";

        reset(); send({key(VK_LCONTROL)}); pump();
        input.activate_native(native);
        send({key(VK_LCONTROL, false)}); pump();
        require(router.current_modifiers() == 0, "captured Ctrl release after native focus must not leave modifiers stuck");
        input.native_window_lost_focus(native.output);

        {
            overlay::CommandRegistry commands;
            overlay::HotkeyManager hotkeys(commands, router);
            std::vector<std::string> actions;
            commands.register_command({"test.quick", "", OVL_COMMAND_ARGUMENT_BOOL},
                [&](const std::string& args) { actions.push_back(args); return overlay::CommandResult{OVL_OK,args,{}}; }, 0);
            require(hotkeys.register_default(nlohmann::json{{"id","test.quick"},{"key",VK_CONTROL},
                {"context","global"},{"mode","hold"},{"command","test.quick"},{"down",true},{"up",false}}, &error), error.c_str());
            capture.set_global_bindings(hotkeys.global_bindings());
            probe_control_chord = true;
            for (const auto ctrl : {VK_LCONTROL, VK_RCONTROL}) {
                for (const auto letter : {'C','V','A'}) {
                    reset(); actions.clear(); downstream_control = downstream_control_letters = 0;
                    letters_have_control = true;
                    send({key(ctrl)}); pump();
                    send({key(letter),key(letter,false)}); pump();
                    send({key(ctrl,false)}); pump();
                    require(captured == 0 && downstream_control == 2 && downstream_control_letters == 2 && letters_have_control,
                        "global Ctrl hold must preserve system Ctrl+C/V/A with no Overlay focus");
                    require(actions == std::vector<std::string>{"true","false"},
                        "pass-through Ctrl must still start and finish the global hold exactly once");
                }
            }
            probe_control_chord = false;
            capture.set_global_bindings({});
            std::cout << "PASS global left/right Ctrl holds preserve system Ctrl+C/V/A and hold notifications\n";
        }

        capture.set_global_bindings({{VK_LMENU,0},{VK_RMENU,0},{VK_TAB,4}});
        for (int focus = 0; focus < 3; ++focus) {
            if (focus == 1) input.activate_native(native);
            if (focus == 2) { input.native_window_lost_focus(native.output); input.activate_overlay(desktop); }
            for (const auto alt : {VK_LMENU, VK_RMENU}) {
                reset();
                send({key(alt),key(VK_TAB),key(VK_TAB,false),key(alt,false)}); pump();
                require(captured == 2 && routed.size() == (focus == 1 ? 2 : 4) && downstream_alt_tab == 2,
                    "Alt-Tab must capture only Tab while forwarding the original Alt pair in every focus domain");
                const auto tab = std::find_if(routed.begin(), routed.end(), [](const auto& event) { return event.code == VK_TAB; });
                require(tab != routed.end() && tab->modifiers == overlay::InputModifierAlt && router.current_modifiers() == 0,
                    "Alt-Tab must arrive in order and release modifiers");
            }
        }
        input.clear_overlay();
        capture.set_global_bindings({}); input.native_window_lost_focus(native.output);
        std::cout << "PASS first left/right Alt-Tab, captured Tab and pass-through Alt, outside/native/overlay focus\n";

        {
            overlay::CommandRegistry commands;
            overlay::HotkeyManager hotkeys(commands, router);
            std::vector<std::string> actions;
            commands.register_command({"test.switch", "", OVL_COMMAND_ARGUMENT_BOOL},
                [&](const std::string& args) { actions.push_back(args); return overlay::CommandResult{OVL_OK,args,{}}; }, 0);
            require(hotkeys.register_default(nlohmann::json{{"id","test.switch"},{"key",83},{"modifiers",4},
                {"holdModifiers",4},{"mode","hold"},{"command","test.switch"},{"down",true},{"up",false}}, &error), error.c_str());
            capture.set_global_bindings(hotkeys.global_bindings());
            block_system_chord = true;
            for (int focus = 0; focus < 3; ++focus) {
                if (focus == 1) input.activate_native(native);
                if (focus == 2) { input.native_window_lost_focus(native.output); input.activate_overlay(desktop); }
                for (const auto alt : {VK_LMENU, VK_RMENU}) {
                    reset(); actions.clear();
                    send({key(alt), key('S'), key('S',false)}); pump();
                    require(actions == std::vector<std::string>{"true"}, "S release must keep the Alt hold active");
                    send({key('S'), key('S',false), key(alt,false)}); pump();
                    require(actions == std::vector<std::string>{"true","true","false"}, "repeat S then Alt release must execute in order");
                    require(captured == 4 && downstream_s == 0 && downstream_alt_tab == 2,
                        "capture only S pairs and forward the original Alt pair");
                    reset(); actions.clear();
                    send({key(alt), key(VK_TAB), key(VK_TAB,false), key(alt,false)}); pump();
                    require(captured == 0 && downstream_alt_tab == 4 && actions.empty(),
                        "system Alt+Tab must pass through in every focus domain");
                }
            }
            input.clear_overlay(); input.native_window_lost_focus(native.output);
            capture.set_global_bindings({});
            block_system_chord = false;
        }
        std::cout << "PASS Alt+S hold/repeat/release and system Alt+Tab pass-through in all focus domains\n";

        input.activate_overlay(desktop);
        input.dispatch_raw({overlay::RoutedInputKind::Keyboard,0,VK_MENU,0x38,0,0,0,true});
        input.dispatch_raw({overlay::RoutedInputKind::Keyboard,0,VK_TAB,0x0f,0,0,0,true});
        require(!input.active_target() && !capture.enabled(), "system Alt+Tab must relinquish exclusive Overlay focus");
        input.dispatch_raw({overlay::RoutedInputKind::Keyboard,RI_KEY_BREAK,VK_TAB,0x0f,0,0,0,false});
        input.dispatch_raw({overlay::RoutedInputKind::Keyboard,RI_KEY_BREAK,VK_MENU,0x38,0,0,0,false});
        std::cout << "PASS system window switch releases exclusive logical focus\n";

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
