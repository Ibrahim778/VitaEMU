// The timer and the watchdog that each core of the Cortex-A9 MPCore has for itself: docs/hardware/arm-mpcore.md.
// By chapter 4 of the MPCore Technical Reference Manual.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <utility>

#include "core/device.h"
#include "core/scheduler.h"

namespace vitaemu {

class PrivateTimers : public Device {  // 0x1A000600, size 0x100
public:
    static constexpr unsigned kCores = 4, kTimerInterrupt = 29, kWatchdogInterrupt = 30;

    // `now`: the time at which the access that is being made happens. `scheduler` must outlive it.
    PrivateTimers(Scheduler& scheduler, std::function<Picoseconds()> now)
        : scheduler_(scheduler), now_(std::move(now)) {}
    ~PrivateTimers() override { scheduler_.cancel(event_); }
    PrivateTimers(const PrivateTimers&) = delete;
    PrivateTimers& operator=(const PrivateTimers&) = delete;
    PrivateTimers(PrivateTimers&&) = delete;
    PrivateTimers& operator=(PrivateTimers&&) = delete;

    std::function<unsigned()> core;                           // who makes the access; core 0 if not set
    std::function<void(unsigned core, unsigned id)> on_zero;  // a core's request went up
    std::function<void(unsigned core)> on_reset_request;      // a watchdog was not fed
    std::function<void()> on_alarm_set;                       // an access has made something due

    const char* name() const override { return "private timers"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;  // all but what a watchdog's reset leaves behind

private:
    struct Countdown {
        std::uint32_t load = 0, control = 0;
        std::uint32_t counted = 0;  // what it held at `since`
        Picoseconds since = 0;
        std::uint64_t seen = 0;  // how often it has been at 0 since then, as far as was looked at
        bool zero = false;       // the event flag
    };
    struct Core {
        Countdown timer, watchdog;
        bool was_reset = false;  // the watchdog's reset flag
        bool disabling = false;  // the first of the two words was the last thing written
    };

    std::uint64_t ticks(const Countdown& c) const;  // since `since`
    std::uint32_t count(const Countdown& c) const;
    std::uint64_t zeros(const Countdown& c) const;  // how often it has been at 0 since then
    static void begin(Countdown& c, std::uint32_t at, Picoseconds now);
    void settle(Countdown& c);               // counts from now on
    void look(unsigned who, bool watchdog);  // whether it has come to 0
    void look();
    void arrange();  // the next moment one will

    Scheduler& scheduler_;
    std::function<Picoseconds()> now_;
    std::array<Core, kCores> cores_;
    std::uint64_t event_ = 0;  // in the scheduler; 0: none
};

}  // namespace vitaemu
