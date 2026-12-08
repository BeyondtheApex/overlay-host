#pragma once
#include <overlay/render_core.h>
#include <d3d11_4.h>
#include <wrl/client.h>
#include <array>
#include <chrono>
#include <mutex>
#include <unordered_map>

namespace overlay {
using Microsoft::WRL::ComPtr;
struct Vertex {
    float position[3];
    float color[4];
    float uv[2];
};

struct DrawBatch {
    ovl_id surface{};
    uint32_t first{};
    uint32_t count{6};
    std::array<int64_t, 4> stack{};
};

struct RenderCore::Impl {
    ComPtr<ID3D11Device5> device;
    ComPtr<ID3D11DeviceContext4> context;
    ComPtr<ID3D11Fence> copy_fence;
    uint64_t copy_sequence{};
    ComPtr<ID3D11VertexShader> vertex_shader, fullscreen_shader;
    ComPtr<ID3D11PixelShader> pixel_shader;
    ComPtr<ID3D11InputLayout> layout;
    ComPtr<ID3D11BlendState> blend, opacity_blend;
    ComPtr<ID3D11RasterizerState> rasterizer;
    ComPtr<ID3D11SamplerState> sampler;
    ComPtr<ID3D11Buffer> vertex_buffer;
    size_t vertex_capacity{};
    bool vertices_uploaded{};
    ComPtr<ID3D11RenderTargetView> owned_color, color;
    uint32_t width{}, height{}, owned_width{}, owned_height{};
    float global_opacity{1};
    bool last_frame_has_content{};
    uint64_t cached_scene_generation{};
    ovl_id cached_camera{}, cached_output{}, cached_focused_view{};
    std::vector<Vertex> cached_vertices;
    std::vector<DrawBatch> cached_batches;
    struct SurfaceTexture {
        ComPtr<ID3D11Texture2D> texture;
        ComPtr<ID3D11ShaderResourceView> view;
        D3D11_TEXTURE2D_DESC desc{};
    };
    std::unordered_map<ovl_id, SurfaceTexture> surfaces;
    struct Readback {
        ovl_id surface{};
        uint32_t max_width{}, max_height{};
        ComPtr<ID3D11Texture2D> staging;
        SurfaceFrame frame;
        bool ready{};
        std::string error;
        std::chrono::steady_clock::time_point created;
    };
    std::unordered_map<uint64_t, Readback> readbacks;
    std::mutex readback_mutex;
    uint64_t next_readback_id{1};
};

inline bool check_gpu(HRESULT hr, const char* operation, std::string* error) {
    if (SUCCEEDED(hr)) return true;
    if (error) *error = std::string(operation) + " failed (HRESULT " + std::to_string(hr) + ")";
    return false;
}
}
