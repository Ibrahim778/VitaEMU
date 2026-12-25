// Holds a machine that somebody watches to the PC's clock.
#pragma once

#include <chrono>
#include <optional>

#include "core/scheduler.h"

namespace vitaemu {

class Pace {
public:
    using Time = std::chrono::nanoseconds;
    // The machine's clock shows `machine` and the PC's `host`: how long the machine has to wait.
    // One that fell behind is let off what it lost, all but kSlack, and not made to hurry.
    Time wait(Picoseconds machine, Time host);

    static constexpr Time kSlack = std::chrono::milliseconds(50);
    // Nobody waits for longer than this: the clock has jumped.
    static constexpr Time kLongest = std::chrono::seconds(2);

private:
    std::optional<Time> start_;  // what the PC's clock showed, or would have, at the machine's 0
};

}  // namespace vitaemu
