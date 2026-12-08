#include <overlay/render_core.h>

#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <vector>

using Microsoft::WRL::ComPtr;

namespace {
void require(bool condition, const std::string& message) {
    if (!condition) throw std::runtime_error(message);
}

void upload(overlay::RenderCore& renderer, ID3D11Device* device, ID3D11DeviceContext* context,
            ovl_id surface, std::array<uint8_t, 4> bgra, UINT size = 1,
            std::span<const overlay::SurfaceDamageRect> dirty = {}) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = size;
    desc.MipLevels = desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
    std::vector<std::array<uint8_t, 4>> source(size * size, bgra);
    D3D11_SUBRESOURCE_DATA data{source.data(), size * 4, 0};
    ComPtr<ID3D11Texture2D> texture;
    require(SUCCEEDED(device->CreateTexture2D(&desc, &data, &texture)), "create source texture");
    ComPtr<ID3D11Query> ready;
    D3D11_QUERY_DESC query{D3D11_QUERY_EVENT, 0};
    require(SUCCEEDED(device->CreateQuery(&query, &ready)), "create upload fence");
    context->End(ready.Get());
    context->Flush();
    HRESULT status;
    while ((status = context->GetData(ready.Get(), nullptr, 0, 0)) == S_FALSE) Sleep(1);
    require(SUCCEEDED(status), "wait for upload");
    ComPtr<IDXGIResource1> resource;
    require(SUCCEEDED(texture.As(&resource)), "query shared source");
    HANDLE handle{};
    require(SUCCEEDED(resource->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &handle)), "share source");
    std::string error;
    const bool imported = renderer.copy_cef_shared_texture(surface, handle, size, size, &error, dirty);
    CloseHandle(handle);
    require(imported, error);
}

std::vector<uint8_t> pixels(overlay::RenderCore& renderer) {
    ComPtr<ID3D11Resource> resource;
    renderer.color_target()->GetResource(&resource);
    ComPtr<ID3D11Texture2D> texture;
    require(SUCCEEDED(resource.As(&texture)), "get output texture");
    D3D11_TEXTURE2D_DESC desc;
    texture->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.BindFlags = desc.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> staging;
    require(SUCCEEDED(renderer.native_device()->CreateTexture2D(&desc, nullptr, &staging)), "create staging texture");
    ComPtr<ID3D11DeviceContext> context;
    renderer.native_device()->GetImmediateContext(&context);
    context->CopyResource(staging.Get(), texture.Get());
    D3D11_MAPPED_SUBRESOURCE mapped{};
    require(SUCCEEDED(context->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &mapped)), "read pixels");
    std::vector<uint8_t> result;
    for (UINT y = 0; y < desc.Height; ++y) {
        auto* row = static_cast<uint8_t*>(mapped.pData) + y * mapped.RowPitch;
        result.insert(result.end(), row, row + desc.Width * 4);
    }
    context->Unmap(staging.Get(), 0);
    return result;
}
}

int main() try {
    overlay::RenderCore renderer;
    std::string error;
    require(renderer.initialize(64, 64, &error), error);
    require(renderer.global_opacity() == 1.0f, "default opacity");
    ComPtr<ID3D11Device> producer;
    ComPtr<ID3D11DeviceContext> context;
    require(SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
        &producer, nullptr, &context)), "create surface producer");

    overlay::Scene scene;
    const auto camera = scene.create_camera(scene.create_node(0), overlay::ProjectionKind::Orthographic, 1);
    require(scene.update_camera(camera, overlay::ProjectionKind::Orthographic, 1, 64, 1, .01f, 1000), "camera");
    const auto back_surface = scene.create_surface("opacity-test", 1, 1);
    const auto front_surface = scene.create_surface("opacity-test", 1, 1);
    upload(renderer, producer.Get(), context.Get(), back_surface, {255, 0, 0, 255});
    upload(renderer, producer.Get(), context.Get(), front_surface, {0, 128, 0, 128});
    upload(renderer, producer.Get(), context.Get(), front_surface, {0, 0, 128, 128});
    const auto back_node = scene.create_node(0), front_node = scene.create_node(0);
    auto transform = overlay::Transform::identity();
    transform.matrix[0] = transform.matrix[5] = 48;
    transform.matrix[14] = 1;
    require(scene.update_node(back_node, transform, 0, true), "back placement");
    transform.matrix[0] = transform.matrix[5] = 24;
    require(scene.update_node(front_node, transform, 1, true), "front placement");
    const auto back = scene.create_view(back_node, back_surface);
    const auto front = scene.create_view(front_node, front_surface);
    require(scene.update_view(front, .5f, true, true, true), "per-View opacity");

    // Cover the owned target and the native target used by DirectComposition.
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = desc.Height = 64;
    desc.ArraySize = desc.MipLevels = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> target;
    ComPtr<ID3D11RenderTargetView> native_target;
    require(SUCCEEDED(renderer.native_device()->CreateTexture2D(&desc, nullptr, &target)), "create test target");
    require(SUCCEEDED(renderer.native_device()->CreateRenderTargetView(target.Get(), nullptr, &native_target)), "create target view");
    for (const auto* kind : {"desktop.overlay", "native.window"}) {
        const auto output = scene.create_output(kind, 64, 64, true, camera);
        require(scene.bind_view_output(back, output) && scene.bind_view_output(front, output), "bind Views");
        if (std::string(kind) == "native.window") {
            require(renderer.use_native_color_target(native_target.Get(), 64, 64, &error), error);
        }
        const auto snapshot = scene.snapshot();
        renderer.set_global_opacity(1);
        require(renderer.render(snapshot, camera, output, &error, front), error);
        const auto baseline = pixels(renderer);
        const size_t center = (32 * 64 + 32) * 4;
        std::cout << kind << " center BGRA: " << int(baseline[center]) << ',' << int(baseline[center + 1])
                  << ',' << int(baseline[center + 2]) << ',' << int(baseline[center + 3]) << '\n';
        require(std::abs(int(baseline[center]) - 191) <= 1 &&
                std::abs(int(baseline[center + 2]) - 64) <= 1 && baseline[center + 3] == 255,
                "overlapping Views must compose before global opacity");
        for (float opacity : {.5f, 0.0f, .25f, 1.0f}) {
            renderer.set_global_opacity(opacity);
            require(renderer.render(snapshot, camera, output, &error, front), error);
            const auto actual = pixels(renderer);
            for (size_t i = 0; i < actual.size(); ++i)
                require(std::abs(float(actual[i]) - baseline[i] * opacity) <= 1,
                        std::string(kind) + " RGB/alpha did not scale together at opacity " + std::to_string(opacity));
        }
        require(scene.generation() == snapshot.generation, "global opacity must preserve View state");
    }
    // Each producer handle contains entirely different pixels outside damage.
    // A full copy on the second paint would overwrite the saved background.
    constexpr overlay::SurfaceDamageRect dirty[] = {{0, 1, 1, 1}, {2, 0, 1, 1}};
    auto verify_surface = [&](UINT size, auto expected) {
        auto request = renderer.request_surface_frame(front_surface, size, size, &error);
        bool ready = false;
        overlay::RenderCore::SurfaceFrame frame;
        for (int i = 0; i < 500 && !ready; ++i) {
            renderer.service_surface_frames();
            require(renderer.poll_surface_frame(request, frame, ready, &error), error);
            if (!ready) Sleep(1);
        }
        require(ready && frame.width == size && frame.height == size, "thumbnail dimensions");
        for (UINT y = 0; y < size; ++y)
            for (UINT x = 0; x < size; ++x)
                require(frame.bgra[(y * size + x) * 4] == expected(x, y), "damage readback mismatch");
    };
    upload(renderer, producer.Get(), context.Get(), front_surface, {11,0,0,255}, 4, dirty);
    upload(renderer, producer.Get(), context.Get(), front_surface, {22,0,0,255}, 4, dirty);
    verify_surface(4, [](UINT x, UINT y) { return (x == 0 && y == 1) || (x == 2 && y == 0) ? 22 : 11; });
    constexpr overlay::SurfaceDamageRect invalid[] = {{3, 3, 2, 2}};
    upload(renderer, producer.Get(), context.Get(), front_surface, {33,0,0,255}, 4, invalid);
    verify_surface(4, [](UINT, UINT) { return 33; });
    upload(renderer, producer.Get(), context.Get(), front_surface, {44,0,0,255}, 3, dirty);
    verify_surface(3, [](UINT, UINT) { return 44; });
    renderer.release_surface(front_surface);
    upload(renderer, producer.Get(), context.Get(), front_surface, {55,0,0,255}, 3, dirty);
    verify_surface(3, [](UINT, UINT) { return 55; });
    std::cout << "PASS final RGB/alpha, overlapping Views, focus outline, zero/recovery, cached scene, owned/native targets\n";
    return 0;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
