#pragma once

#include <overlay/abi.h>

#include <cstdint>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace overlay {

class Scene;

struct DomRegion {
    float x{};
    float y{};
    float width{};
    float height{};
    bool capture{};
    bool input_declared{};
    int order{};
    std::string window_action;
};

struct DomSnapshot {
    float width{};
    float height{};
    struct Frame {
        std::string id;
        std::string parent;
        float embed_x{};
        float embed_y{};
        uint64_t sequence{};
        std::vector<DomRegion> regions;
    };
    uint64_t next_sequence{1};
    std::unordered_map<std::string, Frame> frames;
};

struct PopupSurface {
    ovl_id owner_view{};
    ovl_id node{};
    ovl_id surface{};
    ovl_id view{};
    int x{};
    int y{};
    uint32_t width{};
    uint32_t height{};
};

std::vector<DomRegion> compose_dom_regions(const DomSnapshot& snapshot);
void update_popup_surface(Scene& scene, PopupSurface& popup,
    std::unordered_map<ovl_id, ovl_id>& view_pages, ovl_id page, ovl_id owner_view,
    uint32_t page_width, uint32_t page_height, bool show, int x, int y, uint32_t width, uint32_t height);

} // namespace overlay
