#pragma once

#include <overlay/abi.h>
#include <overlay/command_registry.h>
#include <overlay/event_bus.h>
#include <overlay/input_router.h>
#include <overlay/scene.h>

#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <functional>
#include <stop_token>

namespace overlay {

class PluginManager final {
public:
    struct Instance;

    PluginManager(CommandRegistry& commands, EventBus& events, Scene& scene, InputRouter& input);
    ~PluginManager();

    PluginManager(const PluginManager&) = delete;
    PluginManager& operator=(const PluginManager&) = delete;

    bool load(const std::filesystem::path& package_root,
              std::string id,
              std::string version,
              std::string* error);
    bool stop(const std::string& id, std::string* error);
    std::vector<std::string> list() const;

    using PageCreator = std::function<ovl_result(const ovl_page_create_request*, ovl_page_create_response*, const std::string&)>;
    using PageDestroyer = std::function<ovl_result(const ovl_page_destroy_request*)>;
    using PageResizer = std::function<ovl_result(const ovl_page_resize_request*)>;
    using PageNavigator = std::function<ovl_result(const ovl_page_navigate_request*)>;
    void set_page_creator(PageCreator creator);
    void set_page_destroyer(PageDestroyer destroyer);
    void set_page_resizer(PageResizer resizer);
    void set_page_navigator(PageNavigator navigator);
    // Catalog-managed packages store mutable state outside immutable package files.
    void set_storage_root(std::filesystem::path root);
    using CommandExecutor = std::function<CommandResult(const std::string&, const std::string&, const std::string&, std::stop_token)>;
    // Configure before loading plugins. Control commands share the host's
    // dispatch boundary; typed scene/input/frame ABI calls remain direct.
    void set_command_executor(CommandExecutor executor) { command_executor_ = std::move(executor); }

private:
    static ovl_result register_command(const ovl_host_api*, const ovl_command_description*,
                                       ovl_command_handler_fn, void*, ovl_plugin_registration*);
    static ovl_result unregister(const ovl_host_api*, ovl_plugin_registration);
    static ovl_result emit_event(const ovl_host_api*, ovl_string, ovl_string);
    static ovl_result query_json(const ovl_host_api*, ovl_string, ovl_string, ovl_string*);
    static ovl_result create_page(const ovl_host_api*, const ovl_page_create_request*, ovl_page_create_response*);
    static ovl_result destroy_page(const ovl_host_api*, const ovl_page_destroy_request*);
    static ovl_result resize_page(const ovl_host_api*, const ovl_page_resize_request*);
    static ovl_result navigate_page(const ovl_host_api*, const ovl_page_navigate_request*);
    static ovl_result create_node(const ovl_host_api*, const ovl_node_create_request*, ovl_node_create_response*);
    static ovl_result update_node(const ovl_host_api*, const ovl_node_update_request*);
    static ovl_result update_view(const ovl_host_api*, const ovl_view_update_request*);
    static ovl_result destroy_entity(const ovl_host_api*, const ovl_entity_request*);
    static ovl_result register_input(const ovl_host_api*, const ovl_input_subscription_request*, ovl_plugin_registration*);
    static ovl_result register_hotkey(const ovl_host_api*, const ovl_hotkey_registration_request*, ovl_plugin_registration*);
    static ovl_result set_input_focus(const ovl_host_api*, const ovl_input_focus_request*);
    static void free_string(const ovl_host_api*, ovl_string);

    CommandRegistry& commands_;
    EventBus& events_;
    Scene& scene_;
    InputRouter& input_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, std::unique_ptr<Instance>> instances_;
    PageCreator page_creator_;
    PageDestroyer page_destroyer_;
    PageResizer page_resizer_;
    PageNavigator page_navigator_;
    std::filesystem::path storage_root_;
    CommandExecutor command_executor_;
};

}
