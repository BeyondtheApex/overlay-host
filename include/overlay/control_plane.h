#pragma once

#include <overlay/command_registry.h>
#include <overlay/event_bus.h>
#include <overlay/input_router.h>
#include <overlay/hotkey_manager.h>
#include <overlay/plugin_manager.h>
#include <overlay/operation_manager.h>
#include <overlay/plugin_catalog.h>
#include <overlay/script_plugin_manager.h>
#include <overlay/service_manager.h>
#include <overlay/shared_buffer_manager.h>
#include <overlay/workspace_store.h>
#include <overlay/scene.h>

#include <string>
#include <unordered_map>
#include <mutex>
#include <atomic>
#include <deque>
#include <future>
#include <stop_token>
#include <thread>
#include <optional>

namespace overlay {

class ControlPlane final {
public:
    enum class FramePhase : uint32_t { Idle, Accepted, Applied, Ready, Presented, Failed };
    struct FrameStatus {
        uint64_t id{};
        FramePhase phase{FramePhase::Idle};
        uint64_t accepted_generation{};
        uint64_t applied_generation{};
        uint64_t ready_generation{};
        uint64_t presented_generation{};
        std::string error;
    };
    using PageCreator = PluginManager::PageCreator;
    using PageDestroyer = PluginManager::PageDestroyer;
    using PageResizer = PluginManager::PageResizer;
    using PageNavigator = PluginManager::PageNavigator;
    ControlPlane();
    ~ControlPlane();

    CommandRegistry& commands() { return commands_; }
    EventBus& events() { return events_; }
    Scene& scene() { return scene_; }
    InputRouter& input() { return input_; }
    HotkeyManager& hotkeys() { return hotkeys_; }
    PluginManager& plugins() { return plugins_; }
    ScriptPluginManager& script_plugins() { return script_plugins_; }
    PluginCatalog& plugin_catalog() { return plugin_catalog_; }
    OperationManager& operations() { return operations_; }
    ServiceManager& services() { return services_; }
    SharedBufferManager& shared_buffers() { return shared_buffers_; }
    WorkspaceStore& workspaces() { return workspaces_; }
    void set_page_backend(PageCreator creator, PageDestroyer destroyer, PageResizer resizer = {}, PageNavigator navigator = {});
    void destroy_all_pages();
    void bind_main_thread();
    void set_main_thread_wake(std::function<void()> wake);
    size_t drain_main_thread_tasks(size_t maximum = 64);
    bool post_on_main(std::function<void()> task) const;
    CommandResult execute_on_main(const std::string& name, const std::string& arguments_json,
                                  std::stop_token stop = {}, const std::string& caller = {}) const;
    CommandResult invoke_on_main(std::function<CommandResult()> task,
                                 std::stop_token stop = {}) const;
    std::string current_caller() const;
    std::unordered_map<ovl_id, std::string> scene_entity_owners() const;
    void begin_frame();
    void frame_applied(uint64_t generation);
    void frame_ready(uint64_t generation);
    void frame_presented(uint64_t generation);
    void frame_failed(std::string error);
    FrameStatus frame_status() const;
    void request_shutdown() { shutdown_requested_.store(true, std::memory_order_release); }
    bool shutdown_requested() const { return shutdown_requested_.load(std::memory_order_acquire); }
    void set_input_status_provider(std::function<std::string()> provider) { input_status_provider_ = std::move(provider); }

    CommandResult execute(const std::string& name, const std::string& arguments_json) const;
    std::optional<std::pair<uint32_t, uint32_t>> page_overlay_size(ovl_id page) const;
    std::string describe() const;

private:
    void track_scene_entity(ovl_id id);
    bool cleanup_script_resources(const std::string& owner, std::string* error);
    CommandResult resize_managed_page(ovl_id page, uint32_t width, uint32_t height) const;
    std::optional<ovl_id> managed_page_for_node(ovl_id node) const;
    CommandRegistry commands_;
    EventBus events_;
    Scene scene_;
    InputRouter input_;
    HotkeyManager hotkeys_;
    PluginManager plugins_;
    ScriptPluginManager script_plugins_;
    PluginCatalog plugin_catalog_;
    OperationManager operations_;
    ServiceManager services_;
    SharedBufferManager shared_buffers_;
    WorkspaceStore workspaces_;
    mutable std::mutex page_mutex_;
    PageCreator page_creator_;
    PageDestroyer page_destroyer_;
    PageResizer page_resizer_;
    PageNavigator page_navigator_;
    std::unordered_map<ovl_id, ovl_page_create_response> managed_pages_;
    std::unordered_map<ovl_id, std::vector<ovl_id>> page_consumers_;
    std::unordered_map<ovl_id, std::string> page_owners_;
    std::unordered_map<ovl_id, std::string> scene_entity_owners_;
    mutable std::mutex main_thread_mutex_;
    mutable std::deque<std::pair<std::function<CommandResult()>, std::promise<CommandResult>>> main_thread_tasks_;
    std::thread::id main_thread_id_{};
    bool main_thread_bound_{};
    std::function<void()> main_thread_wake_;
    mutable std::mutex frame_mutex_;
    FrameStatus frame_status_;
    FrameStatus completed_frame_status_;
    std::atomic<bool> shutdown_requested_{false};
    std::function<std::string()> input_status_provider_;
};

}
