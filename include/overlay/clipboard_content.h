#pragma once
#include <cstdint>
#include <string>
#include <string_view>

namespace overlay {
// Decode captured PNG/JPEG/etc. or a packed Windows DIB into bounded PNG.
// This never reads or changes the live Windows clipboard.
bool clipboard_image_png(std::string_view bytes, bool dib, uint32_t max_edge,
                         std::string& png, uint32_t& width, uint32_t& height,
                         bool& resized, std::string& error);
}
