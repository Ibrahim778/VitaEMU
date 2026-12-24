// DMA1, whose seven channels move the samples, the host's frames and the compass's bytes.
// A request is served at once. Of DMA2 the chip's program only clears the flags.
#pragma once

#include <array>
#include <cstdint>
#include <functional>

#include "hw/motion/stm32_block.h"

namespace vitaemu {

class Stm32Dma : public Stm32Block {  // 0x40020000
public:
    // `memory`: the bytes at an address, or nullptr where nothing can be moved.
    Stm32Dma(Stm32Wires& wires, std::function<std::uint8_t*(Addr, unsigned size, bool write)> memory)
        : Stm32Block(wires, "DMA1"), memory_(std::move(memory)) {}

    std::function<void(unsigned channel)> on_enable;  // channels count from 1

    // Whether the channel would serve a request of the register at `peripheral` now.
    bool ready(unsigned channel, Addr peripheral, bool to_memory);
    // For a channel that is ready.
    void put(unsigned channel, std::uint32_t value);
    std::uint32_t take(unsigned channel);
    std::uint32_t remaining(unsigned channel) const { return channels_[channel - 1].count; }

    void reset() override;

private:
    struct Channel {
        std::uint32_t ccr = 0, count = 0, reload = 0, peripheral = 0, memory = 0, at = 0;
    };
    std::uint32_t load(Addr offset) override;
    void store(Addr offset, std::uint32_t value) override;
    std::uint8_t* step(unsigned channel, unsigned& size, bool write);
    void done(unsigned channel);
    void line(unsigned channel);

    std::function<std::uint8_t*(Addr, unsigned, bool)> memory_;
    std::array<Channel, 7> channels_{};
    std::uint32_t isr_ = 0;
};

class Stm32Dma2 : public Stm32Block {  // 0x40020400
public:
    explicit Stm32Dma2(Stm32Wires& wires) : Stm32Block(wires, "DMA2") {}

private:
    std::uint32_t load(Addr offset) override {
        if (offset != 0x04)
            missing(offset);
        return 0;
    }
    void store(Addr offset, std::uint32_t value) override {
        if (offset != 0x04)
            missing(offset);
        only(offset, value, 0x000FFFFF);
    }
};

}  // namespace vitaemu
