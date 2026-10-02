#pragma once
#include <cstdint>
#include <optional>
#include <string>
#include <vector>
namespace overlay {
std::string base64_encode(const std::vector<uint8_t>& bytes);
std::optional<std::vector<uint8_t>> base64_decode(const std::string& text);
}
