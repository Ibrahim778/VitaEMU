// One ARM processor core (Cortex-A9), run by Unicorn's translator.
//
// Nothing of Unicorn shows here: only src/cpu/arm includes its header.
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>

#include "core/bus.h"
#include "core/cpu.h"
#include "core/diagnostics.h"

namespace vitaemu {

enum class ArmLine { Irq, Fiq };

class ArmCore : public Cpu {
public:
    ArmCore(unsigned index, Bus& bus, Diagnostics& diag);  // Cortex-A9; index 0-3 is the core number
    ~ArmCore() override;
    ArmCore(const ArmCore&) = delete;
    ArmCore& operator=(const ArmCore&) = delete;

    // Gives the core direct access to RAM the bus also maps at `base`. Call for every
    // RAM mapping of the ARM bus before the first run. Everything not mapped this way
    // goes to the bus. base and size are multiples of 4 KiB; std::logic_error if not,
    // if the range overlaps an earlier one, or after the first run.
    void map_ram(Addr base, std::uint8_t* host, std::size_t size);

    // cycles = instructions executed: max_instructions, or up to four more when the
    // count ends on a Thumb `it` or inside its block, which is run as one piece.
    // An access the bus does not answer stops the run through Diagnostics ("bus
    // fault"). Code is only ever fetched from RAM given to map_ram. When a run stops
    // during a device access (a bus fault, or the device stopping the run), that
    // instruction is not counted and pc stays on it; what it had already done is not
    // undone. After wfi the result is Sleep, and stays Sleep until an interrupt line
    // is high.
    RunResult run(std::uint64_t max_instructions) override;
    void set_irq(unsigned line, bool level) override;  // 0 = IRQ, 1 = FIQ; level-sensitive
    void reset() override;                             // secure SVC, ARM state, pc 0
    std::uint32_t pc() const override;
    std::uint32_t reg(unsigned n) const;  // r0-r15, as the current mode sees them
    // Writing r15 sets where the core runs next; bit 0 chooses Thumb state, as bx does.
    void set_reg(unsigned n, std::uint32_t value);
    std::uint32_t cpsr() const;
    std::uint64_t instructions() const;  // since construction
    unsigned index() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

}  // namespace vitaemu
