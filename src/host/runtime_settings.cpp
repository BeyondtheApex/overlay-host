#include <overlay/runtime_settings.h>
#include <overlay/json_file.h>

#include <nlohmann/json.hpp>

#include <stdexcept>

#include <algorithm>
#include <cmath>

namespace overlay {

using nlohmann::json;

namespace {
constexpr uint32_t kMinimumFrameRate = 1;
constexpr uint32_t kMaximumFrameRate = 240;
}

void RuntimeSettings::set_path(std::filesystem::path path) {
    std::lock_guard lock(mutex_);
    path_ = std::move(path);
    settings_ = {};
    load_failed_ = false;
}

bool RuntimeSettings::load(std::string* error) {
    std::lock_guard lock(mutex_);
    try {
        json value;
        if (!read_json_file(path_, value, error)) { load_failed_ = true; return false; }
        if (value.is_null()) { settings_ = {}; load_failed_ = false; return true; }
        const int version = value.at("version").get<int>();
        if (version != 1 && version != 2) throw std::runtime_error("unsupported settings schema version");
        if (value.contains("maxFrameRate") && (!value.at("maxFrameRate").is_number_unsigned() ||
            value.at("maxFrameRate").get<uint64_t>() > kMaximumFrameRate))
            throw std::runtime_error("invalid maxFrameRate");
        const uint32_t frame_rate = value.value("maxFrameRate", settings_.max_frame_rate);
        if (value.contains("globalOpacity") && !value.at("globalOpacity").is_number())
            throw std::runtime_error("globalOpacity must be a number");
        const float global_opacity = value.value("globalOpacity", 1.0f);
        if (!std::isfinite(global_opacity) || global_opacity < 0.0f || global_opacity > 1.0f)
            throw std::runtime_error("globalOpacity must be between 0 and 1");
        const bool exclude_from_capture = value.value("excludeFromCapture", settings_.exclude_from_capture);
        const bool shared_input = value.value("sharedInput", false);
        // Preserve saved combined settings from before mouse/keyboard were split.
        const bool shared_mouse_input = value.value("sharedMouseInput", shared_input);
        OutputClip desktop_view_bounds;
        if (value.contains("desktopViewBounds")) {
            const auto& bounds = value.at("desktopViewBounds");
            if (!bounds.is_array() || bounds.size() != 4 ||
                !std::all_of(bounds.begin(), bounds.end(), [](const auto& v) { return v.is_number(); }))
                throw std::runtime_error("desktopViewBounds requires four numbers");
            desktop_view_bounds.bounds = bounds.get<std::array<float, 4>>();
        }
        if (!desktop_view_bounds.valid()) throw std::runtime_error("invalid desktopViewBounds");
        const std::string search_url = value.value("searchUrl", settings_.search_url);
        if (!valid_search_url(search_url)) throw std::runtime_error("invalid searchUrl");
        const uint32_t idle_minutes = value.value("tabIdleMinutes", settings_.tab_idle_minutes);
        const uint32_t archive_days = value.value("tabArchiveDays", settings_.tab_archive_days);
        const uint32_t plugin_idle_minutes = value.value("pluginIdleMinutes", settings_.plugin_idle_minutes);
        const uint32_t clipboard_retention_days = value.value("clipboardRetentionDays", settings_.clipboard_retention_days);
        if (idle_minutes < 1 || idle_minutes > 10080 || archive_days < 1 || archive_days > 3650 ||
            plugin_idle_minutes < 1 || plugin_idle_minutes > 10080 ||
            clipboard_retention_days < 1 || clipboard_retention_days > 3650)
            throw std::runtime_error("invalid tab lifecycle timeout");
        const std::string download_directory = value.value("downloadDirectory", settings_.download_directory);
        if (!download_directory.empty() && !std::filesystem::u8path(download_directory).is_absolute())
            throw std::runtime_error("downloadDirectory must be an absolute path");
        if (frame_rate < kMinimumFrameRate || frame_rate > kMaximumFrameRate) {
            if (error) *error = "settings maxFrameRate must be between 1 and 240";
            load_failed_ = true;
            return false;
        }
        settings_.max_frame_rate = frame_rate;
        settings_.global_opacity = global_opacity;
        settings_.exclude_from_capture = exclude_from_capture;
        settings_.shared_input = shared_input;
        settings_.shared_mouse_input = shared_mouse_input;
        settings_.desktop_view_bounds = desktop_view_bounds;
        settings_.search_url = search_url;
        settings_.tab_idle_minutes = idle_minutes;
        settings_.tab_archive_days = archive_days;
        settings_.plugin_idle_minutes = plugin_idle_minutes;
        settings_.clipboard_retention_days = clipboard_retention_days;
        settings_.download_directory = download_directory;
        load_failed_ = false;
        return true;
    } catch (const std::exception& exception) {
        load_failed_ = true;
        if (error) *error = "failed to load runtime settings: " + std::string(exception.what());
        return false;
    }
}

RuntimeSettings::Snapshot RuntimeSettings::snapshot() const {
    std::lock_guard lock(mutex_);
    return settings_;
}

bool RuntimeSettings::update_max_frame_rate(uint32_t max_frame_rate, std::string* error) {
    if (max_frame_rate < kMinimumFrameRate || max_frame_rate > kMaximumFrameRate) {
        if (error) *error = "maxFrameRate must be between 1 and 240";
        return false;
    }
    std::lock_guard lock(mutex_);
    if (settings_.max_frame_rate == max_frame_rate) return true;
    const Snapshot previous = settings_;
    settings_.max_frame_rate = max_frame_rate;
    if (save_locked(error)) return true;
    settings_ = previous;
    return false;
}

bool RuntimeSettings::update_exclude_from_capture(bool enabled, std::string* error) {
    std::lock_guard lock(mutex_);
    if (settings_.exclude_from_capture == enabled) return true;
    const Snapshot previous = settings_;
    settings_.exclude_from_capture = enabled;
    if (save_locked(error)) return true;
    settings_ = previous;
    return false;
}

bool RuntimeSettings::update(Snapshot settings, std::string* error) {
    if (!std::isfinite(settings.global_opacity) || settings.global_opacity < 0.0f || settings.global_opacity > 1.0f) {
        if (error) *error = "globalOpacity must be between 0 and 1";
        return false;
    }
    if (!settings.desktop_view_bounds.valid()) {
        if (error) *error = "desktopViewBounds must be ordered left/top/right/bottom values between 0 and 1";
        return false;
    }
    if (settings.max_frame_rate < kMinimumFrameRate || settings.max_frame_rate > kMaximumFrameRate) {
        if (error) *error = "maxFrameRate must be between 1 and 240";
        return false;
    }
    std::lock_guard lock(mutex_);
    if (settings_.max_frame_rate == settings.max_frame_rate &&
        settings_.global_opacity == settings.global_opacity &&
        settings_.exclude_from_capture == settings.exclude_from_capture &&
        settings_.shared_input == settings.shared_input &&
        settings_.shared_mouse_input == settings.shared_mouse_input &&
        settings_.desktop_view_bounds == settings.desktop_view_bounds &&
        settings_.search_url == settings.search_url &&
        settings_.tab_idle_minutes == settings.tab_idle_minutes &&
        settings_.tab_archive_days == settings.tab_archive_days &&
        settings_.plugin_idle_minutes == settings.plugin_idle_minutes &&
        settings_.clipboard_retention_days == settings.clipboard_retention_days &&
        settings_.download_directory == settings.download_directory) return true;
    if (!settings.download_directory.empty() && !std::filesystem::u8path(settings.download_directory).is_absolute()) {
        if (error) *error = "downloadDirectory must be an absolute path";
        return false;
    }
    if (!valid_search_url(settings.search_url)) {
        if (error) *error = "searchUrl must contain {query} and use http or https";
        return false;
    }
    if (settings.tab_idle_minutes < 1 || settings.tab_idle_minutes > 10080 ||
        settings.tab_archive_days < 1 || settings.tab_archive_days > 3650) {
        if (error) *error = "tab idle timeout must be 1-10080 minutes and archive timeout 1-3650 days";
        return false;
    }
    if (settings.plugin_idle_minutes < 1 || settings.plugin_idle_minutes > 10080) {
        if (error) *error = "plugin idle timeout must be between 1 and 10080 minutes";
        return false;
    }
    if (settings.clipboard_retention_days < 1 || settings.clipboard_retention_days > 3650) {
        if (error) *error = "clipboard retention must be between 1 and 3650 days";
        return false;
    }
    const Snapshot previous = settings_;
    settings_ = settings;
    if (save_locked(error)) return true;
    settings_ = previous;
    return false;
}

bool RuntimeSettings::save_locked(std::string* error) const {
    if (load_failed_) {
        if (error) *error = "settings are invalid; repair the file before writing (previous version: .bak)";
        return false;
    }
    if (path_.empty()) {
        if (error) *error = "runtime settings path is not configured";
        return false;
    }
    return write_json_file(path_, json{{"version", 2}, {"maxFrameRate", settings_.max_frame_rate},
        {"globalOpacity", settings_.global_opacity},
        {"sharedInput", settings_.shared_input},
        {"sharedMouseInput", settings_.shared_mouse_input},
        {"excludeFromCapture", settings_.exclude_from_capture}, {"searchUrl", settings_.search_url},
        {"desktopViewBounds", settings_.desktop_view_bounds.bounds},
        {"tabIdleMinutes", settings_.tab_idle_minutes}, {"tabArchiveDays", settings_.tab_archive_days},
        {"pluginIdleMinutes", settings_.plugin_idle_minutes},
        {"clipboardRetentionDays", settings_.clipboard_retention_days},
        {"downloadDirectory", settings_.download_directory}}, error);
}

bool RuntimeSettings::valid_search_url(const std::string& value) {
    const bool scheme = value.starts_with("https://") || value.starts_with("http://");
    return scheme && value.find("{query}") != std::string::npos && value.size() <= 2048;
}

} // namespace overlay
