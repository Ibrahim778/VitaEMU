// The timers of the syscon's chip that its firmware uses, and the clock's interrupt
// every half second. docs/hardware/ernie.md, "The chip's timers".
#pragma once

#include <cstdint>

#include "core/scheduler.h"
#include "hw/syscon/k0r_interrupt_unit.h"
#include "hw/syscon/k0r_registers.h"

namespace vitaemu {

inline constexpr Picoseconds kK0rClock = 125'000;  // 8 MHz

// Channels 1 to 4 of timer array 0 and channel 0 of array 1: interval and one-count.
class K0rTimers {
public:
    K0rTimers(K0rRegisters& registers, K0rInterruptUnit& interrupts, Scheduler& scheduler, Diagnostics& diagnostics);
    ~K0rTimers() = default;
    K0rTimers(const K0rTimers&) = delete;
    K0rTimers& operator=(const K0rTimers&) = delete;
    K0rTimers(K0rTimers&&) = delete;
    K0rTimers& operator=(K0rTimers&&) = delete;
    // Their clock stands still, as in STOP, and goes on: each counts on from where it was.
    void stand_still();
    void go_on();
    void state(State& s);

private:
    struct Channel {
        unsigned number;
        std::uint32_t tcr, tmr, tdr, tps;
        std::uint16_t vector;
        std::uint64_t event = 0;         // 0: not running
        Picoseconds due = 0, count = 0;  // when it is through, and how long a count is
        Picoseconds left = 0;            // standing still: how long it still has
    };
    void start(Channel& channel);
    void load(Channel& channel);
    void over(Channel& channel);
    void stop(Channel& channel);
    Channel* channel(unsigned unit, unsigned number);
    void for_each(std::uint32_t address, unsigned unit, std::uint16_t bits, void (K0rTimers::*what)(Channel&));

    K0rRegisters& registers_;
    K0rInterruptUnit& interrupts_;
    Scheduler& scheduler_;
    static constexpr unsigned kChannels = 5;
    Channel channels_[kChannels]{
        {0, 0xF01C0, 0xF01C8, 0xFFF70, 0xF01DE, 0x56},
        {1, 0xF0182, 0xF0192, 0xFFF1A, 0xF01B6, 0x2E},
        {2, 0xF0184, 0xF0194, 0xFFF64, 0xF01B6, 0x30},
        {3, 0xF0186, 0xF0196, 0xFFF66, 0xF01B6, 0x32},
        {4, 0xF0188, 0xF0198, 0xFFF68, 0xF01B6, 0x42}};  // channel 0 of unit 1, then 1 to 4 of unit 0
};

// The real-time clock. Only its interrupt is modelled: it does not keep the time.
class K0rRtc {
public:
    K0rRtc(K0rRegisters& registers, K0rInterruptUnit& interrupts, Scheduler& scheduler, Diagnostics& diagnostics);
    ~K0rRtc() = default;
    K0rRtc(const K0rRtc&) = delete;
    K0rRtc& operator=(const K0rRtc&) = delete;
    K0rRtc(K0rRtc&&) = delete;
    K0rRtc& operator=(K0rRtc&&) = delete;
    void state(State& s);

private:
    void tick();

    K0rInterruptUnit& interrupts_;
    Scheduler& scheduler_;
    std::uint64_t event_ = 0;
};

}  // namespace vitaemu
