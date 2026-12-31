// The three parts of the GPU that work at the same time, each on one thing after the other, and
// how they hold each other up. docs/hardware/gpu.md (What takes how long), STANDINS row 103.
#pragma once

#include <array>
#include <cstdint>
#include <functional>

#include "core/scheduler.h"

namespace vitaemu {

enum class GpuPart : std::uint8_t { Geometry, Pixels, Transfers };

// What a part has to do, and how that gets along with a picture that is being drawn
struct GpuWork {
    std::uint64_t clocks = 0;  // that it takes alone
    double tasks = 0;          // of geometry: those of the shader core that has most, for each of these clocks
    // Of a picture: for how many clocks another task waits until its turn comes between those of the pixels, and
    // how much longer transfers take beside it, for it uses the memory too
    double holds = 0, memory = 0;
};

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
    void begin(GpuPart which, const GpuWork& work, std::function<void()> end);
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
    // For how many clocks a task of the shader cores that is none of the pixels' waits for its turn now
    double holds() const {
        return goes_on(GpuPart::Pixels) ? parts_[static_cast<unsigned>(GpuPart::Pixels)].work.holds : 0;
    }

private:
    struct Part {
        GpuWork work;
        std::uint64_t left = 0;            // of its clocks, from `since` on
        Picoseconds since = 0, clock = 0;  // what one takes now; 0: it stands still
        std::uint64_t event = 0;
        std::function<void()> end;  // none: nothing to do
        bool held = false, stopped = false;
    };
    void count();  // what was done until now
    void plan();   // when each part is to be looked at next
    void look(unsigned n);
    double slowed(GpuPart part) const;  // how much longer its clocks take beside the picture that is being drawn

    Scheduler& scheduler_;
    std::function<Picoseconds()> now_;
    Picoseconds clock_ = 1'000'000 / 111;
    std::array<Part, 3> parts_;
    std::array<Picoseconds, 3> worked_{};
};

}  // namespace vitaemu
