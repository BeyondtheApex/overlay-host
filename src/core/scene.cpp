#include <overlay/scene.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <functional>
#include <unordered_map>

namespace overlay {

using nlohmann::json;

using Matrix = std::array<float, 16>;

Matrix multiply_matrix(const Matrix& a, const Matrix& b) {
    Matrix result{};
    for (int column = 0; column < 4; ++column)
        for (int row = 0; row < 4; ++row)
            for (int k = 0; k < 4; ++k) result[column * 4 + row] += a[k * 4 + row] * b[column * 4 + k];
    return result;
}

bool inverse_matrix(const Matrix& source, Matrix& output) {
    float augmented[4][8]{};
    for (int row = 0; row < 4; ++row) {
        for (int column = 0; column < 4; ++column) augmented[row][column] = source[column * 4 + row];
        augmented[row][row + 4] = 1.0f;
    }
    for (int column = 0; column < 4; ++column) {
        int pivot = column;
        for (int row = column + 1; row < 4; ++row)
            if (std::abs(augmented[row][column]) > std::abs(augmented[pivot][column])) pivot = row;
        if (std::abs(augmented[pivot][column]) < 1e-8f) return false;
        for (int k = 0; k < 8; ++k) std::swap(augmented[column][k], augmented[pivot][k]);
        const float divisor = augmented[column][column];
        for (float& value : augmented[column]) value /= divisor;
        for (int row = 0; row < 4; ++row) if (row != column) {
            const float factor = augmented[row][column];
            for (int k = 0; k < 8; ++k) augmented[row][k] -= factor * augmented[column][k];
        }
    }
    for (int row = 0; row < 4; ++row)
        for (int column = 0; column < 4; ++column) output[column * 4 + row] = augmented[row][column + 4];
    return true;
}

std::array<float, 4> transform_point(const Matrix& matrix, float x, float y, float z, float w = 1.0f) {
    return {matrix[0] * x + matrix[4] * y + matrix[8] * z + matrix[12] * w,
            matrix[1] * x + matrix[5] * y + matrix[9] * z + matrix[13] * w,
            matrix[2] * x + matrix[6] * y + matrix[10] * z + matrix[14] * w,
            matrix[3] * x + matrix[7] * y + matrix[11] * z + matrix[15] * w};
}

Transform Transform::identity() {
    Transform transform;
    transform.matrix = {1.0f, 0.0f, 0.0f, 0.0f,
                        0.0f, 1.0f, 0.0f, 0.0f,
                        0.0f, 0.0f, 1.0f, 0.0f,
                        0.0f, 0.0f, 0.0f, 1.0f};
    return transform;
}

std::array<float, 16> Camera::projection_matrix() const {
    std::array<float, 16> matrix{};
    if (projection == ProjectionKind::Orthographic) {
        const float width = orthographic_height * aspect_ratio;
        matrix[0] = 2.0f / width;
        matrix[5] = 2.0f / orthographic_height;
        matrix[10] = 1.0f / (far_plane - near_plane);
        matrix[14] = -near_plane / (far_plane - near_plane);
        matrix[15] = 1.0f;
        return matrix;
    }

    const float y_scale = 1.0f / std::tan(vertical_fov_radians * 0.5f);
    matrix[0] = y_scale / aspect_ratio;
    matrix[5] = y_scale;
    matrix[10] = far_plane / (far_plane - near_plane);
    matrix[11] = 1.0f;
    matrix[14] = -(near_plane * far_plane) / (far_plane - near_plane);
    return matrix;
}

Scene::Scene() = default;

uint64_t Scene::generation() const {
    std::shared_lock lock(mutex_);
    return generation_;
}

uint64_t Scene::surface_generation() const {
    std::shared_lock lock(mutex_);
    return surface_generation_;
}

bool Scene::has_output(ovl_id id) const {
    std::shared_lock lock(mutex_);
    return outputs_.contains(id);
}

ovl_id Scene::create_surface(std::string source_kind, uint32_t width, uint32_t height) {
    std::unique_lock lock(mutex_);
    const ovl_id id = next_id_++;
    surfaces_.emplace(id, Surface{id, std::move(source_kind), width, height, 0, true});
    ++generation_;
    return id;
}

ovl_id Scene::create_node(ovl_id parent, std::string name) {
    std::unique_lock lock(mutex_);
    if (parent != 0 && !nodes_.contains(parent)) {
        return 0;
    }
    const ovl_id id = next_id_++;
    nodes_.emplace(id, Node{id, parent, std::move(name), Transform::identity(), 0, true});
    ++generation_;
    return id;
}

ovl_id Scene::create_view(ovl_id node, ovl_id surface) {
    std::unique_lock lock(mutex_);
    if (!nodes_.contains(node) || !surfaces_.contains(surface)) {
        return 0;
    }
    const ovl_id id = next_id_++;
    views_.emplace(id, View{id, node, surface, 1.0f, true, true, 0});
    ++generation_;
    return id;
}

ovl_id Scene::create_camera(ovl_id node, ProjectionKind projection, float aspect_ratio) {
    std::unique_lock lock(mutex_);
    if (!nodes_.contains(node) || !std::isfinite(aspect_ratio) || aspect_ratio <= 0.0f) {
        return 0;
    }
    const ovl_id id = next_id_++;
    Camera camera;
    camera.id = id;
    camera.node = node;
    camera.projection = projection;
    camera.aspect_ratio = aspect_ratio;
    cameras_.emplace(id, camera);
    ++generation_;
    return id;
}

ovl_id Scene::create_output(std::string kind, uint32_t width, uint32_t height, bool transparent, ovl_id camera) {
    std::unique_lock lock(mutex_);
    if (camera && !cameras_.contains(camera)) return 0;
    const ovl_id id = next_id_++;
    outputs_.emplace(id, Output{id, std::move(kind), camera, width, height, transparent});
    ++generation_;
    return id;
}

// These helpers run under the scene write lock. Pixel delivery changes only
// consumers of that surface. Layout edits mark the old and new consumers.
ovl_id Scene::visible_output(const View& view) const {
    if (!view.visible || view.opacity <= 0) return 0;
    auto visible = [&](ovl_id node) {
        for (unsigned depth = 0; node && depth <= 128; ++depth) {
            const auto it = nodes_.find(node);
            if (it == nodes_.end() || !it->second.visible) return false;
            node = it->second.parent;
        }
        return node == 0;
    };
    if (!visible(view.node)) return 0;
    if (!view.overlay_parent) return view.output;
    const auto owner = views_.find(view.overlay_parent);
    if (owner == views_.end() || !owner->second.visible || !visible(owner->second.node)) return 0;
    return view.edge_layout || owner->second.output == view.output ? owner->second.output : 0;
}

void Scene::invalidate_view(const View& view) {
    auto mark = [&](const View& item) {
        if (auto it = outputs_.find(visible_output(item)); it != outputs_.end())
            it->second.layout_revision = generation_ + 1;
    };
    mark(view);
    for (const auto& [id, child] : views_)
        if (child.overlay_parent == view.id) mark(child);
}

void Scene::invalidate_node(ovl_id node) {
    auto affected = [&](ovl_id child) {
        for (unsigned depth = 0; child && depth <= 128; ++depth) {
            if (child == node) return true;
            auto it = nodes_.find(child);
            if (it == nodes_.end()) break;
            child = it->second.parent;
        }
        return false;
    };
    for (const auto& [id, view] : views_)
        if (affected(view.node)) invalidate_view(view);
    for (auto& [id, output] : outputs_) {
        const auto camera = cameras_.find(output.camera);
        if (camera != cameras_.end() && affected(camera->second.node))
            output.layout_revision = generation_ + 1;
    }
}

bool Scene::update_surface(ovl_id id, uint32_t width, uint32_t height, uint64_t source_generation) {
    std::unique_lock lock(mutex_);
    const auto it = surfaces_.find(id);
    if (it == surfaces_.end()) {
        return false;
    }
    it->second.width = width;
    it->second.height = height;
    it->second.generation = source_generation;
    ++surface_generation_;
    for (const auto& [view_id, view] : views_) {
        if (view.surface != id) continue;
        const auto output = outputs_.find(visible_output(view));
        if (output != outputs_.end()) output->second.surface_revision = surface_generation_;
    }
    // Surface pixels and source generation do not invalidate transforms,
    // visibility, ordering, or hit-test geometry.
    return true;
}

bool Scene::update_node(ovl_id id, const Transform& transform, int32_t order, bool visible) {
    std::unique_lock lock(mutex_);
    const auto it = nodes_.find(id);
    if (it == nodes_.end()) {
        return false;
    }
    if (it->second.local_transform.matrix == transform.matrix && it->second.order == order &&
        it->second.visible == visible) return true;
    invalidate_node(id);
    it->second.local_transform = transform;
    it->second.order = order;
    it->second.visible = visible;
    invalidate_node(id);
    ++generation_;
    return true;
}

bool Scene::apply_node_updates(const std::vector<NodeUpdate>& updates) {
    std::unique_lock lock(mutex_);
    for (const NodeUpdate& update : updates) {
        const auto it = nodes_.find(update.id);
        if (it == nodes_.end()) return false;
        if (update.parent_set && update.parent != 0 && !nodes_.contains(update.parent)) return false;
        if (update.parent_set && update.parent == update.id) return false;
        for (ovl_id cursor = update.parent_set ? update.parent : it->second.parent; cursor != 0;) {
            if (cursor == update.id) return false;
            const auto parent_it = nodes_.find(cursor);
            if (parent_it == nodes_.end()) return false;
            cursor = parent_it->second.parent;
        }
        for (float value : update.transform.matrix) if (!std::isfinite(value)) return false;
    }
    bool changed = false;
    for (const NodeUpdate& update : updates) {
        auto& node = nodes_.at(update.id);
        if ((!update.parent_set || node.parent == update.parent) && node.local_transform.matrix == update.transform.matrix &&
            node.order == update.order && node.visible == update.visible) continue;
        invalidate_node(update.id);
        changed = true;
        if (update.parent_set) node.parent = update.parent;
        node.local_transform = update.transform;
        node.order = update.order;
        node.visible = update.visible;
        invalidate_node(update.id);
    }
    if (changed) ++generation_;
    return true;
}

bool Scene::reparent_node(ovl_id id, ovl_id parent) {
    std::unique_lock lock(mutex_);
    const auto it = nodes_.find(id);
    if (it == nodes_.end() || (parent != 0 && !nodes_.contains(parent)) || parent == id) return false;
    for (ovl_id cursor = parent; cursor != 0;) {
        if (cursor == id) return false;
        const auto parent_it = nodes_.find(cursor);
        if (parent_it == nodes_.end()) return false;
        cursor = parent_it->second.parent;
    }
    if (it->second.parent == parent) return true;
    invalidate_node(id);
    it->second.parent = parent;
    invalidate_node(id);
    ++generation_;
    return true;
}

bool Scene::update_view(ovl_id id, float opacity, bool interactive, bool visible, std::optional<bool> topmost) {
    std::unique_lock lock(mutex_);
    const auto it = views_.find(id);
    if (it == views_.end() || !std::isfinite(opacity) || opacity < 0.0f || opacity > 1.0f) {
        return false;
    }
    if (it->second.opacity == opacity && it->second.interactive == interactive &&
        it->second.visible == visible && (!topmost || it->second.topmost == *topmost)) return true;
    const bool visual = it->second.opacity != opacity || it->second.visible != visible ||
                        (topmost && it->second.topmost != *topmost);
    if (visual) invalidate_view(it->second);
    it->second.opacity = opacity;
    it->second.interactive = interactive;
    it->second.visible = visible;
    if (topmost) it->second.topmost = *topmost;
    if (visual) invalidate_view(it->second);
    ++generation_;
    return true;
}

bool Scene::set_view_overlay_parent(ovl_id view, ovl_id parent, std::optional<ViewEdgeLayout> layout) {
    std::unique_lock lock(mutex_);
    const auto found = views_.find(view), owner = views_.find(parent);
    if (found == views_.end()) return false;
    if (layout && (!parent || !std::isfinite(layout->height) || layout->height < 1 || layout->height > 4096 ||
        !std::isfinite(layout->gap) || layout->gap < 0 || layout->gap > 4096 ||
        owner == views_.end() || !nodes_.contains(found->second.node) ||
        nodes_.at(found->second.node).parent != owner->second.node)) return false;
    if (found->second.overlay_parent == parent && found->second.edge_layout == layout) return true;
    // Auxiliary Views form a single level: render order and focus resolve to
    // one primary owner. Reject both ways of introducing a nested chain.
    if (parent && (owner == views_.end() || view == parent || owner->second.overlay_parent ||
        std::any_of(views_.begin(), views_.end(), [view](const auto& entry) {
            return entry.second.overlay_parent == view;
        }))) return false;
    invalidate_view(found->second);
    found->second.overlay_parent = parent;
    found->second.edge_layout = layout;
    invalidate_view(found->second);
    ++generation_;
    return true;
}

bool Scene::update_camera(ovl_id id, ProjectionKind projection, float vertical_fov_radians,
                          float orthographic_height, float aspect_ratio,
                          float near_plane, float far_plane) {
    if (!std::isfinite(vertical_fov_radians) || !std::isfinite(orthographic_height) ||
        !std::isfinite(aspect_ratio) || !std::isfinite(near_plane) || !std::isfinite(far_plane) ||
        vertical_fov_radians <= 0.0f || vertical_fov_radians >= 3.1415926535f ||
        orthographic_height <= 0.0f || aspect_ratio <= 0.0f || near_plane <= 0.0f ||
        far_plane <= near_plane) {
        return false;
    }
    std::unique_lock lock(mutex_);
    const auto it = cameras_.find(id);
    if (it == cameras_.end()) return false;
    if (it->second.projection == projection && it->second.vertical_fov_radians == vertical_fov_radians &&
        it->second.orthographic_height == orthographic_height && it->second.aspect_ratio == aspect_ratio &&
        it->second.near_plane == near_plane && it->second.far_plane == far_plane) return true;
    for (auto& [key, output] : outputs_)
        if (output.camera == id) output.layout_revision = generation_ + 1;
    it->second.projection = projection;
    it->second.vertical_fov_radians = vertical_fov_radians;
    it->second.orthographic_height = orthographic_height;
    it->second.aspect_ratio = aspect_ratio;
    it->second.near_plane = near_plane;
    it->second.far_plane = far_plane;
    ++generation_;
    return true;
}

bool Scene::bind_view(ovl_id view, ovl_id node, ovl_id surface) {
    std::unique_lock lock(mutex_);
    const auto it = views_.find(view);
    if (it == views_.end() || !nodes_.contains(node) || !surfaces_.contains(surface)) {
        return false;
    }
    if (it->second.node == node && it->second.surface == surface) return true;
    invalidate_view(it->second);
    it->second.node = node;
    it->second.surface = surface;
    invalidate_view(it->second);
    ++generation_;
    return true;
}

bool Scene::bind_output_camera(ovl_id output, ovl_id camera) {
    std::unique_lock lock(mutex_);
    const auto output_it = outputs_.find(output);
    if (output_it == outputs_.end() || (camera && !cameras_.contains(camera))) return false;
    if (output_it->second.camera == camera) return true;
    output_it->second.layout_revision = generation_ + 1;
    output_it->second.camera = camera;
    ++generation_;
    return true;
}

bool Scene::resize_output(ovl_id output, uint32_t width, uint32_t height) {
    if (!width || !height) return false;
    std::unique_lock lock(mutex_);
    const auto it = outputs_.find(output);
    if (it == outputs_.end()) return false;
    if (it->second.width == width && it->second.height == height) return true;
    it->second.width = width;
    it->second.height = height;
    it->second.layout_revision = generation_ + 1;
    ++generation_;
    return true;
}

bool Scene::bind_view_output(ovl_id view, ovl_id output) {
    std::unique_lock lock(mutex_);
    const auto view_it = views_.find(view);
    if (view_it == views_.end() || (output != 0 && !outputs_.contains(output))) return false;
    if (view_it->second.output == output) return true;
    invalidate_view(view_it->second);
    view_it->second.output = output;
    invalidate_view(view_it->second);
    ++generation_;
    return true;
}

bool Scene::set_output_clip(ovl_id output, OutputClip clip) {
    if (!clip.valid()) return false;
    std::unique_lock lock(mutex_);
    const auto it = outputs_.find(output);
    if (it == outputs_.end()) return false;
    if (it->second.clip == clip) return true;
    it->second.layout_revision = generation_ + 1;
    it->second.clip = clip;
    ++generation_;
    return true;
}

bool Scene::output_contains(ovl_id output, float x, float y) const {
    std::shared_lock lock(mutex_);
    const auto it = outputs_.find(output);
    return it != outputs_.end() && it->second.clip.contains(x, y, it->second.width, it->second.height);
}

bool Scene::destroy(ovl_id id) {
    std::unique_lock lock(mutex_);
    if (nodes_.contains(id)) invalidate_node(id);
    for (const auto& [key, view] : views_)
        if (key == id || view.surface == id) invalidate_view(view);
    for (auto& [key, output] : outputs_)
        if (output.camera == id) output.layout_revision = generation_ + 1;
    bool removed = surfaces_.erase(id) != 0;
    std::vector<ovl_id> subtree;
    if (nodes_.contains(id)) {
        subtree.push_back(id);
        for (size_t index = 0; index < subtree.size(); ++index) {
            for (const auto& [node_id, node] : nodes_) {
                if (node.parent == subtree[index] &&
                    std::find(subtree.begin(), subtree.end(), node_id) == subtree.end()) {
                    subtree.push_back(node_id);
                }
            }
        }
        for (ovl_id node_id : subtree) removed = nodes_.erase(node_id) != 0 || removed;
    } else {
        removed = nodes_.erase(id) != 0 || removed;
    }
    removed = views_.erase(id) != 0 || removed;
    removed = cameras_.erase(id) != 0 || removed;
    if (outputs_.erase(id)) {
        for (auto& [view_id, view] : views_) {
            (void)view_id;
            if (view.output == id) view.output = 0;
        }
        removed = true;
    }
    if (removed) {
        for (auto it = views_.begin(); it != views_.end();) {
            if (it->second.node == id || it->second.surface == id ||
                std::find(subtree.begin(), subtree.end(), it->second.node) != subtree.end()) {
                it = views_.erase(it);
            } else {
                ++it;
            }
        }
        for (auto it = cameras_.begin(); it != cameras_.end();) {
            if (it->second.node == id ||
                std::find(subtree.begin(), subtree.end(), it->second.node) != subtree.end()) {
                it = cameras_.erase(it);
            } else {
                ++it;
            }
        }
        ++generation_;
    }
    return removed;
}

SceneSnapshot Scene::snapshot() const {
    std::shared_lock lock(mutex_);
    SceneSnapshot result;
    result.generation = generation_;
    result.surface_generation = surface_generation_;
    result.nodes.reserve(nodes_.size());
    result.views.reserve(views_.size());
    result.cameras.reserve(cameras_.size());
    result.surfaces.reserve(surfaces_.size());
    result.outputs.reserve(outputs_.size());
    for (const auto& [id, value] : nodes_) { (void)id; result.nodes.push_back(value); }
    for (const auto& [id, value] : views_) { (void)id; result.views.push_back(value); }
    for (const auto& [id, value] : cameras_) { (void)id; result.cameras.push_back(value); }
    for (const auto& [id, value] : surfaces_) { (void)id; result.surfaces.push_back(value); }
    for (const auto& [id, value] : outputs_) { (void)id; result.outputs.push_back(value); }
    if (std::none_of(result.views.begin(), result.views.end(), [](const auto& view) { return view.edge_layout.has_value(); })) return result;
    // Resolve edge attachments in the shared snapshot, so drawing, hit testing
    // and geometry inspection all use the same corrected transform immediately.
    std::unordered_map<ovl_id, Node*> nodes;
    for (auto& item : result.nodes) nodes.emplace(item.id, &item);
    std::unordered_map<ovl_id, Matrix> worlds;
    std::function<Matrix(ovl_id, unsigned)> world = [&](ovl_id id, unsigned depth) {
        if (!id || depth > 128 || !nodes.contains(id)) return Transform::identity().matrix;
        if (const auto it = worlds.find(id); it != worlds.end()) return it->second;
        const auto* node = nodes.at(id);
        const auto matrix = multiply_matrix(world(node->parent, depth + 1), node->local_transform.matrix);
        worlds.emplace(id, matrix);
        return matrix;
    };
    for (auto& view : result.views) {
        if (!view.edge_layout || !nodes.contains(view.node)) continue;
        const auto owner = views_.find(view.overlay_parent);
        if (owner == views_.end()) continue;
        auto* node = nodes.at(view.node);
        Matrix inverse;
        if (!inverse_matrix(world(node->parent, 0), inverse)) continue;
        const auto parent = world(owner->second.node, 0);
        const auto width = std::hypot(parent[0], parent[1], parent[2]);
        const auto height = std::hypot(parent[4], parent[5], parent[6]);
        if (!std::isfinite(width) || !std::isfinite(height) || width < 1 || height < 1) continue;
        const auto layout = *view.edge_layout;
        Matrix placed = parent;
        const auto offset = (layout.bottom ? -1.f : 1.f) * (height / 2 + layout.gap + layout.height / 2);
        for (int axis = 0; axis < 3; ++axis) {
            placed[4 + axis] = parent[4 + axis] * layout.height / height;
            placed[12 + axis] = parent[12 + axis] + parent[4 + axis] * offset / height;
        }
        node->local_transform.matrix = multiply_matrix(inverse, placed);
        view.output = owner->second.output;
        view.layout_width = static_cast<uint32_t>(std::clamp(std::lround(width), 1l, 8192l));
        view.layout_height = static_cast<uint32_t>(std::lround(layout.height));
        worlds.clear();
    }
    return result;
}

std::string Scene::to_json() const {
    const SceneSnapshot value = snapshot();
    json result;
    result["generation"] = value.generation;
    result["nodes"] = json::array();
    result["views"] = json::array();
    result["cameras"] = json::array();
    result["surfaces"] = json::array();
    result["outputs"] = json::array();
    for (const Node& node : value.nodes) {
        result["nodes"].push_back({{"id", node.id}, {"parent", node.parent}, {"name", node.name},
            {"order", node.order}, {"visible", node.visible}, {"matrix", node.local_transform.matrix}});
    }
    for (const View& view : value.views) {
        result["views"].push_back({{"id", view.id}, {"node", view.node}, {"surface", view.surface},
            {"opacity", view.opacity}, {"interactive", view.interactive}, {"visible", view.visible},
            {"output", view.output}, {"topmost", view.topmost}, {"overlayParent", view.overlay_parent}});
        if (view.edge_layout) result["views"].back()["layout"] = {
            {"edge", view.edge_layout->bottom ? "bottom" : "top"}, {"height", view.edge_layout->height},
            {"gap", view.edge_layout->gap}, {"width", view.layout_width}};
    }
    for (const Camera& camera : value.cameras) {
        result["cameras"].push_back({{"id", camera.id}, {"node", camera.node},
            {"projection", camera.projection == ProjectionKind::Orthographic ? "orthographic" : "perspective"},
            {"verticalFovRadians", camera.vertical_fov_radians},
            {"orthographicHeight", camera.orthographic_height}, {"aspectRatio", camera.aspect_ratio},
            {"nearPlane", camera.near_plane}, {"farPlane", camera.far_plane},
            {"projectionMatrix", camera.projection_matrix()}});
    }
    for (const Surface& surface : value.surfaces) {
        result["surfaces"].push_back({{"id", surface.id}, {"source", surface.source_kind},
            {"width", surface.width}, {"height", surface.height}, {"generation", surface.generation}});
    }
    for (const Output& output : value.outputs) {
        result["outputs"].push_back({{"id", output.id}, {"kind", output.kind}, {"camera", output.camera},
            {"width", output.width}, {"height", output.height}, {"transparent", output.transparent},
            {"clip", output.clip.bounds}});
    }
    return result.dump();
}

std::optional<PickResult> Scene::pick(ovl_id camera, float x, float y,
                                      uint32_t viewport_width, uint32_t viewport_height, ovl_id output,
                                      ovl_id skip_view, ovl_id preferred_view, std::span<const ovl_id> excluded) const {
    if (!std::isfinite(x) || !std::isfinite(y) || viewport_width == 0 || viewport_height == 0) return std::nullopt;
    const SceneSnapshot value = snapshot();
    if (output) {
        const auto destination = std::find_if(value.outputs.begin(), value.outputs.end(),
            [output](const Output& item) { return item.id == output; });
        if (destination == value.outputs.end() || !destination->clip.contains(x, y, viewport_width, viewport_height))
            return std::nullopt;
    }
    const auto camera_it = std::find_if(value.cameras.begin(), value.cameras.end(),
        [camera](const Camera& item) { return item.id == camera; });
    if (camera_it == value.cameras.end()) return std::nullopt;
    std::unordered_map<ovl_id, const Node*> nodes;
    for (const Node& node : value.nodes) nodes.emplace(node.id, &node);
    std::unordered_map<ovl_id, Matrix> worlds;
    std::unordered_map<ovl_id, bool> visible;
    std::function<Matrix(ovl_id, uint32_t)> world = [&](ovl_id id, uint32_t depth) {
        if (depth > 128) return Transform::identity().matrix;
        if (auto found = worlds.find(id); found != worlds.end()) return found->second;
        const auto it = nodes.find(id);
        if (it == nodes.end()) return Transform::identity().matrix;
        Matrix result = it->second->local_transform.matrix;
        if (it->second->parent) result = multiply_matrix(world(it->second->parent, depth + 1), result);
        worlds.emplace(id, result);
        return result;
    };
    std::function<bool(ovl_id, uint32_t)> is_visible = [&](ovl_id id, uint32_t depth) {
        if (depth > 128) return false;
        if (auto found = visible.find(id); found != visible.end()) return found->second;
        const auto it = nodes.find(id);
        if (it == nodes.end()) return false;
        const bool result = it->second->visible && (!it->second->parent || is_visible(it->second->parent, depth + 1));
        visible.emplace(id, result);
        return result;
    };
    Matrix camera_inverse;
    if (!inverse_matrix(world(camera_it->node, 0), camera_inverse)) return std::nullopt;
    const Matrix view_projection = multiply_matrix(camera_it->projection_matrix(), camera_inverse);
    Matrix inverse_view_projection;
    if (!inverse_matrix(view_projection, inverse_view_projection)) return std::nullopt;
    const float ndc_x = 2.0f * x / static_cast<float>(viewport_width) - 1.0f;
    const float ndc_y = 1.0f - 2.0f * y / static_cast<float>(viewport_height);
    auto unproject = [&](float z) {
        const auto point = transform_point(inverse_view_projection, ndc_x, ndc_y, z);
        if (std::abs(point[3]) < 1e-6f) return std::array<float, 3>{point[0], point[1], point[2]};
        return std::array<float, 3>{point[0] / point[3], point[1] / point[3], point[2] / point[3]};
    };
    const auto origin = unproject(0.0f), far_point = unproject(1.0f);
    std::optional<PickResult> best;
    ViewStack best_stack{};
    std::unordered_map<ovl_id, const View*> views;
    for (const auto& view : value.views) views.emplace(view.id, &view);
    for (const View& view : value.views) {
        if (output != 0 && view.output != output) continue;
        if (view.id == skip_view || std::find(excluded.begin(), excluded.end(), view.id) != excluded.end()) continue;
        if (!view.visible || !view.interactive || view.opacity <= 0.0f || !is_visible(view.node, 0)) continue;
        const auto owner = views.find(view.overlay_parent);
        const View* parent = owner == views.end() ? nullptr : owner->second;
        if (view.overlay_parent && (!parent || !parent->visible ||
            parent->output != view.output || !is_visible(parent->node, 0))) continue;
        const Matrix model = world(view.node, 0);
        Matrix inverse_model;
        if (!inverse_matrix(model, inverse_model)) continue;
        const auto local_origin = transform_point(inverse_model, origin[0], origin[1], origin[2]);
        const auto local_far = transform_point(inverse_model, far_point[0], far_point[1], far_point[2]);
        const float dx = local_far[0] - local_origin[0], dy = local_far[1] - local_origin[1], dz = local_far[2] - local_origin[2];
        if (std::abs(dz) < 1e-6f) continue;
        const float t = -local_origin[2] / dz;
        const float hit_x = local_origin[0] + dx * t, hit_y = local_origin[1] + dy * t;
        if (t < 0.0f || hit_x < -0.5f || hit_x > 0.5f || hit_y < -0.5f || hit_y > 0.5f) continue;
        const auto world_hit = transform_point(model, hit_x, hit_y, 0.0f);
        const float distance = std::sqrt((world_hit[0] - origin[0]) * (world_hit[0] - origin[0]) +
                                         (world_hit[1] - origin[1]) * (world_hit[1] - origin[1]) +
                                         (world_hit[2] - origin[2]) * (world_hit[2] - origin[2]));
        const auto node_it = nodes.find(view.node);
        const int32_t order = node_it == nodes.end() ? 0 : node_it->second->order;
        // RenderCore draws equal-order views in ascending entity id. When two
        // coplanar views overlap, the later-drawn view is therefore the one
        // visible on top and must also win input picking.
        const auto parent_node = parent ? nodes.find(parent->node) : nodes.end();
        const auto stack = view_stack(view, parent, order, parent_node == nodes.end() ? 0 : parent_node->second->order,
                                      camera_it->projection, preferred_view);
        const bool wins = stack[0] || best_stack[0] ? stack > best_stack :
            order > (best ? best->order : 0) || (best && order == best->order &&
                (distance < best->distance || (distance == best->distance && view.id > best->view)));
        if (!best || wins) {
            best = PickResult{view.id, view.node, distance, order,
                              hit_x + 0.5f, 0.5f - hit_y};
            best_stack = stack;
        }
    }
    return best;
}

}
