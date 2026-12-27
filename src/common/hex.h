// Numbers in hexadecimal, for messages.
#pragma once

#include <cstdint>
#include <format>
#include <string>

namespace vitaemu {

// A number's digits, at least so many: "0000beef".
inline std::string hex_digits(std::uint32_t value, int digits = 8) { return std::format("{:0{}x}", value, digits); }

// The same, marked as hexadecimal: "0x0000beef".
inline std::string hex_number(std::uint32_t value, int digits = 8) { return std::format("0x{:0{}x}", value, digits); }

}  // namespace vitaemu
