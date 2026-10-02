#pragma once
#include <array>
#include <cmath>
#include <cstdint>

namespace overlay {
// Normalized left/top/right/bottom. Rendering and input use the same inward
// rounding, so even a fractional boundary cannot leak a pixel into a margin.
struct OutputClip {
    std::array<float, 4> bounds{0, 0, 1, 1};
    bool valid() const {
        for (float v : bounds) if (!std::isfinite(v) || v < 0 || v > 1) return false;
        return bounds[0] < bounds[2] && bounds[1] < bounds[3];
    }
    std::array<uint32_t, 4> pixels(uint32_t width, uint32_t height) const {
        return {static_cast<uint32_t>(std::ceil(bounds[0] * width)),
                static_cast<uint32_t>(std::ceil(bounds[1] * height)),
                static_cast<uint32_t>(std::floor(bounds[2] * width)),
                static_cast<uint32_t>(std::floor(bounds[3] * height))};
    }
    bool contains(float x, float y, uint32_t width, uint32_t height) const {
        const auto p = pixels(width, height);
        return x >= p[0] && y >= p[1] && x < p[2] && y < p[3];
    }
    bool operator==(const OutputClip&) const = default;
};
}
