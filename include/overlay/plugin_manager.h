#pragma once
#include <overlay/plugin_policy.h>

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
    struct RuntimeInfo {
        std::string id;
        std::vector<ovl_id> pages;
        std::vector<ovl_id> entities;
        uint32_t commands{};
        uint32_t inputs{};
        bool input_method{};
    };
    std::vector<RuntimeInfo> runtime_info() const;
    PluginPolicy policy(const std::string& id) const;

    using PageCreator = std::function<ovl_result(const ovl_page_create_request*, ovl_page_create_response*, const std::string&)>;
    using PageDestroyer = std::function<ovl_result(const ovl_page_destroy_request*)>;
    using PageResizer = std::function<ovl_result(const ovl_page_resize_request*)>;
    using PageNavigator = std::function<ovl_result(const ovl_page_navigate_request*)>;
    using ResourceRegistrar = std::function<void(const std::string&, const std::filesystem::path&)>;
    void set_resource_registrar(ResourceRegistrar registrar) { resource_registrar_ = std::move(registrar); }
    using RegistrationCleanup = std::function<void(const std::string&)>;
    void set_registration_cleanup(RegistrationCleanup cleanup) { registration_cleanup_ = std::move(cleanup); }
    void set_page_creator(PageCreator creator);
    void set_page_destroyer(PageDestroyer destroyer);
    void set_page_resizer(PageResizer resizer);
    void set_page_navigator(PageNavigator navigator);
    using InputTextHandler = std::function<ovl_result(const ovl_input_text_request*)>;
    using InputCompositionHandler = std::function<ovl_result(const ovl_input_composition_request*)>;
    using InputCandidateHandler = std::function<ovl_result(const ovl_input_candidate_request*, ovl_id)>;
    using InputFocusHandler = std::function<ovl_result(const ovl_input_focus_request*)>;
    using ClipboardReadHandler = std::function<ovl_result(const ovl_clipboard_history_request*, ovl_clipboard_history_response*)>;
    using ClipboardItemHandler = std::function<ovl_result(const ovl_clipboard_item_request*)>;
    using PageMessageHandler = std::function<ovl_result(ovl_id, ovl_string)>;
    void set_input_text_handler(InputTextHandler handler);
    void set_input_composition_handler(InputCompositionHandler handler);
    void set_input_candidate_handler(InputCandidateHandler handler);
    void set_input_focus_handler(InputFocusHandler handler);
    void set_clipboard_handlers(ClipboardReadHandler read, ClipboardItemHandler paste, ClipboardItemHandler remove);
    void set_page_message_handler(PageMessageHandler handler);
    bool is_plugin_caller(const std::string& id) const;
    bool is_input_method_page(ovl_id page) const;
    bool set_input_method_page_ready(ovl_id page, bool ready);
    std::vector<ovl_id> input_method_pages() const;
    ovl_id active_input_method_page() const { return active_input_method_page_.load(std::memory_order_acquire); }
    bool select_input_method_page(ovl_id page);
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
    static ovl_result register_input_method(const ovl_host_api*, const ovl_input_method_registration_request*, ovl_plugin_registration*);
    static ovl_result commit_text(const ovl_host_api*, const ovl_input_text_request*);
    static ovl_result update_composition(const ovl_host_api*, const ovl_input_composition_request*);
    static ovl_result update_candidates(const ovl_host_api*, const ovl_input_candidate_request*);
    static ovl_result read_clipboard_history(const ovl_host_api*, const ovl_clipboard_history_request*, ovl_clipboard_history_response*);
    static ovl_result paste_clipboard_item(const ovl_host_api*, const ovl_clipboard_item_request*);
    static ovl_result delete_clipboard_item(const ovl_host_api*, const ovl_clipboard_item_request*);
    static ovl_result post_page_message(const ovl_host_api*, ovl_id, ovl_string);
    static void free_string(const ovl_host_api*, ovl_string);

    CommandRegistry& commands_;
    std::atomic<ovl_id> active_input_method_page_{};
    EventBus& events_;
    Scene& scene_;
    InputRouter& input_;
    mutable std::mutex mutex_;
    std::unordered_map<std::string, std::unique_ptr<Instance>> instances_;
    ResourceRegistrar resource_registrar_;
    RegistrationCleanup registration_cleanup_;
    PageCreator page_creator_;
    PageDestroyer page_destroyer_;
    PageResizer page_resizer_;
    PageNavigator page_navigator_;
    InputTextHandler input_text_handler_;
    InputCompositionHandler input_composition_handler_;
    InputCandidateHandler input_candidate_handler_;
    InputFocusHandler input_focus_handler_;
    ClipboardReadHandler clipboard_read_handler_;
    ClipboardItemHandler clipboard_paste_handler_;
    ClipboardItemHandler clipboard_delete_handler_;
    PageMessageHandler page_message_handler_;
    std::filesystem::path storage_root_;
    CommandExecutor command_executor_;
};

}
