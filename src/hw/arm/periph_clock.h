// The clock of the timers in the Cortex-A9 MPCore's private region.
#pragma once

#include <cstdint>

#include "core/scheduler.h"

namespace vitaemu::periph_clock {

// 333 ticks every 2000 ns: what DTrace reckons with.
inline constexpr std::uint64_t kTicks = 333, kPicoseconds = 2'000'000;

constexpr std::uint64_t ticks(Picoseconds ps) {
    return ps / kPicoseconds * kTicks + ps % kPicoseconds * kTicks / kPicoseconds;
}
// The first moment at which so many ticks have passed.
constexpr Picoseconds time(std::uint64_t ticks) {
    return ticks / kTicks * kPicoseconds + (ticks % kTicks * kPicoseconds + kTicks - 1) / kTicks;
}

}  // namespace vitaemu::periph_clock
