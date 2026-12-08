#include "render_impl.h"
#include <algorithm>
#include <cstring>

namespace overlay {
namespace {
bool valid_damage(const SurfaceDamageRect& r, UINT width, UINT height) {
    return r.x >= 0 && r.y >= 0 && r.width > 0 && r.height > 0 &&
           int64_t(r.x) + r.width <= width && int64_t(r.y) + r.height <= height;
}
}

bool RenderCore::copy_cef_shared_texture(ovl_id surface, void* handle, uint32_t width, uint32_t height,
                                         std::string* error, std::span<const SurfaceDamageRect> damage) {
    if (!impl_->device || !surface || !handle || !width || !height)
        return check_gpu(E_INVALIDARG, "CEF shared frame", error);
    ComPtr<ID3D11Texture2D> source;
    if (!check_gpu(impl_->device->OpenSharedResource1(handle, IID_PPV_ARGS(&source)), "open CEF frame", error))
        return false;
    D3D11_TEXTURE2D_DESC desc{};
    source->GetDesc(&desc);
    if (desc.Width != width || desc.Height != height || desc.MipLevels != 1 || desc.ArraySize != 1 ||
        desc.SampleDesc.Count != 1 ||
        (desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM && desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM &&
         desc.Format != DXGI_FORMAT_B8G8R8A8_UNORM_SRGB && desc.Format != DXGI_FORMAT_R8G8B8A8_UNORM_SRGB))
        return check_gpu(E_INVALIDARG, "CEF frame dimensions or format", error);

    auto current = impl_->surfaces.find(surface);
    Impl::SurfaceTexture replacement;
    bool replace = current == impl_->surfaces.end() || current->second.desc.Width != width ||
                   current->second.desc.Height != height || current->second.desc.Format != desc.Format;
    if (replace) {
        replacement.desc = desc;
        replacement.desc.Usage = D3D11_USAGE_DEFAULT;
        replacement.desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        replacement.desc.CPUAccessFlags = replacement.desc.MiscFlags = 0;
        if (!check_gpu(impl_->device->CreateTexture2D(&replacement.desc, nullptr, &replacement.texture),
                       "allocate surface", error) ||
            !check_gpu(impl_->device->CreateShaderResourceView(replacement.texture.Get(), nullptr, &replacement.view),
                       "create surface view", error)) return false;
    }
    auto* destination = replace ? replacement.texture.Get() : current->second.texture.Get();
    ComPtr<IDXGIKeyedMutex> mutex;
    if (desc.MiscFlags & D3D11_RESOURCE_MISC_SHARED_KEYEDMUTEX) {
        if (!check_gpu(source.As(&mutex), "query CEF keyed mutex", error)) return false;
        HRESULT hr = mutex->AcquireSync(0, 1000);
        if (hr != S_OK) return check_gpu(FAILED(hr) ? hr : HRESULT_FROM_WIN32(hr), "acquire CEF frame", error);
    }
    const bool full = replace || damage.empty() || std::ranges::any_of(damage, [&](const auto& rect) {
        return !valid_damage(rect, width, height) || (rect.width == width && rect.height == height);
    });
    if (full) {
        impl_->context->CopyResource(destination, source.Get());
    } else {
        for (const auto& rect : damage) {
            const D3D11_BOX box{UINT(rect.x), UINT(rect.y), 0, UINT(rect.x + rect.width), UINT(rect.y + rect.height), 1};
            impl_->context->CopySubresourceRegion(destination, 0, box.left, box.top, 0, source.Get(), 0, &box);
        }
    }
    // CEF can recycle the source as soon as the callback returns. Wait only
    // through this copy, even when no output consumes the surface this turn.
    const auto value = ++impl_->copy_sequence;
    HRESULT hr = impl_->context->Signal(impl_->copy_fence.Get(), value);
    impl_->context->Flush();
    if (SUCCEEDED(hr)) hr = impl_->copy_fence->SetEventOnCompletion(value, nullptr);
    if (mutex) {
        HRESULT release = mutex->ReleaseSync(0);
        if (SUCCEEDED(hr)) hr = release;
    }
    if (!check_gpu(hr, "complete CEF frame copy", error) ||
        !check_gpu(impl_->device->GetDeviceRemovedReason(), "CEF copy device", error)) return false;
    if (replace) impl_->surfaces.insert_or_assign(surface, std::move(replacement));
    return true;
}

void RenderCore::release_surface(ovl_id surface) {
    impl_->surfaces.erase(surface);
    std::lock_guard lock(impl_->readback_mutex);
    for (auto& [id, request] : impl_->readbacks) {
        if (!request.ready && request.surface == surface) {
            request.ready = true;
            request.error = "surface was released before frame readback completed";
            request.staging.Reset();
        }
    }
}

bool RenderCore::has_pending_surface_frames() const {
    std::lock_guard lock(impl_->readback_mutex);
    return std::ranges::any_of(impl_->readbacks, [](const auto& item) { return !item.second.ready; });
}

void RenderCore::cancel_surface_frame(uint64_t request) {
    std::lock_guard lock(impl_->readback_mutex);
    impl_->readbacks.erase(request);
}

void RenderCore::collect_surface_frames() {
    const auto now = std::chrono::steady_clock::now();
    std::lock_guard lock(impl_->readback_mutex);
    std::erase_if(impl_->readbacks, [&](const auto& item) {
        return now - item.second.created >= std::chrono::seconds(5);
    });
}

uint64_t RenderCore::request_surface_frame(ovl_id surface, uint32_t width, uint32_t height, std::string* error) {
    if (!surface || !width || !height || width > 4096 || height > 4096) {
        if (error) *error = "invalid surface or thumbnail bounds";
        return 0;
    }
    collect_surface_frames();
    std::lock_guard lock(impl_->readback_mutex);
    if (impl_->readbacks.size() >= 16) {
        if (error) *error = "too many pending frame requests";
        return 0;
    }
    auto id = impl_->next_readback_id++;
    auto& request = impl_->readbacks[id];
    request.surface = surface;
    request.max_width = width;
    request.max_height = height;
    request.created = std::chrono::steady_clock::now();
    return id;
}

bool RenderCore::poll_surface_frame(uint64_t id, SurfaceFrame& frame, bool& ready, std::string* error) {
    std::lock_guard lock(impl_->readback_mutex);
    auto it = impl_->readbacks.find(id);
    if (it == impl_->readbacks.end()) {
        if (error) *error = "frame request not found";
        return false;
    }
    ready = it->second.ready;
    if (!ready) return true;
    bool success = it->second.error.empty();
    if (success) frame = std::move(it->second.frame);
    else if (error) *error = it->second.error;
    impl_->readbacks.erase(it);
    return success;
}

void RenderCore::service_surface_frames() {
    std::lock_guard lock(impl_->readback_mutex);
    bool submitted = false;
    for (auto& [id, request] : impl_->readbacks) {
        if (request.ready) continue;
        if (!request.staging) {
            auto it = impl_->surfaces.find(request.surface);
            if (it == impl_->surfaces.end()) continue;
            auto desc = it->second.desc;
            desc.Usage = D3D11_USAGE_STAGING;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            desc.BindFlags = 0;
            if (!check_gpu(impl_->device->CreateTexture2D(&desc, nullptr, &request.staging),
                           "allocate thumbnail readback", &request.error)) {
                request.ready = true;
                continue;
            }
            impl_->context->CopyResource(request.staging.Get(), it->second.texture.Get());
            submitted = true;
            continue;
        }
        D3D11_MAPPED_SUBRESOURCE mapped{};
        HRESULT hr = impl_->context->Map(request.staging.Get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped);
        if (hr == DXGI_ERROR_WAS_STILL_DRAWING) continue;
        request.ready = true;
        if (!check_gpu(hr, "map thumbnail readback", &request.error)) continue;
        D3D11_TEXTURE2D_DESC desc{};
        request.staging->GetDesc(&desc);
        const float scale = std::min({1.f, float(request.max_width) / desc.Width, float(request.max_height) / desc.Height});
        auto& frame = request.frame;
        frame.width = std::max(1u, UINT(desc.Width * scale));
        frame.height = std::max(1u, UINT(desc.Height * scale));
        frame.bgra.resize(size_t(frame.width) * frame.height * 4);
        const bool rgba = desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM || desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB;
        for (UINT y = 0; y < frame.height; ++y) {
            const auto* row = static_cast<const uint8_t*>(mapped.pData) + size_t(y) * desc.Height / frame.height * mapped.RowPitch;
            auto* out = frame.bgra.data() + size_t(y) * frame.width * 4;
            if (!rgba && frame.width == desc.Width) {
                std::memcpy(out, row, frame.width * 4);
                continue;
            }
            for (UINT x = 0; x < frame.width; ++x) {
                std::memcpy(out, row + size_t(x) * desc.Width / frame.width * 4, 4);
                if (rgba) std::swap(out[0], out[2]);
                out += 4;
            }
        }
        impl_->context->Unmap(request.staging.Get(), 0);
        request.staging.Reset();
    }
    if (submitted) impl_->context->Flush();
}
}
