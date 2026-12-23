// The syscon's I2C bus, on which nobody answers. docs/STANDINS.md row 87.
#pragma once

#include "core/scheduler.h"
#include "hw/syscon/k0r_interrupt_unit.h"
#include "hw/syscon/k0r_registers.h"

namespace vitaemu {

class K0rI2c {
public:
    K0rI2c(K0rRegisters& registers, K0rInterruptUnit& interrupts, Scheduler& scheduler, Diagnostics& diagnostics);
    K0rI2c(const K0rI2c&) = delete;

private:
    void control(std::uint16_t value);
    void address(std::uint16_t value);
    void interrupt_after(unsigned bits);

    K0rRegisters& registers_;
    K0rInterruptUnit& interrupts_;
    Scheduler& scheduler_;
    Diagnostics& diag_;
    std::uint64_t event_ = 0;
    bool started_ = false;  // a start with no address behind it yet
};

}  // namespace vitaemu
