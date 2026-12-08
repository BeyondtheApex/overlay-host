#pragma once

#include <cstdint>
#include <string_view>
#include <vector>

namespace system_plugin {
struct Screenshot {
    std::vector<uint8_t> png;
    int32_t x{}, y{};
    uint32_t source_width{}, source_height{}, width{}, height{};
    int64_t captured_at{};
};

// Captures physical desktop pixels without changing focus, files or clipboard.
Screenshot screenshot(std::string_view target, uint32_t max_edge);
}
