#pragma once

#include <cstdint>
#include <filesystem>
#include <mutex>
#include <string>
#include <overlay/output_clip.h>

namespace overlay {

// Host-owned settings shared by rendering, input and page lifecycle.
// Keep this deliberately small: every exposed value has an immediate runtime effect.
class RuntimeSettings final {
public:
    struct Snapshot {
        uint32_t max_frame_rate{60};
        float global_opacity{1.0f};
        bool exclude_from_capture{false};
        bool shared_input{false}; // Keyboard sharing; retains the existing command/JSON name.
        bool shared_mouse_input{false};
        std::string search_url{"https://www.google.com/search?q={query}"};
        uint32_t tab_idle_minutes{30};
        uint32_t tab_archive_days{30};
        uint32_t plugin_idle_minutes{30};
        uint32_t clipboard_retention_days{7};
        std::string download_directory;
        OutputClip desktop_view_bounds;
    };

    void set_path(std::filesystem::path path);
    bool load(std::string* error);
    Snapshot snapshot() const;
    bool update_max_frame_rate(uint32_t max_frame_rate, std::string* error);
    bool update_exclude_from_capture(bool enabled, std::string* error);
    bool update(Snapshot settings, std::string* error);
    static bool valid_search_url(const std::string& value);

private:
    bool save_locked(std::string* error) const;

    mutable std::mutex mutex_;
    std::filesystem::path path_;
    Snapshot settings_;
    bool load_failed_{};
};

} // namespace overlay
