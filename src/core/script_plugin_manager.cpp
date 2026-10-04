#include <overlay/script_plugin_manager.h>

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <fstream>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace overlay {

using nlohmann::json;

namespace {

struct PendingResponse {
    bool done{};
    bool ok{};
    json result;
    std::string error;
};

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
    void close_and_wait(const std::function<void()>& pump) {
        std::unique_lock lock(mutex);
        accepting = false;
        while (active != 0) {
            idle.wait_for(lock, std::chrono::milliseconds(5));
            lock.unlock();
            pump();
            lock.lock();
        }
    }
    mutable std::mutex mutex;
    std::condition_variable idle;
    bool accepting{true};
    size_t active{};
};

thread_local std::vector<CallbackGate*> callback_stack;

bool CallbackGate::is_current() const {
    return std::find(callback_stack.begin(), callback_stack.end(), this) != callback_stack.end();
}

class CallbackLease final {
public:
    explicit CallbackLease(std::shared_ptr<CallbackGate> gate) : gate_(std::move(gate)), entered_(gate_ && gate_->enter()) {
        if (entered_) callback_stack.push_back(gate_.get());
    }
    ~CallbackLease() { if (entered_) { callback_stack.pop_back(); gate_->leave(); } }
    explicit operator bool() const { return entered_; }
private:
    std::shared_ptr<CallbackGate> gate_;
    bool entered_{};
};

std::string input_json(const RoutedInputEvent& event) {
    return json{{"kind", static_cast<uint32_t>(event.kind)}, {"flags", event.flags},
        {"code", event.code}, {"valueX", event.value_x}, {"valueY", event.value_y},
        {"timestamp", event.timestamp}, {"modifiers", event.modifiers}, {"pressed", event.pressed}}.dump();
}

} // namespace

struct ScriptPluginManager::Instance {
    ScriptPluginManager* manager{};
    std::string id;
    std::filesystem::path package_root;
    PluginPolicy policy;
    std::mutex mutex;
    std::mutex write_mutex;
    std::condition_variable response_cv;
    uint64_t next_request{1};
    bool ready{};
    bool loading{true};
    bool stopped{};
    std::atomic<bool> reader_done{true};
    std::string startup_error;
    std::unordered_map<uint64_t, PendingResponse> pending;
    std::unordered_map<uint64_t, CommandAllowlist> call_scopes;
    CommandAllowlist activation_scope;
    std::vector<CommandRegistry::RegistrationId> commands;
    std::vector<InputRouter::RegistrationId> inputs;
    std::shared_ptr<CallbackGate> callback_gate{std::make_shared<CallbackGate>()};
#if defined(_WIN32)
    HANDLE process{};
    HANDLE job{};
    HANDLE stdin_write{};
    HANDLE stdout_read{};
    std::thread reader;
#endif
};

namespace {

#if defined(_WIN32)
void join_reader(ScriptPluginManager::Instance& instance) {
    while (!instance.reader_done.load(std::memory_order_acquire)) {
        instance.manager->pump_while_waiting();
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
    }
    if (instance.reader.joinable()) instance.reader.join();
}

void close_input(ScriptPluginManager::Instance& instance) {
    std::lock_guard lock(instance.write_mutex);
    if (instance.stdin_write) { CloseHandle(instance.stdin_write); instance.stdin_write = nullptr; }
}

void terminate_tree(ScriptPluginManager::Instance& instance, UINT code) {
    // Handles remain stable until the reader is joined. On protocol failure
    // terminate descendants too; retaining an instance for diagnostics must
    // not leave its Agent/MCP/service processes running.
    if (instance.job) TerminateJobObject(instance.job, code);
    else if (instance.process) TerminateProcess(instance.process, code);
}

bool write_line(ScriptPluginManager::Instance& instance, const json& message) {
    const std::string line = message.dump() + "\n";
    std::lock_guard write_lock(instance.write_mutex);
    if (!instance.stdin_write) return false;
    DWORD written = 0;
    return WriteFile(instance.stdin_write, line.data(), static_cast<DWORD>(line.size()), &written, nullptr) &&
        written == line.size();
}

CommandResult invoke(ScriptPluginManager::Instance& instance, const char* type, json message) {
    std::unique_lock lock(instance.mutex);
    if (instance.stopped || !instance.stdin_write) return {OVL_BUSY, {}, "script plugin is stopped"};
    const uint64_t id = instance.next_request++;
    message["type"] = type;
    message["id"] = id;
    message["allowedCommands"] = nullptr;
    if (const auto allowed = CommandScope::current()) {
        message["allowedCommands"] = *allowed;
        // Reuse a scope token across calls with the same selected set. Keep it
        // for delayed JS continuations; unknown/expired tokens fail closed.
        auto scope = std::find_if(instance.call_scopes.begin(), instance.call_scopes.end(),
            [&](const auto& entry) { return *entry.second == *allowed; });
        if (scope == instance.call_scopes.end()) {
            if (instance.call_scopes.size() >= 1024) return {OVL_BUSY, {}, "too many distinct script caller scopes"};
            instance.call_scopes.emplace(id, allowed);
            message["context"] = id;
        } else message["context"] = scope->first;
    }
    instance.pending.emplace(id, PendingResponse{});
    lock.unlock();
    if (!write_line(instance, message)) {
        lock.lock();
        instance.pending.erase(id);
        return {OVL_INTERNAL_ERROR, {}, "failed to send request to script plugin"};
    }
    lock.lock();
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!instance.stopped) {
        const auto it = instance.pending.find(id);
        if (it != instance.pending.end() && it->second.done) break;
        if (std::chrono::steady_clock::now() >= deadline) {
            instance.pending.erase(id);
            return {OVL_BUSY, {}, "script plugin request timed out"};
        }
        instance.response_cv.wait_for(lock, std::chrono::milliseconds(5));
        lock.unlock();
        // A script callback may call the host while the host waits here.
        // Pump queued host work only on the bound main thread.
        instance.manager->pump_while_waiting();
        lock.lock();
    }
    const auto it = instance.pending.find(id);
    if (it == instance.pending.end()) return {OVL_BUSY, {}, "script plugin stopped"};
    if (!it->second.done && instance.stopped) {
        instance.pending.erase(it);
        return {OVL_BUSY, {}, instance.startup_error.empty() ? "script plugin disconnected" : instance.startup_error};
    }
    PendingResponse response = std::move(it->second);
    instance.pending.erase(it);
    return response.ok ? CommandResult{OVL_OK, response.result.dump(), {}}
                       : CommandResult{OVL_INTERNAL_ERROR, {}, response.error};
}

bool spawn_node(ScriptPluginManager::Instance& instance, const std::filesystem::path& runner,
                const std::filesystem::path& entry, std::string* error) {
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
    HANDLE child_stdin_read{}, child_stdout_write{};
    if (!CreatePipe(&child_stdin_read, &instance.stdin_write, &attributes, 0) ||
        !SetHandleInformation(instance.stdin_write, HANDLE_FLAG_INHERIT, 0) ||
        !CreatePipe(&instance.stdout_read, &child_stdout_write, &attributes, 0) ||
        !SetHandleInformation(instance.stdout_read, HANDLE_FLAG_INHERIT, 0)) {
        if (error) *error = "CreatePipe failed for script plugin";
        if (child_stdin_read) CloseHandle(child_stdin_read);
        if (child_stdout_write) CloseHandle(child_stdout_write);
        return false;
    }
    STARTUPINFOW startup{sizeof(startup)};
    startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    startup.hStdInput = child_stdin_read;
    startup.hStdOutput = child_stdout_write;
    startup.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    PROCESS_INFORMATION process{};
    std::wstring command = L"node --experimental-transform-types \"" + runner.wstring() + L"\" \"" + entry.wstring() + L"\" \"" + std::wstring(instance.id.begin(), instance.id.end()) + L"\"";
    const BOOL created = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW | CREATE_SUSPENDED, nullptr, instance.package_root.wstring().c_str(), &startup, &process);
    CloseHandle(child_stdin_read);
    CloseHandle(child_stdout_write);
    if (!created) {
        if (error) *error = "CreateProcess(node) failed: " + std::to_string(GetLastError());
        CloseHandle(instance.stdin_write); instance.stdin_write = nullptr;
        CloseHandle(instance.stdout_read); instance.stdout_read = nullptr;
        return false;
    }
    instance.job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!instance.job || !SetInformationJobObject(instance.job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) ||
        !AssignProcessToJobObject(instance.job, process.hProcess)) {
        if (error) *error = "Cannot contain script plugin process tree";
        TerminateProcess(process.hProcess, 1);
        CloseHandle(process.hThread); CloseHandle(process.hProcess);
        if (instance.job) { CloseHandle(instance.job); instance.job = nullptr; }
        return false;
    }
    ResumeThread(process.hThread);
    CloseHandle(process.hThread);
    instance.process = process.hProcess;
    return true;
}
#endif

} // namespace

ScriptPluginManager::ScriptPluginManager(CommandRegistry& commands, EventBus& events,
                                         InputRouter& input, HostCall host_call)
    : commands_(commands), events_(events), input_(input), host_call_(std::move(host_call)) {}

ScriptPluginManager::~ScriptPluginManager() {
    std::vector<std::string> ids = list();
    for (const std::string& id : ids) {
        std::string ignored;
        stop(id, &ignored);
    }
}

void ScriptPluginManager::set_runner_path(std::filesystem::path path) { runner_path_ = std::move(path); }

void ScriptPluginManager::request_shutdown() {
    shutting_down_.store(true, std::memory_order_release);
    std::lock_guard lock(mutex_);
    for (const auto& [id, instance] : instances_) {
        (void)id;
        if (!instance) continue;
        std::lock_guard instance_lock(instance->mutex);
        if (instance->loading) {
            instance->stopped = true;
            instance->startup_error = "script plugin loading canceled during shutdown";
            instance->response_cv.notify_all();
        }
    }
}

bool ScriptPluginManager::load(const std::filesystem::path& package_root,
                               std::string id, std::string version, std::string* error) {
    if (shutting_down_.load(std::memory_order_acquire)) {
        if (error) *error = "script plugin manager is shutting down";
        return false;
    }
    if (id.empty() || version.empty() || !std::filesystem::exists(package_root) || runner_path_.empty() ||
        !std::filesystem::exists(runner_path_)) {
        if (error) *error = "invalid script plugin package or Node runner";
        return false;
    }
    {
        std::lock_guard lock(mutex_);
        if (instances_.contains(id)) {
            if (error) *error = "plugin already loaded: " + id;
            return false;
        }
    }
    std::filesystem::path entry;
    PluginPolicy policy;
    try {
        std::ifstream manifest(package_root / "plugin.json");
        const json value = json::parse(manifest);
        policy = PluginPolicy::from_manifest(value);
        const std::filesystem::path relative_entry = value.at("entry").get<std::string>();
        if (relative_entry.empty() || relative_entry.is_absolute()) throw std::runtime_error("script entry must be package-relative");
        const auto root = std::filesystem::weakly_canonical(package_root);
        const auto candidate = std::filesystem::weakly_canonical(root / relative_entry);
        const auto relative = candidate.lexically_relative(root);
        if (relative.empty() || relative == "." || relative.generic_string().starts_with(".."))
            throw std::runtime_error("script entry escapes package root");
        entry = candidate;
    } catch (const std::exception& exception) {
        if (error) *error = "invalid script plugin.json: " + std::string(exception.what());
        return false;
    }
    if (!std::filesystem::exists(entry)) {
        if (error) *error = "script entry does not exist";
        return false;
    }
    const std::string extension = entry.extension().string();
    if (extension != ".js" && extension != ".mjs" && extension != ".cjs" && extension != ".ts" && extension != ".mts") {
        if (error) *error = "script entry must be JS or TS";
        return false;
    }
    auto instance = std::make_unique<Instance>();
    instance->manager = this;
    instance->id = std::move(id);
    instance->package_root = package_root;
    instance->policy = policy;
    instance->activation_scope = CommandScope::current();
    const std::string loaded_id = instance->id;
    {
        std::lock_guard lock(mutex_);
        if (instances_.contains(loaded_id)) {
            if (error) *error = "plugin already loaded: " + loaded_id;
            return false;
        }
        // Reserve the id before starting Node. A second caller must observe
        // this loading instance instead of launching an unmanaged process.
        instances_.emplace(loaded_id, std::move(instance));
        instance = nullptr;
    }
    Instance* raw = nullptr;
    {
        std::lock_guard lock(mutex_);
        raw = instances_.at(loaded_id).get();
    }
#if defined(_WIN32)
    auto fail_load = [&](const std::string& message) {
        { std::lock_guard lock(raw->mutex); raw->stopped = true; raw->response_cv.notify_all(); }
        raw->callback_gate->close_and_wait([this] { pump_while_waiting(); });
        close_input(*raw);
        terminate_tree(*raw, 1);
        join_reader(*raw);
        if (raw->job) { CloseHandle(raw->job); raw->job = nullptr; }
        std::vector<CommandRegistry::RegistrationId> registered_commands;
        std::vector<InputRouter::RegistrationId> registered_inputs;
        {
            std::lock_guard lock(raw->mutex);
            registered_commands = std::move(raw->commands);
            registered_inputs = std::move(raw->inputs);
        }
        for (const auto registration : registered_commands) commands_.unregister(registration);
        for (const auto registration : registered_inputs) input_.unregister(registration);
        if (raw->stdout_read) { CloseHandle(raw->stdout_read); raw->stdout_read = nullptr; }
        if (raw->process) { CloseHandle(raw->process); raw->process = nullptr; }
        {
            std::lock_guard lock(mutex_);
            instances_.erase(loaded_id);
        }
        std::string cleanup_error;
        if (resource_cleanup_) resource_cleanup_(loaded_id, &cleanup_error);
        if (error) *error = cleanup_error.empty() ? message : message + "; " + cleanup_error;
        return false;
    };
    if (!spawn_node(*raw, runner_path_, entry, error)) {
        const std::string message = error && !error->empty() ? *error : "failed to start script plugin";
        return fail_load(message);
    }
    raw->reader_done.store(false, std::memory_order_release);
    raw->reader = std::thread([this, raw] {
        std::string partial;
        char buffer[4096];
        DWORD read = 0;
        try {
        while (ReadFile(raw->stdout_read, buffer, sizeof(buffer), &read, nullptr) && read != 0) {
            partial.append(buffer, read);
            if (partial.size() > 8 * 1024 * 1024) throw std::runtime_error("script IPC message exceeds 8 MiB");
            size_t newline = 0;
            while ((newline = partial.find('\n')) != std::string::npos) {
                const std::string line = partial.substr(0, newline);
                partial.erase(0, newline + 1);
                if (!handle_message(*raw, line)) throw std::runtime_error("invalid script IPC message");
            }
        }
        } catch (const std::exception& exception) {
            std::lock_guard lock(raw->mutex);
            raw->startup_error = "script protocol failure: " + std::string(exception.what());
        } catch (...) {
            std::lock_guard lock(raw->mutex);
            raw->startup_error = "unknown script protocol failure";
        }
        terminate_tree(*raw, 1);
        {
        std::lock_guard lock(raw->mutex);
        raw->stopped = true;
        if (raw->startup_error.empty()) raw->startup_error = "script process disconnected";
        raw->response_cv.notify_all();
        }
        raw->callback_gate->close_and_wait([] {});
        // Quarantine failed runtime registrations. Keep the instance only for
        // diagnostics and explicit cleanup/restart; no dangling handlers remain.
        std::lock_guard lock(raw->mutex);
        for (const auto registration : raw->commands) commands_.unregister(registration);
        for (const auto registration : raw->inputs) input_.unregister(registration);
        raw->commands.clear(); raw->inputs.clear();
        raw->reader_done.store(true, std::memory_order_release);
        raw->response_cv.notify_all();
    });
    {
        std::unique_lock lock(raw->mutex);
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(10);
        while (!raw->ready && !raw->stopped && raw->startup_error.empty() &&
               !shutting_down_.load(std::memory_order_acquire) && std::chrono::steady_clock::now() < deadline) {
            raw->response_cv.wait_for(lock, std::chrono::milliseconds(5));
            lock.unlock();
            pump_while_waiting();
            lock.lock();
        }
        if (!raw->ready || raw->stopped || !raw->startup_error.empty()) {
            const std::string startup_error = raw->startup_error.empty() ? "script plugin did not become ready" : raw->startup_error;
            lock.unlock();
            return fail_load(startup_error);
        }
        raw->loading = false;
    }
#else
    (void)entry;
    { std::lock_guard lock(mutex_); instances_.erase(loaded_id); }
    if (error) *error = "script plugins are currently implemented on Windows only";
    return false;
#endif
    events_.publish("plugin.script.loaded", json{{"id", loaded_id}, {"version", version}}.dump());
    return true;
}

bool ScriptPluginManager::stop(const std::string& id, std::string* error) {
    std::unique_ptr<Instance> instance;
    {
        std::lock_guard lock(mutex_);
        const auto found = instances_.find(id);
        if (found == instances_.end()) {
            if (error) *error = "script plugin not loaded: " + id;
            return false;
        }
        {
            std::lock_guard instance_lock(found->second->mutex);
            if (found->second->loading) {
                if (error) *error = "script plugin is still loading: " + id;
                return false;
            }
        }
        if (found->second->callback_gate->is_current()) {
            if (error) *error = "script plugin cannot stop itself from an active callback";
            return false;
        }
        instance = std::move(found->second);
        instances_.erase(found);
    }
    {
        std::lock_guard lock(instance->mutex);
        instance->stopped = true;
        instance->response_cv.notify_all();
    }
    instance->callback_gate->close_and_wait([this] { pump_while_waiting(); });
    std::vector<CommandRegistry::RegistrationId> commands;
    std::vector<InputRouter::RegistrationId> inputs;
    {
        std::lock_guard lock(instance->mutex);
        commands = std::move(instance->commands);
        inputs = std::move(instance->inputs);
    }
    for (const auto registration : commands) commands_.unregister(registration);
    for (const auto registration : inputs) input_.unregister(registration);
#if defined(_WIN32)
    close_input(*instance);
    if (instance->process) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(1);
        while (WaitForSingleObject(instance->process, 0) == WAIT_TIMEOUT && std::chrono::steady_clock::now() < deadline) {
            pump_while_waiting();
            std::this_thread::sleep_for(std::chrono::milliseconds(2));
        }
        if (WaitForSingleObject(instance->process, 0) == WAIT_TIMEOUT) TerminateProcess(instance->process, 0);
    }
    terminate_tree(*instance, 0);
    join_reader(*instance);
    if (instance->job) { CloseHandle(instance->job); instance->job = nullptr; }
    if (instance->stdout_read) CloseHandle(instance->stdout_read);
    if (instance->process) CloseHandle(instance->process);
#endif
    const bool cleaned = !resource_cleanup_ || resource_cleanup_(id, error);
    events_.publish("plugin.script.stopped", json{{"id", id}}.dump());
    return cleaned;
}

std::filesystem::path ScriptPluginManager::package_root(const std::string& id) const {
    std::lock_guard lock(mutex_);
    const auto found = instances_.find(id);
    return found == instances_.end() ? std::filesystem::path{} : found->second->package_root;
}

std::vector<std::string> ScriptPluginManager::list() const {
    std::lock_guard lock(mutex_);
    std::vector<std::string> result;
    result.reserve(instances_.size());
    for (const auto& [id, instance] : instances_) { (void)instance; result.push_back(id); }
    return result;
}

PluginPolicy ScriptPluginManager::policy(const std::string& id) const {
    std::lock_guard lock(mutex_);
    const auto found = instances_.find(id);
    return found == instances_.end() ? PluginPolicy{} : found->second->policy;
}

std::string ScriptPluginManager::failure(const std::string& id) const {
    std::lock_guard lock(mutex_);
    const auto found = instances_.find(id);
    if (found == instances_.end()) return {};
    std::lock_guard instance_lock(found->second->mutex);
    return found->second->stopped ? found->second->startup_error : std::string{};
}

bool ScriptPluginManager::running(const std::string& id) const {
    std::lock_guard lock(mutex_);
    const auto found = instances_.find(id);
    if (found == instances_.end()) return false;
    std::lock_guard instance_lock(found->second->mutex);
    return found->second->ready && !found->second->loading && !found->second->stopped;
}

bool ScriptPluginManager::handle_message(Instance& instance, const std::string& line) {
    json message;
    try { message = json::parse(line); } catch (...) { return false; }
    if (!message.is_object() || !message.contains("type") || !message.at("type").is_string()) return false;
    const std::string type = message.value("type", "");
    if (type == "fatal") throw std::runtime_error(message.value("error", "script plugin failed"));
    if (type == "call" || type == "response") {
        if (!message.contains("id") || !message.at("id").is_number_unsigned() || message.at("id") == 0) return false;
    }
    if (type == "call" && (!message.contains("name") || !message.at("name").is_string())) return false;
    if (type == "response" && (!message.contains("ok") || !message.at("ok").is_boolean())) return false;
    if (type == "ready" || type == "fatal") {
        std::lock_guard lock(instance.mutex);
        instance.ready = type == "ready";
        if (type == "fatal") instance.startup_error = message.value("error", "script plugin startup failed");
        instance.response_cv.notify_all();
        return true;
    }
    if (type == "response") {
        std::lock_guard lock(instance.mutex);
        const auto found = instance.pending.find(message.value("id", uint64_t{0}));
        if (found == instance.pending.end()) return true; // Late response after a timeout.
        found->second.done = true;
        found->second.ok = message.value("ok", false);
        found->second.result = message.value("result", json::object());
        found->second.error = message.value("error", "script plugin request failed");
        instance.response_cv.notify_all();
        return true;
    }
    if (type == "call") {
        const uint64_t id = message.value("id", uint64_t{0});
        CommandAllowlist allowed;
        {
            std::lock_guard lock(instance.mutex);
            if (instance.stopped) return true;
            allowed = instance.activation_scope;
            if (message.contains("context") && !message.at("context").is_null()) {
                const auto found = instance.call_scopes.find(message.at("context").get<uint64_t>());
                if (found == instance.call_scopes.end()) throw std::runtime_error("unknown script caller scope");
                allowed = found->second;
            }
        }
        const auto task = [this, target = &instance, gate = instance.callback_gate, allowed, id,
                           name = message.at("name").get<std::string>(), arguments = message.value("arguments", json::object()).dump()] {
            // Acquire before dereferencing target. A queued task may outlive
            // its instance, but stop closes the shared gate before deletion.
            CallbackLease lease(gate);
            if (!lease) return;
            CommandScope scope(allowed);
            CommandResult response;
            try { response = host_call_(target->id, name, arguments); }
            catch (const std::exception& error) { response = {OVL_INTERNAL_ERROR, {}, error.what()}; }
            catch (...) { response = {OVL_INTERNAL_ERROR, {}, "script host call failed"}; }
            write_line(*target, json{{"type", "hostResponse"}, {"id", id}, {"ok", response.code == OVL_OK},
                {"result", response.json.empty() ? json::object() : json::parse(response.json, nullptr, false)}, {"error", response.error}});
        };
        if (!host_dispatch_ || !host_dispatch_(task))
            write_line(instance, json{{"type", "hostResponse"}, {"id", id}, {"ok", false}, {"error", "host dispatch queue unavailable or full"}});
        return true;
    }
    if (type == "registerCommand") {
        if (!instance.callback_gate->is_accepting()) return false;
        const std::string token = message.value("token", "");
        const std::string name = message.value("name", "");
        std::lock_guard registration_lock(instance.mutex);
        if (!instance.callback_gate->is_accepting()) return false;
        std::string registration_error;
        const auto registration = commands_.register_command({name, message.value("summary", ""),
            message.value("flags", 0u) & OVL_COMMAND_ARGUMENT_BOOL, instance.id, message.value("category", ""), {}, {},
            message.value("inputSchema", json{}).is_null() ? std::string{} : message.value("inputSchema", json{}).dump(),
            message.value("outputSchema", json{}).is_null() ? std::string{} : message.value("outputSchema", json{}).dump(),
            message.value("userAction", true), message.value("toolVisible", true), message.value("inputMethod", instance.policy.input_method)},
            [&instance, token, gate = instance.callback_gate](const std::string& arguments) {
                CallbackLease lease(gate);
                if (!lease) return CommandResult{OVL_BUSY, {}, "script plugin is stopping"};
                return invoke(instance, "invokeCommand", json{{"token", token}, {"arguments", json::parse(arguments, nullptr, false)}});
            }, std::hash<std::string>{}(instance.id), &registration_error);
        if (registration) instance.commands.push_back(registration);
        write_line(instance, json{{"type", "registrationResponse"}, {"token", token},
            {"ok", registration != 0}, {"error", registration_error}});
        return true;
    }
    if (type == "registerInput" || type == "registerHotkey") {
        if (type == "registerHotkey" ||
            (message.value("eventMask", 0u) & input_kind_mask(RoutedInputKind::Keyboard))) return false;
        if (!instance.callback_gate->is_accepting()) return false;
        const std::string token = message.value("token", "");
        const int priority = message.value("priority", 0);
        const bool consume = message.value("consume", false);
        auto handler = [&instance, token, gate = instance.callback_gate](const RoutedInputEvent& event) {
            CallbackLease lease(gate);
            if (!lease) return false;
            const CommandResult response = invoke(instance, "input", json{{"token", token}, {"event", json::parse(input_json(event))}});
            if (response.code != OVL_OK) return false;
            const json result = json::parse(response.json, nullptr, false);
            return !result.is_discarded() && result.value("handled", false);
        };
        std::lock_guard registration_lock(instance.mutex);
        if (!instance.callback_gate->is_accepting()) return false;
        InputRouter::RegistrationId registration = 0;
        registration = input_.subscribe(message.value("eventMask", 0u), priority, consume, std::move(handler));
        if (registration) instance.inputs.push_back(registration);
        write_line(instance, json{{"type", "registrationResponse"}, {"token", token},
            {"ok", registration != 0}, {"error", registration ? "" : "input registration rejected"}});
        return true;
    }
    return false;
}

} // namespace overlay
