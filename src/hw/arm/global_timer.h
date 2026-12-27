// The Cortex-A9 MPCore's global timer: docs/hardware/arm-mpcore.md. By chapter 4 of the MPCore
// Technical Reference Manual.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <utility>

#include "core/device.h"
#include "core/scheduler.h"

namespace vitaemu {

// One counter of 64 bits, and a comparator for each core.
class GlobalTimer : public Device {  // 0x1A000200, size 0x100
public:
    static constexpr unsigned kCores = 4, kInterrupt = 27;

    // `now`: the time at which the access that is being made happens. `scheduler` must outlive it.
    GlobalTimer(Scheduler& scheduler, std::function<Picoseconds()> now) : scheduler_(scheduler), now_(std::move(now)) {}
    ~GlobalTimer() override { scheduler_.cancel(event_); }
    GlobalTimer(const GlobalTimer&) = delete;
    GlobalTimer& operator=(const GlobalTimer&) = delete;
    GlobalTimer(GlobalTimer&&) = delete;
    GlobalTimer& operator=(GlobalTimer&&) = delete;

    std::function<unsigned()> core;               // who makes the access; core 0 if not set
    std::function<void(unsigned core)> on_match;  // a core's request went up
    std::function<void()> on_alarm_set;           // an access has made something due

    const char* name() const override { return "global timer"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    struct Comparator {
        std::uint32_t control = 0;  // its three bits of the control register
        bool reached = false;
        std::uint64_t at = 0;
        std::uint32_t step = 0;
    };

    std::uint64_t count() const;
    void look();     // which comparators the count has reached
    void arrange();  // the next moment one will be

    Scheduler& scheduler_;
    std::function<Picoseconds()> now_;
    std::uint32_t control_ = 0;  // the bits all cores share
    std::uint64_t counted_ = 0;  // what it held when it was last switched on or off
    Picoseconds since_ = 0;      // when that was
    std::array<Comparator, kCores> comparators_;
    std::uint64_t event_ = 0;  // in the scheduler; 0: none
};

}  // namespace vitaemu
