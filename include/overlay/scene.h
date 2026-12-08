#pragma once

#include <overlay/abi.h>
#include <overlay/output_clip.h>

#include <array>
#include <algorithm>
#include <cstdint>
#include <optional>
#include <span>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace overlay {

struct Transform {
    std::array<float, 16> matrix{};
    static Transform identity();
};

struct Surface {
    ovl_id id{};
    std::string source_kind;
    uint32_t width{};
    uint32_t height{};
    uint64_t generation{};
    bool premultiplied_alpha{true};
};

struct Node {
    ovl_id id{};
    ovl_id parent{};
    std::string name;
    Transform local_transform;
    int32_t order{};
    bool visible{true};
};

struct ViewEdgeLayout {
    float height{};
    float gap{};
    bool bottom{};
    bool operator==(const ViewEdgeLayout&) const = default;
};

struct View {
    ovl_id id{};
    ovl_id node{};
    ovl_id surface{};
    float opacity{1.0f};
    bool interactive{true};
    bool visible{true};
    ovl_id output{};
    bool topmost{};
    // Auxiliary presentation (e.g. CEF popup) shares its owner's stacking group.
    ovl_id overlay_parent{};
    // Opt-in owner-edge layout; height does not inherit owner plane scaling.
    std::optional<ViewEdgeLayout> edge_layout;
    // Resolved snapshot viewport, never a persistent Surface size/cache.
    uint32_t layout_width{}, layout_height{};
};

enum class ProjectionKind : uint32_t {
    Perspective = 0,
    Orthographic = 1
};

// Shared by rendering and picking; perspective keeps its existing spatial rules.
constexpr uint32_t view_layer(const View& view, ProjectionKind projection, ovl_id focused_view) {
    if (projection != ProjectionKind::Orthographic) return 0;
    return view.topmost ? 2 : view.id == focused_view ? 1 : 0;
}

using ViewStack = std::array<int64_t, 4>;
inline ViewStack view_stack(const View& view, const View* owner, int32_t order, int32_t owner_order,
                           ProjectionKind projection, ovl_id focused_view) {
    const auto layer = view_layer(view, projection, focused_view);
    if (owner && projection == ProjectionKind::Orthographic)
        return {std::max(layer, view_layer(*owner, projection, focused_view)), owner_order,
                static_cast<int64_t>(owner->id), static_cast<int64_t>(view.id)};
    return {layer, order, static_cast<int64_t>(view.id), 0};
}

struct Camera {
    ovl_id id{};
    ovl_id node{};
    ProjectionKind projection{ProjectionKind::Perspective};
    float vertical_fov_radians{1.0471975512f};
    float orthographic_height{10.0f};
    float aspect_ratio{16.0f / 9.0f};
    float near_plane{0.01f};
    float far_plane{1000.0f};

    std::array<float, 16> projection_matrix() const;
};

struct Output {
    ovl_id id{};
    std::string kind;
    ovl_id camera{};
    uint32_t width{};
    uint32_t height{};
    bool transparent{true};
    OutputClip clip;
    // Last pixel and layout updates affecting this output.
    uint64_t surface_revision{};
    uint64_t layout_revision{1};
};

struct SceneSnapshot {
    uint64_t generation{};
    uint64_t surface_generation{};
    std::vector<Node> nodes;
    std::vector<View> views;
    std::vector<Camera> cameras;
    std::vector<Surface> surfaces;
    std::vector<Output> outputs;
};

struct PickResult {
    ovl_id view{};
    ovl_id node{};
    float distance{};
    int32_t order{};
    float u{};
    float v{};
};

struct NodeUpdate {
    ovl_id id{};
    Transform transform;
    int32_t order{};
    bool visible{true};
    ovl_id parent{};
    bool parent_set{false};
};

class Scene final {
public:
    bool set_view_overlay_parent(ovl_id view, ovl_id parent,
                                 std::optional<ViewEdgeLayout> layout = std::nullopt);
    Scene();

    uint64_t generation() const;
    uint64_t surface_generation() const;
    ovl_id create_surface(std::string source_kind, uint32_t width, uint32_t height);
    ovl_id create_node(ovl_id parent, std::string name = {});
    ovl_id create_view(ovl_id node, ovl_id surface);
    ovl_id create_camera(ovl_id node, ProjectionKind projection, float aspect_ratio);
    ovl_id create_output(std::string kind, uint32_t width, uint32_t height, bool transparent, ovl_id camera = 0);

    bool update_surface(ovl_id id, uint32_t width, uint32_t height, uint64_t source_generation);
    bool update_node(ovl_id id, const Transform& transform, int32_t order, bool visible);
    bool apply_node_updates(const std::vector<NodeUpdate>& updates);
    bool reparent_node(ovl_id id, ovl_id parent);
    bool update_view(ovl_id id, float opacity, bool interactive, bool visible = true,
                     std::optional<bool> topmost = std::nullopt);
    bool update_camera(ovl_id id, ProjectionKind projection, float vertical_fov_radians,
                       float orthographic_height, float aspect_ratio,
                       float near_plane, float far_plane);
    bool bind_output_camera(ovl_id output, ovl_id camera);
    bool resize_output(ovl_id output, uint32_t width, uint32_t height);
    bool has_output(ovl_id id) const;
    bool set_output_clip(ovl_id output, OutputClip clip);
    bool output_contains(ovl_id output, float x, float y) const;
    bool bind_view_output(ovl_id view, ovl_id output);
    bool bind_view(ovl_id view, ovl_id node, ovl_id surface);
    bool destroy(ovl_id id);

    SceneSnapshot snapshot() const;
    std::optional<PickResult> pick(ovl_id camera, float x, float y,
                                   uint32_t viewport_width, uint32_t viewport_height,
                                   ovl_id output = 0, ovl_id skip_view = 0,
                                   ovl_id preferred_view = 0, std::span<const ovl_id> excluded = {}) const;
    std::string to_json() const;

private:
    ovl_id visible_output(const View& view) const;
    void invalidate_view(const View& view);
    void invalidate_node(ovl_id node);
    mutable std::shared_mutex mutex_;
    uint64_t generation_{1};
    uint64_t surface_generation_{1};
    ovl_id next_id_{1};
    std::unordered_map<ovl_id, Surface> surfaces_;
    std::unordered_map<ovl_id, Node> nodes_;
    std::unordered_map<ovl_id, View> views_;
    std::unordered_map<ovl_id, Camera> cameras_;
    std::unordered_map<ovl_id, Output> outputs_;
};

}
