// Numbers as text, and text as numbers.
#pragma once

#include <charconv>
#include <concepts>
#include <cstdint>
#include <format>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>

#include "common/bytes.h"

namespace vitaemu {

// A number's hexadecimal digits, at least so many: "0000beef".
inline std::string hex_digits(std::uint32_t value, int digits = 8) { return std::format("{:0{}x}", value, digits); }

// The same, marked as hexadecimal: "0x0000beef".
inline std::string hex_number(std::uint32_t value, int digits = 8) { return std::format("0x{:0{}x}", value, digits); }

// The whole number that a text is; nothing for a text that has anything else in it, or for a number
// too large for its type.
template <std::unsigned_integral Number = std::uint32_t>
std::optional<Number> read_number(std::string_view text, int base = 10) {
    const char* const begin = text.data();
    const char* const end = begin + text.size();
    Number value{};
    const auto [rest, error] = std::from_chars(begin, end, value, base);
    return error == std::errc{} && rest == end ? std::optional(value) : std::nullopt;
}

inline bool marked_as_hex(std::string_view text) { return text.starts_with("0x") || text.starts_with("0X"); }

// A hexadecimal number, with or without the 0x.
template <std::unsigned_integral Number = std::uint32_t>
std::optional<Number> read_hex(std::string_view text) {
    return read_number<Number>(text.substr(marked_as_hex(text) ? 2 : 0), 16);
}

// Bytes of two digits each, with nothing between them.
std::optional<Bytes> read_hex_bytes(std::string_view text);
std::string hex_text(ByteSpan bytes);

}  // namespace vitaemu
