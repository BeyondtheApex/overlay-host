#pragma once

#include <cstdint>
#include <functional>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

namespace overlay {

struct Event {
    std::string name;
    std::string payload_json;
    uint64_t sequence{};
};

class EventBus final {
public:
    using SubscriptionId = uint64_t;
    using Subscriber = std::function<void(const Event&)>;

    SubscriptionId subscribe(Subscriber subscriber, size_t capacity = 256);
    void unsubscribe(SubscriptionId subscription);
    void publish(std::string name, std::string payload_json);
    size_t dropped(SubscriptionId subscription) const;
    ~EventBus();

private:
    struct Subscription {
        Subscriber subscriber;
        size_t capacity{};
        mutable std::mutex mutex;
        std::condition_variable condition;
        std::deque<Event> queue;
        size_t dropped{};
        bool stopping{};
        std::thread worker;
    };
    static void stop_subscription(const std::shared_ptr<Subscription>& subscription);
    mutable std::mutex mutex_;
    std::unordered_map<SubscriptionId, std::shared_ptr<Subscription>> subscribers_;
    SubscriptionId next_subscription_{1};
    uint64_t next_sequence_{1};
};

}
