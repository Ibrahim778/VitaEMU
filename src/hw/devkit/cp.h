// A development kit's communication processor with no PC attached: what it answers on the
// kit's debug links, and nothing of the computer behind it.
// docs/superpowers/specs/2026-12-23-communication-processor-design.md.
#pragma once

#include <cstdint>
#include <functional>

#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "hw/devkit/deci4p.h"

namespace vitaemu {

// Seconds since 1970, and what the user's time is ahead of them.
struct CpClock {
    std::uint32_t seconds = 1'767'225'600;  // the start of 2026: a fixed date, so that runs repeat
    std::uint32_t difference = 0;
};

class Cp {
public:
    static constexpr Picoseconds kAnswerAfter = 100'000'000;  // 0.1 ms (docs/STANDINS.md)
    // `clock`: its own when the machine's is 0. `now` is where the
    // machine is inside its slice, which `scheduler` learns at the end.
    Cp(const CpClock& clock, Scheduler& scheduler, Diagnostics& diag, std::function<Picoseconds()> now);

    // A whole packet that arrived on a link: the SDIO function and its channel.
    void receive(unsigned link, unsigned channel, ByteSpan packet);
    std::function<void(unsigned link, unsigned channel, Bytes packet)> send;
    const CpClock& clock() const { return clock_; }  // when the machine's was 0, as it is set now
    std::function<void()> on_alarm_set;  // an event was scheduled

private:
    void dcmp(unsigned link, unsigned channel, ByteSpan packet);
    void cpup(unsigned link, unsigned channel, ByteSpan packet);
    void answer(unsigned link, unsigned channel, Bytes packet);

    CpClock clock_;
    Scheduler& scheduler_;
    Diagnostics& diag_;
    const std::function<Picoseconds()> now_;
};

}  // namespace vitaemu
