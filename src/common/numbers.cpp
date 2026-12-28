#include "common/numbers.h"

namespace vitaemu {

std::optional<Bytes> read_hex_bytes(std::string_view text) {
    if (text.size() % 2 != 0)
        return std::nullopt;
    Bytes out;
    out.reserve(text.size() / 2);
    for (std::size_t i = 0; i < text.size(); i += 2) {
        const auto byte = read_number<std::uint8_t>(text.substr(i, 2), 16);
        if (!byte)
            return std::nullopt;
        out.push_back(*byte);
    }
    return out;
}

std::string hex_text(ByteSpan bytes) {
    std::string out;
    for (const std::uint8_t byte : bytes)
        out += std::format("{:02x}", byte);
    return out;
}

}  // namespace vitaemu
