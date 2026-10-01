#pragma once

#include <cstdint>
#include <atomic>
#include <mutex>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace overlay {

class ServiceManager final {
public:
    struct Status { uint64_t id{}; std::string name; bool running{}; bool ready{}; bool restartable{}; uint32_t exit_code{}; std::string log; };
    ServiceManager() = default;
    ~ServiceManager();
    uint64_t start(std::string name, std::string command_line, std::string working_directory,
                   std::string ready_marker = {}, uint32_t ready_timeout_ms = 5000, std::string* error = nullptr);
    uint64_t restart(uint64_t id, std::string* error);
    bool stop(uint64_t id, std::string* error);
    std::optional<Status> query(uint64_t id) const;
    std::vector<Status> list();

private:
    struct Entry;
    mutable std::mutex mutex_;
    uint64_t next_id_{1};
    std::unordered_map<uint64_t, std::shared_ptr<Entry>> entries_;
};

} // namespace overlay
