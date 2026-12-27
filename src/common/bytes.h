// Byte buffers and bounds-checked little-endian readers.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace vitaemu {

using Bytes = std::vector<std::uint8_t>;
using ByteSpan = std::span<const std::uint8_t>;

// A file or structure that does not have the layout its format requires.
struct FormatError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// The bytes a text is made of, and the text that bytes are.
inline ByteSpan bytes_in(std::string_view text) {
    return {reinterpret_cast<const std::uint8_t*>(text.data()), text.size()};
}
inline std::string_view text_in(ByteSpan bytes) { return {reinterpret_cast<const char*>(bytes.data()), bytes.size()}; }

inline ByteSpan sub(ByteSpan data, std::uint64_t off, std::uint64_t size) {
    if (off > data.size() || size > data.size() - off) {
        throw FormatError("read of " + std::to_string(size) + " bytes at offset " + std::to_string(off) +
                          " is outside a " + std::to_string(data.size()) + "-byte buffer");
    }
    return data.subspan(static_cast<std::size_t>(off), static_cast<std::size_t>(size));
}

inline std::uint8_t rd8(ByteSpan data, std::uint64_t off) { return sub(data, off, 1)[0]; }

inline std::uint16_t rd16(ByteSpan data, std::uint64_t off) {
    auto b = sub(data, off, 2);
    return static_cast<std::uint16_t>(b[0] | (b[1] << 8));
}

inline std::uint32_t rd32(ByteSpan data, std::uint64_t off) {
    auto b = sub(data, off, 4);
    return static_cast<std::uint32_t>(b[0]) | (static_cast<std::uint32_t>(b[1]) << 8) |
           (static_cast<std::uint32_t>(b[2]) << 16) | (static_cast<std::uint32_t>(b[3]) << 24);
}

inline std::uint64_t rd64(ByteSpan data, std::uint64_t off) {
    return static_cast<std::uint64_t>(rd32(data, off)) | (static_cast<std::uint64_t>(rd32(data, off + 4)) << 32);
}

inline void wr16(Bytes& out, std::size_t off, std::uint16_t v) {
    out.at(off) = static_cast<std::uint8_t>(v);
    out.at(off + 1) = static_cast<std::uint8_t>(v >> 8);
}

inline void wr32(Bytes& out, std::size_t off, std::uint32_t v) {
    for (int i = 0; i < 4; i++)
        out.at(off + i) = static_cast<std::uint8_t>(v >> (8 * i));
}

inline void wr64(Bytes& out, std::size_t off, std::uint64_t v) {
    for (int i = 0; i < 8; i++)
        out.at(off + i) = static_cast<std::uint8_t>(v >> (8 * i));
}

}  // namespace vitaemu
