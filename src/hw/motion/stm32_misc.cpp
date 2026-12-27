#include "hw/motion/stm32_misc.h"

#include <algorithm>
#include <cstdio>
#include <string>

namespace vitaemu {
namespace {

constexpr std::uint32_t kKey1 = 0x45670123, kKey2 = 0xCDEF89AB;
constexpr std::uint32_t kBusy = 1, kProgramError = 4, kProtectError = 0x10, kDone = 0x20;
constexpr std::uint32_t kProgram = 1, kErase = 2, kGo = 0x40, kLock = 0x80, kErrorInterrupt = 0x400,
                        kDoneInterrupt = 0x1000;
constexpr Picoseconds kEraseTime = 20'000'000'000, kProgramTime = 50'000'000;
constexpr std::uint32_t kPage = 1024;

constexpr std::uint32_t kEnabled = 0x2000, kTransmitter = 8, kTxe = 0x80, kTc = 0x40;

std::string hex(Addr a) {
    char text[12];
    std::snprintf(text, sizeof text, "0x%08X", a);
    return text;
}

}  // namespace

void Stm32Flash::reset() {
    event_.cancel();  // what was under way is lost
    acr_ = 0x30;
    sr_ = ar_ = 0;
    cr_ = kLock;
    keyed_ = false;
    line();
}

void Stm32Flash::line() {
    wires_.irq(4, ((sr_ & kDone) && (cr_ & kDoneInterrupt)) ||
                      ((sr_ & (kProgramError | kProtectError)) && (cr_ & kErrorInterrupt)));
}

void Stm32Flash::program(Addr address, unsigned size, std::uint32_t value) {
    if (address < kWritable || address > kEnd - size) {
        stop("a write at " + hex(address) + ", outside the calibration's pages");
        return;
    }
    if (size != 2 || address % 2) {
        stop("a write at " + hex(address) + " that is not a halfword");
        return;
    }
    if (cr_ & kLock || !(cr_ & kProgram)) {
        stop("a write at " + hex(address) + " without PG");
        return;
    }
    if (sr_ & kBusy) {
        stop("a write at " + hex(address) + " while it is busy");
        return;
    }
    const std::uint32_t o = address - kBase;
    const bool erased = flash_[o] == 0xFF && flash_[o + 1] == 0xFF;
    if (!erased && value) {
        sr_ |= kProgramError;
        line();
        return;
    }
    at_ = address;
    half_ = static_cast<std::uint16_t>(value);
    erasing_ = false;
    sr_ |= kBusy;
    event_.arm(kProgramTime);
}

void Stm32Flash::finish() {
    const std::uint32_t o = at_ - kBase;
    const std::uint32_t size = erasing_ ? kPage : 2;
    if (erasing_) {
        std::fill_n(flash_.begin() + o, kPage, std::uint8_t{0xFF});
    } else {
        flash_[o] &= static_cast<std::uint8_t>(half_);
        flash_[o + 1] &= static_cast<std::uint8_t>(half_ >> 8);
    }
    written_ = true;
    cr_ &= ~kGo;
    sr_ = (sr_ & ~kBusy) | kDone;
    if (on_changed)
        on_changed(at_, size);
    line();
}

std::uint32_t Stm32Flash::load(Addr offset) {
    switch (offset) {
    case 0x00: return acr_;
    case 0x0C: return sr_;
    case 0x10: return cr_;
    default: missing(offset);
    }
}

void Stm32Flash::store(Addr offset, std::uint32_t value) {
    switch (offset) {
    case 0x00:
        // Latency, half cycle and prefetch, which change no time here.
        if (only(offset, value & ~0x20u, 0x1F))
            acr_ = (value & 0x1F) | (value & 0x10 ? 0x20 : 0);
        return;
    case 0x04:
        if (!(cr_ & kLock))
            return;
        if (!keyed_ && value == kKey1) {
            keyed_ = true;
        } else if (keyed_ && value == kKey2) {
            keyed_ = false;
            cr_ &= ~kLock;
        } else {
            stop("a wrong key");
        }
        return;
    case 0x0C:
        if (only(offset, value, kBusy | kProgramError | kProtectError | kDone))
            sr_ &= ~(value & ~kBusy);
        line();
        return;
    case 0x10:
        if (cr_ & kLock)
            return;  // locked, it takes nothing
        // No option bytes and no erase of the whole.
        if (!only(offset, value, kProgram | kErase | kGo | kLock | kErrorInterrupt | kDoneInterrupt))
            return;
        if (sr_ & kBusy) {
            stop("CR is written while it is busy");
            return;
        }
        cr_ = value & ~kGo;
        line();
        if (value & kGo) {
            if (!(value & kErase) || value & kLock) {
                stop("a start without a page to erase");
                return;
            }
            if (ar_ < kWritable || ar_ >= kEnd) {
                stop("an erase at " + hex(ar_) + ", outside the calibration's pages");
                return;
            }
            at_ = ar_ & ~(kPage - 1);
            erasing_ = true;
            cr_ |= kGo;
            sr_ |= kBusy;
            event_.arm(kEraseTime);
        }
        return;
    case 0x14: ar_ = value; return;
    default: missing(offset);
    }
}

void Stm32Iwdg::reset() {
    event_.cancel();
    prescaler_ = 0;
    reload_ = 0xFFF;
    unlocked_ = running_ = false;
}

void Stm32Iwdg::reload() {
    const std::uint64_t divider = std::min(4u << prescaler_, 256u);
    event_.arm(stm32_cycles((reload_ + 1ull) * divider, 40'000));
}

std::uint32_t Stm32Iwdg::load(Addr offset) {
    if (offset == 0x04)
        return prescaler_;
    if (offset == 0x08)
        return reload_;
    missing(offset);
}

void Stm32Iwdg::store(Addr offset, std::uint32_t value) {
    switch (offset) {
    case 0x00:
        unlocked_ = value == 0x5555;
        if (value == 0xCCCC) {
            running_ = true;
        } else if (value != 0xAAAA && value != 0x5555) {
            stop("an unknown key");
            return;
        }
        if (running_ && !unlocked_)
            reload();
        return;
    case 0x04:
        if (only(offset, value, 7) && unlocked_)
            prescaler_ = value;
        return;
    case 0x08:
        if (only(offset, value, 0xFFF) && unlocked_)
            reload_ = value;
        return;
    default: missing(offset);
    }
}

std::uint32_t Stm32Pwr::load(Addr offset) {
    if (offset == 0x00)
        return cr_;
    if (offset == 0x04)
        return 0;  // no wake from standby, no standby, the supply is good
    missing(offset);
}

void Stm32Pwr::store(Addr offset, std::uint32_t value) {
    if (offset != 0x00)
        missing(offset);
    // LPDS, PDDS and the two bits that clear flags.
    if (only(offset, value, 0xF))
        cr_ = value & 3;
}

void Stm32Usart::reset() {
    event_.cancel();
    sr_ = kTxe | kTc;
    brr_ = cr1_ = cr2_ = cr3_ = gtpr_ = 0;
    line();
}

void Stm32Usart::line() { wires_.irq(37, (cr1_ & kEnabled) && (sr_ & cr1_ & (kTxe | kTc))); }

void Stm32Usart::send() {
    // Start, eight bits and a stop bit, at PCLK2 by the divider.
    event_.arm(stm32_cycles(10ull * std::max(brr_, 16u), wires_.clocks.pclk2));
}

void Stm32Usart::sent() {
    if (!(sr_ & kTxe)) {
        sr_ |= kTxe;
        send();
    } else {
        sr_ |= kTc;
    }
    line();
}

std::uint32_t Stm32Usart::load(Addr offset) {
    switch (offset) {
    case 0x00: return sr_;
    case 0x04: return 0;  // nothing ever comes
    case 0x08: return brr_;
    case 0x0C: return cr1_;
    case 0x10: return cr2_;
    case 0x14: return cr3_;
    case 0x18: return gtpr_;
    default: missing(offset);
    }
}

void Stm32Usart::store(Addr offset, std::uint32_t value) {
    switch (offset) {
    case 0x00:
        if (only(offset, value, 0x3FF))
            sr_ &= value | ~(kTc | 0x20u);
        break;
    case 0x04:
        if (!only(offset, value, 0x1FF))
            return;
        if (!(cr1_ & kEnabled) || !(cr1_ & kTransmitter)) {
            stop("data is written while the transmitter is off");
            return;
        }
        ++bytes_;
        sr_ &= ~(kTxe | kTc);
        line();
        if (!event_.armed()) {
            sr_ |= kTxe;  // at once to the shift register
            send();
        }
        break;
    case 0x08:
        if (only(offset, value, 0xFFFF))
            brr_ = value;
        break;
    case 0x0C:
        // Eight bits, no parity; the interrupts of the two ways.
        if (only(offset, value, kEnabled | 0xEC))
            cr1_ = value;
        break;
    case 0x10:
        if (only(offset, value, 0))
            cr2_ = value;
        break;
    case 0x14:
        if (only(offset, value, 0))
            cr3_ = value;
        break;
    case 0x18:
        if (only(offset, value, 0))
            gtpr_ = value;
        break;
    default: missing(offset);
    }
    line();
}

}  // namespace vitaemu
