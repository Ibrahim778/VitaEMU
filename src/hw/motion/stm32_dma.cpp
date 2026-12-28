#include "hw/motion/stm32_dma.h"

#include <string>

namespace vitaemu {
namespace {

constexpr std::uint32_t kEnable = 1, kComplete = 2, kHalf = 4, kError = 8, kFromMemory = 0x10, kCircular = 0x20,
                        kMemoryUp = 0x80;

}  // namespace

void Stm32Dma::reset() {
    channels_ = {};
    isr_ = 0;
    for (unsigned n = 1; n <= 7; ++n)
        line(n);
}

bool Stm32Dma::ready(unsigned channel, Addr peripheral, bool to_memory) {
    const Channel& c = channels_[channel - 1];
    if (!(c.ccr & kEnable) || !c.count || (clocked && !clocked()))
        return false;
    if (c.peripheral != peripheral || !(c.ccr & kFromMemory) != to_memory) {
        stop("channel " + std::to_string(channel) + " is not set up for the request that comes to it");
        return false;
    }
    return true;
}

std::uint8_t* Stm32Dma::step(unsigned channel, unsigned& size, bool write) {
    Channel& c = channels_[channel - 1];
    size = 1u << (c.ccr >> 8 & 3);
    std::uint8_t* p = memory_(c.at, size, write);
    if (!p)
        stop("channel " + std::to_string(channel) + " points at no memory it can use");
    return p;
}

void Stm32Dma::put(unsigned channel, std::uint32_t value) {
    unsigned size = 0;
    if (std::uint8_t* p = step(channel, size, true)) {
        for (unsigned i = 0; i < size; ++i)
            p[i] = static_cast<std::uint8_t>(value >> 8 * i);
    }
    done(channel);
}

std::uint32_t Stm32Dma::take(unsigned channel) {
    unsigned size = 0;
    std::uint32_t value = 0;
    if (const std::uint8_t* p = step(channel, size, false)) {
        for (unsigned i = 0; i < size; ++i)
            value |= std::uint32_t{p[i]} << 8 * i;
    }
    done(channel);
    return value;
}

void Stm32Dma::done(unsigned channel) {
    Channel& c = channels_[channel - 1];
    const unsigned shift = 4 * (channel - 1);
    if (c.ccr & kMemoryUp)
        c.at += 1u << (c.ccr >> 8 & 3);
    --c.count;
    if (c.count == c.reload / 2)
        isr_ |= (kHalf | 1u) << shift;
    if (!c.count) {
        isr_ |= (kComplete | 1u) << shift;
        if (c.ccr & kCircular) {
            c.count = c.reload;
            c.at = c.memory;
        }
    }
    line(channel);
}

void Stm32Dma::line(unsigned channel) {
    const std::uint32_t flags = isr_ >> 4 * (channel - 1);
    const std::uint32_t enables = channels_[channel - 1].ccr;
    wires_.irq(10 + channel, (flags & enables & (kComplete | kHalf | kError)) != 0);
}

std::uint32_t Stm32Dma::load(Addr offset) {
    if (offset == 0x00)
        return isr_;
    if (offset == 0x04)
        return 0;
    const unsigned n = (offset - 0x08) / 0x14;
    const unsigned r = (offset - 0x08) % 0x14;
    if (offset < 0x08 || n >= 7)
        missing(offset);
    const Channel& c = channels_[n];
    switch (r) {
    case 0x0: return c.ccr;
    case 0x4: return c.count;
    case 0x8: return c.peripheral;
    case 0xC: return c.memory;
    default: missing(offset);
    }
}

void Stm32Dma::store(Addr offset, std::uint32_t value) {
    if (offset == 0x04) {
        if (!only(offset, value, 0x0FFFFFFF))
            return;
        for (unsigned n = 0; n < 7; ++n) {
            std::uint32_t clear = value >> 4 * n & 0xF;
            if (clear & 1)
                clear = 0xF;
            isr_ &= ~(clear << 4 * n);
            if (!(isr_ >> 4 * n & (kComplete | kHalf | kError)))
                isr_ &= ~(1u << 4 * n);
            line(n + 1);
        }
        return;
    }
    const unsigned n = (offset - 0x08) / 0x14;
    const unsigned r = (offset - 0x08) % 0x14;
    if (offset < 0x08 || n >= 7 || r > 0xC)
        missing(offset);
    Channel& c = channels_[n];
    const bool enabled = c.ccr & kEnable;
    switch (r) {
    case 0x0: {
        // No memory to memory, no peripheral address that moves; both sides one size.
        if (!only(offset, value, 0x3FBF))
            return;
        if (value & kEnable && ((value >> 8 & 3) != (value >> 10 & 3) || (value >> 8 & 3) == 3)) {
            stop("channel " + std::to_string(n + 1) + " with two sizes of data");
            return;
        }
        c.ccr = value;
        line(n + 1);
        if (!enabled && value & kEnable) {
            c.at = c.memory;
            if (on_enable)
                on_enable(n + 1);
        }
        return;
    }
    // The rest cannot be written while the channel is on.
    case 0x4:
        if (!enabled && only(offset, value, 0xFFFF))
            c.count = c.reload = value;
        return;
    case 0x8:
        if (!enabled)
            c.peripheral = value;
        return;
    default:
        if (!enabled)
            c.memory = value;
        return;
    }
}

}  // namespace vitaemu
