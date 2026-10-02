#include <overlay/base64.h>
#include <array>
namespace overlay {
const char kBase64Alphabet[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

std::string base64_encode(const std::vector<uint8_t>& bytes) {
    std::string output;
    output.reserve(((bytes.size() + 2) / 3) * 4);
    for (size_t index = 0; index < bytes.size(); index += 3) {
        const uint32_t value = static_cast<uint32_t>(bytes[index]) << 16 |
            (index + 1 < bytes.size() ? static_cast<uint32_t>(bytes[index + 1]) << 8 : 0) |
            (index + 2 < bytes.size() ? bytes[index + 2] : 0);
        output.push_back(kBase64Alphabet[(value >> 18) & 63]);
        output.push_back(kBase64Alphabet[(value >> 12) & 63]);
        output.push_back(index + 1 < bytes.size() ? kBase64Alphabet[(value >> 6) & 63] : '=');
        output.push_back(index + 2 < bytes.size() ? kBase64Alphabet[value & 63] : '=');
    }
    return output;
}

std::optional<std::vector<uint8_t>> base64_decode(const std::string& text) {
    if (text.empty() || text.size() % 4 != 0) return std::nullopt;
    std::array<int8_t, 256> table{};
    table.fill(-1);
    for (int index = 0; index < 64; ++index) table[static_cast<uint8_t>(kBase64Alphabet[index])] = static_cast<int8_t>(index);
    std::vector<uint8_t> output;
    output.reserve(text.size() / 4 * 3);
    for (size_t index = 0; index < text.size(); index += 4) {
        const bool third_padding = text[index + 2] == '=';
        const bool fourth_padding = text[index + 3] == '=';
        if ((third_padding && !fourth_padding) || (third_padding || fourth_padding) && index + 4 != text.size()) return std::nullopt;
        const int first = table[static_cast<uint8_t>(text[index])];
        const int second = table[static_cast<uint8_t>(text[index + 1])];
        const int third = third_padding ? 0 : table[static_cast<uint8_t>(text[index + 2])];
        const int fourth = fourth_padding ? 0 : table[static_cast<uint8_t>(text[index + 3])];
        if (first < 0 || second < 0 || third < 0 || fourth < 0) return std::nullopt;
        const uint32_t value = static_cast<uint32_t>(first << 18 | second << 12 | third << 6 | fourth);
        output.push_back(static_cast<uint8_t>(value >> 16));
        if (!third_padding) output.push_back(static_cast<uint8_t>(value >> 8));
        if (!fourth_padding) output.push_back(static_cast<uint8_t>(value));
    }
    return output;
}

}
