#pragma once
#include <overlay/plugin_pages.h>
#include <overlay/cef_scene_state.h>
#include <overlay/render_core.h>
namespace overlay {
// Owns the backend wiring for Page creation, resize, navigation and teardown.
struct PageBackend {
    ControlPlane& control_plane;
    CefRuntime& cef;
    RenderCore& renderer;
    InputCoordinator& input_coordinator;
    PluginPages& plugin_pages;
    ovl_id camera_node;
    ovl_id desktop_output_id;
    std::unordered_map<ovl_id, DomSnapshot>& dom_regions;
    std::mutex& dom_regions_mutex;
    std::mutex& ime_ranges_mutex;
    std::unordered_map<ovl_id, RECT>& ime_ranges;
    std::unordered_map<ovl_id, ovl_id>& page_views;
    std::unordered_map<ovl_id, ovl_id>& page_nodes;
    std::unordered_map<ovl_id, ovl_id>& page_surfaces;
    std::unordered_map<ovl_id, std::pair<uint32_t, uint32_t>>& page_sizes;
    std::unordered_map<ovl_id, ovl_id>& view_pages;
    std::unordered_map<ovl_id, ovl_id>& surface_pages;
    std::unordered_map<ovl_id, std::string>& page_owners;
    std::unordered_map<ovl_id, PopupSurface>& popup_surfaces;
    void bind();
};
}
