#include "hw/motion/stm32_rcc.h"

#include <algorithm>

namespace vitaemu {
namespace {

constexpr std::uint32_t kHsi = 8'000'000, kHse = 24'000'000;
constexpr std::uint32_t kHsiOn = 1, kHsiReady = 2, kHseOn = 1u << 16, kHseReady = 1u << 17, kPllOn = 1u << 24,
                        kPllReady = 1u << 25;
constexpr std::uint32_t kPllSource = 1u << 16, kPllXtPre = 1u << 17;
// DMA1, DMA2, SRAM, FLITF
constexpr std::uint32_t kAhb = 0x17;
// AFIO, GPIO A-G, ADC1, ADC2, TIM1, SPI1, USART1
constexpr std::uint32_t kApb2 = 0x5FFD;
// TIM2-4, SPI2, USART2-3, I2C1-2, USB, PWR
constexpr std::uint32_t kApb1 = 0x10E64007;
// By the number of a bus's enable register.
constexpr std::uint32_t kEnableBits[] = {kAhb, kApb2, kApb1};

// CR's bits of the oscillator or PLL that SW chooses.
std::uint32_t on_bit(std::uint32_t source) {
    if (source == 0)
        return kHsiOn;
    return source == 1 ? kHseOn : kPllOn;
}
std::uint32_t ready_bit(std::uint32_t source) {
    if (source == 0)
        return kHsiReady;
    return source == 1 ? kHseReady : kPllReady;
}

}  // namespace

bool Stm32Rcc::enabled(Stm32Gate gate) const {
    const auto n = static_cast<unsigned>(gate);
    return enables_[n / 32] >> n % 32 & 1;
}

// `next`: the register as it is written, without the bits that only the chip sets.
void Stm32Rcc::Source::set(std::uint32_t next, bool timed) {
    if (!(next & on)) {
        event.cancel();
        reg &= ~(on | ready);
    } else if (!(reg & on)) {
        reg |= on;
        if (timed) {
            event.arm(takes);
        } else {
            reg |= ready;
        }
    }
}

void Stm32Rcc::reset() {
    for (Source* const s : {&hsi_, &hse_, &pll_, &lsi_})
        s->event.cancel();
    cr_ = 0x83;  // the internal oscillator, its trim at the middle
    cfgr_ = cfgr2_ = csr_ = 0;
    resets_[0] = resets_[1] = 0;
    enables_[0] = 0x14;
    enables_[1] = enables_[2] = 0;
    update();
}

void Stm32Rcc::leave_stop() {
    change([this] {
        hse_.set(0, timed_);
        pll_.set(0, timed_);
        hsi_.event.cancel();
        cr_ |= kHsiOn | kHsiReady;
        cfgr_ &= ~0xFu;
    });
}

void Stm32Rcc::update() {
    std::uint32_t system = kHsi;
    switch (cfgr_ & 3) {
    case 1: system = kHse; break;
    case 2: {
        const std::uint32_t in = cfgr_ & kPllSource ? kHse / ((cfgr2_ & 0xF) + 1) : kHsi / 2;
        system = in * std::min((cfgr_ >> 18 & 0xF) + 2, 16u);
        break;
    }
    default: break;  // the internal oscillator
    }
    constexpr unsigned kAhbShift[16] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 2, 3, 4, 6, 7, 8, 9};
    constexpr unsigned kApbShift[8] = {0, 0, 0, 0, 1, 2, 3, 4};
    clocks_.hclk = system >> kAhbShift[cfgr_ >> 4 & 0xF];
    const unsigned apb1 = kApbShift[cfgr_ >> 8 & 7];
    const unsigned apb2 = kApbShift[cfgr_ >> 11 & 7];
    clocks_.pclk1 = clocks_.hclk >> apb1;
    clocks_.pclk2 = clocks_.hclk >> apb2;
    clocks_.timclk = apb2 ? clocks_.pclk2 * 2 : clocks_.pclk2;  // timers run at twice a divided APB
    clocks_.adcclk = clocks_.pclk2 / (2 * ((cfgr_ >> 14 & 3) + 1));
}

void Stm32Rcc::change(std::function<void()> apply) {
    wires_.later([this, apply = std::move(apply)] {
        if (before_change)
            before_change();
        apply();
        update();
        if (after_change)
            after_change();
    });
}

std::uint32_t Stm32Rcc::load(Addr offset) {
    switch (offset) {
    case 0x00: return cr_;
    case 0x04: return cfgr_ | (cfgr_ & 3) << 2;  // the switch follows at once
    case 0x08: return 0;
    case 0x0C: return resets_[0];
    case 0x10: return resets_[1];
    case 0x14: return enables_[0];
    case 0x18: return enables_[1];
    case 0x1C: return enables_[2];
    case 0x20: return 0;
    case 0x24: return csr_ | flags_;
    case 0x2C: return cfgr2_;
    default: missing(offset);
    }
}

void Stm32Rcc::store(Addr offset, std::uint32_t value) {
    switch (offset) {
    case 0x00: {
        // HSI and its trim, HSE, PLL; bypass and the clock security system stay off.
        if (!only(offset, value & ~(kHsiReady | kHseReady | kPllReady | 0xFF00u), kHsiOn | 0xF8u | kHseOn | kPllOn))
            return;
        if (!(value & on_bit(cfgr_ & 3))) {
            stop("the clock in use is switched off");
            return;
        }
        cr_ = (cr_ & ~0xF8u) | (value & 0xF8u);
        for (Source* const s : {&hsi_, &hse_, &pll_})
            s->set(value, timed_);
        return;
    }
    case 0x04: {
        // SW, HPRE, PPRE1, PPRE2, ADCPRE, PLLSRC, PLLXTPRE, PLLMUL, USBPRE; no clock output.
        if (!only(offset, value & ~0xCu, 0x007FFFF3))
            return;
        const std::uint32_t source = value & 3;
        if (source == 3 || !(cr_ & ready_bit(source))) {
            stop("a system clock that is not running is chosen");
            return;
        }
        if (cr_ & kPllOn && (value ^ cfgr_) & 0x003F0000) {
            stop("the PLL is set up while it runs");
            return;
        }
        change([this, value] {
            cfgr_ = value & 0x007FFFF3;
            cfgr2_ = (cfgr2_ & ~1u) | (value & kPllXtPre ? 1 : 0);  // the same bit on the value line
        });
        return;
    }
    case 0x08:
        only(offset, value, 0x009F001F & ~0x1F00u);  // flags are cleared; no interrupt of RCC
        return;
    case 0x0C:
    case 0x10: {
        const unsigned bus = offset == 0x0C ? 1 : 2;
        if (!only(offset, value, bus == 1 ? kApb2 : kApb1))
            return;
        const std::uint32_t rising = value & ~resets_[bus - 1];
        resets_[bus - 1] = value;
        for (unsigned bit = 0; bit < 32; ++bit) {
            if (rising >> bit & 1 && on_reset)
                on_reset(static_cast<Stm32Gate>(bus * 32 + bit));
        }
        return;
    }
    case 0x14:
    case 0x18:
    case 0x1C: {
        const unsigned bus = (offset - 0x14) / 4;
        if (!only(offset, value, kEnableBits[bus]) || enables_[bus] == value)
            return;
        // The timer counts only with its clock: a change is a change of its clock.
        if (bus == 1 && (value ^ enables_[1]) >> 11 & 1) {
            if (before_change)
                wires_.later(before_change);
            enables_[bus] = value;
            if (after_change)
                wires_.later(after_change);
        } else {
            enables_[bus] = value;
        }
        return;
    }
    case 0x20:
        only(offset, value, 0);  // the backup domain's, which needs PWR's permission
        return;
    case 0x24:
        if (!only(offset, value & ~0xFC000002u, 1u | 1u << 24))
            return;
        lsi_.set(value, timed_);
        if (value >> 24 & 1)
            flags_ = 0;
        return;
    case 0x2C:
        if (!only(offset, value, 0xF))
            return;
        if (cr_ & kPllOn && value != cfgr2_) {
            stop("the PLL's divider is set while it runs");
            return;
        }
        change([this, value] {
            cfgr2_ = value;
            cfgr_ = (cfgr_ & ~kPllXtPre) | (value & 1 ? kPllXtPre : 0);
        });
        return;
    default: missing(offset);
    }
}

}  // namespace vitaemu
