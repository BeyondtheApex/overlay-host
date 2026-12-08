#include "render_impl.h"
#include <d3dcompiler.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>

namespace overlay {
namespace {
constexpr char shader[] = R"hlsl(
Texture2D sourceTexture;
SamplerState sourceSampler;
struct Input { float3 position : POSITION; float4 color : COLOR; float2 uv : TEXCOORD; };
struct Output { float4 position : SV_Position; float4 color : COLOR; float2 uv : TEXCOORD; };
Output vertexMain(Input input) {
    Output result = {float4(input.position, 1), input.color, input.uv};
    return result;
}
Output fullscreenMain(uint id : SV_VertexID) {
    float2 corner = float2((id << 1) & 2, id & 2);
    Output result = {float4(corner * 2 - 1, 0, 1), float4(1,1,1,1), float2(-1,-1)};
    return result;
}
float4 pixelMain(Output input) : SV_Target {
    if (input.uv.x < 0) return input.color;
    float4 color = sourceTexture.Sample(sourceSampler, input.uv);
    return float4(color.rgb * input.color.rgb, color.a) * input.color.a;
}
)hlsl";

bool compile(const char* entry, const char* profile, ComPtr<ID3DBlob>& code, std::string* error) {
    ComPtr<ID3DBlob> diagnostics;
    HRESULT hr = D3DCompile(shader, sizeof(shader)-1, "overlay", nullptr, nullptr, entry, profile,
                            D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &diagnostics);
    if (FAILED(hr) && diagnostics && error) {
        *error = static_cast<const char*>(diagnostics->GetBufferPointer());
        return false;
    }
    return check_gpu(hr, entry, error);
}
using Matrix = std::array<float, 16>;

Matrix multiply(const Matrix& a, const Matrix& b) {
    Matrix result{};
    for (int column = 0; column < 4; ++column) {
        for (int row = 0; row < 4; ++row) {
            for (int k = 0; k < 4; ++k) {
                result[column * 4 + row] += a[k * 4 + row] * b[column * 4 + k];
            }
        }
    }
    return result;
}

std::array<float, 4> transform(const Matrix& matrix, float x, float y, float z) {
    return {
        matrix[0] * x + matrix[4] * y + matrix[8] * z + matrix[12],
        matrix[1] * x + matrix[5] * y + matrix[9] * z + matrix[13],
        matrix[2] * x + matrix[6] * y + matrix[10] * z + matrix[14],
        matrix[3] * x + matrix[7] * y + matrix[11] * z + matrix[15],
    };
}

bool inverse(const Matrix& source, Matrix& inverse);

std::vector<Vertex> focus_outline(const SceneSnapshot& scene, ovl_id camera_id, ovl_id output_id,
                                  ovl_id view_id, uint32_t width, uint32_t height, bool force_front) {
    if (!view_id || !width || !height) return {};
    const auto camera = std::find_if(scene.cameras.begin(), scene.cameras.end(),
        [camera_id](const Camera& item) { return item.id == camera_id; });
    const auto view = std::find_if(scene.views.begin(), scene.views.end(),
        [view_id](const View& item) { return item.id == view_id; });
    if (camera == scene.cameras.end() || view == scene.views.end() ||
        (output_id && view->output != output_id) || !view->visible || view->opacity <= 0.0f) return {};

    std::unordered_map<ovl_id, const Node*> nodes;
    for (const auto& node : scene.nodes) nodes.emplace(node.id, &node);
    std::unordered_map<ovl_id, Matrix> worlds;
    std::function<Matrix(ovl_id, uint32_t)> world = [&](ovl_id id, uint32_t depth) -> Matrix {
        if (depth > 128) return Transform::identity().matrix;
        if (const auto found = worlds.find(id); found != worlds.end()) return found->second;
        const auto found = nodes.find(id);
        if (found == nodes.end()) return Transform::identity().matrix;
        Matrix result = found->second->local_transform.matrix;
        if (found->second->parent) result = multiply(world(found->second->parent, depth + 1), result);
        worlds.emplace(id, result);
        return result;
    };
    for (ovl_id node_id = view->node; node_id;) {
        const auto found = nodes.find(node_id);
        if (found == nodes.end() || !found->second->visible) return {};
        node_id = found->second->parent;
    }
    Matrix camera_inverse{};
    if (!inverse(world(camera->node, 0), camera_inverse)) return {};
    const Matrix view_projection = multiply(camera->projection_matrix(), camera_inverse);
    const Matrix mvp = multiply(view_projection, world(view->node, 0));
    constexpr float corners[4][2] = {{-0.5f, -0.5f}, {0.5f, -0.5f}, {0.5f, 0.5f}, {-0.5f, 0.5f}};
    std::array<std::array<float, 3>, 4> projected{};
    for (size_t i = 0; i < projected.size(); ++i) {
        const auto point = transform(mvp, corners[i][0], corners[i][1], 0.0f);
        if (point[3] <= 1e-6f) return {};
        projected[i] = {point[0] / point[3], point[1] / point[3], point[2] / point[3]};
    }

    constexpr float half_width_px = 2.0f;
    constexpr float depth = 0.0001f;
    constexpr float color[4] = {0.05f, 0.75f, 1.0f, 0.95f};
    std::vector<Vertex> result;
    result.reserve(24);
    const auto emit = [&](float x, float y, float z) {
        Vertex vertex{};
        vertex.position[0] = x;
        vertex.position[1] = y;
        vertex.position[2] = force_front ? depth : z;
        for (size_t channel = 0; channel < 4; ++channel) vertex.color[channel] = color[channel];
        vertex.uv[0] = -1.0f;
        vertex.uv[1] = -1.0f;
        result.push_back(vertex);
    };
    for (size_t i = 0; i < projected.size(); ++i) {
        const auto& a = projected[i];
        const auto& b = projected[(i + 1) % projected.size()];
        const float dx = (b[0] - a[0]) * static_cast<float>(width) * 0.5f;
        const float dy = (a[1] - b[1]) * static_cast<float>(height) * 0.5f;
        const float length = std::sqrt(dx * dx + dy * dy);
        if (length < 1.0f) continue;
        const float nx = -dy / length * half_width_px * 2.0f / static_cast<float>(width);
        const float ny = dx / length * half_width_px * 2.0f / static_cast<float>(height);
        const float ax0 = a[0] + nx, ay0 = a[1] + ny;
        const float ax1 = a[0] - nx, ay1 = a[1] - ny;
        const float bx0 = b[0] + nx, by0 = b[1] + ny;
        const float bx1 = b[0] - nx, by1 = b[1] - ny;
        emit(ax0, ay0, a[2]); emit(bx0, by0, b[2]); emit(bx1, by1, b[2]);
        emit(ax0, ay0, a[2]); emit(bx1, by1, b[2]); emit(ax1, ay1, a[2]);
    }
    return result;
}

bool inverse(const Matrix& source, Matrix& inverse) {
    float augmented[4][8]{};
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) augmented[row][column] = source[column * 4 + row];
        augmented[row][row + 4] = 1.0f;
    }
    for (int column = 0; column < 4; ++column) {
        int pivot = column;
        for (int row = column + 1; row < 4; ++row) {
            if (std::abs(augmented[row][column]) > std::abs(augmented[pivot][column])) pivot = row;
        }
        if (std::abs(augmented[pivot][column]) < 1e-8f) return false;
        for (int k = 0; k < 8; ++k) std::swap(augmented[column][k], augmented[pivot][k]);
        const float divisor = augmented[column][column];
        for (float& value : augmented[column]) value /= divisor;
        for (int row = 0; row < 4; ++row) {
            if (row == column) continue;
            const float factor = augmented[row][column];
            for (int k = 0; k < 8; ++k) augmented[row][k] -= factor * augmented[column][k];
        }
    }
    for (int row = 0; row < 4; ++row)
        for (int column = 0; column < 4; ++column)
            inverse[column * 4 + row] = augmented[row][column + 4];
    return true;
}

}

RenderCore::RenderCore() : impl_(std::make_unique<Impl>()) {}
RenderCore::~RenderCore() = default;

bool RenderCore::initialize(uint32_t width, uint32_t height, std::string* error) {
    ComPtr<ID3D11Device> device;
    ComPtr<ID3D11DeviceContext> context;
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    if (std::getenv("OVERLAY_D3D11_DEBUG")) flags |= D3D11_CREATE_DEVICE_DEBUG;
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, 2,
                                   D3D11_SDK_VERSION, &device, nullptr, &context);
    if (!check_gpu(hr, "D3D11CreateDevice", error) ||
        !check_gpu(device.As(&impl_->device), "query D3D11 device", error) ||
        !check_gpu(context.As(&impl_->context), "query D3D11 context", error) ||
        !check_gpu(impl_->device->CreateFence(0, D3D11_FENCE_FLAG_NONE, IID_PPV_ARGS(&impl_->copy_fence)),
                   "create CEF copy fence", error)) return false;

    ComPtr<ID3DBlob> vertex, fullscreen, pixel;
    if (!compile("vertexMain", "vs_5_0", vertex, error) ||
        !compile("fullscreenMain", "vs_5_0", fullscreen, error) ||
        !compile("pixelMain", "ps_5_0", pixel, error)) return false;
    const D3D11_INPUT_ELEMENT_DESC elements[] = {
        {"POSITION", 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, offsetof(Vertex, position), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"COLOR", 0, DXGI_FORMAT_R32G32B32A32_FLOAT, 0, offsetof(Vertex, color), D3D11_INPUT_PER_VERTEX_DATA, 0},
        {"TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, offsetof(Vertex, uv), D3D11_INPUT_PER_VERTEX_DATA, 0}
    };
    if (!check_gpu(device->CreateInputLayout(elements, 3, vertex->GetBufferPointer(), vertex->GetBufferSize(),
                                              &impl_->layout), "create vertex layout", error) ||
        !check_gpu(device->CreateVertexShader(vertex->GetBufferPointer(), vertex->GetBufferSize(), nullptr,
                                               &impl_->vertex_shader), "create scene vertex shader", error) ||
        !check_gpu(device->CreateVertexShader(fullscreen->GetBufferPointer(), fullscreen->GetBufferSize(), nullptr,
                                               &impl_->fullscreen_shader), "create fullscreen shader", error) ||
        !check_gpu(device->CreatePixelShader(pixel->GetBufferPointer(), pixel->GetBufferSize(), nullptr,
                                              &impl_->pixel_shader), "create pixel shader", error)) return false;
    D3D11_BLEND_DESC blending{};
    auto& target = blending.RenderTarget[0];
    target.BlendEnable = TRUE;
    target.SrcBlend = target.SrcBlendAlpha = D3D11_BLEND_ONE;
    target.DestBlend = target.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    target.BlendOp = target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    if (!check_gpu(device->CreateBlendState(&blending, &impl_->blend), "create page blending", error)) return false;
    target.SrcBlend = target.SrcBlendAlpha = D3D11_BLEND_ZERO;
    target.DestBlend = target.DestBlendAlpha = D3D11_BLEND_BLEND_FACTOR;
    if (!check_gpu(device->CreateBlendState(&blending, &impl_->opacity_blend), "create opacity blending", error)) return false;
    D3D11_RASTERIZER_DESC raster{};
    raster.FillMode = D3D11_FILL_SOLID;
    raster.CullMode = D3D11_CULL_NONE;
    raster.DepthClipEnable = raster.ScissorEnable = TRUE;
    D3D11_SAMPLER_DESC sampler{};
    sampler.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sampler.AddressU = sampler.AddressV = sampler.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sampler.ComparisonFunc = D3D11_COMPARISON_NEVER;
    sampler.MaxLOD = D3D11_FLOAT32_MAX;
    if (!check_gpu(device->CreateRasterizerState(&raster, &impl_->rasterizer), "create rasterizer", error) ||
        !check_gpu(device->CreateSamplerState(&sampler, &impl_->sampler), "create sampler", error)) return false;
    return resize(width, height, error);
}

bool RenderCore::resize(uint32_t width, uint32_t height, std::string* error) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.BindFlags = D3D11_BIND_RENDER_TARGET;
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11RenderTargetView> target;
    if (!impl_->device || !check_gpu(impl_->device->CreateTexture2D(&desc, nullptr, &texture), "allocate scene target", error) ||
        !check_gpu(impl_->device->CreateRenderTargetView(texture.Get(), nullptr, &target), "create scene target view", error))
        return false;
    impl_->owned_color = target;
    impl_->owned_width = width;
    impl_->owned_height = height;
    return use_native_color_target(target.Get(), width, height, error);
}

void RenderCore::release_native_color_target() {
    impl_->context->OMSetRenderTargets(0, nullptr, nullptr);
    use_native_color_target(impl_->owned_color.Get(), impl_->owned_width, impl_->owned_height);
}

bool RenderCore::use_native_color_target(ID3D11RenderTargetView* view, uint32_t width, uint32_t height,
                                         std::string* error) {
    if (!view || !width || !height) return check_gpu(E_INVALIDARG, "bind color target", error);
    if (width != impl_->width || height != impl_->height) impl_->cached_scene_generation = 0;
    impl_->color = view;
    impl_->width = width;
    impl_->height = height;
    return true;
}

bool RenderCore::render(const SceneSnapshot& scene, ovl_id camera_id, ovl_id output_id,
                        std::string* error, ovl_id focused_view) {
    if (!impl_->color || !impl_->vertex_shader) {
        if (error) *error = "renderer is not initialized";
        return false;
    }
    const bool rebuild_geometry = impl_->cached_scene_generation != scene.generation ||
        impl_->cached_camera != camera_id || impl_->cached_output != output_id ||
        impl_->cached_focused_view != focused_view;
    if (rebuild_geometry) {
      const auto camera_it = std::find_if(scene.cameras.begin(), scene.cameras.end(),
          [camera_id](const Camera& camera) { return camera.id == camera_id; });
      if (camera_it == scene.cameras.end()) {
          if (error) *error = "camera id does not exist in scene snapshot";
          return false;
      }
      std::unordered_map<ovl_id, const Node*> nodes;
      for (const Node& node : scene.nodes) nodes.emplace(node.id, &node);
      std::unordered_map<ovl_id, Matrix> world_cache;
      std::unordered_map<ovl_id, bool> visibility_cache;
      std::function<Matrix(ovl_id, uint32_t)> world_matrix = [&](ovl_id id, uint32_t depth) -> Matrix {
        if (depth > 128) return Transform::identity().matrix;
        if (auto found = world_cache.find(id); found != world_cache.end()) return found->second;
        const auto found = nodes.find(id);
        if (found == nodes.end()) return Transform::identity().matrix;
        Matrix result = found->second->local_transform.matrix;
        if (found->second->parent) result = multiply(world_matrix(found->second->parent, depth + 1), result);
        world_cache.emplace(id, result);
        return result;
      };
      std::function<bool(ovl_id, uint32_t)> node_visible = [&](ovl_id id, uint32_t depth) -> bool {
        if (depth > 128) return false;
        if (auto found = visibility_cache.find(id); found != visibility_cache.end()) return found->second;
        const auto found = nodes.find(id);
        if (found == nodes.end()) return false;
        bool visible = found->second->visible;
        if (visible && found->second->parent) visible = node_visible(found->second->parent, depth + 1);
        visibility_cache.emplace(id, visible);
        return visible;
      };
      Matrix camera_world = world_matrix(camera_it->node, 0);
      Matrix camera_inverse{};
      if (!inverse(camera_world, camera_inverse)) {
          if (error) *error = "camera transform is singular";
          return false;
      }
      const Matrix view_projection = multiply(camera_it->projection_matrix(), camera_inverse);

      impl_->cached_batches.clear();
      impl_->cached_vertices.clear();
      impl_->cached_vertices.reserve(scene.views.size() * 6);
      std::unordered_map<ovl_id, const View*> view_lookup;
      for (const auto& item : scene.views) view_lookup.emplace(item.id, &item);
      std::vector<const View*> ordered_views;
      ordered_views.reserve(scene.views.size());
      for (const View& view : scene.views) ordered_views.push_back(&view);
      std::stable_sort(ordered_views.begin(), ordered_views.end(), [&](const View* lhs, const View* rhs) {
        const auto left_node = nodes.find(lhs->node), right_node = nodes.find(rhs->node);
        const int32_t left_order = left_node == nodes.end() ? 0 : left_node->second->order;
        const int32_t right_order = right_node == nodes.end() ? 0 : right_node->second->order;
        if (left_order != right_order) return left_order < right_order;
        return lhs->id < rhs->id;
      });
      for (const View* view_pointer : ordered_views) {
        const View& view = *view_pointer;
        if (output_id != 0 && view.output != output_id) continue;
        const auto node_it = nodes.find(view.node);
        if (node_it == nodes.end() || !node_visible(view.node, 0) || !view.visible || view.opacity <= 0.0f) continue;
        const auto owner_it = view_lookup.find(view.overlay_parent);
        const View* owner = owner_it == view_lookup.end() ? nullptr : owner_it->second;
        if (view.overlay_parent && (!owner || !owner->visible ||
            owner->output != view.output || !node_visible(owner->node, 0))) continue;
        Matrix model_view_projection = multiply(view_projection, world_matrix(view.node, 0));
        const float corners[4][2] = {{-0.5f, -0.5f}, {0.5f, -0.5f},
                                     {0.5f, 0.5f}, {-0.5f, 0.5f}};
        Vertex projected[4]{};
        bool valid = true;
        for (int index = 0; index < 4; ++index) {
            auto point = transform(model_view_projection, corners[index][0], corners[index][1], 0.0f);
            if (point[3] <= 1e-6f) { valid = false; break; }
            for (int channel = 0; channel < 3; ++channel) projected[index].position[channel] = point[channel] / point[3];
            projected[index].color[0] = 1.0f;
            projected[index].color[1] = 1.0f;
            projected[index].color[2] = 1.0f;
            projected[index].color[3] = view.opacity;
            projected[index].uv[0] = (corners[index][0] + 0.5f);
            projected[index].uv[1] = 0.5f - corners[index][1];
        }
        if (!valid) continue;
        constexpr int indices[] = {0, 1, 2, 0, 2, 3};
        const auto owner_node = owner ? nodes.find(owner->node) : nodes.end();
        const auto stack = view_stack(view, owner,
            node_it->second->order, owner_node == nodes.end() ? 0 : owner_node->second->order,
            camera_it->projection, focused_view);
        impl_->cached_batches.push_back({view.surface,
            static_cast<uint32_t>(impl_->cached_vertices.size()), 6,
            stack});
        for (int index : indices) impl_->cached_vertices.push_back(projected[index]);
        if (view.id == focused_view) {
          std::vector<Vertex> outline = focus_outline(scene, camera_id, output_id, focused_view,
              impl_->width, impl_->height, camera_it->projection == ProjectionKind::Orthographic);
          if (!outline.empty()) {
            impl_->cached_batches.push_back({0,
                static_cast<uint32_t>(impl_->cached_vertices.size()),
                static_cast<uint32_t>(outline.size()), stack});
            impl_->cached_vertices.insert(impl_->cached_vertices.end(), outline.begin(), outline.end());
          }
        }
      }
      std::stable_sort(impl_->cached_batches.begin(), impl_->cached_batches.end(),
          [](const DrawBatch& left, const DrawBatch& right) { return left.stack < right.stack; });
      impl_->vertices_uploaded = false;
      impl_->cached_focused_view = focused_view;
      impl_->cached_scene_generation = scene.generation;
      impl_->cached_camera = camera_id;
      impl_->cached_output = output_id;
    }
    const auto& batches = impl_->cached_batches;
    const auto& vertices = impl_->cached_vertices;

    if (!impl_->vertices_uploaded && !vertices.empty()) {
        if (vertices.size() > UINT_MAX / sizeof(Vertex)) return check_gpu(E_INVALIDARG, "vertex count", error);
        if (vertices.size() > impl_->vertex_capacity) {
            D3D11_BUFFER_DESC desc{};
            desc.ByteWidth = static_cast<UINT>(vertices.size() * sizeof(Vertex));
            desc.Usage = D3D11_USAGE_DYNAMIC;
            desc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
            desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
            ComPtr<ID3D11Buffer> buffer;
            if (!check_gpu(impl_->device->CreateBuffer(&desc, nullptr, &buffer), "allocate vertices", error)) return false;
            impl_->vertex_buffer = std::move(buffer);
            impl_->vertex_capacity = vertices.size();
        }
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (!check_gpu(impl_->context->Map(impl_->vertex_buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped),
                       "upload vertices", error)) return false;
        std::memcpy(mapped.pData, vertices.data(), vertices.size() * sizeof(Vertex));
        impl_->context->Unmap(impl_->vertex_buffer.Get(), 0);
        impl_->vertices_uploaded = true;
    }
    auto* ctx = impl_->context.Get();
    constexpr float clear[4]{};
    ctx->OMSetRenderTargets(1, impl_->color.GetAddressOf(), nullptr);
    ctx->ClearRenderTargetView(impl_->color.Get(), clear);
    ctx->OMSetBlendState(impl_->blend.Get(), nullptr, UINT_MAX);
    ctx->RSSetState(impl_->rasterizer.Get());
    D3D11_VIEWPORT viewport{0, 0, float(impl_->width), float(impl_->height), 0, 1};
    ctx->RSSetViewports(1, &viewport);
    const RECT full{0, 0, LONG(impl_->width), LONG(impl_->height)};
    RECT clip = full;
    if (const auto destination = std::ranges::find(scene.outputs, output_id, &Output::id); destination != scene.outputs.end()) {
        auto bounds = destination->clip.pixels(impl_->width, impl_->height);
        clip = {LONG(bounds[0]), LONG(bounds[1]), LONG(std::max(bounds[0], bounds[2])), LONG(std::max(bounds[1], bounds[3]))};
    }
    ctx->RSSetScissorRects(1, &clip);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->IASetInputLayout(impl_->layout.Get());
    const UINT stride = sizeof(Vertex), offset = 0;
    ctx->IASetVertexBuffers(0, 1, impl_->vertex_buffer.GetAddressOf(), &stride, &offset);
    ctx->VSSetShader(impl_->vertex_shader.Get(), nullptr, 0);
    ctx->PSSetShader(impl_->pixel_shader.Get(), nullptr, 0);
    ctx->PSSetSamplers(0, 1, impl_->sampler.GetAddressOf());
    bool drew_content = false;
    for (const auto& batch : batches) {
        ID3D11ShaderResourceView* view = nullptr;
        if (batch.surface) {
            const auto surface = impl_->surfaces.find(batch.surface);
            if (surface == impl_->surfaces.end()) continue;
            view = surface->second.view.Get();
        }
        ctx->PSSetShaderResources(0, 1, &view);
        ctx->Draw(batch.count, batch.first);
        drew_content = true;
    }
    ID3D11ShaderResourceView* unbound = nullptr;
    ctx->PSSetShaderResources(0, 1, &unbound);
    if (drew_content && impl_->global_opacity < 1.0f) {
        float factor[4];
        std::fill_n(factor, 4, impl_->global_opacity);
        ctx->OMSetBlendState(impl_->opacity_blend.Get(), factor, UINT_MAX);
        ctx->RSSetScissorRects(1, &full);
        ctx->IASetInputLayout(nullptr);
        ctx->VSSetShader(impl_->fullscreen_shader.Get(), nullptr, 0);
        ctx->Draw(3, 0);
    }
    impl_->last_frame_has_content = drew_content;
    return true;
}

ID3D11Device* RenderCore::native_device() const { return impl_->device.Get(); }
ID3D11RenderTargetView* RenderCore::color_target() const { return impl_->color.Get(); }
void RenderCore::set_global_opacity(float opacity) { impl_->global_opacity = opacity; }
float RenderCore::global_opacity() const { return impl_->global_opacity; }
bool RenderCore::last_frame_has_content() const { return impl_->last_frame_has_content; }
uint32_t RenderCore::width() const { return impl_->width; }
uint32_t RenderCore::height() const { return impl_->height; }

}
