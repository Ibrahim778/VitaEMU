// What every block of the motion chip's STM32F10x is made of: registers of one word each,
// a clock that may be off, and events that wait on the chip's scheduler.
#pragma once

#include <cstdint>
#include <functional>
#include <string>

#include "core/device.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"

namespace vitaemu {

// In hertz; what RCC makes of its settings.
struct Stm32Clocks {
    std::uint32_t hclk = 8'000'000, pclk1 = 8'000'000, pclk2 = 8'000'000, timclk = 8'000'000, adcclk = 4'000'000;
};

inline Picoseconds stm32_cycles(std::uint64_t cycles, std::uint32_t hertz) {
    return cycles * 1'000'000'000'000ull / hertz;
}

// What a block has of the chip around it.
struct Stm32Wires {
    Diagnostics& diag;
    Scheduler& scheduler;
    const Stm32Clocks& clocks;
    std::function<void(unsigned line, bool level)> irq;
    // Runs it once the scheduler stands where the processor does: at once, or after the
    // instruction that is running.
    std::function<void(std::function<void()>)> later;
};

// One event that may be on its way.
class Stm32Event {
public:
    Stm32Event(Stm32Wires& wires, std::function<void()> fire) : wires_(wires), fire_(std::move(fire)) {}
    void arm(Picoseconds delay);  // counted from the moment `later` runs; replaces an earlier one
    void cancel();
    bool armed() const { return armed_; }

private:
    Stm32Wires& wires_;
    std::function<void()> fire_;
    Picoseconds delay_ = 0;
    std::uint64_t id_ = 0, generation_ = 0;
    bool armed_ = false;
};

class Stm32Block : public Device {
public:
    const char* name() const override { return name_; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;

    std::function<bool()> clocked;  // none: it needs no clock

protected:
    // `halfwords`: its registers are 16 bits wide and may be accessed so. `quiet`: without
    // its clock it reads 0 and takes nothing, as the chip does, and the run goes on.
    Stm32Block(Stm32Wires& wires, const char* name, bool halfwords = false, bool quiet = false)
        : wires_(wires), name_(name), halfwords_(halfwords), quiet_(quiet) {}

    virtual std::uint32_t load(Addr offset) = 0;
    virtual void store(Addr offset, std::uint32_t value) = 0;

    [[noreturn]] void missing(Addr offset) const { throw UnmappedOffset(name_, offset); }
    void stop(const std::string& what);
    // False, and the run stops, if a bit outside `allowed` is set.
    bool only(Addr offset, std::uint32_t value, std::uint32_t allowed);

    Stm32Wires& wires_;

private:
    bool open(Addr offset, unsigned size);

    const char* name_;
    const bool halfwords_, quiet_;
};

}  // namespace vitaemu
