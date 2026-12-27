// The converter's scan and the timer that starts it. The scan's end is one event: its
// samples then go to memory together, `scan_time` after the trigger.
#pragma once

#include <array>
#include <cstdint>
#include <functional>

#include "hw/motion/stm32_block.h"
#include "hw/motion/stm32_dma.h"

namespace vitaemu {

class Stm32Adc : public Stm32Block {  // ADC1, 0x40012400
public:
    Stm32Adc(Stm32Wires& wires, Stm32Dma& dma)
        : Stm32Block(wires, "ADC1"), dma_(dma), calibrated_(wires, [this] { cr2_ &= ~4u; }) {}

    void take_time() { timed_ = true; }  // a calibration is not over at once
    std::function<void()> begin_scan;
    std::function<std::uint16_t(unsigned channel)> convert;  // std::out_of_range: nothing is wired there

    Picoseconds scan_time() const;
    void triggered();  // by TIM1's channel 3; at the end of the scan it starts
    void reset() override;

private:
    std::uint32_t load(Addr offset) override;
    void store(Addr offset, std::uint32_t value) override;
    unsigned channels() const { return (sqr_[0] >> 20 & 0xF) + 1; }
    unsigned channel(unsigned rank) const;
    void line();

    Stm32Dma& dma_;
    Stm32Event calibrated_;
    bool timed_ = false;
    std::uint32_t sr_ = 0, cr1_ = 0, cr2_ = 0, smpr_[2] = {}, sqr_[3] = {}, dr_ = 0;
};

class Stm32Adc2 : public Stm32Block {  // 0x40012800: only looked at by the shared interrupt
public:
    explicit Stm32Adc2(Stm32Wires& wires) : Stm32Block(wires, "ADC2") {}

private:
    std::uint32_t load(Addr offset) override {
        if (offset != 0x00 && offset != 0x04)
            missing(offset);
        return 0;
    }
    void store(Addr offset, std::uint32_t /*value*/) override { missing(offset); }
};

class Stm32Tim1 : public Stm32Block {  // 0x40012C00
public:
    Stm32Tim1(Stm32Wires& wires, Stm32Adc& adc)
        : Stm32Block(wires, "TIM1", true), adc_(adc), event_(wires, [this] { scan(); }) {}

    // Around every change of what it counts with; `resume` counts only if it may.
    void halt();
    void resume();
    std::function<bool()> frozen;  // the chip is in STOP
    void reset() override;

private:
    std::uint32_t load(Addr offset) override;
    void store(Addr offset, std::uint32_t value) override;
    void apply(Addr offset, std::uint32_t value);
    Picoseconds tick() const { return stm32_cycles(psc_ + 1ull, wires_.clocks.timclk); }
    void scan();

    Stm32Adc& adc_;
    Stm32Event event_;
    std::uint32_t cr1_ = 0, cr2_ = 0, smcr_ = 0, dier_ = 0, sr_ = 0, ccmr2_ = 0, ccer_ = 0, psc_ = 0, arr_ = 0xFFFF,
                  ccr3_ = 0, rcr_ = 0, bdtr_ = 0;
    std::uint32_t count_ = 0;           // at `since_`
    Picoseconds since_ = 0, next_ = 0;  // next_: the trigger that is waited for
    bool running_ = false;
};

}  // namespace vitaemu
