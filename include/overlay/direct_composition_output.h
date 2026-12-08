#pragma once

#include <cstdint>
#include <memory>
#include <string>

namespace overlay {
class RenderCore;
namespace platform {

class DirectCompositionOutput final {
public:
    DirectCompositionOutput();
    ~DirectCompositionOutput();

    DirectCompositionOutput(const DirectCompositionOutput&) = delete;
    DirectCompositionOutput& operator=(const DirectCompositionOutput&) = delete;

    bool initialize(void* hwnd, RenderCore& renderer, uint32_t width, uint32_t height,
                    std::string* error = nullptr);
    bool initialize(void* hwnd, RenderCore& renderer, uint32_t width, uint32_t height,
                    bool capture_protected, std::string* error = nullptr);
    bool resize(RenderCore& renderer, uint32_t width, uint32_t height,
                std::string* error = nullptr);
    bool set_capture_protection(RenderCore& renderer, bool enabled,
                                std::string* error = nullptr);
    bool capture_protected() const;
    bool needs_present() const;
    bool begin_frame(RenderCore& renderer, std::string* error = nullptr);
    bool present(std::string* error = nullptr);

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}
}
