// How the console lies, and how it turns there: from where the user wants it to what its
// sensors feel. No host time and no host mathematics: a run repeats on every compiler.
#pragma once

#include <cstdint>

#include "core/scheduler.h"
#include "hw/board/controls.h"

namespace vitaemu {

// The console's axes: x to the right, y to the top edge, z out of the screen.
struct Vec3 {
    double x = 0, y = 0, z = 0;
};

// The same three in the room: each of length 1, x to the east, y to the north, z up.
struct ConsoleAxes {
    Vec3 right, top, out;
};

class MotionPose {
public:
    // The console moves in steps of one scan of its converter; what is left over waits for
    // the next advance().
    static constexpr Picoseconds kStep = 62'500'000;

    void set(const Controls::Motion& target);
    void advance(Picoseconds dt);
    Vec3 gravity() const;  // in g, less the console's own acceleration; on its back 0, 0, -1
    Vec3 rate() const;     // in degrees a second, right-handed
    Vec3 field() const;    // the Earth's, in microtesla
    ConsoleAxes axes() const;

private:
    struct Axis {
        std::int64_t at = 0, speed = 0;  // in 1/640000 of a degree; that much a step
    };
    bool resting() const;
    void step();

    Controls::Motion target_{};
    Axis pitch_, roll_, yaw_;
    Picoseconds left_ = 0;
    unsigned shaken_ = 0;  // steps into the shake
};

}  // namespace vitaemu
