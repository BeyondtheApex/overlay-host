#pragma once
#include <overlay/control_plane.h>
#include <overlay/cef_runtime.h>
#include <overlay/input_coordinator.h>
#include <overlay/clipboard_history.h>
#include <nlohmann/json.hpp>
#include <unordered_map>
#include <mutex>

namespace overlay {
// Host-side presentation and bridge for plugin-owned pages. Browser lifetime
// belongs to the plugin; a background page's scene View exists only on demand.
class PluginPages final {
public:
    using IdMap = std::unordered_map<ovl_id, ovl_id>;
    using Sizes = std::unordered_map<ovl_id, std::pair<uint32_t, uint32_t>>;
    PluginPages(ControlPlane&, CefRuntime&, InputCoordinator&, ovl_id desktop, ovl_id camera,
        std::mutex&, IdMap& views, IdMap& nodes, IdMap& surfaces, IdMap& view_pages,
        Sizes&, std::unordered_map<ovl_id, std::string>& owners,
        std::unordered_map<uint64_t, ovl_id>& tabs,
        std::mutex& ranges_mutex, std::unordered_map<ovl_id, RECT>& ranges,
        ClipboardHistory& clipboard);
    void bind();
    void clipboard_changed();
    void created(ovl_id page, bool background, bool topmost = false);
    void removed(ovl_id page);
    bool background(ovl_id page) const;
    nlohmann::json describe(ovl_id page) const;
    std::string settings_url(const std::string& owner) const;
    std::string host_call(ovl_id page, const std::string& owner,
                          const std::string& command, const std::string& arguments);
    void tick();
private:
    struct Presentation {
        bool background{};
        std::string policy{"shown"};
        bool requested{};
        bool ready{};
        std::string error;
        bool ascii{};
        ovl_id target{};
        ovl_id output{};
        float opacity{1.0f};
        bool topmost{};
        bool composing{};
        bool candidates{};
        std::string schema;
    };
    struct Settings {
        std::string url;
        ovl_id page{}, window{};
        std::string open_command, close_command;
    };
    void present(ovl_id page, bool requested);
    void position();
    nlohmann::json list() const;
    CommandResult update(const nlohmann::json&);
    CommandResult open_settings(const std::string& owner);
    CommandResult close_settings(const std::string& owner);
    std::string ime_call(ovl_id, const std::string&, const nlohmann::json&);
    CommandResult request_page(ovl_id page, const std::string& method, nlohmann::json payload);
    ControlPlane& control_plane;
    CefRuntime& cef;
    InputCoordinator& input_coordinator;
    ClipboardHistory& clipboard;
    ovl_id desktop_output_id;
    ovl_id camera_node;
    std::mutex& dom_regions_mutex;
    IdMap& page_views;
    IdMap& page_nodes;
    IdMap& page_surfaces;
    IdMap& view_pages;
    Sizes& page_sizes;
    std::unordered_map<ovl_id, std::string>& page_owners;
    std::unordered_map<uint64_t, ovl_id>& tab_pages;
    std::mutex& ime_ranges_mutex;
    std::unordered_map<ovl_id, RECT>& ime_ranges;
    std::unordered_map<ovl_id, Presentation> states;
    std::unordered_map<std::string, Settings> settings;
    std::unordered_map<std::string, std::vector<std::string>> network_domains;
    std::optional<InputTarget> previous_target;
    struct PageRequest { ovl_id page{}; bool done{}; nlohmann::json result; std::string error; };
    std::mutex page_requests_mutex;
    std::unordered_map<uint64_t, PageRequest> page_requests;
    uint64_t next_page_request{1};
};
}
