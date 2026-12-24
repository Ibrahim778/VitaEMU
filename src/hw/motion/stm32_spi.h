// SPI2, the chip's end of the host link: a slave, eight bits at a time, by DMA both ways.
#pragma once

#include <cstdint>

#include "hw/motion/stm32_block.h"
#include "hw/motion/stm32_dma.h"

namespace vitaemu {

class Stm32Spi : public Stm32Block {  // 0x40003800
public:
    Stm32Spi(Stm32Wires& wires, Stm32Dma& dma) : Stm32Block(wires, "SPI2", true), dma_(dma) {}

    // A byte of the master's, which sends the least significant bit first, against ours.
    std::uint8_t exchange(std::uint8_t byte);
    void pump();  // serves what asks for DMA
    void reset() override;

private:
    std::uint32_t load(Addr offset) override;
    void store(Addr offset, std::uint32_t value) override;
    void line();

    Stm32Dma& dma_;
    std::uint32_t cr1_ = 0, cr2_ = 0, sr_ = 2, crc_ = 7, i2s_ = 0;
    std::uint8_t tx_ = 0, rx_ = 0, last_ = 0xFF;
};

}  // namespace vitaemu
