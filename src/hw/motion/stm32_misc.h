// The flash controller, the independent watchdog, the power control and USART1.
#pragma once

#include <cstdint>
#include <functional>
#include <span>

#include "hw/motion/stm32_block.h"

namespace vitaemu {

// A page erases in 20 ms and a halfword programs in 50 us (docs/STANDINS.md, 210). Only
// the calibration's pages can be written.
class Stm32Flash : public Stm32Block {  // 0x40022000
public:
    static constexpr Addr kBase = 0x08000000, kWritable = 0x0800F400, kEnd = 0x08010000;

    Stm32Flash(Stm32Wires& wires, std::span<std::uint8_t> flash)
        : Stm32Block(wires, "FLASH"), flash_(flash), event_(wires, [this] { finish(); }) {}

    std::function<void(Addr address, std::uint32_t size)> on_changed;
    void program(Addr address, unsigned size, std::uint32_t value);  // a write into the array
    bool written() const { return written_; }
    void reset() override;

private:
    std::uint32_t load(Addr offset) override;
    void store(Addr offset, std::uint32_t value) override;
    void finish();
    void line();

    std::span<std::uint8_t> flash_;
    Stm32Event event_;
    std::uint32_t acr_ = 0x30, sr_ = 0, cr_ = 0x80, ar_ = 0;
    Addr at_ = 0;
    std::uint16_t half_ = 0;
    bool keyed_ = false, erasing_ = false, written_ = false;
};

class Stm32Iwdg : public Stm32Block {  // 0x40003000; it has a clock of its own, 40 kHz
public:
    explicit Stm32Iwdg(Stm32Wires& wires) : Stm32Block(wires, "IWDG"), event_(wires, [this] { on_expire(); }) {}

    std::function<void()> on_expire;
    bool running() const { return running_; }
    void reset() override;

private:
    std::uint32_t load(Addr offset) override;
    void store(Addr offset, std::uint32_t value) override;
    void reload();

    Stm32Event event_;
    std::uint32_t prescaler_ = 0, reload_ = 0xFFF;
    bool unlocked_ = false, running_ = false;
};

class Stm32Pwr : public Stm32Block {  // 0x40007000
public:
    // The program never gives it its clock: its writes are then lost, as on the chip.
    explicit Stm32Pwr(Stm32Wires& wires) : Stm32Block(wires, "PWR", false, true) {}
    bool standby() const { return cr_ & 2; }    // and not STOP, when the processor sleeps deeply
    bool low_power() const { return cr_ & 1; }  // the regulator in STOP
    void reset() override { cr_ = 0; }

private:
    std::uint32_t load(Addr offset) override;
    void store(Addr offset, std::uint32_t value) override;

    std::uint32_t cr_ = 0;
};

// Transmit only. What it sends is text of the firmware: counted and dropped.
class Stm32Usart : public Stm32Block {  // 0x40013800
public:
    explicit Stm32Usart(Stm32Wires& wires) : Stm32Block(wires, "USART1", true), event_(wires, [this] { sent(); }) {}

    std::uint64_t bytes() const { return bytes_; }
    void reset() override;

private:
    std::uint32_t load(Addr offset) override;
    void store(Addr offset, std::uint32_t value) override;
    void send();
    void sent();
    void line();

    Stm32Event event_;
    std::uint32_t sr_ = 0xC0, brr_ = 0, cr1_ = 0, cr2_ = 0, cr3_ = 0, gtpr_ = 0;
    std::uint64_t bytes_ = 0;
};

}  // namespace vitaemu
