// The timers at 0xE20B1000 on the ARM's bus: long ones, 64 bits, and word timers. Each
// counts at a rate its control word chooses and interrupts at a limit.
// docs/hardware/timers.md.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "core/device.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"

namespace vitaemu {

class SocTimer : public Device {
public:
    enum class Kind { Long, Word };

    // `now`: the time at which the access that is being made happens; it may be a little
    // ahead of the scheduler's. `diag` and `scheduler` must outlive the timer.
    SocTimer(std::string name, Kind kind, Diagnostics& diag, Scheduler& scheduler, std::function<Picoseconds()> now);
    ~SocTimer() override;
    SocTimer(const SocTimer&) = delete;
    SocTimer& operator=(const SocTimer&) = delete;
    SocTimer(SocTimer&&) = delete;
    SocTimer& operator=(SocTimer&&) = delete;

    std::function<void(bool)> on_interrupt;  // the line's level changed
    std::function<void()> on_alarm_set;      // an access has made something due

    const char* name() const override { return name_.c_str(); }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    std::uint64_t count() const;
    Picoseconds time_of(std::uint64_t ticks) const;
    void settle();   // the count so far becomes the start of what follows
    void arrange();  // the interrupt that is due, if any
    void matched();
    void set_status(std::uint32_t status);
    void unknown(const std::string& what);

    const std::string name_;
    const Kind kind_;
    Diagnostics& diag_;
    Scheduler& scheduler_;
    std::function<Picoseconds()> now_;

    std::uint32_t control_ = 0;
    bool running_ = false;
    std::uint32_t mhz_ = 0, divider_ = 1;  // of its clock, while it runs
    std::uint64_t start_ = 0;              // the count at started_, or while it stands still
    std::uint64_t rounds_ = 0;             // of one that repeats, since started_
    Picoseconds started_ = 0;
    std::uint64_t limit_ = 0;
    std::uint32_t status_ = 0;
    std::uint64_t event_ = 0;  // in the scheduler; 0: none
};

}  // namespace vitaemu
