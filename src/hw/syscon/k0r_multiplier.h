// The multiplier and divider of the syscon's chip: 16 by 16 bits, and 32 by 32 with the
// remainder and an interrupt at the end. docs/STANDINS.md, row 105.
#pragma once

#include "core/scheduler.h"
#include "core/state.h"
#include "hw/syscon/k0r_interrupt_unit.h"
#include "hw/syscon/k0r_registers.h"

namespace vitaemu {

class K0rMultiplier {
public:
    K0rMultiplier(K0rRegisters& registers, K0rInterruptUnit& interrupts, Scheduler& scheduler);
    ~K0rMultiplier() = default;
    K0rMultiplier(const K0rMultiplier&) = delete;
    K0rMultiplier& operator=(const K0rMultiplier&) = delete;
    K0rMultiplier(K0rMultiplier&&) = delete;
    K0rMultiplier& operator=(K0rMultiplier&&) = delete;

    // A division takes 16 clocks from now on, and is not done at once.
    void take_time() { timed_ = true; }
    bool busy() const { return busy_; }
    void state(State& s) const;  // NotAtRest during a division

private:
    void multiply();
    void divide();
    void divided();

    K0rRegisters& registers_;
    K0rInterruptUnit& interrupts_;
    Scheduler& scheduler_;
    bool timed_ = false, busy_ = false;
};

}  // namespace vitaemu
