// The motion sensor chip with everything around it: an STM32F10x that runs its own firmware,
// the sensors at its converter and the compass on its I2C bus. The syscon holds its reset and
// its power, the ARM talks to it over SPI 1. It has a clock of its own, and whoever looks at
// it catches it up first.
#pragma once

#include <cstdint>
#include <functional>
#include <memory>

#include "common/bytes.h"
#include "core/bus.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "cpu/cortexm/cortex_m3.h"
#include "hw/board/controls.h"
#include "hw/motion/motion_pose.h"
#include "hw/soc/spi_master.h"

namespace vitaemu {

class MotionBoard {
public:
    static constexpr std::size_t kFlashSize = 0x10000;

    // Off, and held in reset.
    MotionBoard(Bytes flash, Diagnostics& diagnostics);
    ~MotionBoard();
    MotionBoard(const MotionBoard&) = delete;
    MotionBoard& operator=(const MotionBoard&) = delete;
    MotionBoard(MotionBoard&&) = delete;
    MotionBoard& operator=(MotionBoard&&) = delete;

    // Its oscillators, its PLL and the converter's calibration take their time from now on, and so
    // does it to start after its supply and to wake from STOP (docs/STANDINS.md, 210).
    void take_time();

    bool run_until(Picoseconds time);  // false once the run has stopped
    Picoseconds now() const;
    // Off, held or in STOP: nothing happens before somebody does something to it.
    bool idle() const;

    void set_power(bool on);
    void set_reset(bool held);
    void set_program_select(bool high);  // looked at when the reset ends
    bool host_line() const;              // to the ARM
    void on_host_line(std::function<void(bool)> line);
    SpiDevice& host();  // the ARM's side of the frames; caught up by the caller
    void set_motion(const Controls::Motion& motion);
    ConsoleAxes axes();  // how the console is held at now()

    ByteSpan flash() const;
    bool flash_written() const;  // since it was made
    std::uint64_t instructions() const;

    // For tests, which work the blocks without a program.
    Bus& bus();
    CortexM3& cpu();
    Scheduler& scheduler();
    bool irq_line(unsigned line) const;  // as the blocks hold the processor's interrupt lines
    void enter_stop();                   // what a WFI with SLEEPDEEP does

private:
    struct Chip;
    std::unique_ptr<Chip> chip_;
};

}  // namespace vitaemu
