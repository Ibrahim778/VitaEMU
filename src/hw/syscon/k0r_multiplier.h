// The multiplier and divider of the syscon's chip: 16 by 16 bits, and 32 by 32 with the
// remainder. A division is done at once, where the chip takes 16 clocks (docs/STANDINS.md,
// row 105).
#pragma once

#include "hw/syscon/k0r_registers.h"

namespace vitaemu {

class K0rMultiplier {
public:
    explicit K0rMultiplier(K0rRegisters& registers);
    K0rMultiplier(const K0rMultiplier&) = delete;

private:
    void multiply();
    void divide();

    K0rRegisters& registers_;
};

}  // namespace vitaemu
