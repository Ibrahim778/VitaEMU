// Kermit: the PSP inside the Vita as one part of the machine. It owns the Allegrex, its
// address space, its devices and the graphics engine, and what the ARM has of it: the lines
// both ways, the SRAM they share, the bank and access words, the LCD DMA, and power, reset
// and clock. Core, devices and graphics engine share one clock.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <span>
#include <vector>

#include "core/bus.h"
#include "core/device.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "cpu/allegrex/allegrex.h"
#include "cpu/allegrex/allegrex_clock.h"
#include "hw/psp/ge.h"
#include "hw/psp/kirk.h"
#include "hw/psp/psp_bus.h"
#include "hw/psp/psp_display.h"
#include "hw/psp/psp_dma.h"
#include "hw/psp/psp_system.h"

namespace vitaemu {

// What the core's memory costs it, for take_time.
std::span<const AllegrexClock::Memory> psp_memory_clocks();

class Kermit : public PspClock {
public:
    static constexpr unsigned kLines = 32;  // line n is ARM interrupt 64 + n
    static constexpr std::uint64_t kCompatHz = 333'000'000;

    // What a run of the core was: how far it got from where it was asked to start.
    struct Slice {
        std::uint64_t cycles = 0;
        Picoseconds time = 0;
        StopReason reason = StopReason::Budget;
    };

    // `edram` is the 2 MiB at the ARM's 0x1C000000; `memory` is what the banks and the LCD
    // DMA may point into.
    Kermit(Scheduler& scheduler, Diagnostics& diag, std::shared_ptr<Ram> edram, std::vector<PspBus::Memory> memory);
    ~Kermit() override = default;
    Kermit(const Kermit&) = delete;
    Kermit& operator=(const Kermit&) = delete;
    Kermit(Kermit&&) = delete;
    Kermit& operator=(Kermit&&) = delete;

    // The core waits for results and memory and has its caches, the graphics engine waits for its textures, and copies
    // take as long as on a PSP: docs/hardware/psp.md, "Time".
    void take_time();
    // The graphics engine draws and the vector unit calculates as a PSP's does, bit for bit where that is known, and
    // the video RAM's mirrors have their order: docs/hardware/psp.md, "Exactly".
    void be_exact();
    std::uint64_t bus_hz() const;
    Allegrex& cpu() { return *cpu_; }
    PspBus& bus() { return bus_; }
    PspInterrupts& interrupts() { return *interrupts_; }
    Ge& ge() { return *ge_; }
    // KIRK's keys, from the user's files, and what is this console's own. Without them every
    // command that needs one stops the run with the key's name.
    void set_keys(KeyStore keys, Bytes console_seed);

    // ---- the ARM's side
    std::shared_ptr<Device> arm_lines() { return arm_lines_; }            // 0xE5070000
    std::shared_ptr<Device> lcd_dma() { return lcd_dma_; }                // 0xE5071000
    std::shared_ptr<Device> arm_sram() { return arm_sram_; }              // 0xE8100000, 4 KiB
    std::shared_ptr<Device> arm_regbus() { return arm_regbus_; }          // 0xE8000000
    std::shared_ptr<Device> arm_grab() { return arm_grab_; }              // 0xE8300000, the secure page
    std::shared_ptr<Device> arm_grab_ports() { return arm_grab_ports_; }  // 0xE8301000, the other
    std::function<void(unsigned line)> on_arm_interrupt;                  // a pulse
    std::function<void()> on_picture;                                     // the LCD DMA's buffer is new
    std::function<void()> on_work;                                        // the core has been given something to do

    // ---- power. It is held in reset to begin with.
    void set_reset(bool held);  // while held, the devices are as after power-on
    void set_hold(bool held);   // the core stands still, as while its clock changes
    void set_compat_clock(std::uint64_t hz);
    void set_regbus_reset(bool held);  // of the access words
    bool running() const { return !reset_ && !hold_ && !ports_stopped_; }
    std::function<void()> on_let_go;  // it was not running, and is

    // Lets `time` pass: the core and the events, on one clock. For a caller with no clock
    // of its own: the bench and the tests.
    void run(Picoseconds time);
    // Runs the core alone, for a machine that owns the clock and fires the events. It starts
    // at `from` (or at the clock, if that is later) and runs at most `max_cycles`; it returns
    // early when something has been scheduled or a line to the ARM has risen. The scheduler
    // is not advanced.
    Slice run_core(Picoseconds from, std::uint64_t max_cycles);
    // Halted, with nothing that ends it but something from outside.
    bool stays_asleep() const { return cpu_->stays_asleep(); }
    Picoseconds cycle_time() const { return 1'000'000'000'000ull / cpu_->clock_hz(); }  // rounded down

    Picoseconds now() const override;
    std::uint64_t at(Picoseconds when, std::function<void()> fn) override;
    void cancel(std::uint64_t id) override { scheduler_.cancel(id); }

private:
    class Lines;
    class ArmLines;
    class ArmSram;
    class ArmRegbus;
    class ArmGrab;
    class ArmGrabPorts;
    class GeRegisters;

    void change(bool& what, bool to);  // one of the three that running() is made of
    void catch_up(Picoseconds to);     // time the core slept through
    void work();
    void update_clock();
    void update_lines();
    void arm_raise(unsigned line);
    void psp_raise(unsigned line);

    Scheduler& scheduler_;
    Diagnostics& diag_;
    PspBus bus_;
    std::unique_ptr<Allegrex> cpu_;
    std::unique_ptr<Ge> ge_;
    PspDmaEngine dma_engine_;

    std::shared_ptr<PspInterrupts> interrupts_;
    std::shared_ptr<PspSysreg> sysreg_;
    std::shared_ptr<PspDividers> dividers_;
    std::shared_ptr<PspDmacPlus> dmacplus_;
    std::shared_ptr<PspLcdc> lcdc_;
    std::shared_ptr<PspLcdDma> lcd_dma_;
    std::shared_ptr<Kirk> kirk_;
    std::shared_ptr<Device> arm_lines_, arm_sram_, arm_regbus_, arm_grab_, arm_grab_ports_;

    // The lines, as each side left them.
    std::uint32_t pending_ = 0, enabled_ = 0, trigger_ = 0;  // the PSP's
    std::array<std::uint32_t, kLines> let_through_ = {};     // the ARM's
    std::array<std::uint32_t, 5> access_ = {};               // SonyRegbus: [1] is the SRAM's

    bool reset_ = true, hold_ = false, ports_stopped_ = false;
    bool fresh_ = true;  // the core is to start from its reset
    bool regbus_reset_ = false;
    std::uint64_t compat_hz_ = kCompatHz;
    bool in_slice_ = false;
    Picoseconds slice_from_ = 0;
    Picoseconds accounted_ = 0;  // the time up to which the core's cycles are counted
    std::uint64_t slice_cycles_ = 0;
};

}  // namespace vitaemu
