// The interrupt controller of the syscon's chip: requests, masks and levels for the
// vectors 0x04 to 0x62, and the edges of the pins INTP0 to INTP5 and INTP13.
#pragma once

#include <cstdint>
#include <functional>

#include "cpu/rl78/k0r.h"
#include "hw/syscon/k0r_registers.h"

namespace vitaemu {

class K0rInterruptUnit : public K0rInterruptController {
public:
    // hold: called when IF, MK or PR is written, which puts off interrupts for one
    // instruction (K0rCpu::hold_interrupts).
    K0rInterruptUnit(K0rRegisters& registers, const std::function<void()>& hold);

    void request(std::uint16_t vector);         // std::logic_error for a vector it does not have
    void pin_edge(unsigned intp, bool rising);  // requests it if EGP or EGN asks for this edge

    bool pending() const override;
    std::optional<K0rInterrupt> highest() const override;
    void accept(std::uint16_t vector) override;

private:
    std::uint16_t waiting(unsigned word) const;
    static unsigned bit_of(std::uint16_t vector);

    static constexpr unsigned kWords = 3;
    K0rRegisters& registers_;
    // Looked at before every instruction, so not by their addresses.
    const std::uint16_t *requests_[kWords]{}, *masks_[kWords]{}, *levels_low_[kWords]{}, *levels_high_[kWords]{};
};

}  // namespace vitaemu
