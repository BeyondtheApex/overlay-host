#include <overlay/service_manager.h>

#include <algorithm>
#include <memory>
#include <thread>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace overlay {

struct ServiceManager::Entry {
    uint64_t id{};
    std::string name;
    mutable std::mutex mutex;
    std::string log;
    std::string ready_marker;
    bool ready{};
    uint32_t exit_code{STILL_ACTIVE};
    std::atomic<bool> finished{false};
#if defined(_WIN32)
    HANDLE process{};
    HANDLE job{};
    HANDLE output{};
    std::thread reader;
#endif
};

ServiceManager::~ServiceManager() {
    std::vector<uint64_t> ids;
    { std::lock_guard lock(mutex_); for (const auto& [id, entry] : entries_) { (void)entry; ids.push_back(id); } }
    for (const auto id : ids) { std::string ignored; stop(id, &ignored); }
}

uint64_t ServiceManager::start(std::string name, std::string command_line, std::string working_directory,
                               std::string ready_marker, uint32_t ready_timeout_ms, std::string* error) {
#if !defined(_WIN32)
    (void)name; (void)command_line; (void)working_directory; (void)ready_marker; (void)ready_timeout_ms;
    if (error) *error = "managed services are currently implemented on Windows only";
    return 0;
#else
    if (name.empty() || command_line.empty()) { if (error) *error = "service name and command line are required"; return 0; }
    auto entry = std::make_shared<Entry>();
    SECURITY_ATTRIBUTES attributes{sizeof(attributes), nullptr, TRUE};
    HANDLE child_output{};
    if (!CreatePipe(&entry->output, &child_output, &attributes, 0) || !SetHandleInformation(entry->output, HANDLE_FLAG_INHERIT, 0)) {
        if (error) *error = "failed to create service output pipe";
        return 0;
    }
    STARTUPINFOW startup{sizeof(startup)};
    startup.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
    startup.wShowWindow = SW_HIDE;
    startup.hStdOutput = child_output;
    startup.hStdError = child_output;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    std::wstring command(command_line.begin(), command_line.end());
    std::wstring cwd(working_directory.begin(), working_directory.end());
    PROCESS_INFORMATION process{};
    const BOOL started = CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE, CREATE_NO_WINDOW,
        nullptr, cwd.empty() ? nullptr : cwd.c_str(), &startup, &process);
    CloseHandle(child_output);
    if (!started) { CloseHandle(entry->output); if (error) *error = "CreateProcess failed: " + std::to_string(GetLastError()); return 0; }
    CloseHandle(process.hThread);
    entry->process = process.hProcess;
    entry->ready_marker = std::move(ready_marker);
    entry->ready = entry->ready_marker.empty();
    entry->job = CreateJobObjectW(nullptr, nullptr);
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
    limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    if (!entry->job || !SetInformationJobObject(entry->job, JobObjectExtendedLimitInformation, &limits, sizeof(limits)) ||
        !AssignProcessToJobObject(entry->job, entry->process)) {
        if (entry->job) CloseHandle(entry->job);
        TerminateProcess(entry->process, 1);
        CloseHandle(entry->process); CloseHandle(entry->output);
        if (error) *error = "failed to assign service process job";
        return 0;
    }
    {
        std::vector<std::shared_ptr<Entry>> retired;
        std::lock_guard lock(mutex_);
        constexpr size_t kServiceHistoryLimit = 256;
        for (auto it = entries_.begin(); entries_.size() >= kServiceHistoryLimit && it != entries_.end();) {
            if (it->second->finished.load(std::memory_order_acquire)) {
                retired.push_back(std::move(it->second));
                it = entries_.erase(it);
            } else ++it;
        }
        entry->id = next_id_++; entry->name = std::move(name); entries_.emplace(entry->id, entry);
    }
    entry->reader = std::thread([entry] {
        char buffer[1024]; DWORD read = 0;
        while (ReadFile(entry->output, buffer, sizeof(buffer), &read, nullptr) && read) {
            std::lock_guard lock(entry->mutex);
            entry->log.append(buffer, read);
            if (entry->log.size() > 65536) entry->log.erase(0, entry->log.size() - 65536);
            if (!entry->ready && !entry->ready_marker.empty() && entry->log.find(entry->ready_marker) != std::string::npos) entry->ready = true;
        }
    });
    if (!entry->ready_marker.empty()) {
        const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(ready_timeout_ms);
        while (std::chrono::steady_clock::now() < deadline) {
            {
                std::lock_guard lock(entry->mutex);
                if (entry->ready) return entry->id;
            }
            if (WaitForSingleObject(entry->process, 0) == WAIT_OBJECT_0) break;
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
        std::string stop_error;
        stop(entry->id, &stop_error);
        if (error) *error = "service readiness marker was not observed";
        return 0;
    }
    return entry->id;
#endif
}

bool ServiceManager::stop(uint64_t id, std::string* error) {
    std::shared_ptr<Entry> entry;
    { std::lock_guard lock(mutex_); const auto found = entries_.find(id); if (found == entries_.end()) { if (error) *error = "service not found"; return false; } entry = found->second; }
#if defined(_WIN32)
    if (entry->job) { CloseHandle(entry->job); entry->job = nullptr; }
    if (entry->process && WaitForSingleObject(entry->process, 1000) == WAIT_TIMEOUT) TerminateProcess(entry->process, 0);
    if (entry->reader.joinable()) entry->reader.join();
    if (entry->process) { GetExitCodeProcess(entry->process, reinterpret_cast<LPDWORD>(&entry->exit_code)); CloseHandle(entry->process); entry->process = nullptr; }
    if (entry->output) { CloseHandle(entry->output); entry->output = nullptr; }
#endif
    entry->finished.store(true, std::memory_order_release);
    return true;
}

std::optional<ServiceManager::Status> ServiceManager::query(uint64_t id) const {
    std::shared_ptr<Entry> entry;
    { std::lock_guard lock(mutex_); const auto found = entries_.find(id); if (found == entries_.end()) return std::nullopt; entry = found->second; }
    Status status{entry->id, entry->name};
#if defined(_WIN32)
    DWORD code = entry->exit_code;
    if (entry->process) GetExitCodeProcess(entry->process, &code);
    status.running = entry->process && code == STILL_ACTIVE;
    status.exit_code = code;
#endif
    std::lock_guard lock(entry->mutex); status.ready = entry->ready; status.log = entry->log;
    return status;
}

std::vector<ServiceManager::Status> ServiceManager::list() const {
    std::vector<uint64_t> ids; { std::lock_guard lock(mutex_); for (const auto& [id, entry] : entries_) { (void)entry; ids.push_back(id); } }
    std::vector<Status> result; for (const auto id : ids) if (auto status = query(id)) result.push_back(std::move(*status)); return result;
}

} // namespace overlay
