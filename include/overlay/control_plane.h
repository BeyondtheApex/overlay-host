#pragma once

#include <overlay/command_registry.h>
#include <overlay/event_bus.h>
#include <overlay/input_router.h>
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
    size_t drain_main_thread_tasks(size_t maximum = 64);
    CommandResult execute_on_main(const std::string& name, const std::string& arguments_json,
                                  std::stop_token stop = {}, const std::string& caller = {}) const;
    std::string current_caller() const;
    void begin_frame();
    void frame_applied(uint64_t generation);
    void frame_ready(uint64_t generation);
    void frame_presented(uint64_t generation);
    void frame_failed(std::string error);
    FrameStatus frame_status() const;
    void request_shutdown() { shutdown_requested_.store(true, std::memory_order_release); }
    bool shutdown_requested() const { return shutdown_requested_.load(std::memory_order_acquire); }

    CommandResult execute(const std::string& name, const std::string& arguments_json) const;
    std::string describe() const;

private:
    CommandRegistry commands_;
    EventBus events_;
    Scene scene_;
    InputRouter input_;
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
    mutable std::mutex main_thread_mutex_;
    mutable std::deque<std::pair<std::function<CommandResult()>, std::promise<CommandResult>>> main_thread_tasks_;
    std::thread::id main_thread_id_{};
    bool main_thread_bound_{};
    mutable std::mutex frame_mutex_;
    FrameStatus frame_status_;
    FrameStatus completed_frame_status_;
    std::atomic<bool> shutdown_requested_{false};
};

}
