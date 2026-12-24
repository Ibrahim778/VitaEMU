// The clock behind a DSI head's picture: two multiplying stages on 27 MHz, set by the thirteen
// words of a head in pervasive. docs/hardware/hdmi.md.
#pragma once

#include <array>
#include <cstdint>

namespace vitaemu {

// A time as a fraction, in picoseconds. 0 above: there is none.
struct CountTime {
    std::uint64_t over = 0, under = 1;
    bool operator==(const CountTime&) const = default;
};

struct PixelClockWords {
    std::uint32_t resets[3] = {};        // +0x00: of the first stage, of the second, of what comes out
    std::uint32_t config = 0;            // +0x24: bit 4, the first stage is used
    std::uint32_t first[3] = {};         // +0x30
    std::uint32_t second[3] = {};        // +0x40
};

// How long one count of a line takes: two of the clock that the words make.
CountTime count_time(const PixelClockWords& words);

}  // namespace vitaemu
