#include <overlay/event_bus.h>

#include <utility>

namespace overlay {

EventBus::SubscriptionId EventBus::subscribe(Subscriber subscriber, size_t capacity) {
    if (!subscriber || capacity == 0) {
        return 0;
    }
    auto subscription = std::make_shared<Subscription>();
    subscription->subscriber = std::move(subscriber);
    subscription->capacity = capacity;
    SubscriptionId id = 0;
    subscription->worker = std::thread([subscription] {
        for (;;) {
            Event event;
            {
                std::unique_lock lock(subscription->mutex);
                subscription->condition.wait(lock, [&] { return subscription->stopping || !subscription->queue.empty(); });
                if (subscription->queue.empty() && subscription->stopping) break;
                event = std::move(subscription->queue.front());
                subscription->queue.pop_front();
            }
            try { subscription->subscriber(event); } catch (...) {}
        }
    });
    {
        std::lock_guard lock(mutex_);
        id = next_subscription_++;
        subscribers_.emplace(id, std::move(subscription));
    }
    return id;
}

void EventBus::unsubscribe(SubscriptionId subscription) {
    std::shared_ptr<Subscription> removed;
    {
        std::lock_guard lock(mutex_);
        const auto found = subscribers_.find(subscription);
        if (found == subscribers_.end()) return;
        removed = std::move(found->second);
        subscribers_.erase(found);
    }
    stop_subscription(removed);
}

void EventBus::publish(std::string name, std::string payload_json) {
    std::vector<std::shared_ptr<Subscription>> subscribers;
    uint64_t sequence = 0;
    {
        std::lock_guard lock(mutex_);
        sequence = next_sequence_++;
        subscribers.reserve(subscribers_.size());
        for (const auto& [id, subscriber] : subscribers_) {
            (void)id;
            subscribers.push_back(subscriber);
        }
    }
    const Event event{std::move(name), std::move(payload_json), sequence};
    for (const auto& subscriber : subscribers) {
        std::lock_guard lock(subscriber->mutex);
        if (subscriber->stopping) continue;
        if (subscriber->queue.size() >= subscriber->capacity) {
            subscriber->queue.pop_front();
            ++subscriber->dropped;
        }
        subscriber->queue.push_back(event);
        subscriber->condition.notify_one();
    }
}

size_t EventBus::dropped(SubscriptionId subscription) const {
    std::shared_ptr<Subscription> found;
    {
        std::lock_guard lock(mutex_);
        const auto it = subscribers_.find(subscription);
        if (it == subscribers_.end()) return 0;
        found = it->second;
    }
    std::lock_guard lock(found->mutex);
    return found->dropped;
}

void EventBus::stop_subscription(const std::shared_ptr<Subscription>& subscription) {
    if (!subscription) return;
    {
        std::lock_guard lock(subscription->mutex);
        subscription->stopping = true;
    }
    subscription->condition.notify_one();
    if (subscription->worker.joinable()) {
        if (subscription->worker.get_id() == std::this_thread::get_id()) subscription->worker.detach();
        else subscription->worker.join();
    }
}

EventBus::~EventBus() {
    std::vector<std::shared_ptr<Subscription>> subscriptions;
    {
        std::lock_guard lock(mutex_);
        for (auto& [id, subscription] : subscribers_) { (void)id; subscriptions.push_back(std::move(subscription)); }
        subscribers_.clear();
    }
    for (const auto& subscription : subscriptions) stop_subscription(subscription);
}

}
