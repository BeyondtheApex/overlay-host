#pragma once
#include <memory>
#include <string>
#include <unordered_set>

namespace overlay {
// Null means a local unrestricted call; an empty set deliberately grants no
// commands. Capture this value before crossing a thread or process boundary.
using CommandAllowlist = std::shared_ptr<const std::unordered_set<std::string>>;
class CommandScope final {
public:
    explicit CommandScope(CommandAllowlist value) : previous_(current_) { current_ = std::move(value); }
    ~CommandScope() { current_ = std::move(previous_); }
    static CommandAllowlist current() { return current_; }
private:
    CommandAllowlist previous_;
    inline static thread_local CommandAllowlist current_;
};
}
