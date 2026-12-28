#include "hw/display/pixel_clock.h"

#include <numeric>

namespace vitaemu {

CountTime count_time(const PixelClockWords& words) {
    // One setting has more than this in its first word, and what that means is not known.
    constexpr std::uint32_t kUnknown = 0xFF00FE00;
    if (words.resets[1] || words.resets[2] ||
        ((words.config & 0x10) && (words.resets[0] || (words.first[0] & kUnknown))) || (words.second[0] & kUnknown))
        return {};
    std::uint64_t times = 1;
    std::uint64_t by = 4;
    // Bits 0 to 7 multiply and bit 8 doubles; bits 16 on and, of the next word, 8 to 11 divide.
    const auto stage = [&](const std::uint32_t(&w)[3]) {
        times *= ((w[0] & 0xFF) + 1) * (w[0] & 0x100 ? 2 : 1);
        by *= std::uint64_t{(w[0] >> 16 & 0xFF) + 1} * ((w[1] >> 8 & 0xF) + 1);
    };
    if (words.config & 0x10)
        stage(words.first);
    stage(words.second);
    // Two clocks of 27 MHz x times / by; a clock of 27 MHz is 1,000,000 / 27 ps.
    CountTime out{2'000'000 * by, 27 * times};
    const std::uint64_t common = std::gcd(out.over, out.under);
    return {out.over / common, out.under / common};
}

}  // namespace vitaemu
