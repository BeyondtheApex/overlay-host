#pragma once

#include <overlay/control_plane.h>

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace overlay {

class ControlServer final {
public:
    explicit ControlServer(ControlPlane& control_plane);
    ~ControlServer();

    ControlServer(const ControlServer&) = delete;
    ControlServer& operator=(const ControlServer&) = delete;

    bool start(uint16_t port, std::string* error);
    void stop();
    uint16_t port() const { return port_; }

private:
    void run();
    void serve_client(uintptr_t client);
    std::string execute_request(const std::string& request_id, const std::string& fingerprint,
                                const std::string& command, const std::string& arguments);

    ControlPlane& control_plane_;
    std::atomic<bool> stopping_{false};
    std::thread thread_;
    std::atomic<uintptr_t> listener_{0};
    uint16_t port_{0};
    std::mutex clients_mutex_;
    std::unordered_set<uintptr_t> clients_;
    std::condition_variable clients_idle_;
    size_t active_clients_{};
    struct IdempotencyEntry {
        std::string fingerprint;
        std::string response;
        bool done{};
        std::condition_variable changed;
    };
    std::mutex idempotency_mutex_;
    std::unordered_map<std::string, std::shared_ptr<IdempotencyEntry>> idempotent_results_;
    std::deque<std::string> idempotent_order_;
    size_t in_flight_requests_{};
};

}
