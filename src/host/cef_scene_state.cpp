#include <overlay/cef_scene_state.h>

#include <algorithm>

namespace overlay {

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
