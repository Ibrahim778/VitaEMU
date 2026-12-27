// The PSP's system devices: system control and the clock dividers, the interrupt controller,
// the four timers, the memory protection (kept, not enforced) and the memory controller.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <utility>

#include "common/bytes.h"
#include "core/device.h"
#include "core/diagnostics.h"
#include "hw/psp/psp_bus.h"
#include "hw/register_list.h"

namespace vitaemu {

namespace pspirq {
inline constexpr unsigned timer0 = 15, system_time = 19, dmacplus = 21, dmac0 = 22, dmac1 = 23, kirk = 24, ge = 25,
                          vblank = 30, lines = 31;
}

// 0xBC300000. Sources are numbered 0 to 63; three words of pending and enable bits.
class PspInterrupts : public Device {
public:
    explicit PspInterrupts(Diagnostics& diag) : diag_(diag) {}

    std::function<void(bool level)> on_output;  // to the core

    void set(unsigned source, bool level);  // a line that follows its device
    void latch(unsigned source);            // a pulse, kept until it is written off

    const char* name() const override { return "PSP interrupt controller"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;
    bool output() const { return output_; }

private:
    std::uint32_t pending(unsigned word) const;  // of the three
    void update();

    Diagnostics& diag_;
    std::uint64_t levels_ = 0, latched_ = 0;
    std::array<std::uint32_t, 3> mask_ = {};
    bool output_ = false;
};

// 0xBC500000: four timers, each counting down from its period.
class PspTimers : public Device {
public:
    static constexpr std::uint64_t kHz = 48'000'000;  // before the prescaler

    PspTimers(PspClock& clock, PspInterrupts& irq, Diagnostics& diag) : clock_(clock), irq_(irq), diag_(diag) {}

    const char* name() const override { return "PSP timers"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    struct Timer {
        std::uint32_t period = 0;  // 22 bits; a round is one more than this
        std::uint32_t left = 0;
        bool interrupt = false, running = false;
        std::uint32_t rounds = 0;  // since the control word was last read, up to 255
        std::uint32_t num = ~0u, den = ~0u;
        Picoseconds base = 0;        // when `counted` was 0
        std::uint64_t counted = 0;   // ticks since base that are in left and rounds
        std::uint64_t p = 0, q = 1;  // a tick is p/q picoseconds
        std::uint64_t event = 0;
    };

    void rate(Timer& t, unsigned n);
    void sync(Timer& t);
    void restart(Timer& t);  // counts from now on
    void arm(unsigned n);
    static std::uint32_t control(const Timer& t);

    PspClock& clock_;
    PspInterrupts& irq_;
    Diagnostics& diag_;
    std::array<Timer, 4> timers_;
};

// 0xBC600000: the kernel's clock, a word that counts up and tells when it reaches another.
class PspSystemTime : public Device {
public:
    PspSystemTime(PspClock& clock, PspInterrupts& irq, Diagnostics& diag) : clock_(clock), irq_(irq), diag_(diag) {}

    const char* name() const override { return "PSP system time"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    bool counts() const { return num_ && den_; }
    std::uint64_t ticks() const;  // since base_
    void restart(std::uint32_t value);
    void arm();

    PspClock& clock_;
    PspInterrupts& irq_;
    Diagnostics& diag_;
    std::uint32_t start_ = 0, compare_ = 0, num_ = 0, den_ = 0;  // start_: the word at base_
    Picoseconds base_ = 0;
    std::uint64_t event_ = 0;
};

// 0xBC100000. The version, resets, clock gates and selects; what only gates a part this
// machine has always on is kept and no more.
class PspSysreg : public Device {
public:
    static constexpr std::uint32_t kVersion = 0xF0000000;

    explicit PspSysreg(Diagnostics& diag) : diag_(diag) { reset(); }

    std::function<void()> on_core_reset;  // the bit "SC" was set
    std::function<void()> on_pll;         // it was set
    // What the PLL gives of its 333 MHz, as a fraction.
    std::pair<std::uint32_t, std::uint32_t> pll() const;
    // What peripheral timer n counts: 7, the lines of the display.
    unsigned timer_source(unsigned n) const { return words_[0x60 / 4] >> 4 * n & 7; }

    // The chip's serial number comes of what is this console's own; without it a read stops.
    void set_serial(ByteSpan console_seed);

    const char* name() const override { return "PSP system control"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    static bool plain(Addr offset);

    Diagnostics& diag_;
    std::array<std::uint32_t, 0x80 / 4> words_ = {};
    std::optional<std::uint64_t> serial_;
};

// 0xBC200000: what the core's clock and the bus's are of the PLL's, num/den in 9 bits each.
class PspDividers : public Device {
public:
    explicit PspDividers(Diagnostics& diag) : diag_(diag) { reset(); }

    std::function<void()> on_change;  // of the core's
    std::uint32_t num() const { return cpu_ >> 16; }
    std::uint32_t den() const { return cpu_ & 0x1FF; }
    std::uint32_t bus_num() const { return bus_ >> 16; }  // the bus's, of half the PLL's clock
    std::uint32_t bus_den() const { return bus_ & 0x1FF; }

    const char* name() const override { return "PSP clock dividers"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    Diagnostics& diag_;
    std::uint32_t cpu_ = 0, bus_ = 0;
};

// 0xBD000000: the write barrier, which is through at once, and a few words.
class PspMemoryControl : public RegisterList {
public:
    PspMemoryControl();
    std::uint32_t read(Addr offset, unsigned size) override;
};

std::shared_ptr<RegisterList> psp_protection();  // 0xBC000000

}  // namespace vitaemu
