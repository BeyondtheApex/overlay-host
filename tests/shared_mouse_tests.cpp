// Real Raw Input -> scene pick -> CEF DOM, alongside a native underlay.
#include <overlay/browser_profiles.h>
#include <overlay/desktop_input_bridge.h>
#include <nlohmann/json.hpp>
#include <windowsx.h>
#include <chrono>
#include <fstream>
#include <iostream>
#include <stdexcept>
#include <thread>

namespace {
using Json = nlohmann::json;
int underlay_down{}, underlay_up{}, underlay_wheel{}, underlay_hwheel{};
bool underlay_hover{};
LRESULT CALLBACK underlay_proc(HWND hwnd, UINT message, WPARAM wparam, LPARAM lparam) {
    switch (message) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_MOUSEMOVE:
        underlay_hover = GET_X_LPARAM(lparam) >= 40 && GET_X_LPARAM(lparam) < 240 &&
            GET_Y_LPARAM(lparam) >= 40 && GET_Y_LPARAM(lparam) < 200;
        return 0;
    case WM_LBUTTONDOWN: ++underlay_down; SetCapture(hwnd); return 0;
    case WM_LBUTTONUP: ++underlay_up; ReleaseCapture(); return 0;
    case WM_MOUSEWHEEL: ++underlay_wheel; return 0;
    case WM_MOUSEHWHEEL: ++underlay_hwheel; return 0;
    }
    return DefWindowProcW(hwnd, message, wparam, lparam);
}
void require(bool value, const char* error) { if (!value) throw std::runtime_error(error); }
void inject(DWORD flags, DWORD data = 0, LONG x = 0, LONG y = 0) {
    INPUT event{};
    event.type = INPUT_MOUSE;
    event.mi.dwFlags = flags;
    event.mi.mouseData = data;
    event.mi.dx = x; event.mi.dy = y;
    require(SendInput(1, &event, sizeof(event)) == 1, "mouse injection failed");
}
void move_to(int x, int y) {
    const int ox = GetSystemMetrics(SM_XVIRTUALSCREEN), oy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    inject(MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK, 0,
        static_cast<LONG>((static_cast<int64_t>(x - ox) * 65535) / (GetSystemMetrics(SM_CXVIRTUALSCREEN) - 1)),
        static_cast<LONG>((static_cast<int64_t>(y - oy) * 65535) / (GetSystemMetrics(SM_CYVIRTUALSCREEN) - 1)));
}
}

int main(int argc, char** argv) {
    const int subprocess = overlay::CefRuntime::execute_process(argc, argv);
    if (subprocess >= 0) return subprocess;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    POINT saved_cursor{}; GetCursorPos(&saved_cursor);
    const HWND saved_foreground = GetForegroundWindow();
    constexpr int ox = 100, oy = 100, width = 360, height = 240;
    WNDCLASSW klass{};
    klass.hInstance = GetModuleHandleW(nullptr); klass.lpfnWndProc = underlay_proc;
    klass.lpszClassName = L"OverlaySharedMouseUnderlay";
    RegisterClassW(&klass);
    HWND underlay = CreateWindowExW(WS_EX_TOPMOST | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
        klass.lpszClassName, L"Shared mouse test underlay", WS_POPUP,
        ox, oy, width, height, nullptr, nullptr, klass.hInstance, nullptr);
    if (!underlay) return 77;
    ShowWindow(underlay, SW_SHOWNOACTIVATE);
    const auto root = std::filesystem::temp_directory_path() / ("overlay-shared-mouse-" +
        std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
    overlay::ControlPlane control;
    overlay::CefRuntime cef;
    overlay::InputCoordinator input(control.input(), cef);
    overlay::platform::OverlayWindow window;
    std::mutex dom_mutex, reports_mutex;
    std::unordered_map<ovl_id, overlay::DomSnapshot> dom;
    std::unordered_map<ovl_id, std::pair<uint32_t, uint32_t>> sizes;
    std::unordered_map<ovl_id, ovl_id> views, surfaces;
    std::unordered_map<ovl_id, overlay::PopupSurface> popups;
    std::unordered_map<std::string, int> reports;
    std::vector<Json> history;
    bool dom_hover{}, ready{};
    int result = 0;
    try {
        std::string error;
        overlay::BrowserProfiles profiles;
        require(profiles.open(root, "", &error), error.c_str());
        require(cef.initialize(profiles.storage_paths(), &error), error.c_str());
        require(window.create(L"Shared mouse test overlay", ox, oy, width, height), "overlay creation failed");
        auto& scene = control.scene();
        const auto camera_node = scene.create_node(0);
        auto transform = overlay::Transform::identity(); transform.matrix[14] = -2;
        scene.update_node(camera_node, transform, 0, true);
        const auto camera = scene.create_camera(camera_node, overlay::ProjectionKind::Orthographic, float(width) / height);
        scene.update_camera(camera, overlay::ProjectionKind::Orthographic, 1, height, float(width) / height, .01f, 1000);
        const auto output = scene.create_output("desktop.overlay", width, height, true, camera);
        const auto node = scene.create_node(0), surface = scene.create_surface("cef", 200, 160);
        transform = overlay::Transform::identity(); transform.matrix[0] = 200; transform.matrix[5] = 160;
        transform.matrix[12] = -40;
        scene.update_node(node, transform, 0, true);
        const auto view = scene.create_view(node, surface); scene.bind_view_output(view, output);
        const auto html = root / "fixture.html";
        std::ofstream(html) << R"(<!doctype html><style>html,body{margin:0;width:100%;height:100%}
          #target{width:100%;height:100%;background:teal}#target:hover{background:red}</style>
          <body data-ovl-input="passthrough"><div id="target"></div><script>
          const report=(type,event)=>window.overlay.host.call('test.report',
            {type,target:event?.target?.id,x:event?.clientX,y:event?.clientY,hover:document.querySelector('#target').matches(':hover')});
          ['mousemove','mousedown','mouseup','click','dblclick','wheel','mouseout'].forEach(type=>
            document.addEventListener(type,event=>report(type,event)));
          report('ready');</script>)";
        int64_t page{};
        require(cef.create_page("file:///" + html.generic_string(), 200, 160,
            [&](const auto& frame) { return scene.update_surface(surface, frame.width, frame.height, frame.sequence); },
            {}, {}, {}, {}, &page, &error, true,
            [&](int64_t, const std::string&, const std::string& arguments) {
                const auto report = Json::parse(arguments);
                std::lock_guard lock(reports_mutex);
                ++reports[report.at("type").get<std::string>()];
                if (report.at("type") == "click" && report.value("target", "") == "target") ++reports["targetclick"];
                history.push_back(report);
                dom_hover = report.at("hover").get<bool>(); ready = true;
                return "null";
            }), error.c_str());
        sizes[page] = {200, 160}; views[view] = page; surfaces[surface] = page;
        auto& snapshot = dom[page]; snapshot.width = 200; snapshot.height = 160;
        snapshot.frames["main"] = {"main", "", 0, 0, 1, {{0, 0, 200, 160, false, true, 0, {}}}};
        overlay::DesktopInputBridge bridge(control, cef, input, window, camera, output, ox, oy,
            width, height, dom, dom_mutex, sizes, views, surfaces, popups);
        bool keyboard_capture{};
        input.set_desktop_focus_handler([&](bool enabled) { keyboard_capture = enabled; });
        bridge.install(); window.show();
        auto pump = [&](int milliseconds = 160) {
            const auto end = GetTickCount64() + milliseconds;
            do {
                window.pump_messages();
                for (const auto& event : window.drain_input_events())
                    if (event.kind != overlay::platform::InputEventKind::Keyboard) bridge.raw_mouse(event);
                cef.pump(); Sleep(1);
            } while (GetTickCount64() < end);
        };
        auto count = [&](const char* type) { std::lock_guard lock(reports_mutex); return reports[type]; };
        auto hovered = [&] { std::lock_guard lock(reports_mutex); return dom_hover; };
        auto check = [&](auto condition, const char* message) {
            const auto end = GetTickCount64() + 3000;
            while (!condition() && GetTickCount64() < end) pump(20);
            require(condition(), message);
        };
        for (int n = 0; n < 100; ++n) {
            pump(100);
            std::lock_guard lock(reports_mutex);
            if (ready && scene.snapshot().surfaces.front().generation) break;
        }
        require(count("ready") == 1 && scene.snapshot().surfaces.front().generation, "CEF fixture did not paint/load");
        auto click = [&] { inject(MOUSEEVENTF_LEFTDOWN); pump(40); inject(MOUSEEVENTF_LEFTUP); pump(); };

        move_to(ox + 80, oy + 80); pump(); click();
        require(underlay_down == 1 && underlay_up == 1 && count("click") == 0,
            "ordinary passthrough must deliver only to the underlay");
        bridge.set_shared_mouse(true);
        require(!input.shared_input(), "mouse sharing must not enable keyboard sharing");
        move_to(ox + 90, oy + 80); pump();
        check([&] { return underlay_hover && hovered(); }, "native hover and actual DOM :hover must coexist");
        click();
        require(underlay_down == 2 && underlay_up == 2 && count("click") == 1,
            "shared passthrough must deliver exactly one click to both targets");
        require(input.active_target() && input.active_target()->view == view, "shared click must establish logical View focus");
        require(GetForegroundWindow() == saved_foreground, "shared Overlay must not change OS foreground focus");
        require(keyboard_capture, "mouse-only sharing must preserve exclusive keyboard capture");

        dom[page].frames["main"].regions.front().capture = true;
        click();
        require(underlay_down == 3 && count("click") == 2,
            "shared capture DOM region must still deliver to both targets");
        require(count("dblclick") == 1, "raw double-click timing must reach CEF");
        inject(MOUSEEVENTF_WHEEL, WHEEL_DELTA); pump();
        inject(MOUSEEVENTF_HWHEEL, WHEEL_DELTA); pump();
        check([&] { return underlay_wheel == 1 && underlay_hwheel == 1 && count("wheel") == 2; },
            "vertical and horizontal wheel must reach both targets");

        inject(MOUSEEVENTF_LEFTDOWN); pump(40);
        require(GetCapture() == underlay, "shared drag must leave native mouse capture with the underlay");
        move_to(ox + 300, oy + 80); pump();
        inject(MOUSEEVENTF_LEFTUP); pump();
        require(underlay_up == 4 && count("mouseup") == 3, "drag release must reach both targets outside the View");
        move_to(ox + 310, oy + 80); pump();
        require(!underlay_hover && !hovered(), "leaving a View must clear both hover states");

        click();
        require(!input.active_target() && !keyboard_capture, "outside click must release exclusive keyboard focus with shared mouse");
        input.set_shared_input(true);
        require(bridge.shared_mouse(), "keyboard toggle must preserve mouse sharing");
        move_to(ox + 80, oy + 80); pump();
        const auto both_native = underlay_down, both_dom = count("click"); click();
        require(underlay_down == both_native + 1 && count("click") == both_dom + 1 && !keyboard_capture,
            "both sharing modes must coexist without keyboard capture");
        move_to(ox + 300, oy + 80); pump(); click();
        require(input.active_target().has_value(), "shared keyboard focus must survive outside mouse click");
        input.set_shared_input(false);
        require(!input.active_target() && bridge.shared_mouse(), "disabling keyboard sharing after outside click clears only keyboard focus");
        input.set_shared_input(true);
        move_to(ox + 80, oy + 80); pump();
        const auto native_before = underlay_down, dom_before = count("click");
        bridge.set_shared_mouse(false); click();
        require(underlay_down == native_before && count("click") == dom_before + 1,
            "disabling mouse sharing must restore exclusive DOM capture");
        require(input.shared_input() && !keyboard_capture, "keyboard-only sharing must leave mouse interception independent");
        input.set_shared_input(false);
        bridge.set_shared_mouse(true); inject(MOUSEEVENTF_LEFTDOWN); pump(40);
        const auto ups_before = count("mouseup"), clicks_before = count("targetclick");
        bridge.set_shared_mouse(false); pump();
        require(count("mouseup") == ups_before + 1, "mode change must cancel the logical drag once");
        require(count("targetclick") == clicks_before, "mode change must not click the pressed control");
        inject(MOUSEEVENTF_LEFTUP); pump();
        require(GetCapture() == nullptr, "mode change must not leave system mouse capture stuck");
        bridge.set_shared_mouse(true);
        scene.set_output_clip(output, {{0, 0, .5f, 1}});
        inject(MOUSEEVENTF_LEFTDOWN); pump(40);
        const auto clip_ups = count("mouseup"), clip_clicks = count("targetclick"), native_ups = underlay_up;
        move_to(ox + 210, oy + 80); pump();
        require(count("mouseup") == clip_ups + 1 && count("targetclick") == clip_clicks && !hovered(),
            "leaving the desktop clip must cancel the drag and clear hover without clicking the control");
        require(GetCapture() == underlay, "clip cancellation must preserve the underlay's capture");
        inject(MOUSEEVENTF_LEFTUP); pump();
        require(underlay_up == native_ups + 1 && count("mouseup") == clip_ups + 1,
            "release outside clip must reach only the underlay after logical cancellation");
        scene.set_output_clip(output, {});
        move_to(ox + 80, oy + 80); pump();
        scene.update_view(view, 1, false);
        const auto inactive_before = count("click"); click();
        require(count("click") == inactive_before, "noninteractive View must not receive shared mouse input");
        scene.update_view(view, 1, true);
        bridge.set_enabled(false);
        const auto disabled_before = count("click"); click();
        require(count("click") == disabled_before, "disabled Overlay must not receive shared mouse input");
        bridge.set_enabled(true);
        scene.destroy(view); click();
        require(count("click") == disabled_before, "destroyed View must not receive shared mouse input");
        window.set_mouse_callback({}); window.set_hit_test_callback({});
        std::cout << "PASS: simultaneous native/DOM hover, passthrough/capture clicks, double click, both wheels,\n"
                     "      independent mouse/keyboard modes and focus policy, logical drag/clip cancellation without OS capture,\n"
                     "      mode changes, inactive/disabled/destroyed Views, OS focus preserved\n";
    } catch (const std::exception& exception) {
        std::cerr << "FAIL: " << exception.what() << '\n'; result = 1;
        std::lock_guard lock(reports_mutex);
        std::cerr << "Native down/up/wheel/hwheel/hover: " << underlay_down << '/' << underlay_up << '/'
                  << underlay_wheel << '/' << underlay_hwheel << '/' << underlay_hover << '\n';
        for (const auto& report : history) std::cerr << report.dump() << '\n';
    }
    window.set_mouse_callback({}); window.set_hit_test_callback({});
    cef.shutdown();
    window.destroy(); DestroyWindow(underlay);
    SetCursorPos(saved_cursor.x, saved_cursor.y);
    std::cout << "Synthetic data: " << root << '\n';
    return result;
}
