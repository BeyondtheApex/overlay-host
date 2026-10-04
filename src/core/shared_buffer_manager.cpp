#include <overlay/shared_buffer_manager.h>

#include <algorithm>

namespace overlay {

SharedBufferManager::SharedBufferManager(uint64_t capacity) : capacity_(capacity) {}

std::optional<SharedBufferManager::Info> SharedBufferManager::create(
    std::string owner, std::string mime_type, std::vector<uint8_t> data, std::string* error) {
    if (owner.empty() || data.empty()) {
        if (error) *error = "buffer owner and data are required";
        return std::nullopt;
    }
    std::lock_guard lock(mutex_);
    if (data.size() > capacity_ - bytes_used_) {
        if (error) *error = "shared buffer capacity exceeded";
        return std::nullopt;
    }
    Info info{next_id_++, std::move(owner), std::move(mime_type), data.size(), 1};
    bytes_used_ += data.size();
    entries_.emplace(info.id, Entry{info, std::move(data)});
    return info;
}

std::optional<std::vector<uint8_t>> SharedBufferManager::read(
    uint64_t id, uint64_t offset, uint64_t length, std::string* error) const {
    std::lock_guard lock(mutex_);
    const auto found = entries_.find(id);
    if (found == entries_.end()) {
        if (error) *error = "shared buffer not found";
        return std::nullopt;
    }
    const auto& data = found->second.data;
    if (offset > data.size() || length > data.size() - offset) {
        if (error) *error = "shared buffer read range is invalid";
        return std::nullopt;
    }
    return std::vector<uint8_t>(data.begin() + static_cast<size_t>(offset),
                                data.begin() + static_cast<size_t>(offset + length));
}

std::optional<SharedBufferManager::Info> SharedBufferManager::query(uint64_t id) const {
    std::lock_guard lock(mutex_);
    const auto found = entries_.find(id);
    return found == entries_.end() ? std::nullopt : std::optional<Info>(found->second.info);
}

std::optional<SharedBufferManager::Info> SharedBufferManager::append(
    uint64_t id, uint64_t expected_size, const std::vector<uint8_t>& data, std::string* error) {
    std::lock_guard lock(mutex_);
    const auto found=entries_.find(id);
    if(found==entries_.end()) { if(error)*error="shared buffer not found";return std::nullopt; }
    auto& entry=found->second;
    if(entry.data.size()!=expected_size) { if(error)*error="buffer size changed; query before retrying";return std::nullopt; }
    if(data.empty() || data.size()>262144 || data.size()>capacity_-bytes_used_) {
        if(error)*error="buffer append requires 1..262144 bytes within available capacity";return std::nullopt;
    }
    entry.data.insert(entry.data.end(),data.begin(),data.end());bytes_used_+=data.size();
    entry.info.size=entry.data.size();++entry.info.generation;return entry.info;
}

std::vector<SharedBufferManager::Info> SharedBufferManager::list(const std::string& owner) const {
    std::lock_guard lock(mutex_);
    std::vector<Info> result;
    for (const auto& [id, entry] : entries_) {
        (void)id;
        if (owner.empty() || entry.info.owner == owner) result.push_back(entry.info);
    }
    std::sort(result.begin(), result.end(), [](const Info& left, const Info& right) { return left.id < right.id; });
    return result;
}

bool SharedBufferManager::release(uint64_t id, std::string* error) {
    std::lock_guard lock(mutex_);
    const auto found = entries_.find(id);
    if (found == entries_.end()) {
        if (error) *error = "shared buffer not found";
        return false;
    }
    bytes_used_ -= found->second.data.size();
    entries_.erase(found);
    return true;
}

uint64_t SharedBufferManager::bytes_used() const {
    std::lock_guard lock(mutex_);
    return bytes_used_;
}

} // namespace overlay
