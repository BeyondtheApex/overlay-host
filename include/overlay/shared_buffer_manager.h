#pragma once

#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

namespace overlay {

class SharedBufferManager final {
public:
    struct Info {
        uint64_t id{};
        std::string owner;
        std::string mime_type;
        uint64_t size{};
        uint64_t generation{};
    };

    explicit SharedBufferManager(uint64_t capacity = 64ull * 1024ull * 1024ull);
    std::optional<Info> create(std::string owner, std::string mime_type, std::vector<uint8_t> data,
                               std::string* error = nullptr);
    std::optional<std::vector<uint8_t>> read(uint64_t id, uint64_t offset, uint64_t length,
                                             std::string* error = nullptr) const;
    std::optional<Info> query(uint64_t id) const;
    std::optional<Info> append(uint64_t id, uint64_t expected_size, const std::vector<uint8_t>& data,
                               std::string* error = nullptr);
    std::vector<Info> list(const std::string& owner = {}) const;
    bool release(uint64_t id, std::string* error = nullptr);
    uint64_t bytes_used() const;
    uint64_t capacity() const { return capacity_; }

private:
    struct Entry { Info info; std::vector<uint8_t> data; };
    const uint64_t capacity_;
    mutable std::mutex mutex_;
    uint64_t next_id_{1};
    uint64_t bytes_used_{};
    std::unordered_map<uint64_t, Entry> entries_;
};

} // namespace overlay
