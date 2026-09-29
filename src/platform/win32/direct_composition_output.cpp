#include <overlay/direct_composition_output.h>

#include <overlay/render_core.h>

#if defined(_WIN32)
#include <windows.h>
#include <d3d12.h>
#include <dcomp.h>
#include <dxgi1_6.h>
#include <wrl/client.h>

#include <string>

namespace overlay::platform {
using Microsoft::WRL::ComPtr;

struct DirectCompositionOutput::Impl {
    HWND hwnd = nullptr;
    uint32_t width = 0;
    uint32_t height = 0;
    ComPtr<IDXGISwapChain3> swapchain;
    ComPtr<IDCompositionDevice> composition_device;
    ComPtr<IDCompositionTarget> target;
    ComPtr<IDCompositionVisual> visual;
    bool capture_protected = false;
};

namespace {

void set_error(std::string* error, const char* message, HRESULT result = S_OK) {
    if (!error) return;
    *error = message;
    if (FAILED(result)) *error += " (HRESULT " + std::to_string(static_cast<unsigned long>(result)) + ")";
}

}

DirectCompositionOutput::DirectCompositionOutput() : impl_(std::make_unique<Impl>()) {}
DirectCompositionOutput::~DirectCompositionOutput() = default;

bool DirectCompositionOutput::initialize(void* hwnd, RenderCore& renderer, uint32_t width,
                                         uint32_t height, std::string* error) {
    return initialize(hwnd, renderer, width, height, false, error);
}

bool DirectCompositionOutput::initialize(void* hwnd, RenderCore& renderer, uint32_t width,
                                          uint32_t height, bool capture_protected,
                                          std::string* error) {
    if (!hwnd || !width || !height) {
        set_error(error, "invalid DirectComposition output parameters");
        return false;
    }
    auto* d3d_device = static_cast<ID3D12Device*>(renderer.native_d3d12_device());
    auto* command_queue = static_cast<ID3D12CommandQueue*>(renderer.native_d3d12_queue());
    if (!d3d_device || !command_queue) {
        set_error(error, "RenderCore did not expose its D3D12 device and graphics queue");
        return false;
    }
    impl_->hwnd = static_cast<HWND>(hwnd);

    ComPtr<IDXGIFactory2> factory;
    HRESULT hr = CreateDXGIFactory2(0, IID_PPV_ARGS(&factory));
    if (FAILED(hr)) { set_error(error, "failed to create DXGI factory", hr); return false; }

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = width;
    desc.Height = height;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 3;
    desc.Scaling = DXGI_SCALING_STRETCH;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    desc.Flags = capture_protected ? DXGI_SWAP_CHAIN_FLAG_DISPLAY_ONLY : 0;
    ComPtr<IDXGISwapChain1> swapchain;
    hr = factory->CreateSwapChainForComposition(command_queue, &desc, nullptr, &swapchain);
    if (FAILED(hr)) { set_error(error, "failed to create premultiplied-alpha composition swapchain", hr); return false; }
    hr = swapchain.As(&impl_->swapchain);
    if (FAILED(hr)) { set_error(error, "composition swapchain does not support IDXGISwapChain3", hr); return false; }
    impl_->swapchain->SetMaximumFrameLatency(2);

    hr = DCompositionCreateDevice2(nullptr, IID_PPV_ARGS(&impl_->composition_device));
    if (FAILED(hr)) { set_error(error, "failed to create DirectComposition device", hr); return false; }
    hr = impl_->composition_device->CreateTargetForHwnd(impl_->hwnd, TRUE, &impl_->target);
    if (FAILED(hr)) { set_error(error, "failed to bind DirectComposition to overlay HWND", hr); return false; }
    hr = impl_->composition_device->CreateVisual(&impl_->visual);
    if (FAILED(hr)) { set_error(error, "failed to create DirectComposition visual", hr); return false; }
    hr = impl_->visual->SetContent(impl_->swapchain.Get());
    if (FAILED(hr)) { set_error(error, "failed to set composition swapchain content", hr); return false; }
    hr = impl_->target->SetRoot(impl_->visual.Get());
    if (FAILED(hr)) { set_error(error, "failed to set DirectComposition root visual", hr); return false; }
    hr = impl_->composition_device->Commit();
    if (FAILED(hr)) { set_error(error, "failed to commit DirectComposition tree", hr); return false; }
    impl_->width = width;
    impl_->height = height;
    impl_->capture_protected = capture_protected;
    return true;
}

bool DirectCompositionOutput::resize(RenderCore& renderer, uint32_t width, uint32_t height,
                                     std::string* error) {
    if (!impl_->swapchain || !width || !height) {
        set_error(error, "DirectComposition output is not initialized or dimensions are invalid");
        return false;
    }
    if (width == impl_->width && height == impl_->height) return true;
    renderer.release_native_color_target();
    // RHI texture release queues a deferred deletion. Drain it before DXGI
    // checks that every reference to the old swapchain buffers is gone.
    renderer.wait_idle();
    const UINT flags = impl_->capture_protected ? DXGI_SWAP_CHAIN_FLAG_DISPLAY_ONLY : 0;
    HRESULT hr = impl_->swapchain->ResizeBuffers(0, width, height, DXGI_FORMAT_UNKNOWN, flags);
    if (FAILED(hr)) { set_error(error, "failed to resize composition swapchain", hr); return false; }
    impl_->width = width;
    impl_->height = height;
    return true;
}

bool DirectCompositionOutput::set_capture_protection(RenderCore& renderer, bool enabled,
                                                     std::string* error) {
    if (!impl_->swapchain) {
        set_error(error, "DirectComposition output is not initialized");
        return false;
    }
    if (impl_->capture_protected == enabled) return true;
    renderer.release_native_color_target();
    renderer.wait_idle();
    const UINT flags = enabled ? DXGI_SWAP_CHAIN_FLAG_DISPLAY_ONLY : 0;
    const HRESULT hr = impl_->swapchain->ResizeBuffers(0, impl_->width, impl_->height,
                                                        DXGI_FORMAT_UNKNOWN, flags);
    if (FAILED(hr)) {
        set_error(error, "failed to change composition capture protection", hr);
        return false;
    }
    impl_->capture_protected = enabled;
    return true;
}

bool DirectCompositionOutput::capture_protected() const {
    return impl_ && impl_->capture_protected;
}

bool DirectCompositionOutput::begin_frame(RenderCore& renderer, std::string* error) {
    if (!impl_->swapchain) {
        set_error(error, "DirectComposition output is not initialized");
        return false;
    }
    const UINT index = impl_->swapchain->GetCurrentBackBufferIndex();
    ComPtr<ID3D12Resource> resource;
    HRESULT hr = impl_->swapchain->GetBuffer(index, IID_PPV_ARGS(&resource));
    if (FAILED(hr)) { set_error(error, "failed to acquire composition back buffer", hr); return false; }
    return renderer.use_native_color_target(resource.Get(), impl_->width, impl_->height, error);
}

bool DirectCompositionOutput::present(std::string* error) {
    if (!impl_->swapchain) return false;
    const HRESULT hr = impl_->swapchain->Present(1, 0);
    if (FAILED(hr)) { set_error(error, "DirectComposition present failed", hr); return false; }
    return true;
}

}
#else
namespace overlay::platform {
struct DirectCompositionOutput::Impl {};
DirectCompositionOutput::DirectCompositionOutput() : impl_(std::make_unique<Impl>()) {}
DirectCompositionOutput::~DirectCompositionOutput() = default;
bool DirectCompositionOutput::initialize(void*, RenderCore&, uint32_t, uint32_t, bool, std::string*) { return false; }
bool DirectCompositionOutput::initialize(void*, RenderCore&, uint32_t, uint32_t, std::string*) { return false; }
bool DirectCompositionOutput::resize(RenderCore&, uint32_t, uint32_t, std::string*) { return false; }
bool DirectCompositionOutput::set_capture_protection(RenderCore&, bool, std::string*) { return false; }
bool DirectCompositionOutput::capture_protected() const { return false; }
bool DirectCompositionOutput::begin_frame(RenderCore&, std::string*) { return false; }
bool DirectCompositionOutput::present(std::string*) { return false; }
}
#endif
