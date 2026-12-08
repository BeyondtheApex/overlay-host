#pragma once

#include <overlay/scene.h>
#include <overlay/surface_damage.h>
#include <cstdint>
#include <memory>
#include <span>
#include <string>
#include <vector>

struct ID3D11Device;
struct ID3D11RenderTargetView;

namespace overlay {

class RenderCore final {
public:
    struct SurfaceFrame {
        uint32_t width{};
        uint32_t height{};
        std::vector<uint8_t> bgra;
    };
    RenderCore();
    ~RenderCore();

    RenderCore(const RenderCore&) = delete;
    RenderCore& operator=(const RenderCore&) = delete;

    bool initialize(uint32_t width, uint32_t height, std::string* error = nullptr);
    bool resize(uint32_t width, uint32_t height, std::string* error = nullptr);
    void release_native_color_target();
    bool use_native_color_target(ID3D11RenderTargetView* view, uint32_t width, uint32_t height,
                                std::string* error = nullptr);
    bool copy_cef_shared_texture(ovl_id surface, void* shared_handle, uint32_t width,
                                 uint32_t height, std::string* error = nullptr,
                                 std::span<const SurfaceDamageRect> dirty_rects = {});
    void service_surface_frames();
    void release_surface(ovl_id surface);
    uint64_t request_surface_frame(ovl_id surface, uint32_t max_width, uint32_t max_height,
                                   std::string* error = nullptr);
    bool poll_surface_frame(uint64_t request, SurfaceFrame& frame, bool& ready,
                            std::string* error = nullptr);
    bool has_pending_surface_frames() const;
    void cancel_surface_frame(uint64_t request);
    void collect_surface_frames();
    // Applied once to the final premultiplied output, after all Views and overlays.
    void set_global_opacity(float opacity);
    float global_opacity() const;
    bool last_frame_has_content() const;
    bool render(const SceneSnapshot& scene, ovl_id camera, ovl_id output = 0,
                std::string* error = nullptr, ovl_id focused_view = 0);
    bool render(const SceneSnapshot& scene, ovl_id camera, std::string* error) {
        return render(scene, camera, 0, error);
    }

    ID3D11RenderTargetView* color_target() const;
    ID3D11Device* native_device() const;
    uint32_t width() const;
    uint32_t height() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
