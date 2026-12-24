// Reset and clock control, with the value line's second configuration register. The
// oscillators and the PLL are ready at once (docs/STANDINS.md row 207).
#pragma once

#include <cstdint>
#include <functional>

#include "hw/motion/stm32_block.h"

namespace vitaemu {

// The bit of a block in the enable and reset registers: AHB 0, APB2 1, APB1 2, times 32.
enum class Stm32Gate : unsigned {
    Dma1 = 0, Dma2 = 1,
    Afio = 32, GpioA = 34, Adc1 = 41, Adc2 = 42, Tim1 = 43, Usart1 = 46,
    Spi2 = 78, I2c1 = 85, Pwr = 92,
};

class Stm32Rcc : public Stm32Block {  // 0x40021000
public:
    // The reset flags of CSR.
    static constexpr std::uint32_t kPinReset = 1u << 26, kPowerReset = 1u << 27, kSoftwareReset = 1u << 28, kWatchdogReset = 1u << 29;

    // `clocks` is what it keeps up to date.
    Stm32Rcc(Stm32Wires& wires, Stm32Clocks& clocks) : Stm32Block(wires, "RCC"), clocks_(clocks) { reset(); }

    bool enabled(Stm32Gate gate) const;
    std::function<void()> before_change, after_change;  // around a change of a clock
    std::function<void(Stm32Gate)> on_reset;

    void reset() override;                     // the reset flags stay
    void power_lost() { flags_ = 0; }
    void set_reset_flags(std::uint32_t more) { flags_ |= more; }
    void leave_stop();                         // on the internal oscillator

private:
    std::uint32_t load(Addr offset) override;
    void store(Addr offset, std::uint32_t value) override;
    void change(std::function<void()> apply);
    void update();

    Stm32Clocks& clocks_;
    std::uint32_t cr_ = 0, cfgr_ = 0, cfgr2_ = 0, resets_[2] = {}, enables_[3] = {}, csr_ = 0, flags_ = 0;
};

}  // namespace vitaemu
