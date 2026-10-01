// Opt-in measurement, not a timing-sensitive CTest assertion.
// Measures SendInput -> downstream hook (pass-through) or host queue (capture).
#include <overlay/keyboard_capture_hook.h>
#include <overlay/overlay_window.h>
#include <Windows.h>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <future>
#include <numeric>
#include <thread>
#include <vector>
#include <algorithm>

namespace {
using Clock = std::chrono::steady_clock;
constexpr ULONG_PTR tag = 0x4f564c24;
std::atomic<long long> sent_ns{};
std::atomic<int> downstream_count{}, captured_count{};
std::atomic<double> latency_ms{};
long long now_ns() { return std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch()).count(); }
LRESULT CALLBACK downstream(int code, WPARAM message, LPARAM data) {
    if (code == HC_ACTION) {
        const auto& key = *reinterpret_cast<KBDLLHOOKSTRUCT*>(data);
        if (key.vkCode == VK_F24 && key.dwExtraInfo == tag) {
            if (message == WM_KEYDOWN) latency_ms = static_cast<double>(now_ns() - sent_ns.load()) / 1e6;
            ++downstream_count;
        }
    }
    return CallNextHookEx(nullptr, code, message, data);
}
bool sample(const char* label, overlay::platform::OverlayWindow& window, bool capturing) {
    std::vector<double> samples;
    for (int i = 0; i < 100; ++i) {
        downstream_count = 0; captured_count = 0;
        std::promise<void> go;
        auto ready = go.get_future();
        std::thread sender([ready = std::move(ready)]() mutable {
            ready.wait(); Sleep(5);
            INPUT keys[2]{};
            for (auto& key : keys) { key.type = INPUT_KEYBOARD; key.ki.wVk = VK_F24; key.ki.dwExtraInfo = tag; }
            keys[1].ki.dwFlags = KEYEVENTF_KEYUP;
            sent_ns = now_ns();
            SendInput(2, keys, sizeof(INPUT));
        });
        go.set_value();
        Sleep(50); // UI intentionally does not pump messages or consume its queue
        sender.join();
        const auto end = Clock::now() + std::chrono::seconds(2);
        while ((capturing ? captured_count.load() : downstream_count.load()) != 2 && Clock::now() < end) Sleep(1);
        const auto queued = window.drain_input_events();
        if (capturing ? captured_count != 2 || downstream_count != 0 || queued.size() != 2 : downstream_count != 2 || captured_count != 0) {
            std::printf("FAIL %s: captured=%d downstream=%d queued=%zu\n", label, captured_count.load(), downstream_count.load(), queued.size());
            return false;
        }
        samples.push_back(latency_ms.load());
    }
    std::sort(samples.begin(), samples.end());
    std::printf("%s n=%zu ui_stall_ms=50 mean_ms=%.3f p50_ms=%.3f p95_ms=%.3f max_ms=%.3f\n", label, samples.size(),
        std::accumulate(samples.begin(), samples.end(), 0.0) / samples.size(), samples[49], samples[94], samples.back());
    return true;
}
}
int main() {
    std::promise<DWORD> ready;
    std::thread observer([&] {
        MSG message; PeekMessageW(&message, nullptr, 0, 0, PM_NOREMOVE);
        const auto hook = SetWindowsHookExW(WH_KEYBOARD_LL, downstream, GetModuleHandleW(nullptr), 0);
        ready.set_value(hook ? GetCurrentThreadId() : 0);
        if (hook) {
            while (GetMessageW(&message, nullptr, 0, 0) > 0) DispatchMessageW(&message);
            UnhookWindowsHookEx(hook);
        }
    });
    const auto observer_id = ready.get_future().get();
    if (!observer_id) { observer.join(); return 77; }
    bool passed;
    {
        overlay::platform::OverlayWindow window;
        passed = sample("baseline_no_app_hook", window, false);
        overlay::platform::KeyboardCaptureHook capture;
        std::string error;
        passed = passed && capture.install([&](const auto& key) {
            if (!window.enqueue_captured_key(key)) return false;
            if (key.code == VK_F24) {
                if (!(key.flags & RI_KEY_BREAK)) latency_ms = static_cast<double>(now_ns() - sent_ns.load()) / 1e6;
                ++captured_count;
            }
            return true;
        }, &error);
        if (!error.empty()) std::printf("%s\n", error.c_str());
        if (passed) passed = sample("production_hook_pass_through", window, false);
        capture.set_enabled(true);
        if (passed) passed = sample("production_hook_capture_queue", window, true);
        capture.set_enabled(false);
    }
    PostThreadMessageW(observer_id, WM_QUIT, 0, 0);
    observer.join();
    return passed ? 0 : 1;
}
