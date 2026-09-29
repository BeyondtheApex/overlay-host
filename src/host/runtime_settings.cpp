#include <overlay/runtime_settings.h>
#include <overlay/json_file.h>

#include <nlohmann/json.hpp>

#include <stdexcept>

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
        if (value.at("version") != 1) throw std::runtime_error("unsupported settings schema version");
        if (value.contains("maxFrameRate") && (!value.at("maxFrameRate").is_number_unsigned() ||
            value.at("maxFrameRate").get<uint64_t>() > kMaximumFrameRate))
            throw std::runtime_error("invalid maxFrameRate");
        const uint32_t frame_rate = value.value("maxFrameRate", settings_.max_frame_rate);
        const bool exclude_from_capture = value.value("excludeFromCapture", settings_.exclude_from_capture);
        if (frame_rate < kMinimumFrameRate || frame_rate > kMaximumFrameRate) {
            if (error) *error = "settings maxFrameRate must be between 1 and 240";
            load_failed_ = true;
            return false;
        }
        settings_.max_frame_rate = frame_rate;
        settings_.exclude_from_capture = exclude_from_capture;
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
    if (settings.max_frame_rate < kMinimumFrameRate || settings.max_frame_rate > kMaximumFrameRate) {
        if (error) *error = "maxFrameRate must be between 1 and 240";
        return false;
    }
    std::lock_guard lock(mutex_);
    if (settings_.max_frame_rate == settings.max_frame_rate &&
        settings_.exclude_from_capture == settings.exclude_from_capture) return true;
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
    return write_json_file(path_, json{{"version", 1}, {"maxFrameRate", settings_.max_frame_rate},
        {"excludeFromCapture", settings_.exclude_from_capture}}, error);
}

} // namespace overlay
