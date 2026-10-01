#pragma once

#include <overlay/scene.h>

#include <slang-rhi.h>

#include <cstdint>
#include <memory>
#include <string>

namespace overlay {

class RenderCore final {
public:
    RenderCore();
    ~RenderCore();

    RenderCore(const RenderCore&) = delete;
    RenderCore& operator=(const RenderCore&) = delete;

    bool initialize(uint32_t width, uint32_t height, std::string* error = nullptr,
                    rhi::Format target_format = rhi::Format::RGBA8Unorm);
    bool resize(uint32_t width, uint32_t height, std::string* error = nullptr);
    void wait_idle();
    void release_native_color_target();
    bool use_native_color_target(void* d3d12_resource, uint32_t width, uint32_t height,
                                std::string* error = nullptr);
    bool copy_cef_shared_texture(ovl_id surface, void* shared_handle, uint32_t width,
                                 uint32_t height, std::string* error = nullptr);
    void release_surface(ovl_id surface);
    bool render(const SceneSnapshot& scene, ovl_id camera, ovl_id output = 0,
                std::string* error = nullptr, ovl_id focused_view = 0);
    bool render(const SceneSnapshot& scene, ovl_id camera, std::string* error) {
        return render(scene, camera, 0, error);
    }

    rhi::ITexture* color_target() const;
    void* native_d3d12_device() const;
    void* native_d3d12_queue() const;
    uint32_t width() const;
    uint32_t height() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
