#include <overlay/window_capture_protection.h>

#if defined(_WIN32)
#include <windows.h>

namespace overlay::platform {

bool set_window_capture_protection(void* native_window, bool enabled, std::string* error) {
    if (!native_window) {
        if (error) *error = "capture protection requires a window handle";
        return false;
    }
    const HWND hwnd = static_cast<HWND>(native_window);
    const DWORD affinity = enabled ? WDA_EXCLUDEFROMCAPTURE : WDA_NONE;
    if (SetWindowDisplayAffinity(hwnd, affinity)) return true;
    if (error) {
        *error = "SetWindowDisplayAffinity failed (Win32 error " +
            std::to_string(static_cast<unsigned long>(GetLastError())) + ")";
    }
    return false;
}

} // namespace overlay::platform
#else
namespace overlay::platform {
bool set_window_capture_protection(void*, bool, std::string* error) {
    if (error) *error = "capture protection is only available on Windows";
    return false;
}
} // namespace overlay::platform
#endif
