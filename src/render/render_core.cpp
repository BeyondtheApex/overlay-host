#include <overlay/render_core.h>
#include <slang-rhi/shader-cursor.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cmath>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <limits>
#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#if defined(_WIN32)
#include <windows.h>
#include <d3d11.h>
#include <d3d11_1.h>
#include <d3d12.h>
#include <dxgi1_2.h>
#include <dxgidebug.h>
#endif

namespace overlay {
namespace {

using namespace rhi;

struct Vertex {
    float position[3];
    float color[4];
    float uv[2];
};

struct DrawBatch {
    ovl_id view{};
    ovl_id surface{};
    uint32_t first{};
    uint32_t count{6};
    uint32_t layer{};
    std::array<int64_t, 4> stack{};
};

constexpr uint32_t kVertexBufferSlotCount = 6;

class RenderDiagnostics final : public IDebugCallback {
public:
    void SLANG_MCALL handleMessage(DebugMessageType, DebugMessageSource, const char* message) override {
        if (message) std::fprintf(stderr, "[slang-rhi] %s\n", message);
        if (message) OutputDebugStringA(message);
    }
};

constexpr char kSceneShader[] = R"slang(
Texture2D<float4> sourceTexture;
SamplerState sourceSampler;
struct VertexInput { float3 position : POSITION; float4 color : COLOR; float2 uv : TEXCOORD; };
struct VertexOutput { float4 position : SV_Position; float4 color : COLOR; float2 uv : TEXCOORD; };
[shader("vertex")]
VertexOutput vertexMain(VertexInput input) {
    VertexOutput output;
    output.position = float4(input.position, 1.0);
    output.color = input.color;
    output.uv = input.uv;
    return output;
}
[shader("fragment")]
float4 fragmentMain(VertexOutput input) : SV_Target {
    if (input.uv.x < 0.0) return input.color;
    float4 sampleColor = sourceTexture.Sample(sourceSampler, input.uv);
    return float4(sampleColor.rgb * input.color.rgb * input.color.a,
                  sampleColor.a * input.color.a);
}
)slang";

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

struct RenderCore::Impl {
    ComPtr<IDevice> device;
    ComPtr<ICommandQueue> queue;
    ComPtr<IRenderPipeline> pipeline;
    ComPtr<IRenderPipeline> overlay_pipeline;
    ComPtr<ISampler> sampler;
    ComPtr<IInputLayout> input_layout;
    struct VertexBufferSlot {
        ComPtr<IBuffer> buffer;
        uint32_t capacity = 0;
        uint64_t fence_value = 0;
    };
    std::array<VertexBufferSlot, kVertexBufferSlotCount> vertex_buffers;
    ComPtr<IFence> vertex_fence;
    uint32_t next_vertex_buffer = 0;
    uint64_t next_vertex_fence_value = 1;
    ComPtr<ITexture> color;
    ComPtr<ITexture> owned_color;
    ComPtr<ITexture> depth;
    uint32_t depth_width = 0;
    uint32_t depth_height = 0;
    Format target_format = Format::RGBA8Unorm;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t vertex_capacity = 0;
    std::unordered_map<ovl_id, ComPtr<ITexture>> surface_textures;
    struct Readback {
        ovl_id surface{};
        uint32_t width{};
        uint32_t height{};
        uint32_t source_width{};
        uint32_t source_height{};
        uint32_t max_width{};
        uint32_t max_height{};
        uint32_t row_pitch{};
        bool bgra{};
        ComPtr<IBuffer> buffer;
        uint64_t fence_value{};
        bool submitted{};
        bool ready{};
        bool canceled{};
        std::string error;
        std::vector<uint8_t> pixels;
        std::chrono::steady_clock::time_point created{};
    };
    std::unordered_map<uint64_t, Readback> readbacks;
    std::mutex readback_mutex;
    ComPtr<IFence> readback_fence;
    uint64_t next_readback_id{1};
    uint64_t next_readback_fence{1};
    uint64_t cached_scene_generation{};
    ovl_id cached_camera{};
    ovl_id cached_output{};
    ovl_id cached_focused_view{};
    std::vector<Vertex> cached_vertices;
    std::vector<DrawBatch> cached_batches;
#if defined(_WIN32)
    ComPtr<ID3D11Device> cef_d3d11_device;
    ComPtr<ID3D11DeviceContext> cef_d3d11_context;
    struct CefBridgeTexture {
        ComPtr<ID3D11Texture2D> texture;
        HANDLE shared_handle = nullptr;
        uint32_t width = 0;
        uint32_t height = 0;
        DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
        ~CefBridgeTexture() { if (shared_handle) CloseHandle(shared_handle); }
    };
    std::unordered_map<ovl_id, std::unique_ptr<CefBridgeTexture>> cef_bridges;
#endif
};

RenderCore::RenderCore() : impl_(std::make_unique<Impl>()) {}
RenderCore::~RenderCore() {
    if (impl_->queue) impl_->queue->waitOnHost();
}

bool RenderCore::initialize(uint32_t width, uint32_t height, std::string* error, Format target_format) {
    if (!width || !height) {
        if (error) *error = "render target dimensions must be non-zero";
        return false;
    }
    DeviceDesc device_desc{};
    device_desc.deviceType = DeviceType::D3D12;
    const bool enable_debug = std::getenv("OVERLAY_D3D12_DEBUG") != nullptr;
#if defined(_WIN32)
    ID3D12Debug* debug_layer = nullptr;
    if (enable_debug &&
        SUCCEEDED(D3D12GetDebugInterface(__uuidof(ID3D12Debug), reinterpret_cast<void**>(&debug_layer)))) {
        debug_layer->EnableDebugLayer();
        debug_layer->Release();
    }
#endif
    static RenderDiagnostics diagnostics_callback;
    device_desc.debugCallback = &diagnostics_callback;
    device_desc.enableValidation = enable_debug;
    const Feature features[] = {Feature::Rasterization};
    device_desc.requiredFeatures = features;
    device_desc.requiredFeatureCount = 1;
    if (SLANG_FAILED(getRHI()->createDevice(device_desc, impl_->device.writeRef()))) {
        if (error) *error = "Slang-RHI could not create a D3D12 device";
        return false;
    }
    if (SLANG_FAILED(impl_->device->getQueue(QueueType::Graphics, impl_->queue.writeRef()))) {
        if (error) *error = "Slang-RHI could not acquire the graphics queue";
        return false;
    }
    FenceDesc vertex_fence_desc{};
    impl_->vertex_fence = impl_->device->createFence(vertex_fence_desc);
    if (!impl_->vertex_fence) {
        if (error) *error = "failed to create vertex upload fence";
        return false;
    }
    impl_->readback_fence = impl_->device->createFence(FenceDesc{});
    if (!impl_->readback_fence) {
        if (error) *error = "failed to create readback fence";
        return false;
    }
#if defined(_WIN32)
    {
        ID3D11Device* cef_device = nullptr;
        ID3D11DeviceContext* cef_context = nullptr;
        D3D_FEATURE_LEVEL feature_level{};
        const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0};
        const HRESULT result = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, 2, D3D11_SDK_VERSION,
            &cef_device, &feature_level, &cef_context);
        if (FAILED(result)) {
            if (error) *error = "failed to create the isolated CEF D3D11 surface bridge";
            return false;
        }
        impl_->cef_d3d11_device.attach(cef_device);
        impl_->cef_d3d11_context.attach(cef_context);
    }
#endif

    VertexStreamDesc stream{sizeof(Vertex), InputSlotClass::PerVertex, 0};
    InputElementDesc elements[] = {
        {"POSITION", 0, Format::RGB32Float, offsetof(Vertex, position), 0},
        {"COLOR", 0, Format::RGBA32Float, offsetof(Vertex, color), 0},
        {"TEXCOORD", 0, Format::RG32Float, offsetof(Vertex, uv), 0},
    };
    InputLayoutDesc layout_desc{};
    layout_desc.inputElements = elements;
    layout_desc.inputElementCount = 3;
    layout_desc.vertexStreams = &stream;
    layout_desc.vertexStreamCount = 1;
    if (SLANG_FAILED(impl_->device->createInputLayout(layout_desc, impl_->input_layout.writeRef()))) {
        if (error) *error = "failed to create the scene vertex layout";
        return false;
    }

    ComPtr<IShaderProgram> program;
    ComPtr<slang::IBlob> diagnostics;
    slang::IModule* module = impl_->device->getSlangSession()->loadModuleFromSourceString(
        "overlay_scene", "overlay_scene.slang", kSceneShader, diagnostics.writeRef());
    if (!module) {
        if (error) *error = diagnostics ? static_cast<const char*>(diagnostics->getBufferPointer()) :
            "failed to compile the scene Slang module";
        return false;
    }
    slang::IEntryPoint* vertex_entry = nullptr;
    slang::IEntryPoint* fragment_entry = nullptr;
    if (SLANG_FAILED(module->findEntryPointByName("vertexMain", &vertex_entry)) ||
        SLANG_FAILED(module->findEntryPointByName("fragmentMain", &fragment_entry))) {
        if (error) *error = "scene shader is missing an entry point";
        return false;
    }
    slang::IComponentType* entries[] = {vertex_entry, fragment_entry};
    ShaderProgramDesc program_desc{};
    program_desc.linkingStyle = LinkingStyle::SingleProgram;
    program_desc.slangGlobalScope = module;
    program_desc.slangEntryPoints = entries;
    program_desc.slangEntryPointCount = 2;
    if (SLANG_FAILED(impl_->device->createShaderProgram(program_desc, program.writeRef(), diagnostics.writeRef()))) {
        if (error) *error = diagnostics ? static_cast<const char*>(diagnostics->getBufferPointer()) :
            "failed to link the scene shader";
        return false;
    }

    ColorTargetDesc target{};
    target.format = target_format;
    target.enableBlend = true;
    target.color = {BlendFactor::One, BlendFactor::InvSrcAlpha, BlendOp::Add};
    target.alpha = {BlendFactor::One, BlendFactor::InvSrcAlpha, BlendOp::Add};
    RenderPipelineDesc pipeline_desc{};
    pipeline_desc.program = program;
    pipeline_desc.inputLayout = impl_->input_layout;
    pipeline_desc.targets = &target;
    pipeline_desc.targetCount = 1;
    pipeline_desc.depthStencil.format = Format::D32Float;
    pipeline_desc.depthStencil.depthTestEnable = true;
    pipeline_desc.depthStencil.depthWriteEnable = false;
    pipeline_desc.depthStencil.depthFunc = ComparisonFunc::LessEqual;
    pipeline_desc.rasterizer.cullMode = CullMode::None;
    const Result pipeline_result = impl_->device->createRenderPipeline(pipeline_desc, impl_->pipeline.writeRef());
    if (SLANG_FAILED(pipeline_result)) {
        if (error) *error = "failed to create the 3D scene render pipeline (Slang result " +
            std::to_string(static_cast<int>(pipeline_result)) + ")";
#if defined(_WIN32)
        DeviceNativeHandles handles{};
        if (SLANG_SUCCEEDED(impl_->device->getNativeDeviceHandles(&handles))) {
            auto* native_device = reinterpret_cast<ID3D12Device*>(handles.handles[0].value);
            ID3D12InfoQueue* info_queue = nullptr;
            if (native_device && SUCCEEDED(native_device->QueryInterface(__uuidof(ID3D12InfoQueue),
                    reinterpret_cast<void**>(&info_queue)))) {
                const UINT64 message_count = info_queue->GetNumStoredMessages();
                for (UINT64 index = 0; index < message_count; ++index) {
                    SIZE_T message_size = 0;
                    if (FAILED(info_queue->GetMessage(index, nullptr, &message_size)) || !message_size) continue;
                    std::vector<uint8_t> storage(message_size);
                    auto* message = reinterpret_cast<D3D12_MESSAGE*>(storage.data());
                    if (SUCCEEDED(info_queue->GetMessage(index, message, &message_size)) && message->pDescription) {
                        *error += "\nD3D12: ";
                        *error += message->pDescription;
                    }
                }
                info_queue->Release();
            }
        }
#endif
        return false;
    }
    pipeline_desc.depthStencil.depthTestEnable = false;
    pipeline_desc.depthStencil.depthWriteEnable = false;
    if (SLANG_FAILED(impl_->device->createRenderPipeline(pipeline_desc, impl_->overlay_pipeline.writeRef()))) {
        if (error) *error = "failed to create focused-view overlay pipeline";
        return false;
    }
    SamplerDesc sampler_desc{};
    sampler_desc.minFilter = TextureFilteringMode::Linear;
    sampler_desc.magFilter = TextureFilteringMode::Linear;
    sampler_desc.mipFilter = TextureFilteringMode::Linear;
    sampler_desc.addressU = TextureAddressingMode::ClampToEdge;
    sampler_desc.addressV = TextureAddressingMode::ClampToEdge;
    sampler_desc.addressW = TextureAddressingMode::ClampToEdge;
    impl_->sampler = impl_->device->createSampler(sampler_desc);
    if (!impl_->sampler) {
        if (error) *error = "failed to create page surface sampler";
        return false;
    }
    impl_->target_format = target_format;
    return resize(width, height, error);
}

bool RenderCore::resize(uint32_t width, uint32_t height, std::string* error) {
    if (!impl_->device || !width || !height) {
        if (error) *error = "renderer is not initialized or dimensions are invalid";
        return false;
    }
    impl_->queue->waitOnHost();
    TextureDesc color_desc{};
    color_desc.size = {width, height, 1};
    color_desc.format = impl_->target_format;
    color_desc.usage = TextureUsage::RenderTarget | TextureUsage::ShaderResource | TextureUsage::CopySource;
    color_desc.defaultState = ResourceState::RenderTarget;
    color_desc.label = "Scene RGBA output";
    TextureDesc depth_desc{};
    depth_desc.size = {width, height, 1};
    depth_desc.format = Format::D32Float;
    depth_desc.usage = TextureUsage::DepthStencil;
    depth_desc.defaultState = ResourceState::DepthWrite;
    depth_desc.label = "Scene depth buffer";
    ComPtr<ITexture> color = impl_->device->createTexture(color_desc);
    ComPtr<ITexture> depth = impl_->device->createTexture(depth_desc);
    if (!color || !depth) {
        if (error) *error = "failed to allocate scene color/depth targets";
        return false;
    }
    impl_->owned_color = std::move(color);
    impl_->color = impl_->owned_color;
    impl_->depth = std::move(depth);
    impl_->depth_width = width;
    impl_->depth_height = height;
    impl_->width = width;
    impl_->height = height;
    return true;
}

void RenderCore::wait_idle() {
    if (impl_->queue) impl_->queue->waitOnHost();
}

void RenderCore::release_native_color_target() {
    if (impl_->owned_color) impl_->color = impl_->owned_color;
    else impl_->color = nullptr;
}

bool RenderCore::use_native_color_target(void* native_resource, uint32_t width, uint32_t height,
                                         std::string* error) {
    if (!impl_->device || !native_resource || !width || !height) {
        if (error) *error = "invalid native render target";
        return false;
    }
    if (!impl_->depth || width > impl_->depth_width || height > impl_->depth_height) {
        TextureDesc depth_desc{};
        depth_desc.size = {std::max(width, impl_->depth_width), std::max(height, impl_->depth_height), 1};
        depth_desc.format = Format::D32Float;
        depth_desc.usage = TextureUsage::DepthStencil;
        depth_desc.defaultState = ResourceState::DepthWrite;
        depth_desc.label = "Scene depth buffer";
        ComPtr<ITexture> depth = impl_->device->createTexture(depth_desc);
        if (!depth) { if (error) *error = "failed to grow scene depth target"; return false; }
        impl_->depth = std::move(depth);
        impl_->depth_width = depth_desc.size.width;
        impl_->depth_height = depth_desc.size.height;
    }
    TextureDesc desc{};
    desc.size = {width, height, 1};
    desc.format = impl_->target_format;
    desc.usage = TextureUsage::RenderTarget | TextureUsage::Present;
    desc.defaultState = ResourceState::Present;
    desc.label = "DirectComposition back buffer";
    ComPtr<ITexture> texture;
    NativeHandle handle{NativeHandleType::D3D12Resource, reinterpret_cast<uint64_t>(native_resource)};
    if (SLANG_FAILED(impl_->device->createTextureFromNativeHandle(handle, desc, texture.writeRef()))) {
        if (error) *error = "Slang-RHI could not import the DirectComposition back buffer";
        return false;
    }
    impl_->color = std::move(texture);
    impl_->width = width;
    impl_->height = height;
    return true;
}

bool RenderCore::copy_cef_shared_texture(ovl_id surface, void* shared_handle, uint32_t width,
                                         uint32_t height, std::string* error) {
#if defined(_WIN32)
    if (!impl_->device || !impl_->queue || !surface || !shared_handle || !width || !height) {
        if (error) *error = "invalid CEF shared-texture frame";
        return false;
    }
    ID3D11Device1* d3d11_device1 = nullptr;
    if (FAILED(impl_->cef_d3d11_device->QueryInterface(__uuidof(ID3D11Device1),
            reinterpret_cast<void**>(&d3d11_device1)))) {
        if (error) *error = "CEF D3D11 bridge does not expose ID3D11Device1";
        return false;
    }
    ID3D11Texture2D* source_texture = nullptr;
    const HRESULT open_result = d3d11_device1->OpenSharedResource1(
        static_cast<HANDLE>(shared_handle), __uuidof(ID3D11Texture2D),
        reinterpret_cast<void**>(&source_texture));
    d3d11_device1->Release();
    if (FAILED(open_result)) {
        if (error) *error = "D3D11 OpenSharedResource1 failed for the CEF frame (HRESULT " +
            std::to_string(static_cast<unsigned long>(open_result)) + ")";
        return false;
    }
    D3D11_TEXTURE2D_DESC native_desc{};
    source_texture->GetDesc(&native_desc);
    Format format = Format::Undefined;
    if (native_desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM) format = Format::BGRA8Unorm;
    else if (native_desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM) format = Format::RGBA8Unorm;
    else if (native_desc.Format == DXGI_FORMAT_B8G8R8A8_UNORM_SRGB) format = Format::BGRA8UnormSrgb;
    else if (native_desc.Format == DXGI_FORMAT_R8G8B8A8_UNORM_SRGB) format = Format::RGBA8UnormSrgb;
    if (format == Format::Undefined || native_desc.Width != width || native_desc.Height != height ||
        native_desc.ArraySize != 1 || native_desc.MipLevels != 1) {
        source_texture->Release();
        if (error) *error = "CEF texture " + std::to_string(native_desc.Width) + "x" + std::to_string(native_desc.Height) +
            " does not match frame " + std::to_string(width) + "x" + std::to_string(height) +
            " or has unsupported format " + std::to_string(native_desc.Format);
        return false;
    }
    auto& bridge = impl_->cef_bridges[surface];
    if (!bridge || bridge->width != width || bridge->height != height || bridge->format != native_desc.Format) {
        bridge = std::make_unique<Impl::CefBridgeTexture>();
        D3D11_TEXTURE2D_DESC bridge_desc = native_desc;
        bridge_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        bridge_desc.CPUAccessFlags = 0;
        bridge_desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED | D3D11_RESOURCE_MISC_SHARED_NTHANDLE;
        ID3D11Texture2D* bridge_texture = nullptr;
        const HRESULT create_bridge = impl_->cef_d3d11_device->CreateTexture2D(
            &bridge_desc, nullptr, &bridge_texture);
        if (FAILED(create_bridge)) {
            source_texture->Release();
            if (error) *error = "failed to allocate the CEF D3D11 bridge texture (HRESULT " +
                std::to_string(static_cast<unsigned long>(create_bridge)) + ")";
            return false;
        }
        bridge->texture.attach(bridge_texture);
        IDXGIResource1* shared_resource = nullptr;
        if (FAILED(bridge_texture->QueryInterface(__uuidof(IDXGIResource1),
                reinterpret_cast<void**>(&shared_resource))) ||
            FAILED(shared_resource->CreateSharedHandle(nullptr, GENERIC_ALL, nullptr, &bridge->shared_handle))) {
            if (shared_resource) shared_resource->Release();
            source_texture->Release();
            if (error) *error = "failed to export the CEF D3D11 bridge texture";
            return false;
        }
        shared_resource->Release();
        bridge->width = width;
        bridge->height = height;
        bridge->format = native_desc.Format;
    }
    impl_->cef_d3d11_context->CopyResource(bridge->texture, source_texture);
    impl_->cef_d3d11_context->Flush();
    source_texture->Release();

    TextureDesc source_desc{};
    source_desc.size = {width, height, 1};
    source_desc.format = format;
    source_desc.usage = TextureUsage::ShaderResource;
    source_desc.defaultState = ResourceState::ShaderResource;
    source_desc.label = "CEF D3D11 bridge texture";
    ComPtr<ITexture> source;
    auto* d3d12_device = static_cast<ID3D12Device*>(native_d3d12_device());
    ID3D12Resource* bridge_resource = nullptr;
    const HRESULT bridge_open = d3d12_device->OpenSharedHandle(bridge->shared_handle,
        __uuidof(ID3D12Resource), reinterpret_cast<void**>(&bridge_resource));
    if (FAILED(bridge_open)) {
        if (error) *error = "D3D12 could not open the D3D11 bridge texture handle (HRESULT " +
            std::to_string(static_cast<unsigned long>(bridge_open)) + ")";
        return false;
    }
    NativeHandle native_handle{NativeHandleType::D3D12Resource,
        reinterpret_cast<uint64_t>(bridge_resource)};
    const Result import_result = impl_->device->createTextureFromNativeHandle(
        native_handle, source_desc, source.writeRef());
    bridge_resource->Release();
    if (SLANG_FAILED(import_result)) {
        if (error) *error = "Slang-RHI could not import the D3D11 bridge texture into D3D12";
        return false;
    }

    auto& destination = impl_->surface_textures[surface];
    destination = std::move(source);
    impl_->queue->waitOnHost();
    return true;
#else
    (void)surface; (void)shared_handle; (void)width; (void)height;
    if (error) *error = "CEF shared-texture import is only implemented on Windows";
    return false;
#endif
}

bool RenderCore::has_pending_surface_frames() const {
    if (!impl_) return false;
    std::lock_guard lock(impl_->readback_mutex);
    for (const auto& [id, request] : impl_->readbacks)
        if (!request.ready && !request.canceled) return true;
    return false;
}

void RenderCore::release_surface(ovl_id surface) {
    if (!impl_) return;
    impl_->surface_textures.erase(surface);
    std::lock_guard lock(impl_->readback_mutex);
    for (auto& [request, pending] : impl_->readbacks) {
        (void)request;
        if (pending.surface == surface && !pending.ready) {
            pending.error = "surface was released before frame readback completed";
            pending.ready = true;
        }
    }
#if defined(_WIN32)
    impl_->cef_bridges.erase(surface);
#endif
}

void RenderCore::cancel_surface_frame(uint64_t request) {
    std::lock_guard lock(impl_->readback_mutex);
    const auto found = impl_->readbacks.find(request);
    if (found == impl_->readbacks.end()) return;
    // A submitted buffer must stay alive until its fence completes.
    found->second.canceled = true;
}

void RenderCore::collect_surface_frames() {
    std::lock_guard lock(impl_->readback_mutex);
    uint64_t completed{};
    if (!impl_->readback_fence || SLANG_FAILED(impl_->readback_fence->getCurrentValue(&completed))) return;
    const auto now = std::chrono::steady_clock::now();
    for (auto it = impl_->readbacks.begin(); it != impl_->readbacks.end();) {
        auto& pending = it->second;
        if ((pending.canceled || now - pending.created >= std::chrono::seconds(5)) &&
            (!pending.submitted || completed >= pending.fence_value)) it = impl_->readbacks.erase(it);
        else ++it;
    }
}

uint64_t RenderCore::request_surface_frame(ovl_id surface, uint32_t max_width,
                                           uint32_t max_height, std::string* error) {
    if (!surface || !max_width || !max_height || max_width > 4096 || max_height > 4096) {
        if (error) *error = "surface and maximum dimensions are required";
        return 0;
    }
    collect_surface_frames();
    std::lock_guard lock(impl_->readback_mutex);
    const auto now = std::chrono::steady_clock::now();
    if (impl_->readbacks.size() >= 16) {
        if (error) *error = "too many pending frame requests";
        return 0;
    }
    const uint64_t request = impl_->next_readback_id++;
    Impl::Readback pending{};
    pending.surface = surface;
    pending.max_width = max_width;
    pending.max_height = max_height;
    pending.created = now;
    impl_->readbacks.emplace(request, std::move(pending));
    return request;
}

bool RenderCore::poll_surface_frame(uint64_t request, SurfaceFrame& frame, bool& ready,
                                    std::string* error) {
    std::lock_guard lock(impl_->readback_mutex);
    const auto found = impl_->readbacks.find(request);
    if (found == impl_->readbacks.end()) {
        if (error) *error = "frame request not found";
        return false;
    }
    auto& pending = found->second;
    ready = pending.ready;
    if (!ready) return true;
    if (!pending.error.empty()) {
        if (error) *error = pending.error;
        pending.canceled = true;
        return false;
    }
    frame.width = pending.width;
    frame.height = pending.height;
    frame.bgra = std::move(pending.pixels);
    impl_->readbacks.erase(found);
    return true;
}

bool RenderCore::render(const SceneSnapshot& scene, ovl_id camera_id, ovl_id output_id,
                        std::string* error, ovl_id focused_view) {
    if (!impl_->color || !impl_->pipeline) {
        if (error) *error = "renderer is not initialized";
        return false;
    }
    // Readback completion is checked on the render thread. A control command
    // never maps a GPU resource and therefore cannot block on the graphics queue.
    {
        std::lock_guard lock(impl_->readback_mutex);
        uint64_t completed = 0;
        if (SLANG_SUCCEEDED(impl_->readback_fence->getCurrentValue(&completed))) {
            for (auto& [request, pending] : impl_->readbacks) {
                (void)request;
                if (!pending.submitted || pending.ready || pending.canceled || completed < pending.fence_value) continue;
                void* mapped = nullptr;
                if (SLANG_FAILED(impl_->device->mapBuffer(pending.buffer, CpuAccessMode::Read, &mapped))) {
                    pending.error = "failed to map completed frame readback";
                    pending.ready = true;
                    continue;
                }
                const uint32_t source_width = pending.source_width;
                const uint32_t source_height = pending.source_height;
                const float scale = std::min(1.0f, std::min(
                    static_cast<float>(pending.max_width) / source_width,
                    static_cast<float>(pending.max_height) / source_height));
                pending.width = std::max<uint32_t>(1, static_cast<uint32_t>(source_width * scale));
                pending.height = std::max<uint32_t>(1, static_cast<uint32_t>(source_height * scale));
                const size_t row_bytes = static_cast<size_t>(pending.width) * 4;
                pending.pixels.resize(row_bytes * pending.height);
                const auto* source = static_cast<const uint8_t*>(mapped);
                for (uint32_t y = 0; y < pending.height; ++y) {
                    const uint32_t source_y = std::min(source_height - 1,
                        static_cast<uint32_t>((static_cast<uint64_t>(y) * source_height) / pending.height));
                    const auto* row = source + static_cast<size_t>(source_y) * pending.row_pitch;
                    auto* destination = pending.pixels.data() + static_cast<size_t>(y) * row_bytes;
                    for (uint32_t x = 0; x < pending.width; ++x) {
                        const uint32_t source_x = std::min(source_width - 1,
                            static_cast<uint32_t>((static_cast<uint64_t>(x) * source_width) / pending.width));
                        const auto* pixel = row + source_x * 4;
                        if (pending.bgra) {
                            std::memcpy(destination + x * 4, pixel, 4);
                        } else {
                            destination[x * 4 + 0] = pixel[2];
                            destination[x * 4 + 1] = pixel[1];
                            destination[x * 4 + 2] = pixel[0];
                            destination[x * 4 + 3] = pixel[3];
                        }
                    }
                }
                impl_->device->unmapBuffer(pending.buffer);
                pending.buffer = nullptr;
                pending.ready = true;
            }
        }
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
        impl_->cached_batches.push_back({view.id, view.surface,
            static_cast<uint32_t>(impl_->cached_vertices.size()), 6,
            static_cast<uint32_t>(stack[0]), stack});
        for (int index : indices) impl_->cached_vertices.push_back(projected[index]);
        if (view.id == focused_view) {
          std::vector<Vertex> outline = focus_outline(scene, camera_id, output_id, focused_view,
              impl_->width, impl_->height, camera_it->projection == ProjectionKind::Orthographic);
          if (!outline.empty()) {
            const auto layer = view_layer(view, camera_it->projection, focused_view);
            impl_->cached_batches.push_back({focused_view, 0,
                static_cast<uint32_t>(impl_->cached_vertices.size()),
                static_cast<uint32_t>(outline.size()), layer, stack});
            impl_->cached_vertices.insert(impl_->cached_vertices.end(), outline.begin(), outline.end());
          }
        }
      }
      std::stable_sort(impl_->cached_batches.begin(), impl_->cached_batches.end(),
          [](const DrawBatch& left, const DrawBatch& right) { return left.stack < right.stack; });
      impl_->cached_focused_view = focused_view;
      impl_->cached_scene_generation = scene.generation;
      impl_->cached_camera = camera_id;
      impl_->cached_output = output_id;
    }
    const auto& batches = impl_->cached_batches;
    const auto& vertices = impl_->cached_vertices;

    Impl::VertexBufferSlot* vertex_buffer = nullptr;
    if (!vertices.empty()) {
        vertex_buffer = &impl_->vertex_buffers[impl_->next_vertex_buffer++ % kVertexBufferSlotCount];
        if (vertex_buffer->fence_value) {
            uint64_t completed_value = 0;
            if (SLANG_FAILED(impl_->vertex_fence->getCurrentValue(&completed_value))) {
                if (error) *error = "failed to read vertex upload fence";
                return false;
            }
            if (completed_value < vertex_buffer->fence_value) {
                IFence* fences[] = {impl_->vertex_fence};
                const uint64_t values[] = {vertex_buffer->fence_value};
                if (SLANG_FAILED(impl_->device->waitForFences(1, fences, values, true, kTimeoutInfinite))) {
                    if (error) *error = "failed to wait for vertex upload buffer";
                    return false;
                }
            }
        }
    }
    if (vertex_buffer && vertices.size() > vertex_buffer->capacity) {
        const uint32_t capacity = std::max<uint32_t>(6, static_cast<uint32_t>(vertices.size()));
        BufferDesc buffer_desc{};
        buffer_desc.size = static_cast<uint64_t>(capacity) * sizeof(Vertex);
        buffer_desc.memoryType = MemoryType::Upload;
        buffer_desc.usage = BufferUsage::VertexBuffer;
        buffer_desc.defaultState = ResourceState::VertexBuffer;
        buffer_desc.label = "Scene projected vertices";
        ComPtr<IBuffer> buffer = impl_->device->createBuffer(buffer_desc);
        if (!buffer) {
            if (error) *error = "failed to grow scene vertex buffer";
            return false;
        }
        vertex_buffer->buffer = std::move(buffer);
        vertex_buffer->capacity = capacity;
    }
    if (!vertices.empty()) {
        void* mapped = nullptr;
        if (SLANG_FAILED(impl_->device->mapBuffer(vertex_buffer->buffer, CpuAccessMode::Write, &mapped))) {
            if (error) *error = "failed to map scene vertex buffer";
            return false;
        }
        std::memcpy(mapped, vertices.data(), vertices.size() * sizeof(Vertex));
        impl_->device->unmapBuffer(vertex_buffer->buffer);
    }

    RenderPassColorAttachment color_attachment{};
    color_attachment.view = impl_->color->getDefaultView();
    color_attachment.loadOp = LoadOp::Clear;
    color_attachment.clearValue[3] = 0.0f;
    RenderPassDepthStencilAttachment depth_attachment{};
    depth_attachment.view = impl_->depth->getDefaultView();
    depth_attachment.depthLoadOp = LoadOp::Clear;
    depth_attachment.depthClearValue = 1.0f;
    RenderPassDesc pass_desc{};
    pass_desc.colorAttachments = &color_attachment;
    pass_desc.colorAttachmentCount = 1;
    pass_desc.depthStencilAttachment = &depth_attachment;
    ComPtr<ICommandEncoder> encoder = impl_->queue->createCommandEncoder();
    IRenderPassEncoder* pass = encoder->beginRenderPass(pass_desc);
    RenderState state{};
    state.viewports[0] = Viewport::fromSize(static_cast<float>(impl_->width), static_cast<float>(impl_->height));
    state.viewportCount = 1;
    state.scissorRects[0] = ScissorRect::fromSize(impl_->width, impl_->height);
    if (const auto destination = std::find_if(scene.outputs.begin(), scene.outputs.end(),
            [output_id](const Output& item) { return item.id == output_id; }); destination != scene.outputs.end()) {
        const auto bounds = destination->clip.pixels(impl_->width, impl_->height);
        state.scissorRects[0] = {bounds[0], bounds[1], std::max(bounds[0], bounds[2]), std::max(bounds[1], bounds[3])};
    }
    state.scissorRectCount = 1;
    if (!vertices.empty()) {
        state.vertexBuffers[0].buffer = vertex_buffer->buffer;
        state.vertexBufferCount = 1;
    }
    pass->setRenderState(state);
    for (const DrawBatch& batch : batches) {
        ShaderCursor shader_cursor(pass->bindPipeline(batch.layer ? impl_->overlay_pipeline : impl_->pipeline));
        if (batch.surface) {
            ComPtr<ITexture> texture;
            if (auto found = impl_->surface_textures.find(batch.surface); found != impl_->surface_textures.end()) {
                texture = found->second;
            } else {
                // A surface can be created before its first producer frame arrives. Keep
                // the output transparent until an application-owned texture is ready.
                continue;
            }
            shader_cursor["sourceTexture"].setBinding(Binding(texture));
            shader_cursor["sourceSampler"].setBinding(Binding(impl_->sampler));
        } else {
            shader_cursor["sourceTexture"].setBinding(Binding(impl_->color));
            shader_cursor["sourceSampler"].setBinding(Binding(impl_->sampler));
        }
        state.vertexBuffers[0].offset = static_cast<Offset>(batch.first) * sizeof(Vertex);
        pass->setRenderState(state);
        pass->draw(DrawArguments{batch.count});
    }
    pass->end();

    std::vector<uint64_t> submitted_readbacks;
    std::vector<uint64_t> submitted_readback_values;
    {
        std::lock_guard lock(impl_->readback_mutex);
        for (auto& [request, pending] : impl_->readbacks) {
            if (pending.submitted || pending.ready || pending.canceled) continue;
            const auto source = impl_->surface_textures.find(pending.surface);
            if (source == impl_->surface_textures.end() || !source->second) continue;
            const auto source_desc = source->second->getDesc();
            const uint32_t source_width = source_desc.size.width;
            const uint32_t source_height = source_desc.size.height;
            if (!source_width || !source_height ||
                (source_desc.format != Format::BGRA8Unorm && source_desc.format != Format::BGRA8UnormSrgb &&
                 source_desc.format != Format::RGBA8Unorm && source_desc.format != Format::RGBA8UnormSrgb)) {
                pending.error = "surface has no readable texture";
                pending.ready = true;
                continue;
            }
            // Copy at native pitch; once the fence completes, CPU sampling bounds
            // the returned BGRA image to the caller's requested dimensions.
            pending.source_width = source_width;
            pending.source_height = source_height;
            pending.row_pitch = ((source_width * 4u + 255u) / 256u) * 256u;
            BufferDesc buffer_desc{};
            buffer_desc.size = static_cast<uint64_t>(pending.row_pitch) * source_height;
            buffer_desc.memoryType = MemoryType::ReadBack;
            buffer_desc.usage = BufferUsage::CopyDestination;
            buffer_desc.defaultState = ResourceState::CopyDestination;
            buffer_desc.label = "CEF surface asynchronous readback";
            pending.buffer = impl_->device->createBuffer(buffer_desc);
            if (!pending.buffer) {
                pending.error = "failed to allocate frame readback buffer";
                pending.ready = true;
                continue;
            }
            pending.bgra = source_desc.format == Format::BGRA8Unorm ||
                source_desc.format == Format::BGRA8UnormSrgb;
            encoder->copyTextureToBuffer(pending.buffer, 0, buffer_desc.size,
                pending.row_pitch, source->second, 0, 0, {0, 0, 0},
                {source_width, source_height, 1});
            pending.submitted = true;
            submitted_readbacks.push_back(request);
        }
        if (!submitted_readbacks.empty()) {
            const uint64_t fence_value = impl_->next_readback_fence++;
            for (const uint64_t request : submitted_readbacks) {
                auto found = impl_->readbacks.find(request);
                if (found != impl_->readbacks.end()) found->second.fence_value = fence_value;
            }
            submitted_readback_values.push_back(fence_value);
        }
    }
    ComPtr<ICommandBuffer> command_buffer = encoder->finish();
    if (!command_buffer) {
        std::lock_guard lock(impl_->readback_mutex);
        for (auto id : submitted_readbacks) {
            auto& pending = impl_->readbacks.at(id);
            pending.submitted = false; pending.fence_value = 0; pending.buffer = nullptr;
        }
        if (error) *error = "failed to finish scene command buffer";
        return false;
    }
    ICommandBuffer* command_buffers[] = {command_buffer};
    SubmitDesc submit{};
    submit.commandBuffers = command_buffers;
    submit.commandBufferCount = 1;
    uint64_t fence_value = 0;
    IFence* signal_fences[2]{};
    uint64_t signal_values[2]{};
    uint32_t signal_count = 0;
    if (vertex_buffer) {
        fence_value = impl_->next_vertex_fence_value++;
        signal_fences[signal_count] = impl_->vertex_fence;
        signal_values[signal_count++] = fence_value;
    }
    for (size_t index = 0; index < submitted_readbacks.size(); ++index) {
        signal_fences[signal_count] = impl_->readback_fence;
        signal_values[signal_count++] = submitted_readback_values[index];
        // A single fence signal covers every readback copied in this command.
        break;
    }
    submit.signalFences = signal_fences;
    submit.signalFenceValues = signal_values;
    submit.signalFenceCount = signal_count;
    if (SLANG_FAILED(impl_->queue->submit(submit))) {
        std::lock_guard lock(impl_->readback_mutex);
        for (const uint64_t request : submitted_readbacks) {
            auto found = impl_->readbacks.find(request);
            if (found != impl_->readbacks.end()) {
                found->second.submitted = false;
                found->second.fence_value = 0;
                found->second.buffer = nullptr;
            }
        }
        if (error) *error = "failed to submit scene command buffer";
        return false;
    }
    if (vertex_buffer) vertex_buffer->fence_value = fence_value;
    return true;
}

rhi::ITexture* RenderCore::color_target() const { return impl_->color; }
void* RenderCore::native_d3d12_device() const {
    DeviceNativeHandles handles{};
    if (!impl_->device || SLANG_FAILED(impl_->device->getNativeDeviceHandles(&handles))) return nullptr;
    return reinterpret_cast<void*>(handles.handles[0].value);
}
void* RenderCore::native_d3d12_queue() const {
    NativeHandle handle{};
    if (!impl_->queue || SLANG_FAILED(impl_->queue->getNativeHandle(&handle))) return nullptr;
    return reinterpret_cast<void*>(handle.value);
}
uint32_t RenderCore::width() const { return impl_->width; }
uint32_t RenderCore::height() const { return impl_->height; }

}
