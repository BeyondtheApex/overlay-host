#include <overlay/plugin_manager.h>
#include <overlay/focus_controller.h>

#include <nlohmann/json.hpp>

#include <fstream>
#include <algorithm>
#include <cstring>
#include <vector>
#include <cmath>
#include <condition_variable>
#include <unordered_set>
#include <cstddef>
#include <atomic>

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
        // Resolve private runtime DLLs beside the plugin, without changing the
        // process working directory or adding a global DLL search directory.
        handle = LoadLibraryExW(path.c_str(), nullptr,
                               LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_DEFAULT_DIRS);
        if (!handle) {
            error = "LoadLibrary failed for " + path.string() + " (Windows error " +
                    std::to_string(GetLastError()) + ")";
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
    bool input_method{};
    ovl_id input_method_page{};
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
    PluginPolicy policy;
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
    std::mutex pages_mutex;
    std::vector<ovl_plugin_registration> registrations;
    std::unordered_set<RegistrationRecord*> live_registrations;
    std::vector<ovl_page_create_response> pages;
    ovl_id input_method_page{};
    std::shared_ptr<std::atomic_bool> input_method_ready{std::make_shared<std::atomic_bool>(false)};
    // Scene entities are capabilities. Keeping the set here prevents one
    // plugin from mutating or destroying another plugin's Page/View/Node.
    std::unordered_set<ovl_id> owned_entities;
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

bool PluginManager::is_plugin_caller(const std::string& id) const {
    std::lock_guard lock(mutex_);
    return !id.empty() && instances_.contains(id);
}

bool PluginManager::is_input_method_page(ovl_id page) const {
    if (!page) return false;
    std::lock_guard lock(mutex_);
    for (const auto& [id, instance] : instances_) {
        (void)id;
        if (instance && instance->input_method_page == page) return true;
    }
    return false;
}

bool PluginManager::set_input_method_page_ready(ovl_id page, bool ready) {
    if (!page) return false;
    std::lock_guard lock(mutex_);
    for (const auto& [id, instance] : instances_) {
        (void)id;
        if (instance && instance->input_method_page == page) {
            instance->input_method_ready->store(ready);
            if (ready && active_input_method_page_.load() == 0) active_input_method_page_.store(page);
            else if (!ready && active_input_method_page_.load() == page) {
                ovl_id fallback = 0;
                for (const auto& [other_id, other] : instances_) {
                    (void)other_id;
                    if (other && other->input_method_page != page && other->input_method_ready->load() &&
                        (!fallback || other->input_method_page < fallback)) fallback = other->input_method_page;
                }
                active_input_method_page_.store(fallback);
            }
            return true;
        }
    }
    return false;
}

std::vector<ovl_id> PluginManager::input_method_pages() const {
    std::lock_guard lock(mutex_);
    std::vector<ovl_id> pages;
    for (const auto& [id, instance] : instances_) {
        (void)id;
        if (instance && instance->input_method_page) pages.push_back(instance->input_method_page);
    }
    std::sort(pages.begin(), pages.end());
    return pages;
}

bool PluginManager::select_input_method_page(ovl_id page) {
    std::lock_guard lock(mutex_);
    for (const auto& [id, instance] : instances_) {
        (void)id;
        if (instance && instance->input_method_page == page && instance->input_method_ready->load()) {
            active_input_method_page_.store(page);
            return true;
        }
    }
    return false;
}

void PluginManager::set_input_text_handler(InputTextHandler handler) {
    std::lock_guard lock(mutex_);
    input_text_handler_ = std::move(handler);
}

void PluginManager::set_input_composition_handler(InputCompositionHandler handler) {
    std::lock_guard lock(mutex_);
    input_composition_handler_ = std::move(handler);
}

void PluginManager::set_input_candidate_handler(InputCandidateHandler handler) {
    std::lock_guard lock(mutex_);
    input_candidate_handler_ = std::move(handler);
}

void PluginManager::set_input_focus_handler(InputFocusHandler handler) {
    std::lock_guard lock(mutex_);
    input_focus_handler_ = std::move(handler);
}

void PluginManager::set_clipboard_handlers(ClipboardReadHandler read, ClipboardItemHandler paste,
                                           ClipboardItemHandler remove) {
    std::lock_guard lock(mutex_);
    clipboard_read_handler_ = std::move(read);
    clipboard_paste_handler_ = std::move(paste);
    clipboard_delete_handler_ = std::move(remove);
}

void PluginManager::set_page_message_handler(PageMessageHandler handler) {
    std::lock_guard lock(mutex_);
    page_message_handler_ = std::move(handler);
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
    if (ec) {
        if (error) *error = "failed to create plugin data directory: " + ec.message();
        rollback_reservation();
        return false;
    }
    ec.clear();
    std::filesystem::create_directories(instance->cache_root, ec);
    if (ec) {
        if (error) *error = "failed to create plugin cache directory: " + ec.message();
        rollback_reservation();
        return false;
    }

    std::filesystem::path entry_path;
    const auto manifest = package_root / "plugin.json";
    if (std::filesystem::exists(manifest)) {
        try {
            std::ifstream file(manifest);
            const json value = json::parse(file);
            instance->policy = PluginPolicy::from_manifest(value);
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

    if (!std::filesystem::is_regular_file(entry_path)) {
        if (error) *error = "plugin entry is not a regular file: " + entry_path.string();
        rollback_reservation();
        return false;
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
        &PluginManager::set_input_focus, &PluginManager::resize_page, &PluginManager::navigate_page,
        &PluginManager::register_input_method, &PluginManager::commit_text,
        &PluginManager::update_composition, &PluginManager::update_candidates,
        &PluginManager::read_clipboard_history, &PluginManager::paste_clipboard_item,
        &PluginManager::delete_clipboard_item, &PluginManager::post_page_message};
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

    if (resource_registrar_) resource_registrar_(instance->id, instance->package_root);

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
        if (registration_cleanup_) registration_cleanup_(instance->id);
        // A plugin may have created a Page before reporting initialization
        // failure.  The normal stop path owns those Pages, so perform the
        // same cleanup here before the library is released.  Otherwise the
        // scene/CEF backend retains objects whose callbacks point at an
        // unloaded plugin.
        PageDestroyer destroyer;
        {
            std::lock_guard lock(mutex_);
            destroyer = page_destroyer_;
        }
        if (destroyer) {
            std::vector<ovl_page_create_response> pages;
            {
                std::lock_guard pages_lock(instance->pages_mutex);
                pages = std::move(instance->pages);
            }
            for (auto it = pages.rbegin(); it != pages.rend(); ++it) {
                ovl_page_destroy_request request{
                    sizeof(ovl_page_destroy_request), OVL_ABI_VERSION,
                    it->page, it->surface, it->node, it->view};
                (void)destroyer(&request);
            }
        }
        for (const ovl_id entity : instance->owned_entities) scene_.destroy(entity);
        instance->owned_entities.clear();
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
        if (active_input_method_page_.load() == instance->input_method_page) {
            ovl_id fallback = 0;
            for (const auto& [other_id, other] : instances_) {
                (void)other_id;
                if (other && other->input_method_page && other->input_method_ready->load() &&
                    (!fallback || other->input_method_page < fallback)) fallback = other->input_method_page;
            }
            active_input_method_page_.store(fallback);
        }
    }

    // Reject copied registry callbacks before unloading this library.
    // Unblock worker queries before plugin stop joins workers on the UI thread.
    instance->command_stop.request_stop();
    instance->callback_gate->close_and_wait();
    if (instance->stop) instance->stop(instance->state);
    if (registration_cleanup_) registration_cleanup_(instance->id);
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
    bool pages_destroyed = true;
    if (destroyer) {
        // Do not hold the bookkeeping mutex while entering the backend.  A
        // CEF close can synchronously re-enter host/page code, and that code
        // must be able to inspect the instance's page ownership without
        // deadlocking.  The instance is detached from the manager already,
        // so no new pages can be registered during this final drain.
        std::vector<ovl_page_create_response> pages;
        {
            std::lock_guard pages_lock(instance->pages_mutex);
            pages = std::move(instance->pages);
        }
        for (auto it = pages.rbegin(); it != pages.rend(); ++it) {
            ovl_page_destroy_request request{
                sizeof(ovl_page_destroy_request), OVL_ABI_VERSION,
                it->page, it->surface, it->node, it->view};
            const ovl_result destroyed = destroyer(&request);
            if (destroyed.code != OVL_OK) {
                pages_destroyed = false;
                if (error && error->empty()) {
                    *error = to_string(destroyed.message);
                    if (error->empty()) *error = "failed to destroy a plugin page";
                }
            }
        }
    }
    // A plugin may also create standalone nodes through the scene ABI. They
    // belong to this instance even when no Page ever existed.
    for (const ovl_id entity : instance->owned_entities) scene_.destroy(entity);
    instance->owned_entities.clear();
    return pages_destroyed;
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

PluginPolicy PluginManager::policy(const std::string& id) const {
    std::lock_guard lock(mutex_);
    const auto found = instances_.find(id);
    return found == instances_.end() || !found->second ? PluginPolicy{} : found->second->policy;
}
std::vector<PluginManager::RuntimeInfo> PluginManager::runtime_info() const {
    std::lock_guard lock(mutex_);
    std::vector<RuntimeInfo> result;
    result.reserve(instances_.size());
    for (const auto& [id, instance] : instances_) {
        if (!instance || instance->loading) continue;
        RuntimeInfo info;
        info.id = id;
        {
            std::lock_guard pages_lock(instance->pages_mutex);
            for (const auto& page : instance->pages) info.pages.push_back(page.page);
            info.entities.assign(instance->owned_entities.begin(), instance->owned_entities.end());
        }
        {
            std::lock_guard registrations_lock(instance->registrations_mutex);
            for (const auto registration : instance->registrations) {
                const auto* record = static_cast<const RegistrationRecord*>(registration);
                if (record->kind == RegistrationRecord::Kind::Command) ++info.commands;
                else {
                    ++info.inputs;
                    info.input_method |= static_cast<const InputRegistrationRecord*>(record)->input_method;
                }
            }
        }
        result.push_back(std::move(info));
    }
    return result;
}

ovl_result OVL_ABI_CALL PluginManager::register_command(
    const ovl_host_api* api, const ovl_command_description* description,
    ovl_command_handler_fn handler, void* plugin_state, ovl_plugin_registration* registration) {
    auto* instance = instance_from(api);
    if (!instance || !instance->callback_gate->is_accepting() || !description || !handler || !registration ||
        description->size < offsetof(ovl_command_description, flags) + sizeof(description->flags) || description->version != OVL_ABI_VERSION) {
        return result(OVL_INVALID_ARGUMENT, "invalid command registration");
    }
    const std::string name = to_string(description->name);
    std::lock_guard registration_lock(instance->registrations_mutex);
    if (!instance->callback_gate->is_accepting()) return result(OVL_BUSY, "plugin is stopping");
    const auto input_schema = description->size >= offsetof(ovl_command_description, input_schema_json) + sizeof(description->input_schema_json)
        ? to_string(description->input_schema_json) : std::string{};
    const auto output_schema = description->size >= offsetof(ovl_command_description, output_schema_json) + sizeof(description->output_schema_json)
        ? to_string(description->output_schema_json) : std::string{};
    const auto purpose = description->size >= offsetof(ovl_command_description, purpose) + sizeof(description->purpose)
        ? description->purpose : 0u;
    const auto category = description->size >= offsetof(ovl_command_description, category) + sizeof(description->category)
        ? to_string(description->category) : std::string{};
    std::string registration_error;
    const auto command_id = instance->manager->commands_.register_command(
        CommandDescription{name, to_string(description->summary), description->flags, instance->id, category, {}, {}, input_schema, output_schema,
            !(purpose & OVL_COMMAND_INTERNAL), !(purpose & OVL_COMMAND_NO_TOOL), instance->policy.input_method || (purpose & OVL_COMMAND_INPUT_METHOD) != 0},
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
        }, std::hash<std::string>{}(instance->id), &registration_error);
    if (!command_id) {
        return result(OVL_INVALID_ARGUMENT, registration_error.c_str());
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
        auto* input_record = static_cast<InputRegistrationRecord*>(record);
        removed = instance->manager->input_.unregister(input_record->input_id);
        if (input_record->input_method) {
            std::lock_guard lock(instance->manager->mutex_);
            if (instance->input_method_page == input_record->input_method_page) {
                instance->input_method_ready->store(false);
                instance->input_method_page = 0;
                if (instance->manager->active_input_method_page_.load() == input_record->input_method_page)
                    instance->manager->active_input_method_page_.store(0);
            }
        }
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
    if (!instance || !request || !response || request->size < offsetof(ovl_page_create_request, flags) ||
        response->size < offsetof(ovl_page_create_response, output) || request->version != OVL_ABI_VERSION ||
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
    // The response grew an `output` field after the original ABI was shipped.
    // Never let the backend write through the caller's short allocation, and
    // never copy fields past the size advertised by an older plugin.
    ovl_page_create_response normalized{
        sizeof(ovl_page_create_response), OVL_ABI_VERSION, 0, 0, 0, 0, 0};
    const ovl_result created = creator(request, &normalized, instance->id);
    if (created.code == OVL_OK) {
        const uint32_t capacity = response->size;
        const uint32_t copy_size = std::min<uint32_t>(capacity, sizeof(normalized));
        std::memcpy(response, &normalized, copy_size);
        response->size = capacity;
        std::lock_guard lock(instance->pages_mutex);
        instance->pages.push_back(normalized);
        instance->owned_entities.insert(normalized.surface);
        if (normalized.node) instance->owned_entities.insert(normalized.node);
        if (normalized.view) instance->owned_entities.insert(normalized.view);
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
    ovl_page_create_response page{};
    {
        std::lock_guard pages_lock(instance->pages_mutex);
        auto it = std::find_if(instance->pages.begin(), instance->pages.end(),
                               [request](const ovl_page_create_response& value) {
                                   return value.page == request->page && value.surface == request->surface &&
                                          value.node == request->node && value.view == request->view;
                               });
        if (it == instance->pages.end()) return result(OVL_NOT_FOUND, "page is not owned by plugin");
        page = *it;
        instance->pages.erase(it);
        instance->owned_entities.erase(page.surface);
        instance->owned_entities.erase(page.node);
        instance->owned_entities.erase(page.view);
    }
    PageDestroyer destroyer;
    {
        std::lock_guard lock(instance->manager->mutex_);
        destroyer = instance->manager->page_destroyer_;
    }
    if (!destroyer) {
        std::lock_guard pages_lock(instance->pages_mutex);
        instance->pages.push_back(page);
        instance->owned_entities.insert(page.surface);
        instance->owned_entities.insert(page.node);
        instance->owned_entities.insert(page.view);
        return result(OVL_UNSUPPORTED, "page backend is not available");
    }
    const ovl_result destroyed = destroyer(request);
    if (destroyed.code != OVL_OK) {
        std::lock_guard pages_lock(instance->pages_mutex);
        instance->pages.push_back(page);
        instance->owned_entities.insert(page.surface);
        instance->owned_entities.insert(page.node);
        instance->owned_entities.insert(page.view);
    } else {
        std::lock_guard lock(instance->manager->mutex_);
        if (instance->input_method_page == page.page) {
            instance->input_method_ready->store(false);
            instance->input_method_page = 0;
            if (instance->manager->active_input_method_page_.load() == page.page)
                instance->manager->active_input_method_page_.store(0);
        }
    }
    return destroyed;
}

ovl_result OVL_ABI_CALL PluginManager::resize_page(
    const ovl_host_api* api, const ovl_page_resize_request* request) {
    auto* instance = instance_from(api);
    if (!instance || !request || request->size < sizeof(ovl_page_resize_request) ||
        request->version != OVL_ABI_VERSION || request->width == 0 || request->height == 0) {
        return result(OVL_INVALID_ARGUMENT, "invalid page resize request");
    }
    {
        std::lock_guard pages_lock(instance->pages_mutex);
        const auto page = std::find_if(instance->pages.begin(), instance->pages.end(), [request](const auto& value) {
            return value.page == request->page;
        });
        if (page == instance->pages.end()) return result(OVL_NOT_FOUND, "page is not owned by plugin");
    }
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
    {
        std::lock_guard pages_lock(instance->pages_mutex);
        const auto page = std::find_if(instance->pages.begin(), instance->pages.end(), [request](const auto& value) {
            return value.page == request->page;
        });
        if (page == instance->pages.end()) return result(OVL_NOT_FOUND, "page is not owned by plugin");
    }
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
    if (request->parent) {
        std::lock_guard pages_lock(instance->pages_mutex);
        if (!instance->owned_entities.contains(request->parent))
            return result(OVL_NOT_FOUND, "node parent is not owned by plugin");
    }
    const ovl_id node = instance->manager->scene_.create_node(request->parent, to_string(request->name));
    if (!node) return result(OVL_INVALID_ARGUMENT, "node parent does not exist");
    {
        std::lock_guard pages_lock(instance->pages_mutex);
        instance->owned_entities.insert(node);
    }
    response->node = node;
    return result(OVL_OK, "");
}

ovl_result OVL_ABI_CALL PluginManager::update_node(
    const ovl_host_api* api, const ovl_node_update_request* request) {
    auto* instance = instance_from(api);
    if (!instance || !request || request->size < sizeof(ovl_node_update_request) ||
        request->version != OVL_ABI_VERSION) return result(OVL_INVALID_ARGUMENT, "invalid node update request");
    {
        std::lock_guard pages_lock(instance->pages_mutex);
        if (!instance->owned_entities.contains(request->node) ||
            (request->parent_set && request->parent && !instance->owned_entities.contains(request->parent)))
            return result(OVL_NOT_FOUND, "node is not owned by plugin");
    }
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
    ovl_id page_id = 0;
    {
        std::lock_guard pages_lock(instance->pages_mutex);
        for (const auto& page : instance->pages) {
            if (page.node == request->node) { page_id = page.page; break; }
        }
    }
    if (page_id) {
        PluginManager::PageResizer resizer;
        {
            std::lock_guard manager_lock(instance->manager->mutex_);
            resizer = instance->manager->page_resizer_;
        }
        if (resizer) {
            const auto width = static_cast<uint32_t>(std::max(1.0f,
                std::hypot(transform.matrix[0], transform.matrix[1], transform.matrix[2])));
            const auto height = static_cast<uint32_t>(std::max(1.0f,
                std::hypot(transform.matrix[4], transform.matrix[5], transform.matrix[6])));
            const ovl_page_resize_request resize{sizeof(ovl_page_resize_request), OVL_ABI_VERSION,
                page_id, width, height};
            const auto resized = resizer(&resize);
            if (resized.code != OVL_OK) return resized;
        }
    }
    return result(OVL_OK, "");
}

ovl_result OVL_ABI_CALL PluginManager::update_view(
    const ovl_host_api* api, const ovl_view_update_request* request) {
    auto* instance = instance_from(api);
    if (!instance || !request || request->size < sizeof(ovl_view_update_request) ||
        request->version != OVL_ABI_VERSION) return result(OVL_INVALID_ARGUMENT, "invalid view update request");
    {
        std::lock_guard pages_lock(instance->pages_mutex);
        if (!instance->owned_entities.contains(request->view))
            return result(OVL_NOT_FOUND, "view is not owned by plugin");
    }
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
    {
        std::lock_guard pages_lock(instance->pages_mutex);
        if (!instance->owned_entities.contains(request->entity))
            return result(OVL_NOT_FOUND, "entity is not owned by plugin");
        if (!instance->manager->scene_.destroy(request->entity))
            return result(OVL_NOT_FOUND, "entity not found");
        instance->owned_entities.erase(request->entity);
    }
    return result(OVL_OK, "");
}

namespace {

bool owns_input_target(PluginManager::Instance* instance, ovl_id output, ovl_id view, ovl_id page) {
    if (!instance || !output || !view || !page) return false;
    std::lock_guard pages_lock(instance->pages_mutex);
    return std::any_of(instance->pages.begin(), instance->pages.end(),
        [=](const ovl_page_create_response& owned) {
            return owned.page == page && owned.view == view && owned.output == output;
        });
}

ovl_input_event to_abi_input(const RoutedInputEvent& event) {
    return ovl_input_event{sizeof(ovl_input_event), OVL_ABI_VERSION, static_cast<uint32_t>(event.kind),
        event.flags, event.code, event.value_x, event.value_y, event.timestamp, event.modifiers,
        event.pressed ? 1u : 0u, event.output, event.view, event.page, event.domain,
        {event.text.data(), static_cast<uint32_t>(event.text.size())}};
}

template <typename Request, typename Register>
ovl_result register_input_common(const ovl_host_api* api, const Request* request,
                                 ovl_plugin_registration* registration, Register&& register_callback,
                                 size_t minimum_size = sizeof(Request), bool input_method = false,
                                 ovl_id input_method_page = 0,
                                 std::function<void()> on_registered = {}) {
    auto* instance = instance_from(api);
    if (!instance || !instance->callback_gate->is_accepting() || !request || !registration || request->size < minimum_size ||
        request->version != OVL_ABI_VERSION || !request->handler) {
        return result(OVL_INVALID_ARGUMENT, "invalid input registration");
    }
    const auto handler = request->handler;
    const auto plugin_state = request->plugin_state;
    const auto ready = instance->input_method_ready;
    std::lock_guard registration_lock(instance->registrations_mutex);
    if (!instance->callback_gate->is_accepting()) return result(OVL_BUSY, "plugin is stopping");
    if (input_method && std::any_of(instance->registrations.begin(), instance->registrations.end(),
            [](ovl_plugin_registration item) {
                const auto* record = static_cast<RegistrationRecord*>(item);
                return record->kind == RegistrationRecord::Kind::Input &&
                    static_cast<const InputRegistrationRecord*>(record)->input_method;
            })) return result(OVL_ALREADY_EXISTS, "input method is already registered");
    const InputRouter::RegistrationId id = register_callback(
        [handler, plugin_state, gate = instance->callback_gate, ready, input_method,
         manager = instance->manager, input_method_page](const RoutedInputEvent& source) {
            CallbackLease lease(gate);
            if (!lease) return false;
            // Native windows already receive composition from the OS IME.
            if (input_method && (!ready->load() || source.domain != OVL_INPUT_DOMAIN_DESKTOP_OVERLAY ||
                manager->active_input_method_page() != input_method_page)) return false;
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
    record->input_method = input_method;
    record->input_method_page = input_method_page;
    if (on_registered) on_registered();
    *registration = record;
    instance->registrations.push_back(record);
    instance->live_registrations.insert(record);
    return result(OVL_OK, "");
}

} // namespace

ovl_result OVL_ABI_CALL PluginManager::register_input(
    const ovl_host_api* api, const ovl_input_subscription_request* request,
    ovl_plugin_registration* registration) {
    if (request && (request->event_mask & input_kind_mask(RoutedInputKind::Keyboard)))
        return result(OVL_UNSUPPORTED, "keyboard input is routed by the host; register commands and default bindings");
    return register_input_common(api, request, registration, [request, api](InputRouter::Handler handler) {
        auto* instance = instance_from(api);
        return instance->manager->input_.subscribe(request->event_mask, request->priority,
                                                    request->consume != 0, std::move(handler));
    });
}

ovl_result OVL_ABI_CALL PluginManager::register_hotkey(
    const ovl_host_api* api, const ovl_hotkey_registration_request* request,
    ovl_plugin_registration* registration) {
    (void)api; (void)request; (void)registration;
    return result(OVL_UNSUPPORTED, "hotkeys are host-managed; register a command and a default binding");
}

ovl_result OVL_ABI_CALL PluginManager::set_input_focus(
    const ovl_host_api* api, const ovl_input_focus_request* request) {
    auto* instance = instance_from(api);
    if (!instance || !request || request->size < offsetof(ovl_input_focus_request, output) ||
        request->version != OVL_ABI_VERSION) return result(OVL_INVALID_ARGUMENT, "invalid input focus request");
    // New callers provide the complete logical target. The legacy `target`
    // field remains accepted only when it identifies a page owned by this
    // plugin; a page alone cannot safely select a View/output.
    const bool has_target_fields = request->size >= sizeof(ovl_input_focus_request);
    InputTarget target{has_target_fields ? request->output : 0, has_target_fields ? request->view : 0,
                       has_target_fields ? request->page : 0,
                       has_target_fields ? static_cast<InputDomain>(request->domain) : InputDomain::DesktopOverlay};
    if (!target.valid()) {
        if (!request->target) return result(OVL_INVALID_ARGUMENT, "input focus requires output, view and page");
        std::lock_guard pages_lock(instance->pages_mutex);
        const auto found = std::find_if(instance->pages.begin(), instance->pages.end(),
            [&](const auto& page) { return page.page == request->target; });
        if (found == instance->pages.end()) return result(OVL_NOT_FOUND, "input target is not owned by plugin");
        return result(OVL_INVALID_ARGUMENT, "legacy page focus requires a complete target");
    }
    if (!owns_input_target(instance, target.output, target.view, target.page))
        return result(OVL_NOT_FOUND, "input target is not owned by plugin");
    InputFocusHandler callback;
    {
        std::lock_guard lock(instance->manager->mutex_);
        callback = instance->manager->input_focus_handler_;
    }
    return callback ? callback(request) : result(OVL_UNSUPPORTED, "input focus backend is unavailable");
}

ovl_result OVL_ABI_CALL PluginManager::register_input_method(
    const ovl_host_api* api, const ovl_input_method_registration_request* request,
    ovl_plugin_registration* registration) {
    auto* instance = instance_from(api);
    if (!instance || !request || request->size < offsetof(ovl_input_method_registration_request, page))
        return result(OVL_INVALID_ARGUMENT, "invalid input method registration");
    const ovl_id page = request->size >= offsetof(ovl_input_method_registration_request, page) + sizeof(request->page)
        ? request->page : 0;
    if (page) {
        std::lock_guard pages_lock(instance->pages_mutex);
        const bool owned = std::any_of(instance->pages.begin(), instance->pages.end(),
            [page](const auto& item) { return item.page == page; });
        if (!owned) return result(OVL_NOT_FOUND, "input method page is not owned by plugin");
    }
    return register_input_common(api, request, registration, [request, api](InputRouter::Handler handler) {
        auto* instance = instance_from(api);
        return instance->manager->input_.subscribe(
            input_kind_mask(RoutedInputKind::Keyboard) | input_kind_mask(RoutedInputKind::Text) |
                input_kind_mask(RoutedInputKind::ImeComposition),
            request->priority, request->consume != 0, std::move(handler));
    }, offsetof(ovl_input_method_registration_request, page), true, page,
    [instance, page] {
        std::lock_guard lock(instance->manager->mutex_);
        instance->input_method_page = page;
        instance->input_method_ready->store(page == 0);

    });
}

namespace {
template <typename Request>
ovl_result invoke_host_handler(const ovl_host_api* api, const Request* request,
                               std::function<ovl_result(const Request*)> callback,
                               const char* unavailable) {
    auto* instance = instance_from(api);
    if (!instance || !request || request->size < sizeof(Request) || request->version != OVL_ABI_VERSION)
        return result(OVL_INVALID_ARGUMENT, "invalid host request");
    return callback ? callback(request) : result(OVL_UNSUPPORTED, unavailable);
}

template <typename Request>
ovl_result invoke_input_target_handler(const ovl_host_api* api, const Request* request,
                                      std::function<ovl_result(const Request*)> callback,
                                      const char* unavailable) {
    auto* instance = instance_from(api);
    if (!instance || !request || request->size < sizeof(Request) || request->version != OVL_ABI_VERSION)
        return result(OVL_INVALID_ARGUMENT, "invalid input request");
    return callback ? callback(request) : result(OVL_UNSUPPORTED, unavailable);
}
}

ovl_result OVL_ABI_CALL PluginManager::commit_text(const ovl_host_api* api, const ovl_input_text_request* request) {
    auto* instance = instance_from(api);
    InputTextHandler callback;
    if (instance) { std::lock_guard lock(instance->manager->mutex_); callback = instance->manager->input_text_handler_; }
    return invoke_input_target_handler(api, request, std::move(callback), "input text backend is unavailable");
}

ovl_result OVL_ABI_CALL PluginManager::update_composition(
    const ovl_host_api* api, const ovl_input_composition_request* request) {
    auto* instance = instance_from(api);
    InputCompositionHandler callback;
    if (instance) { std::lock_guard lock(instance->manager->mutex_); callback = instance->manager->input_composition_handler_; }
    return invoke_input_target_handler(api, request, std::move(callback), "composition backend is unavailable");
}

ovl_result OVL_ABI_CALL PluginManager::update_candidates(
    const ovl_host_api* api, const ovl_input_candidate_request* request) {
    auto* instance = instance_from(api);
    InputCandidateHandler callback;
    ovl_id input_method_page{};
    if (instance) {
        std::lock_guard lock(instance->manager->mutex_);
        callback = instance->manager->input_candidate_handler_;
        input_method_page = instance->input_method_page;
    }
    std::function<ovl_result(const ovl_input_candidate_request*)> dispatch =
        [callback = std::move(callback), input_method_page](const ovl_input_candidate_request* value) {
            return callback ? callback(value, input_method_page)
                            : result(OVL_UNSUPPORTED, "candidate backend is unavailable");
        };
    return invoke_input_target_handler(api, request, std::move(dispatch), "candidate backend is unavailable");
}

ovl_result OVL_ABI_CALL PluginManager::read_clipboard_history(
    const ovl_host_api* api, const ovl_clipboard_history_request* request,
    ovl_clipboard_history_response* response) {
    auto* instance = instance_from(api);
    if (!instance || !request || !response || request->size < sizeof(*request) ||
        response->size < offsetof(ovl_clipboard_history_response, items_json) + sizeof(response->items_json) ||
        request->version != OVL_ABI_VERSION ||
        response->version != OVL_ABI_VERSION) return result(OVL_INVALID_ARGUMENT, "invalid clipboard request");
    response->items_json = {nullptr, 0};
    ClipboardReadHandler callback;
    {
        std::lock_guard lock(instance->manager->mutex_);
        callback = instance->manager->clipboard_read_handler_;
    }
    if (callback) return callback(request, response);
    const std::string empty = R"({"available":false,"items":[]})";
    char* data = new char[empty.size()];
    std::copy(empty.begin(), empty.end(), data);
    response->items_json = {data, static_cast<uint32_t>(empty.size())};
    return result(OVL_OK, "");
}

ovl_result OVL_ABI_CALL PluginManager::paste_clipboard_item(
    const ovl_host_api* api, const ovl_clipboard_item_request* request) {
    auto* instance = instance_from(api);
    ClipboardItemHandler callback;
    if (instance) { std::lock_guard lock(instance->manager->mutex_); callback = instance->manager->clipboard_paste_handler_; }
    return invoke_host_handler(api, request, std::move(callback), "clipboard backend is unavailable");
}

ovl_result OVL_ABI_CALL PluginManager::delete_clipboard_item(
    const ovl_host_api* api, const ovl_clipboard_item_request* request) {
    auto* instance = instance_from(api);
    ClipboardItemHandler callback;
    if (instance) { std::lock_guard lock(instance->manager->mutex_); callback = instance->manager->clipboard_delete_handler_; }
    return invoke_host_handler(api, request, std::move(callback), "clipboard backend is unavailable");
}

ovl_result OVL_ABI_CALL PluginManager::post_page_message(const ovl_host_api* api, ovl_id page, ovl_string message) {
    auto* instance = instance_from(api);
    if (!instance || !page || !message.data) return result(OVL_INVALID_ARGUMENT, "invalid page message");
    {
        std::lock_guard pages_lock(instance->pages_mutex);
        const auto found = std::find_if(instance->pages.begin(), instance->pages.end(),
            [page](const auto& item) { return item.page == page; });
        if (found == instance->pages.end()) return result(OVL_NOT_FOUND, "page is not owned by plugin");
    }
    PageMessageHandler callback;
    {
        std::lock_guard lock(instance->manager->mutex_);
        callback = instance->manager->page_message_handler_;
    }
    return callback ? callback(page, message) : result(OVL_UNSUPPORTED, "page messaging backend is unavailable");
}

}
