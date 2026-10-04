#include <overlay/operation_manager.h>

#include <thread>

namespace overlay {

struct OperationManager::Entry {
    uint64_t id{};
    std::string name;
    std::atomic<State> state{State::Pending};
    mutable std::mutex result_mutex;
    CommandResult result;
    std::string progress;
    std::jthread worker;
};

const char* operation_state_name(OperationManager::State state) {
    switch (state) {
    case OperationManager::State::Pending: return "pending";
    case OperationManager::State::Running: return "running";
    case OperationManager::State::Succeeded: return "succeeded";
    case OperationManager::State::Failed: return "failed";
    case OperationManager::State::Canceled: return "canceled";
    }
    return "unknown";
}

OperationManager::~OperationManager() {
    std::vector<std::shared_ptr<Entry>> entries;
    { std::lock_guard lock(mutex_); for (const auto& [id, entry] : entries_) { (void)id; entries.push_back(entry); } }
    for (const auto& entry : entries) entry->worker.request_stop();
    // Join from the manager's thread while these strong references keep each
    // Entry alive. This prevents a worker from becoming the last owner and
    // attempting to join its own jthread during destruction.
    for (const auto& entry : entries) if (entry->worker.joinable()) entry->worker.join();
    { std::lock_guard lock(mutex_); entries_.clear(); }
}

uint64_t OperationManager::schedule(std::string name, std::chrono::milliseconds delay, Work work) {
    if (!work) return 0;
    return schedule_progress(std::move(name), delay,
        [work = std::move(work)](std::stop_token stop, Progress) { return work(stop); });
}

uint64_t OperationManager::schedule_progress(std::string name, std::chrono::milliseconds delay, ProgressWork work) {
    if (!work || delay.count() < 0) return 0;
    auto entry = std::make_shared<Entry>();
    std::vector<std::shared_ptr<Entry>> retired;
    {
        std::lock_guard lock(mutex_);
        constexpr size_t kEntryLimit = 1024;
        if (entries_.size() >= kEntryLimit) {
            for (auto it = entries_.begin(); it != entries_.end() && entries_.size() >= kEntryLimit; ) {
                const auto state = it->second->state.load(std::memory_order_acquire);
                if (state == State::Succeeded || state == State::Failed || state == State::Canceled) {
                    retired.push_back(std::move(it->second));
                    it = entries_.erase(it);
                } else ++it;
            }
        }
        if (entries_.size() >= kEntryLimit) return 0;
        entry->id = next_id_++; entry->name = std::move(name); entries_.emplace(entry->id, entry);
    }
    for (const auto& old : retired) if (old->worker.joinable()) old->worker.join();
    entry->worker = std::jthread([entry, delay, work = std::move(work), allowed = CommandScope::current()](std::stop_token stop) {
        CommandScope scope(allowed);
        const auto until = std::chrono::steady_clock::now() + delay;
        while (!stop.stop_requested() && std::chrono::steady_clock::now() < until) std::this_thread::sleep_for(std::chrono::milliseconds(5));
        if (stop.stop_requested()) { entry->state = State::Canceled; return; }
        entry->state = State::Running;
        CommandResult result;
        try { result = work(stop, [entry](std::string value) {
            std::lock_guard lock(entry->result_mutex);
            entry->progress = std::move(value);
        }); } catch (const std::exception& error) { result = {OVL_INTERNAL_ERROR, {}, error.what()}; }
        catch (...) { result = {OVL_INTERNAL_ERROR, {}, "operation threw an unknown exception"}; }
        std::lock_guard result_lock(entry->result_mutex);
        entry->result = std::move(result);
        entry->state = stop.stop_requested() ? State::Canceled : (entry->result.code == OVL_OK ? State::Succeeded : State::Failed);
    });
    return entry->id;
}

bool OperationManager::cancel(uint64_t id) {
    std::shared_ptr<Entry> entry;
    { std::lock_guard lock(mutex_); const auto found = entries_.find(id); if (found == entries_.end()) return false; entry = found->second; }
    entry->worker.request_stop();
    return true;
}

std::optional<OperationManager::Snapshot> OperationManager::query(uint64_t id) const {
    std::shared_ptr<Entry> entry;
    { std::lock_guard lock(mutex_); const auto found = entries_.find(id); if (found == entries_.end()) return std::nullopt; entry = found->second; }
    std::lock_guard result_lock(entry->result_mutex);
    return Snapshot{entry->id, entry->name, entry->state.load(), entry->result, entry->progress};
}

std::vector<OperationManager::Snapshot> OperationManager::list() const {
    std::vector<uint64_t> ids;
    { std::lock_guard lock(mutex_); for (const auto& [id, entry] : entries_) { (void)entry; ids.push_back(id); } }
    std::vector<Snapshot> result;
    for (uint64_t id : ids) if (auto snapshot = query(id)) result.push_back(std::move(*snapshot));
    return result;
}

} // namespace overlay
