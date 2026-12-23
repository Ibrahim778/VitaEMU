// A 64-bit timer that counts microseconds: long timer 5, the system's clock, at
// 0xE20B6000 on the ARM's bus. docs/hardware/timers.md.
#pragma once

#include <cstdint>
#include <functional>

#include "core/device.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"

namespace vitaemu {

class LongTimer : public Device {
public:
    // `now`: the time at which the access that is being made happens.
    LongTimer(const char* name, Diagnostics& diag, std::function<Picoseconds()> now);

    const char* name() const override { return name_; }
    // +0x00 and +0x04: the count, low and high word; set only while it is stopped.
    // +0x08 and +0x0C: the limit, +0x1C: control, all three write-only.
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    std::uint64_t count() const;

    const char* name_;
    Diagnostics& diag_;
    std::function<Picoseconds()> now_;
    std::uint64_t count_ = 0;  // when it was last stopped or set
    std::uint64_t limit_ = 0;
    bool running_ = false;
    Picoseconds started_ = 0;
};

}  // namespace vitaemu
