// What the machine needs from a processor core.
#pragma once

#include <cstdint>

namespace vitaemu {

enum class StopReason {
    Budget,     // ran the cycles it was given
    Sleep,      // waiting for an interrupt
    Fault,      // diagnostics stopped the run
    Requested,  // something asked the core to return early
};

struct RunResult {
    std::uint64_t cycles = 0;
    StopReason reason = StopReason::Budget;
};

class Cpu {
public:
    virtual ~Cpu() = default;
    virtual RunResult run(std::uint64_t max_cycles) = 0;
    virtual void set_irq(unsigned line, bool level) = 0;
    virtual void reset() = 0;
    virtual std::uint32_t pc() const = 0;
};

}  // namespace vitaemu
