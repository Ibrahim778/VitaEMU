// The PSP's picture on its way out. The LCD controller counts lines at its dot clock and
// raises the vertical blank; on the ARM's side the LCD DMA catches the 480x272 picture it is
// fed with into the ARM's memory, once a frame.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <map>
#include <vector>

#include "core/device.h"
#include "core/diagnostics.h"
#include "hw/psp/psp_bus.h"
#include "hw/psp/psp_dma.h"
#include "hw/psp/psp_system.h"

namespace vitaemu {

// 0xBE140000.
class PspLcdc : public Device {
public:
    // Three clocks of 9 MHz to a pixel: the driver gives the widths in these.
    static constexpr std::uint64_t kDotHz = 27'000'000;

    PspLcdc(PspClock& clock, PspInterrupts& irq, Diagnostics& diag) : clock_(clock), irq_(irq), diag_(diag) {}

    std::function<void()> on_vblank;  // a frame has gone out

    // The lines begun since power-on, and how many of them there were at the last vertical
    // sync.
    std::uint64_t line_count() const { return count_at(false); }
    std::uint64_t line_count_at_sync() const { return count_at(true); }

    const char* name() const override { return "PSP LCD controller"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    std::uint32_t reg(Addr offset) const { return words_[offset / 4]; }
    std::uint64_t line_dots() const;  // 0x10 to 0x1C
    std::uint64_t lines() const;      // 0x20 to 0x2C
    void schedule();                  // the next vertical blank
    Picoseconds time_of(std::uint64_t dot) const;
    std::uint64_t count_at(bool sync) const;

    PspClock& clock_;
    PspInterrupts& irq_;
    Diagnostics& diag_;
    std::array<std::uint32_t, 0x204 / 4> words_ = {};
    Picoseconds started_ = 0;
    std::uint64_t frame_ = 0;  // the dot the present frame began at, from started_
    std::uint64_t event_ = 0;
    bool blank_seen_ = false;
    std::uint64_t lines_before_ = 0, sync_before_ = 0;  // when it was last switched on
};

// 0xBE740000: timer 1 of the peripheral timers, set as the display driver sets it, and only
// so: it counts the LCD controller's lines, and keeps the count of each vertical sync.
class PspLineTimer : public Device {
public:
    // `source` is what system control's clock select has for this timer.
    PspLineTimer(PspLcdc& lcdc, std::function<unsigned()> source, Diagnostics& diag)
        : lcdc_(lcdc), source_(std::move(source)), diag_(diag) {}

    const char* name() const override { return "PSP line timer"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    static constexpr unsigned kLines = 7;  // the clock select's value for the lines
    static constexpr std::uint32_t kMode = 0x20201;

    PspLcdc& lcdc_;
    std::function<unsigned()> source_;
    Diagnostics& diag_;
    std::uint32_t control_ = 0, limit_ = 0;
    std::uint64_t base_ = 0;
    bool running_ = false;
};

// 0xE5071000, the ARM's.
class PspLcdDma : public Device {
public:
    static constexpr std::uint32_t kWidth = 480, kHeight = 272;

    PspLcdDma(PspBus& bus, std::vector<PspBus::Memory> memory, Diagnostics& diag)
        : bus_(bus), memory_(std::move(memory)), diag_(diag) {}

    std::function<void()> on_picture;  // one is in the buffer

    // Takes the frame the display is fed with, if the DMA is running.
    void capture(const PspFrame& frame);
    bool running() const { return running_; }

    const char* name() const override { return "PSP LCD DMA"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    std::uint32_t reg(Addr offset) const;

    PspBus& bus_;
    std::vector<PspBus::Memory> memory_;
    Diagnostics& diag_;
    std::map<Addr, std::uint32_t> words_;
    bool running_ = false;
};

}  // namespace vitaemu
