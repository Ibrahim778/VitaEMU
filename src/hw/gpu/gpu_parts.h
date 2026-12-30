// The three parts of the GPU that work at the same time, each on one thing after the other, and
// how they hold each other up. docs/hardware/gpu.md (What takes how long), STANDINS row 103.
#pragma once

#include <array>
#include <cstdint>
#include <functional>

#include "core/scheduler.h"

namespace vitaemu {

enum class GpuPart : std::uint8_t { Geometry, Pixels, Transfers };

class GpuParts {
public:
    // now is the machine's clock, which may be ahead of the scheduler's.
    GpuParts(Scheduler& scheduler, std::function<Picoseconds()> now) : scheduler_(scheduler), now_(std::move(now)) {}
    ~GpuParts() { reset(); }
    GpuParts(const GpuParts&) = delete;
    GpuParts& operator=(const GpuParts&) = delete;
    GpuParts(GpuParts&&) = delete;
    GpuParts& operator=(GpuParts&&) = delete;

    void reset();  // nothing is done any more, and no end is told
    void set_clock(std::uint64_t hz);
    // The part has nothing to do. end: is called when it is done, and may begin something else.
    void begin(GpuPart which, std::uint64_t clocks, std::function<void()> end);
    // Whatever the part has to do stands still, or goes on.
    void hold(GpuPart which, bool on);
    // The part gets no further until the next reset, neither with what it does now nor with what comes.
    void stop(GpuPart which);
    bool busy(GpuPart part) const { return static_cast<bool>(parts_[static_cast<unsigned>(part)].end); }
    // How long each part has worked since the start, whatever was reset meanwhile
    std::array<Picoseconds, 3> worked() {
        count();
        return worked_;
    }
    bool goes_on(GpuPart part) const {  // it is busy, and does not stand still
        const Part& one = parts_[static_cast<unsigned>(part)];
        return one.end && !one.held && !one.stopped;
    }

private:
    struct Part {
        std::uint64_t left = 0;            // clocks, up to `since`
        Picoseconds since = 0, clock = 0;  // what one takes now; 0: it stands still
        std::uint64_t event = 0;
        std::function<void()> end;  // none: nothing to do
        bool held = false, stopped = false;
    };
    void count();  // what was done until now
    void plan();   // when each part is to be looked at next
    void look(unsigned n);

    Scheduler& scheduler_;
    std::function<Picoseconds()> now_;
    Picoseconds clock_ = 1'000'000 / 111;
    std::array<Part, 3> parts_;
    std::array<Picoseconds, 3> worked_{};
};

}  // namespace vitaemu
