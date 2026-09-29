#include <overlay/plugin_manager.h>

#include <nlohmann/json.hpp>

#include <fstream>
#include <algorithm>
#include <cstring>
#include <vector>
#include <cmath>
#include <condition_variable>
#include <unordered_set>

#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif

namespace overlay {

using nlohmann::json;

namespace {

struct DynamicLibrary {
#if defined(_WIN32)
    HMODULE handle{};
#else
    void* handle{};
#endif

    bool open(const std::filesystem::path& path, std::string& error) {
#if defined(_WIN32)
        handle = LoadLibraryW(path.c_str());
        if (!handle) {
            error = "LoadLibrary failed for " + path.string();
            return false;
        }
#else
        handle = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
        if (!handle) {
            error = dlerror();
            return false;
        }
#endif
        return true;
    }

    void* symbol(const char* name) const {
#if defined(_WIN32)
        return reinterpret_cast<void*>(GetProcAddress(handle, name));
#else
        return dlsym(handle, name);
#endif
    }

    void close() {
        if (!handle) return;
#if defined(_WIN32)
        FreeLibrary(handle);
#else
        dlclose(handle);
#endif
        handle = nullptr;
    }

    ~DynamicLibrary() { close(); }
};

struct RegistrationRecord {
    PluginManager* manager{};
    PluginManager::Instance* instance{};
    enum class Kind { Command, Input } kind{};
    virtual ~RegistrationRecord() = default;
};

struct CommandRegistrationRecord final : RegistrationRecord {
    CommandRegistry::RegistrationId command_id{};
};

struct InputRegistrationRecord final : RegistrationRecord {
    InputRouter::RegistrationId input_id{};
};

// CommandRegistry and InputRouter invoke copied handlers after releasing their
// own locks. This gate keeps plugin code mapped until those calls return.
struct CallbackGate {
    bool enter() {
        std::lock_guard lock(mutex);
        if (!accepting) return false;
        ++active;
        return true;
    }
    void leave() {
        std::lock_guard lock(mutex);
        if (--active == 0) idle.notify_all();
    }
    bool is_accepting() const {
        std::lock_guard lock(mutex);
        return accepting;
    }
    bool is_current() const;
    void close_and_wait() {
        std::unique_lock lock(mutex);
        accepting = false;
        idle.wait(lock, [this] { return active == 0; });
    }
    mutable std::mutex mutex;
    std::condition_variable idle;
    bool accepting{true};
    size_t active{};
};

thread_local CallbackGate* current_callback_gate = nullptr;

bool CallbackGate::is_current() const { return current_callback_gate == this; }

class CallbackLease final {
public:
    explicit CallbackLease(std::shared_ptr<CallbackGate> gate) : gate_(std::move(gate)), entered_(gate_ && gate_->enter()) {
        if (entered_) { previous_ = current_callback_gate; current_callback_gate = gate_.get(); }
    }
    ~CallbackLease() { if (entered_) { current_callback_gate = previous_; gate_->leave(); } }
    explicit operator bool() const { return entered_; }
private:
    std::shared_ptr<CallbackGate> gate_;
    CallbackGate* previous_{};
    bool entered_{};
};

std::string to_string(ovl_string value) {
    if (!value.data || value.size == 0) return {};
    return {value.data, value.size};
}

ovl_result result(uint32_t code, const char* message) {
    // ABI messages are borrowed until the next API call on this thread. A
    // CommandResult's string would otherwise dangle as query_json returns.
    thread_local std::string storage;
    storage = message;
    return ovl_result{code, ovl_string{storage.data(), static_cast<uint32_t>(storage.size())}};
}

}

struct PluginManager::Instance {
    PluginManager* manager{};
    std::string id;
    std::string version;
    std::filesystem::path package_root;
    std::filesystem::path data_root;
    std::filesystem::path cache_root;
    std::string package_root_string;
    std::string data_root_string;
    std::string cache_root_string;
    DynamicLibrary library;
    ovl_plugin_entry_fn entry{};
    void* state{};
    ovl_plugin_stop_fn stop{};
    ovl_host_api api{};
    ovl_plugin_context context{};
    std::shared_ptr<CallbackGate> callback_gate{std::make_shared<CallbackGate>()};
    std::stop_source command_stop;
    bool loading{true};
    std::mutex registrations_mutex;
    std::vector<ovl_plugin_registration> registrations;
    std::unordered_set<RegistrationRecord*> live_registrations;
    std::vector<ovl_page_create_response> pages;
};

namespace {

PluginManager::Instance* instance_from(const ovl_host_api* api) {
    return api ? static_cast<PluginManager::Instance*>(api->host_user) : nullptr;
}

}

PluginManager::PluginManager(CommandRegistry& commands, EventBus& events, Scene& scene, InputRouter& input)
    : commands_(commands), events_(events), scene_(scene), input_(input) {}

void PluginManager::set_page_creator(PageCreator creator) {
    std::lock_guard lock(mutex_);
    page_creator_ = std::move(creator);
}

void PluginManager::set_page_destroyer(PageDestroyer destroyer) {
    std::lock_guard lock(mutex_);
    page_destroyer_ = std::move(destroyer);
}

void PluginManager::set_page_resizer(PageResizer resizer) {
    std::lock_guard lock(mutex_);
    page_resizer_ = std::move(resizer);
}

void PluginManager::set_page_navigator(PageNavigator navigator) {
    std::lock_guard lock(mutex_);
    page_navigator_ = std::move(navigator);
}

void PluginManager::set_storage_root(std::filesystem::path root) {
    std::lock_guard lock(mutex_);
    storage_root_ = std::move(root);
}

PluginManager::~PluginManager() {
    std::vector<std::string> ids;
    {
        std::lock_guard lock(mutex_);
        for (const auto& [id, instance] : instances_) {
            (void)instance;
            ids.push_back(id);
        }
    }
    for (const std::string& id : ids) {
        std::string error;
        stop(id, &error);
    }
}

bool PluginManager::load(const std::filesystem::path& package_root,
                         std::string id, std::string version, std::string* error) {
    if (id.empty() || version.empty() || !std::filesystem::exists(package_root)) {
        if (error) *error = "invalid plugin package";
        return false;
    }

    auto instance = std::make_unique<Instance>();
    instance->manager = this;
    instance->id = std::move(id);
    instance->version = std::move(version);
    instance->package_root = package_root;
    const std::string reserved_id = instance->id;
    {
        std::lock_guard lock(mutex_);
        if (instances_.contains(reserved_id)) {
            if (error) *error = "plugin already loaded: " + reserved_id;
            return false;
        }
        // Reserve the id before loading code. Concurrent callers cannot start
        // a second unmanaged instance with the same identity.
        instances_.emplace(reserved_id, nullptr);
    }
    auto rollback_reservation = [&] {
        std::lock_guard lock(mutex_);
        instances_.erase(reserved_id);
    };
    {
        std::lock_guard lock(mutex_);
        if (storage_root_.empty()) {
            instance->data_root = package_root / "data";
            instance->cache_root = package_root / "cache";
        } else {
            instance->data_root = storage_root_ / "data" / instance->id;
            instance->cache_root = storage_root_ / "cache" / instance->id;
        }
    }
    std::error_code ec;
    std::filesystem::create_directories(instance->data_root, ec);
    std::filesystem::create_directories(instance->cache_root, ec);

    std::filesystem::path entry_path;
    const auto manifest = package_root / "plugin.json";
    if (std::filesystem::exists(manifest)) {
        try {
            std::ifstream file(manifest);
            const json value = json::parse(file);
            const std::filesystem::path relative_entry = value.at("entry").get<std::string>();
            if (relative_entry.empty() || relative_entry.is_absolute()) throw std::runtime_error("plugin entry must be package-relative");
            const auto root = std::filesystem::weakly_canonical(package_root);
            const auto candidate = std::filesystem::weakly_canonical(root / relative_entry);
            const auto relative = candidate.lexically_relative(root);
            if (relative.empty() || relative == "." || relative.generic_string().starts_with(".."))
                throw std::runtime_error("plugin entry escapes package root");
            entry_path = candidate;
        } catch (const std::exception& exception) {
            if (error) *error = "invalid plugin.json: " + std::string(exception.what());
            rollback_reservation();
            return false;
        }
    } else {
#if defined(_WIN32)
        entry_path = package_root / (instance->id + ".dll");
#else
        entry_path = package_root / ("lib" + instance->id + ".so");
#endif
    }

    std::string load_error;
    if (!instance->library.open(entry_path, load_error)) {
        if (error) *error = load_error;
        rollback_reservation();
        return false;
    }
    instance->entry = reinterpret_cast<ovl_plugin_entry_fn>(instance->library.symbol("overlay_plugin_entry"));
    if (!instance->entry) {
        if (error) *error = "plugin entry symbol overlay_plugin_entry not found";
        rollback_reservation();
        return false;
    }

    instance->api = ovl_host_api{
        sizeof(ovl_host_api), OVL_ABI_VERSION, instance.get(),
        &PluginManager::register_command, &PluginManager::unregister,
        &PluginManager::emit_event, &PluginManager::query_json,
        &PluginManager::free_string, &PluginManager::create_page, &PluginManager::destroy_page,
        &PluginManager::create_node, &PluginManager::update_node, &PluginManager::update_view,
        &PluginManager::destroy_entity, &PluginManager::register_input, &PluginManager::register_hotkey,
        &PluginManager::set_input_focus, &PluginManager::resize_page, &PluginManager::navigate_page};
    instance->context = ovl_plugin_context{
        sizeof(ovl_plugin_context), OVL_ABI_VERSION,
        {instance->id.data(), static_cast<uint32_t>(instance->id.size())},
        {instance->version.data(), static_cast<uint32_t>(instance->version.size())},
        {instance->package_root.string().data(), static_cast<uint32_t>(instance->package_root.string().size())},
        {instance->data_root.string().data(), static_cast<uint32_t>(instance->data_root.string().size())},
        {instance->cache_root.string().data(), static_cast<uint32_t>(instance->cache_root.string().size())},
        &instance->api};

    // Keep path strings alive for the lifetime of the context.
    instance->package_root_string = instance->package_root.string();
    instance->data_root_string = instance->data_root.string();
    instance->cache_root_string = instance->cache_root.string();
    instance->context.package_root = {instance->package_root_string.data(), static_cast<uint32_t>(instance->package_root_string.size())};
    instance->context.data_root = {instance->data_root_string.data(), static_cast<uint32_t>(instance->data_root_string.size())};
    instance->context.cache_root = {instance->cache_root_string.data(), static_cast<uint32_t>(instance->cache_root_string.size())};

    void* state = nullptr;
    ovl_plugin_stop_fn stop_callback = nullptr;
    const ovl_result init_result = instance->entry(&instance->context, &state, &stop_callback);
    if (init_result.code != OVL_OK) {
        const std::string init_error = to_string(init_result.message);
        instance->state = state;
        instance->stop = stop_callback;
        instance->command_stop.request_stop();
        instance->callback_gate->close_and_wait();
        if (instance->stop) instance->stop(instance->state);
        std::vector<ovl_plugin_registration> registrations;
        {
            std::lock_guard lock(instance->registrations_mutex);
            registrations = std::move(instance->registrations);
        }
        for (ovl_plugin_registration registration : registrations) {
            unregister(&instance->api, registration);
        }
        if (error) *error = init_error;
        rollback_reservation();
        return false;
    }
    instance->state = state;
    instance->stop = stop_callback;
    {
        std::lock_guard lock(mutex_);
        instance->loading = false;
        instances_[reserved_id] = std::move(instance);
    }
    return true;
}

bool PluginManager::stop(const std::string& id, std::string* error) {
    std::unique_ptr<Instance> instance;
    {
        std::lock_guard lock(mutex_);
        const auto it = instances_.find(id);
        if (it == instances_.end()) {
            if (error) *error = "plugin not loaded: " + id;
            return false;
        }
        if (!it->second) {
            if (error) *error = "plugin is still loading: " + id;
            return false;
        }
        if (it->second->loading) {
            if (error) *error = "plugin is still loading: " + id;
            return false;
        }
        if (it->second->callback_gate->is_current()) {
            if (error) *error = "plugin cannot stop itself from an active callback";
            return false;
        }
        instance = std::move(it->second);
        instances_.erase(it);
    }

    // Reject copied registry callbacks before unloading this library.
    // Unblock worker queries before plugin stop joins workers on the UI thread.
    instance->command_stop.request_stop();
    instance->callback_gate->close_and_wait();
    if (instance->stop) instance->stop(instance->state);
    std::vector<ovl_plugin_registration> registrations;
    {
        std::lock_guard lock(instance->registrations_mutex);
        registrations = std::move(instance->registrations);
    }
    for (ovl_plugin_registration registration : registrations) {
        unregister(&instance->api, registration);
    }
    PageDestroyer destroyer;
    {
        std::lock_guard lock(mutex_);
        destroyer = page_destroyer_;
    }
    if (destroyer) {
        for (auto it = instance->pages.rbegin(); it != instance->pages.rend(); ++it) {
            ovl_page_destroy_request request{
                sizeof(ovl_page_destroy_request), OVL_ABI_VERSION,
                it->page, it->surface, it->node, it->view};
            destroyer(&request);
        }
    }
    return true;
}

std::vector<std::string> PluginManager::list() const {
    std::lock_guard lock(mutex_);
    std::vector<std::string> result;
    result.reserve(instances_.size());
    for (const auto& [id, instance] : instances_) {
        (void)instance;
        result.push_back(id);
    }
    return result;
}

ovl_result OVL_ABI_CALL PluginManager::register_command(
    const ovl_host_api* api, const ovl_command_description* description,
    ovl_command_handler_fn handler, void* plugin_state, ovl_plugin_registration* registration) {
    auto* instance = instance_from(api);
    if (!instance || !instance->callback_gate->is_accepting() || !description || !handler || !registration ||
        description->size < sizeof(ovl_command_description) || description->version != OVL_ABI_VERSION) {
        return result(OVL_INVALID_ARGUMENT, "invalid command registration");
    }
    const std::string name = to_string(description->name);
    std::lock_guard registration_lock(instance->registrations_mutex);
    if (!instance->callback_gate->is_accepting()) return result(OVL_BUSY, "plugin is stopping");
    const auto command_id = instance->manager->commands_.register_command(
        CommandDescription{name, to_string(description->summary), description->flags},
        [handler, plugin_state, gate = instance->callback_gate](const std::string& arguments) {
            CallbackLease lease(gate);
            if (!lease) return CommandResult{OVL_BUSY, {}, "plugin is stopping"};
            ovl_command_request request{
                sizeof(ovl_command_request), OVL_ABI_VERSION,
                {arguments.data(), static_cast<uint32_t>(arguments.size())}, 0};
            ovl_command_response response{sizeof(ovl_command_response), OVL_ABI_VERSION, OVL_OK, {}, {}};
            const ovl_result call_result = handler(plugin_state, &request, &response);
            if (response.size < sizeof(ovl_command_response) || response.version != OVL_ABI_VERSION)
                return CommandResult{OVL_INVALID_ARGUMENT, {}, "plugin returned an invalid command response"};
            const uint32_t code = response.code == OVL_OK ? call_result.code : response.code;
            return CommandResult{code,
                to_string(response.result_json), to_string(response.error_message.data ? response.error_message : call_result.message)};
        }, std::hash<std::string>{}(instance->id));
    if (!command_id) {
        return result(OVL_ALREADY_EXISTS, "command name is already registered");
    }

    auto* record = new CommandRegistrationRecord{};
    record->manager = instance->manager;
    record->instance = instance;
    record->kind = RegistrationRecord::Kind::Command;
    record->command_id = command_id;
    *registration = record;
    instance->registrations.push_back(record);
    instance->live_registrations.insert(record);
    return result(OVL_OK, "");
}

ovl_result OVL_ABI_CALL PluginManager::unregister(const ovl_host_api* api, ovl_plugin_registration registration) {
    auto* instance = instance_from(api);
    auto* record = static_cast<RegistrationRecord*>(registration);
    if (!instance || !record) {
        return result(OVL_INVALID_ARGUMENT, "invalid registration");
    }
    std::lock_guard registration_lock(instance->registrations_mutex);
    if (!instance->live_registrations.contains(record) || record->instance != instance || record->manager != instance->manager)
        return result(OVL_INVALID_ARGUMENT, "registration does not belong to this plugin instance");
    bool removed = false;
    if (record->kind == RegistrationRecord::Kind::Command) {
        removed = instance->manager->commands_.unregister(static_cast<CommandRegistrationRecord*>(record)->command_id);
    } else if (record->kind == RegistrationRecord::Kind::Input) {
        removed = instance->manager->input_.unregister(static_cast<InputRegistrationRecord*>(record)->input_id);
    }
    const auto it = std::find(instance->registrations.begin(), instance->registrations.end(), registration);
    if (it != instance->registrations.end()) {
        instance->registrations.erase(it);
    }
    instance->live_registrations.erase(record);
    delete record;
    return removed ? result(OVL_OK, "") : result(OVL_NOT_FOUND, "registration not found");
}

ovl_result OVL_ABI_CALL PluginManager::emit_event(const ovl_host_api* api, ovl_string name, ovl_string payload) {
    auto* instance = instance_from(api);
    if (!instance) return result(OVL_INVALID_ARGUMENT, "invalid host API");
    instance->manager->events_.publish(to_string(name), to_string(payload));
    return result(OVL_OK, "");
}

ovl_result OVL_ABI_CALL PluginManager::query_json(const ovl_host_api* api, ovl_string query,
                                                  ovl_string arguments, ovl_string* output) {
    auto* instance = instance_from(api);
    if (!instance || !output) return result(OVL_INVALID_ARGUMENT, "invalid query");
    if (!instance->manager->command_executor_) return result(OVL_UNSUPPORTED, "host command dispatcher is unavailable");
    const auto command = instance->manager->command_executor_(
        instance->id, to_string(query), to_string(arguments), instance->command_stop.get_token());
    if (command.code != OVL_OK) return result(command.code, command.error.c_str());
    char* buffer = new char[command.json.size()];
    std::copy(command.json.begin(), command.json.end(), buffer);
    *output = {buffer, static_cast<uint32_t>(command.json.size())};
    return result(OVL_OK, "");
}

void OVL_ABI_CALL PluginManager::free_string(const ovl_host_api*, ovl_string value) {
    delete[] value.data;
}

ovl_result OVL_ABI_CALL PluginManager::create_page(
    const ovl_host_api* api, const ovl_page_create_request* request,
    ovl_page_create_response* response) {
    auto* instance = instance_from(api);
    if (!instance || !request || !response || request->size < sizeof(ovl_page_create_request) ||
        response->size < sizeof(ovl_page_create_response) || request->version != OVL_ABI_VERSION ||
        response->version != OVL_ABI_VERSION) {
        return result(OVL_INVALID_ARGUMENT, "invalid page creation request");
    }
    PluginManager::PageCreator creator;
    // Page creation is intentionally callable from a plugin entry callback. The
    // load path no longer holds the manager mutex while invoking plugin code.
    {
        std::lock_guard lock(instance->manager->mutex_);
        creator = instance->manager->page_creator_;
    }
    if (!creator) return result(OVL_UNSUPPORTED, "CEF page backend is not available");
    const ovl_result created = creator(request, response, instance->id);
    if (created.code == OVL_OK) {
        instance->pages.push_back(*response);
    }
    return created;
}

ovl_result OVL_ABI_CALL PluginManager::destroy_page(
    const ovl_host_api* api, const ovl_page_destroy_request* request) {
    auto* instance = instance_from(api);
    if (!instance || !request || request->size < sizeof(ovl_page_destroy_request) ||
        request->version != OVL_ABI_VERSION) {
        return result(OVL_INVALID_ARGUMENT, "invalid page destroy request");
    }
    auto it = std::find_if(instance->pages.begin(), instance->pages.end(),
                           [request](const ovl_page_create_response& page) {
                               return page.page == request->page && page.surface == request->surface &&
                                      page.node == request->node && page.view == request->view;
                           });
    if (it == instance->pages.end()) return result(OVL_NOT_FOUND, "page is not owned by plugin");
    PageDestroyer destroyer;
    {
        std::lock_guard lock(instance->manager->mutex_);
        destroyer = instance->manager->page_destroyer_;
    }
    if (!destroyer) return result(OVL_UNSUPPORTED, "page backend is not available");
    const ovl_result destroyed = destroyer(request);
    if (destroyed.code == OVL_OK) instance->pages.erase(it);
    return destroyed;
}

ovl_result OVL_ABI_CALL PluginManager::resize_page(
    const ovl_host_api* api, const ovl_page_resize_request* request) {
    auto* instance = instance_from(api);
    if (!instance || !request || request->size < sizeof(ovl_page_resize_request) ||
        request->version != OVL_ABI_VERSION || request->width == 0 || request->height == 0) {
        return result(OVL_INVALID_ARGUMENT, "invalid page resize request");
    }
    const auto page = std::find_if(instance->pages.begin(), instance->pages.end(), [request](const auto& value) {
        return value.page == request->page;
    });
    if (page == instance->pages.end()) return result(OVL_NOT_FOUND, "page is not owned by plugin");
    PageResizer resizer;
    {
        std::lock_guard lock(instance->manager->mutex_);
        resizer = instance->manager->page_resizer_;
    }
    if (!resizer) return result(OVL_UNSUPPORTED, "page resize backend is not available");
    return resizer(request);
}

ovl_result OVL_ABI_CALL PluginManager::navigate_page(
    const ovl_host_api* api, const ovl_page_navigate_request* request) {
    auto* instance = instance_from(api);
    if (!instance || !request || request->size < sizeof(ovl_page_navigate_request) ||
        request->version != OVL_ABI_VERSION || !request->url.data || request->url.size == 0) {
        return result(OVL_INVALID_ARGUMENT, "invalid page navigation request");
    }
    const auto page = std::find_if(instance->pages.begin(), instance->pages.end(), [request](const auto& value) {
        return value.page == request->page;
    });
    if (page == instance->pages.end()) return result(OVL_NOT_FOUND, "page is not owned by plugin");
    PageNavigator navigator;
    {
        std::lock_guard lock(instance->manager->mutex_);
        navigator = instance->manager->page_navigator_;
    }
    if (!navigator) return result(OVL_UNSUPPORTED, "page navigation backend is not available");
    return navigator(request);
}

ovl_result OVL_ABI_CALL PluginManager::create_node(
    const ovl_host_api* api, const ovl_node_create_request* request, ovl_node_create_response* response) {
    auto* instance = instance_from(api);
    if (!instance || !request || !response || request->size < sizeof(ovl_node_create_request) ||
        response->size < sizeof(ovl_node_create_response) || request->version != OVL_ABI_VERSION ||
        response->version != OVL_ABI_VERSION) return result(OVL_INVALID_ARGUMENT, "invalid node request");
    const ovl_id node = instance->manager->scene_.create_node(request->parent, to_string(request->name));
    if (!node) return result(OVL_INVALID_ARGUMENT, "node parent does not exist");
    response->node = node;
    return result(OVL_OK, "");
}

ovl_result OVL_ABI_CALL PluginManager::update_node(
    const ovl_host_api* api, const ovl_node_update_request* request) {
    auto* instance = instance_from(api);
    if (!instance || !request || request->size < sizeof(ovl_node_update_request) ||
        request->version != OVL_ABI_VERSION) return result(OVL_INVALID_ARGUMENT, "invalid node update request");
    if (request->parent_set && !instance->manager->scene_.reparent_node(request->node, request->parent)) {
        return result(OVL_INVALID_ARGUMENT, "node reparent failed");
    }
    for (float value : request->transform.matrix) if (!std::isfinite(value)) {
        return result(OVL_INVALID_ARGUMENT, "node transform contains a non-finite value");
    }
    Transform transform;
    std::copy(std::begin(request->transform.matrix), std::end(request->transform.matrix), transform.matrix.begin());
    if (!instance->manager->scene_.update_node(request->node, transform, request->order, request->visible != 0)) {
        return result(OVL_NOT_FOUND, "node not found");
    }
    return result(OVL_OK, "");
}

ovl_result OVL_ABI_CALL PluginManager::update_view(
    const ovl_host_api* api, const ovl_view_update_request* request) {
    auto* instance = instance_from(api);
    if (!instance || !request || request->size < sizeof(ovl_view_update_request) ||
        request->version != OVL_ABI_VERSION) return result(OVL_INVALID_ARGUMENT, "invalid view update request");
    if (!instance->manager->scene_.update_view(request->view, request->opacity,
                                                request->interactive != 0, request->visible != 0)) {
        return result(OVL_NOT_FOUND, "view not found or invalid opacity");
    }
    return result(OVL_OK, "");
}

ovl_result OVL_ABI_CALL PluginManager::destroy_entity(
    const ovl_host_api* api, const ovl_entity_request* request) {
    auto* instance = instance_from(api);
    if (!instance || !request || request->size < sizeof(ovl_entity_request) ||
        request->version != OVL_ABI_VERSION) return result(OVL_INVALID_ARGUMENT, "invalid entity request");
    return instance->manager->scene_.destroy(request->entity)
        ? result(OVL_OK, "") : result(OVL_NOT_FOUND, "entity not found");
}

namespace {

ovl_input_event to_abi_input(const RoutedInputEvent& event) {
    return ovl_input_event{sizeof(ovl_input_event), OVL_ABI_VERSION, static_cast<uint32_t>(event.kind),
        event.flags, event.code, event.value_x, event.value_y, event.timestamp, event.modifiers,
        event.pressed ? 1u : 0u};
}

template <typename Request, typename Register>
ovl_result register_input_common(const ovl_host_api* api, const Request* request,
                                 ovl_plugin_registration* registration, Register&& register_callback) {
    auto* instance = instance_from(api);
    if (!instance || !instance->callback_gate->is_accepting() || !request || !registration || request->size < sizeof(Request) ||
        request->version != OVL_ABI_VERSION || !request->handler) {
        return result(OVL_INVALID_ARGUMENT, "invalid input registration");
    }
    const auto handler = request->handler;
    const auto plugin_state = request->plugin_state;
    std::lock_guard registration_lock(instance->registrations_mutex);
    if (!instance->callback_gate->is_accepting()) return result(OVL_BUSY, "plugin is stopping");
    const InputRouter::RegistrationId id = register_callback(
        [handler, plugin_state, gate = instance->callback_gate](const RoutedInputEvent& source) {
            CallbackLease lease(gate);
            if (!lease) return false;
            const ovl_input_event event = to_abi_input(source);
            uint32_t handled = 0;
            const ovl_result called = handler(plugin_state, &event, &handled);
            return called.code == OVL_OK && handled != 0;
        });
    if (!id) return result(OVL_INVALID_ARGUMENT, "input registration rejected");
    auto* record = new InputRegistrationRecord{};
    record->manager = instance->manager;
    record->instance = instance;
    record->kind = RegistrationRecord::Kind::Input;
    record->input_id = id;
    *registration = record;
    instance->registrations.push_back(record);
    instance->live_registrations.insert(record);
    return result(OVL_OK, "");
}

} // namespace

ovl_result OVL_ABI_CALL PluginManager::register_input(
    const ovl_host_api* api, const ovl_input_subscription_request* request,
    ovl_plugin_registration* registration) {
    return register_input_common(api, request, registration, [request, api](InputRouter::Handler handler) {
        auto* instance = instance_from(api);
        return instance->manager->input_.subscribe(request->event_mask, request->priority,
                                                    request->consume != 0, std::move(handler));
    });
}

ovl_result OVL_ABI_CALL PluginManager::register_hotkey(
    const ovl_host_api* api, const ovl_hotkey_registration_request* request,
    ovl_plugin_registration* registration) {
    auto* instance = instance_from(api);
    if (instance && request && instance->manager->input_.has_hotkey_conflict(request->virtual_key,
        request->modifiers, request->priority)) return result(OVL_ALREADY_EXISTS, "hotkey conflicts with an existing registration");
    return register_input_common(api, request, registration, [request, api](InputRouter::Handler handler) {
        auto* instance = instance_from(api);
        return instance->manager->input_.register_hotkey(request->virtual_key, request->modifiers,
            request->priority, request->consume != 0, std::move(handler));
    });
}

ovl_result OVL_ABI_CALL PluginManager::set_input_focus(
    const ovl_host_api* api, const ovl_input_focus_request* request) {
    auto* instance = instance_from(api);
    if (!instance || !request || request->size < sizeof(ovl_input_focus_request) ||
        request->version != OVL_ABI_VERSION) return result(OVL_INVALID_ARGUMENT, "invalid input focus request");
    (void)instance;
    return result(OVL_UNSUPPORTED, "focus is selected by a native or overlay View click");
}

}
