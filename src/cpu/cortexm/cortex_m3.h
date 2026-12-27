// An ARM Cortex-M3, for the motion sensor chip: the instructions its programs are made of,
// the interrupt controller, SysTick and the system control block. Every other encoding and
// every other system register stops the run. docs/superpowers/specs/2026-12-24-motion-sensors-design.md
#pragma once

#include <cstdint>
#include <memory>
#include <span>

#include "core/bus.h"
#include "core/cpu.h"
#include "core/diagnostics.h"

namespace vitaemu {

class CortexM3Translator;

class CortexM3 : public Cpu {
public:
    struct Memory {
        std::uint32_t base = 0;
        std::span<std::uint8_t> bytes;
    };
    // Flash and RAM are read directly, everything else through the bus, where a write to the
    // bit-band alias of the peripherals becomes a read and a write of the word. All must
    // outlive it.
    CortexM3(Memory flash, Memory ram, Bus& peripherals, Diagnostics& diagnostics);
    ~CortexM3() override;

    void start(std::uint32_t vector_table);  // out of reset, with stack and entry from there
    // At least one instruction, unless it is asleep.
    RunResult run(std::uint64_t max_cycles) override;
    void set_irq(unsigned line, bool level) override;  // a rising level makes it pending
    void reset() override;
    std::uint32_t pc() const override;
    std::uint32_t reg(unsigned n) const;
    void set_reg(unsigned n, std::uint32_t value);
    std::uint32_t xpsr() const;  // flags, ITSTATE and the exception being handled
    void end_run();              // a device wants the board to look: run returns after this instruction

    // Whether the program is translated for the PC where that is possible, or interpreted.
    static inline bool translated_by_default = true;
    void translated(bool on);
    CortexM3Translator* translator() const;  // nullptr: nothing has been translated

    // The program in flash changed: what was decoded of it is stale.
    void flash_changed(std::uint32_t address, std::uint32_t size);
    bool sleeping() const;         // in WFI or WFE, with nothing to wake it
    bool deep_sleep() const;       // and SCR asks for STOP, in which SysTick stands still
    void wake_event();             // for WFE
    bool reset_requested() const;  // by AIRCR
    // Time that passes while it sleeps: SysTick goes on, unless it is a deep sleep.
    void pass(std::uint64_t cycles);
    std::uint64_t cycles_to_systick() const;  // to its next interrupt; UINT64_MAX if there is none
    std::uint64_t instructions() const;

private:
    friend class CortexM3Translator;
    friend class CortexM3Writer;
    struct State;
    std::unique_ptr<State> s_;
};

}  // namespace vitaemu
