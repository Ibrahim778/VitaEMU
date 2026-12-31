#include "hw/motion/stm32_spi.h"

namespace vitaemu {
namespace {

constexpr std::uint32_t kPhase = 1, kPolarity = 2, kMaster = 4, kEnabled = 0x40, kLsbFirst = 0x80, kSelected = 0x100,
                        kSoftware = 0x200;
constexpr std::uint32_t kRxDma = 1, kTxDma = 2, kErrorInterrupt = 0x20;
constexpr std::uint32_t kReceived = 1, kSendEmpty = 2, kOverrun = 0x40;
constexpr Addr kDataRegister = 0x4000380C;

std::uint8_t turned(std::uint8_t b) {
    std::uint8_t r = 0;
    for (unsigned i = 0; i < 8; ++i)
        r = static_cast<std::uint8_t>(r << 1 | (b >> i & 1));
    return r;
}

}  // namespace

void Stm32Spi::reset() {
    cr1_ = cr2_ = i2s_ = 0;
    sr_ = kSendEmpty;
    crc_ = 7;
    tx_ = rx_ = 0;
    last_ = 0xFF;
    line();
}

void Stm32Spi::line() { wires_.irq(36, (cr2_ & kErrorInterrupt) && (sr_ & kOverrun)); }

void Stm32Spi::pump() {
    if (cr2_ & kRxDma && sr_ & kReceived && dma_.ready(4, kDataRegister, true)) {
        dma_.put(4, rx_);
        sr_ &= ~kReceived;
    }
    if (cr1_ & kEnabled && cr2_ & kTxDma && sr_ & kSendEmpty && dma_.ready(5, kDataRegister, false)) {
        tx_ = static_cast<std::uint8_t>(dma_.take(5));
        sr_ &= ~kSendEmpty;
    }
    line();
}

std::uint8_t Stm32Spi::exchange(std::uint8_t byte) {
    // Off, not selected, or in a clock mode that is not the link's, it does not answer.
    if (!(cr1_ & kEnabled) || cr1_ & (kMaster | kSelected) || !(cr1_ & kSoftware) || (clocked && !clocked()))
        return 0xFF;
    if ((cr1_ & (kPhase | kPolarity)) != (kPhase | kPolarity)) {
        stop("a clock mode other than the host's");
        return 0xFF;
    }
    // The byte in DR goes to the shift register with the first clock, and DR is free.
    if (!(sr_ & kSendEmpty)) {
        last_ = tx_;
        sr_ |= kSendEmpty;
        pump();
    }
    const std::uint8_t out = last_;
    const std::uint8_t in = cr1_ & kLsbFirst ? byte : turned(byte);
    if (sr_ & kReceived) {
        sr_ |= kOverrun;  // the new byte is lost
    } else {
        rx_ = in;
        sr_ |= kReceived;
    }
    pump();
    return cr1_ & kLsbFirst ? out : turned(out);
}

std::uint32_t Stm32Spi::load(Addr offset) {
    switch (offset) {
    case 0x00: return cr1_;
    case 0x04: return cr2_;
    case 0x08: return sr_;
    case 0x0C: sr_ &= ~kReceived; return rx_;
    case 0x10: return crc_;
    case 0x1C: return i2s_;
    default: missing(offset);
    }
}

void Stm32Spi::store(Addr offset, std::uint32_t value) {
    switch (offset) {
    case 0x00:
        // Eight bits, two lines, no CRC.
        if (!only(offset, value, kPhase | kPolarity | kMaster | 0x38 | kEnabled | kLsbFirst | kSelected | kSoftware))
            return;
        cr1_ = value;
        break;
    case 0x04:
        if (!only(offset, value, kRxDma | kTxDma | kErrorInterrupt))
            return;
        cr2_ = value;
        break;
    case 0x0C:
        if (!only(offset, value, 0xFF))
            return;
        tx_ = static_cast<std::uint8_t>(value);
        sr_ &= ~kSendEmpty;
        break;
    case 0x10:
        if (only(offset, value, 0xFFFF))
            crc_ = value;  // for a CRC that is never on
        return;
    case 0x1C:
        if (only(offset, value, 0))
            i2s_ = value;
        return;
    default: missing(offset);
    }
    pump();
}

}  // namespace vitaemu
