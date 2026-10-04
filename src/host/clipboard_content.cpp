#include <overlay/clipboard_content.h>
#include <windows.h>
#include <wincodec.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstring>
#include <limits>
#include <vector>

namespace overlay {
using Microsoft::WRL::ComPtr;
namespace {
struct ComScope {
    HRESULT result = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    ~ComScope() { if (SUCCEEDED(result)) CoUninitialize(); }
};
// WIC's BMP decoder expects the file header missing from CF_DIB/CF_DIBV5.
bool bmp_file(std::string_view dib, std::string& result) {
    if (dib.size() < sizeof(BITMAPINFOHEADER)) return false;
    BITMAPINFOHEADER info{};
    std::memcpy(&info, dib.data(), sizeof(info));
    if ((info.biSize != 40 && info.biSize != 52 && info.biSize != 56 && info.biSize != 108 && info.biSize != 124) ||
        info.biSize > dib.size() || info.biWidth <= 0 || info.biHeight == 0 || info.biHeight == LONG_MIN ||
        info.biPlanes != 1 || (info.biBitCount != 1 && info.biBitCount != 4 && info.biBitCount != 8 &&
        info.biBitCount != 16 && info.biBitCount != 24 && info.biBitCount != 32)) return false;
    if (info.biCompression != BI_RGB && info.biCompression != BI_BITFIELDS && info.biCompression != 6) return false;
    uint64_t offset = info.biSize;
    if (info.biSize == 40 && info.biCompression != BI_RGB) offset += info.biCompression == 6 ? 16 : 12;
    const uint64_t colors = info.biClrUsed ? info.biClrUsed : info.biBitCount <= 8 ? 1ull << info.biBitCount : 0;
    if (colors > 256 && info.biBitCount <= 8) return false;
    offset += colors * sizeof(RGBQUAD);
    const uint64_t stride = ((uint64_t(info.biWidth) * info.biBitCount + 31) / 32) * 4;
    const uint64_t pixels = stride * uint64_t(info.biHeight < 0 ? -info.biHeight : info.biHeight);
    if (offset > dib.size() || pixels > dib.size() - offset || dib.size() > UINT32_MAX - sizeof(BITMAPFILEHEADER)) return false;
    BITMAPFILEHEADER file{};
    file.bfType = 0x4d42;
    file.bfSize = static_cast<DWORD>(sizeof(file) + dib.size());
    file.bfOffBits = static_cast<DWORD>(sizeof(file) + offset);
    result.assign(reinterpret_cast<const char*>(&file), sizeof(file));
    result.append(dib);
    return true;
}
}

bool clipboard_image_png(std::string_view bytes, bool dib, uint32_t max_edge,
                         std::string& png, uint32_t& width, uint32_t& height,
                         bool& resized, std::string& error) {
    png.clear(); width = height = 0; resized = false;
    if (bytes.empty() || bytes.size() > 64u * 1024 * 1024 || max_edge < 256 || max_edge > 4096) {
        error = "Image input exceeds 64 MiB or has invalid dimensions limit"; return false;
    }
    std::string bmp;
    if (dib) {
        if (!bmp_file(bytes, bmp)) { error = "Invalid or unsupported Windows DIB image"; return false; }
        bytes = bmp;
    }
    ComScope com;
    if (FAILED(com.result) && com.result != RPC_E_CHANGED_MODE) { error = "Cannot initialize image decoder"; return false; }
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> input;
    ComPtr<IWICBitmapDecoder> decoder;
    ComPtr<IWICBitmapFrameDecode> frame;
    auto failed = [&](HRESULT hr) { if (FAILED(hr)) { error = "Windows image codec failed (" + std::to_string(static_cast<uint32_t>(hr)) + ")"; return true; } return false; };
    if (failed(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))) ||
        failed(factory->CreateStream(&input)) ||
        failed(input->InitializeFromMemory(reinterpret_cast<BYTE*>(const_cast<char*>(bytes.data())), static_cast<DWORD>(bytes.size()))) ||
        failed(factory->CreateDecoderFromStream(input.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &decoder)) ||
        failed(decoder->GetFrame(0, &frame)) || failed(frame->GetSize(&width, &height))) return false;
    if (!width || !height || uint64_t(width) * height > 64ull * 1024 * 1024) { error = "Image exceeds 64 megapixels"; return false; }
    ComPtr<IWICBitmapSource> source = frame;
    ComPtr<IWICBitmapScaler> scaler;
    if (std::max(width, height) > max_edge) {
        const double ratio = double(max_edge) / std::max(width, height);
        width = std::max(1u, static_cast<uint32_t>(width * ratio));
        height = std::max(1u, static_cast<uint32_t>(height * ratio));
        if (failed(factory->CreateBitmapScaler(&scaler)) || failed(scaler->Initialize(source.Get(), width, height, WICBitmapInterpolationModeFant))) return false;
        source = scaler; resized = true;
    }
    ComPtr<IStream> output;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> encoded;
    ComPtr<IPropertyBag2> properties;
    if (failed(CreateStreamOnHGlobal(nullptr, TRUE, &output)) ||
        failed(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
        failed(encoder->Initialize(output.Get(), WICBitmapEncoderNoCache)) ||
        failed(encoder->CreateNewFrame(&encoded, &properties)) || failed(encoded->Initialize(properties.Get())) ||
        failed(encoded->SetSize(width, height))) return false;
    WICPixelFormatGUID format = GUID_WICPixelFormat32bppBGRA;
    if (failed(encoded->SetPixelFormat(&format)) || failed(encoded->WriteSource(source.Get(), nullptr)) ||
        failed(encoded->Commit()) || failed(encoder->Commit())) return false;
    STATSTG stat{};
    if (failed(output->Stat(&stat, STATFLAG_NONAME))) return false;
    if (stat.cbSize.QuadPart > 8u * 1024 * 1024) { error = "Encoded image exceeds 8 MiB; reduce maxImageDimension"; return false; }
    HGLOBAL memory{};
    if (failed(GetHGlobalFromStream(output.Get(), &memory))) return false;
    const auto* data = static_cast<const char*>(GlobalLock(memory));
    if (!data) { error = "Cannot read encoded PNG"; return false; }
    png.assign(data, static_cast<size_t>(stat.cbSize.QuadPart));
    GlobalUnlock(memory);
    return true;
}
}
