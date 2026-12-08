#include "screenshot.h"

#include <windows.h>
#include <dwmapi.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <stdexcept>
#include <string>

namespace system_plugin {
namespace {
using Microsoft::WRL::ComPtr;

void check(HRESULT hr) {
    if (FAILED(hr)) throw std::runtime_error("Screenshot image codec failed: " + std::to_string(static_cast<uint32_t>(hr)));
}
void win32_error(const char* operation) {
    throw std::runtime_error(std::string(operation) + " failed: " + std::to_string(GetLastError()));
}
struct DpiScope {
    DPI_AWARENESS_CONTEXT previous = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    ~DpiScope() { if (previous) SetThreadDpiAwarenessContext(previous); }
};
struct ComScope {
    HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~ComScope() { if (SUCCEEDED(result)) CoUninitialize(); }
};
struct CaptureSurface {
    HDC screen = GetDC(nullptr);
    HDC memory{};
    HBITMAP bitmap{};
    HGDIOBJ previous{};
    ~CaptureSurface() {
        if (previous && previous != HGDI_ERROR) SelectObject(memory, previous);
        if (bitmap) DeleteObject(bitmap);
        if (memory) DeleteDC(memory);
        if (screen) ReleaseDC(nullptr, screen);
    }
};

RECT desktop_bounds() {
    const LONG x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
    return {x, y, x + GetSystemMetrics(SM_CXVIRTUALSCREEN), y + GetSystemMetrics(SM_CYVIRTUALSCREEN)};
}
RECT bounds(std::string_view target) {
    if (target == "desktop") return desktop_bounds();
    if (target == "foreground") {
        const auto window = GetForegroundWindow();
        if (!window || window == GetDesktopWindow() || window == GetShellWindow() ||
            !IsWindowVisible(window) || IsIconic(window))
            throw std::runtime_error("No visible foreground window to capture");
        RECT frame{};
        // DWM excludes invisible resize borders and reports physical pixels.
        // Keep the existing visible-desktop capture path for GPU-rendered apps.
        if (FAILED(DwmGetWindowAttribute(window, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame))) &&
            !GetWindowRect(window, &frame)) win32_error("GetWindowRect");
        const auto desktop = desktop_bounds();
        RECT visible{};
        if (!IntersectRect(&visible, &frame, &desktop))
            throw std::runtime_error("Foreground window is outside the visible desktop");
        return visible;
    }
    POINT point{};
    if (target == "cursor" && !GetCursorPos(&point)) win32_error("GetCursorPos");
    const auto monitor = MonitorFromPoint(point, target == "primary" ? MONITOR_DEFAULTTOPRIMARY : MONITOR_DEFAULTTONEAREST);
    MONITORINFO info{sizeof(info)};
    if (!monitor || !GetMonitorInfoW(monitor, &info)) win32_error("GetMonitorInfo");
    return info.rcMonitor;
}
}

Screenshot screenshot(std::string_view target, uint32_t max_edge) {
    if (target != "cursor" && target != "primary" && target != "desktop" && target != "foreground")
        throw std::invalid_argument("target must be cursor, primary, desktop or foreground");
    if (max_edge < 256 || max_edge > 4096) throw std::invalid_argument("maxImageDimension must be between 256 and 4096");
    DpiScope dpi;
    if (!dpi.previous) win32_error("SetThreadDpiAwarenessContext");
    const auto area = bounds(target);
    const int64_t source_width = int64_t(area.right) - area.left, source_height = int64_t(area.bottom) - area.top;
    if (source_width <= 0 || source_height <= 0 || source_width * source_height > 64ll * 1024 * 1024)
        throw std::runtime_error("Screenshot requires an available desktop of at most 64 megapixels");
    Screenshot result;
    result.x = area.left; result.y = area.top;
    result.source_width = result.width = static_cast<uint32_t>(source_width);
    result.source_height = result.height = static_cast<uint32_t>(source_height);
    CaptureSurface capture;
    if (!capture.screen) win32_error("GetDC");
    capture.memory = CreateCompatibleDC(capture.screen);
    if (!capture.memory) win32_error("CreateCompatibleDC");
    capture.bitmap = CreateCompatibleBitmap(capture.screen, result.width, result.height);
    if (!capture.bitmap) win32_error("CreateCompatibleBitmap");
    capture.previous = SelectObject(capture.memory, capture.bitmap);
    if (!capture.previous || capture.previous == HGDI_ERROR) win32_error("SelectObject");
    if (!BitBlt(capture.memory, 0, 0, result.width, result.height, capture.screen,
                result.x, result.y, SRCCOPY | CAPTUREBLT)) win32_error("BitBlt");
    result.captured_at = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    SelectObject(capture.memory, capture.previous); capture.previous = nullptr;

    ComScope com;
    if (com.result != RPC_E_CHANGED_MODE) check(com.result);
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICBitmap> bitmap;
    check(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory)));
    // GDI alpha is undefined. Ignore it so the screenshot is opaque, not blank.
    check(factory->CreateBitmapFromHBITMAP(capture.bitmap, nullptr, WICBitmapIgnoreAlpha, &bitmap));
    ComPtr<IWICBitmapSource> source = bitmap;
    ComPtr<IWICBitmapScaler> scaler;
    if (std::max(result.width, result.height) > max_edge) {
        const double scale = double(max_edge) / std::max(result.width, result.height);
        result.width = std::max(1u, static_cast<uint32_t>(result.width * scale));
        result.height = std::max(1u, static_cast<uint32_t>(result.height * scale));
        check(factory->CreateBitmapScaler(&scaler));
        check(scaler->Initialize(source.Get(), result.width, result.height, WICBitmapInterpolationModeFant));
        source = scaler;
    }
    ComPtr<IStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    check(CreateStreamOnHGlobal(nullptr, TRUE, &stream));
    check(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder));
    check(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache));
    check(encoder->CreateNewFrame(&frame, nullptr));
    check(frame->Initialize(nullptr));
    check(frame->SetSize(result.width, result.height));
    WICPixelFormatGUID format = GUID_WICPixelFormat24bppBGR;
    check(frame->SetPixelFormat(&format));
    check(frame->WriteSource(source.Get(), nullptr));
    check(frame->Commit()); check(encoder->Commit());
    STATSTG stat{};
    check(stream->Stat(&stat, STATFLAG_NONAME));
    if (stat.cbSize.QuadPart == 0 || stat.cbSize.QuadPart > 8u * 1024 * 1024)
        throw std::runtime_error("Screenshot PNG exceeds 8 MiB; reduce maxImageDimension");
    check(stream->Seek({}, STREAM_SEEK_SET, nullptr));
    result.png.resize(static_cast<size_t>(stat.cbSize.QuadPart));
    ULONG read{};
    check(stream->Read(result.png.data(), static_cast<ULONG>(result.png.size()), &read));
    if (read != result.png.size()) throw std::runtime_error("Incomplete screenshot PNG");
    return result;
}
}
