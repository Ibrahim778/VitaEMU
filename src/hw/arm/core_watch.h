// What the SoC keeps an eye on in an ARM core, for the kernel's crash reports: floating-point exceptions,
// which have an interrupt here, and the last 32 branches. docs/hardware/cortex-a9.md.
#pragma once

#include <cstdint>
#include <functional>

#include "core/device.h"
#include "cpu/arm/arm_core.h"

namespace vitaemu {

class CoreWatch : public Device {  // 0xE3320000, a page of 0x1000 for each core
public:
    const char* name() const override { return "core watch"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

    // The core's side: ArmCore's functions of the same names. Without them it has no exceptions and
    // no branches, and the registers are storage.
    std::function<std::uint32_t(std::uint32_t flags)> watch_float;
    std::function<void(bool on)> watch_ways;
    std::function<ArmWays()> ways;
    void float_flags(std::uint32_t flags);  // for ArmCore::on_float

    std::function<void(bool level)> on_interrupt;

private:
    void look();

    std::uint32_t mask_ = 0;    // the flags of the FPSCR that are to interrupt
    std::uint32_t status_ = 0;  // those that did
    std::uint32_t control_ = 0;
};

}  // namespace vitaemu
