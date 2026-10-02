#pragma once

#include <overlay/command_registry.h>

#include <atomic>
#include <chrono>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <unordered_map>
#include <vector>

namespace overlay {

class OperationManager final {
public:
    enum class State : uint32_t { Pending, Running, Succeeded, Failed, Canceled };
    struct Snapshot { uint64_t id{}; std::string name; State state{}; CommandResult result; std::string progress; };
    using Work = std::function<CommandResult(std::stop_token)>;
    using Progress = std::function<void(std::string)>;
    using ProgressWork = std::function<CommandResult(std::stop_token, Progress)>;

    OperationManager() = default;
    ~OperationManager();
    uint64_t schedule(std::string name, std::chrono::milliseconds delay, Work work);
    uint64_t schedule_progress(std::string name, std::chrono::milliseconds delay, ProgressWork work);
    bool cancel(uint64_t id);
    std::optional<Snapshot> query(uint64_t id) const;
    std::vector<Snapshot> list() const;

private:
    struct Entry;
    mutable std::mutex mutex_;
    uint64_t next_id_{1};
    std::unordered_map<uint64_t, std::shared_ptr<Entry>> entries_;
};

const char* operation_state_name(OperationManager::State state);

} // namespace overlay
