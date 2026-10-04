#pragma once

#include <overlay/sqlite_store.h>
#include <nlohmann/json.hpp>
#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>

namespace overlay {
class CommandRegistry;
class SharedBufferManager;

// One record contains every clipboard format captured from a single copy.
class ClipboardHistory final {
public:
    void set_path(std::filesystem::path path);
    bool load(std::string* error = nullptr);
    void set_owner(void* window);
    void set_buffers(SharedBufferManager* buffers) { buffers_ = buffers; }
    void register_commands(CommandRegistry& commands);
    void changed();
    bool tick(uint32_t retention_days);
    nlohmann::json list(uint32_t limit = 100) const;
    nlohmann::json get(int64_t id) const;
    nlohmann::json read_content(int64_t id, uint32_t max_image_dimension = 2048) const;
    bool restore(int64_t id, std::string* error = nullptr);
    bool remove(int64_t id, std::string* error = nullptr);
    bool clear(std::string* error = nullptr);
    bool put_format(int64_t id, uint32_t format, const std::string& name,
                    const std::string& kind, const std::string& base64, std::string* error = nullptr);
    bool remove_format(int64_t id, uint32_t format, std::string* error = nullptr);
    bool prune(uint32_t retention_days, std::string* error = nullptr);
    static std::string encode(const void* data, size_t size);
    static bool decode(const std::string& text, std::string& bytes);
private:
    mutable std::mutex mutex_;
    std::filesystem::path path_;
    mutable SqliteStore db_;
    void* owner_{};
    SharedBufferManager* buffers_{};
    uint32_t pending_sequence_{};
    uint32_t own_sequence_{};
    int64_t last_restored_id_{};
    int64_t next_retry_ms_{};
    int64_t next_prune_ms_{};
    bool capture(std::string* error);
};

}
