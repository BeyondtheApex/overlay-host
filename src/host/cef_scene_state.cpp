#include <overlay/cef_scene_state.h>
#include <overlay/scene.h>

#include <algorithm>

namespace overlay {

void update_popup_surface(Scene& scene, PopupSurface& popup,
    std::unordered_map<ovl_id, ovl_id>& view_pages, ovl_id page, ovl_id owner_view,
    uint32_t page_width, uint32_t page_height, bool show, int x, int y, uint32_t width, uint32_t height) {
    if (!show) {
        if (popup.view) scene.update_view(popup.view, 1.0f, true, false);
        return;
    }
    if (!width || !height || !page_width || !page_height) return;
    if (owner_view == popup.view) owner_view = popup.owner_view;
    const auto snapshot = scene.snapshot();
    const auto source = std::find_if(snapshot.views.begin(), snapshot.views.end(),
        [owner_view](const auto& view) { return view.id == owner_view; });
    if (source == snapshot.views.end()) return;
    if (!popup.surface) {
        popup.node = scene.create_node(source->node, "cef-popup");
        popup.surface = scene.create_surface("cef.popup", width, height);
        popup.view = scene.create_view(popup.node, popup.surface);
        if (!popup.node || !popup.surface || !popup.view) {
            if (popup.view) scene.destroy(popup.view);
            if (popup.node) scene.destroy(popup.node);
            if (popup.surface) scene.destroy(popup.surface);
            popup = {};
            return;
        }
        view_pages[popup.view] = page;
    }
    popup.owner_view = owner_view;
    scene.reparent_node(popup.node, source->node);
    scene.bind_view_output(popup.view, source->output);
    scene.set_view_overlay_parent(popup.view, owner_view);
    popup.x = x; popup.y = y; popup.width = width; popup.height = height;
    auto transform = Transform::identity();
    transform.matrix[0] = static_cast<float>(width) / page_width;
    transform.matrix[5] = static_cast<float>(height) / page_height;
    transform.matrix[12] = (x + width * 0.5f) / page_width - 0.5f;
    transform.matrix[13] = 0.5f - (y + height * 0.5f) / page_height;
    // Coplanar child; shared stacking order puts it above its owning View.
    scene.update_node(popup.node, transform, 0, true);
    scene.update_view(popup.view, 1.0f, true, true, true);
}

std::vector<DomRegion> compose_dom_regions(const DomSnapshot& snapshot) {
    std::vector<DomRegion> result;
    std::vector<const DomSnapshot::Frame*> frames;
    frames.reserve(snapshot.frames.size());
    for (const auto& [id, frame] : snapshot.frames) { (void)id; frames.push_back(&frame); }
    std::sort(frames.begin(), frames.end(), [](const auto* left, const auto* right) {
        if (left->sequence != right->sequence) return left->sequence < right->sequence;
        return left->id < right->id;
    });
    for (const auto* frame_pointer : frames) {
        const auto& frame = *frame_pointer;
        const auto& id = frame.id;
        float x = 0.0f, y = 0.0f;
        std::string current = id;
        std::unordered_set<std::string> visited;
        bool complete = true;
        while (!current.empty()) {
            if (!visited.insert(current).second) { complete = false; break; }
            const auto found = snapshot.frames.find(current);
            if (found == snapshot.frames.end()) { complete = false; break; }
            x += found->second.embed_x;
            y += found->second.embed_y;
            current = found->second.parent;
        }
        if (!complete) continue;
        for (const DomRegion& local : frame.regions) {
            DomRegion region = local;
            region.x += x;
            region.y += y;
            region.order += static_cast<int>(visited.size()) * 4096;
            region.order += static_cast<int>(std::min<uint64_t>(frame.sequence, 4095));
            result.push_back(region);
        }
    }
    return result;
}

} // namespace overlay
