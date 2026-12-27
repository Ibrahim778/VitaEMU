#include "hw/motion/stm32_adc.h"

#include <algorithm>
#include <stdexcept>
#include <string>

namespace vitaemu {
namespace {

constexpr std::uint32_t kEoc = 2, kScan = 0x100, kEocInterrupt = 0x20;
constexpr std::uint32_t kOn = 1, kCalibrate = 4, kResetCalibration = 8, kDma = 0x100, kExternal = 1u << 20,
                        kTemperature = 1u << 23;
constexpr std::uint64_t kCalibration = 83;  // clocks of the converter
constexpr std::uint32_t kTim1Cc3 = 2u << 17;
constexpr Addr kDataRegister = 0x4001244C;
constexpr unsigned kTemperatureChannel = 16;
// Sample time and the 12.5 of the conversion, in half clocks.
constexpr unsigned kHalves[8] = {28, 40, 52, 82, 108, 136, 168, 504};

constexpr std::uint32_t kCounting = 1, kBufferedReload = 0x80;
constexpr std::uint32_t kChannel3Out = 0x100, kMainOutput = 0x8000;

}  // namespace

void Stm32Adc::reset() {
    calibrated_.cancel();
    sr_ = cr1_ = cr2_ = smpr_[0] = smpr_[1] = sqr_[0] = sqr_[1] = sqr_[2] = dr_ = 0;
    line();
}

unsigned Stm32Adc::channel(unsigned rank) const {
    const unsigned word = 2 - std::min(rank / 6, 2u);  // SQR3 has the first six, then SQR2, then SQR1
    return sqr_[word] >> 5 * (rank % 6) & 0x1F;
}

Picoseconds Stm32Adc::scan_time() const {
    std::uint64_t halves = 0;
    for (unsigned rank = 0; rank < channels(); ++rank) {
        const unsigned c = channel(rank);
        halves += kHalves[(c < 10 ? smpr_[1] >> 3 * c : smpr_[0] >> 3 * (c - 10)) & 7];
    }
    return stm32_cycles(halves, wires_.clocks.adcclk * 2);
}

void Stm32Adc::line() { wires_.irq(18, (sr_ & kEoc) && (cr1_ & kEocInterrupt)); }

void Stm32Adc::triggered() {
    if (!(cr2_ & kOn) || !(cr2_ & kExternal) || (clocked && !clocked()))
        return;
    if ((cr2_ & 7u << 17) != kTim1Cc3) {
        stop("a trigger other than TIM1's channel 3");
        return;
    }
    const unsigned n = channels();
    if (n > 1 && !(cr1_ & kScan)) {
        stop("a sequence without scan mode");
        return;
    }
    if (begin_scan)
        begin_scan();
    for (unsigned rank = 0; rank < n; ++rank) {
        const unsigned c = channel(rank);
        if (c == kTemperatureChannel && !(cr2_ & kTemperature)) {
            stop("the temperature sensor is read while it is off");
            return;
        }
        try {
            dr_ = convert(c);
        } catch (const std::out_of_range&) {
            stop("nothing is wired to channel " + std::to_string(c));
            return;
        }
        if (cr2_ & kDma && dma_.ready(1, kDataRegister, true))
            dma_.put(1, dr_);
    }
    sr_ |= kEoc;
    line();
}

std::uint32_t Stm32Adc::load(Addr offset) {
    switch (offset) {
    case 0x00: return sr_;
    case 0x04: return cr1_;
    case 0x08: return cr2_;
    case 0x0C: return smpr_[0];
    case 0x10: return smpr_[1];
    case 0x2C: return sqr_[0];
    case 0x30: return sqr_[1];
    case 0x34: return sqr_[2];
    case 0x4C:
        sr_ &= ~kEoc;
        line();
        return dr_;
    default: missing(offset);
    }
}

void Stm32Adc::store(Addr offset, std::uint32_t value) {
    switch (offset) {
    case 0x00:
        if (only(offset, value, 0x1F))
            sr_ &= value;
        break;
    case 0x04:
        // EOC's interrupt and scan mode; independent converters.
        if (only(offset, value, kScan | kEocInterrupt))
            cr1_ = value;
        break;
    case 0x08: {
        if (!only(offset, value, kOn | kCalibrate | kResetCalibration | kDma | 7u << 17 | kExternal | kTemperature))
            return;
        // ADON written again with nothing else changed is a start by software.
        if (value == cr2_ && value & kOn) {
            stop("a conversion is started by software");
            return;
        }
        const std::uint32_t calibrates = timed_ ? (value | cr2_) & kCalibrate : 0;
        if (calibrates & ~cr2_)
            calibrated_.arm(stm32_cycles(kCalibration, wires_.clocks.adcclk));
        cr2_ = (value & ~(kCalibrate | kResetCalibration)) | calibrates;
        break;
    }
    case 0x0C:
        if (only(offset, value, 0x00FFFFFF))
            smpr_[0] = value;
        break;
    case 0x10:
        if (only(offset, value, 0x3FFFFFFF))
            smpr_[1] = value;
        break;
    case 0x2C:
        if (only(offset, value, 0x00FFFFFF))
            sqr_[0] = value;
        break;
    case 0x30:
        if (only(offset, value, 0x3FFFFFFF))
            sqr_[1] = value;
        break;
    case 0x34:
        if (only(offset, value, 0x3FFFFFFF))
            sqr_[2] = value;
        break;
    default: missing(offset);
    }
    line();
}

void Stm32Tim1::reset() {
    event_.cancel();
    running_ = false;
    cr1_ = cr2_ = smcr_ = dier_ = sr_ = ccmr2_ = ccer_ = psc_ = ccr3_ = rcr_ = bdtr_ = count_ = 0;
    arr_ = 0xFFFF;
}

void Stm32Tim1::halt() {
    if (!running_)
        return;
    count_ = static_cast<std::uint32_t>((count_ + (wires_.scheduler.now() - since_) / tick()) % (arr_ + 1ull));
    running_ = false;
    event_.cancel();
}

void Stm32Tim1::resume() {
    if (running_ || !(cr1_ & kCounting) || (clocked && !clocked()) || (frozen && frozen()))
        return;
    running_ = true;
    since_ = wires_.scheduler.now();
    if (ccr3_ > arr_)
        return;  // it never matches
    std::uint32_t away = (ccr3_ + arr_ + 1 - count_ % (arr_ + 1)) % (arr_ + 1);
    if (!away)
        away = arr_ + 1;
    next_ = since_ + away * tick();
    event_.arm(next_ + adc_.scan_time() - since_);
}

void Stm32Tim1::scan() {
    since_ = next_;
    count_ = ccr3_;
    sr_ |= 0x9;  // the update and channel 3's match
    if (ccer_ & kChannel3Out && bdtr_ & kMainOutput && ccmr2_ & 0x70)
        adc_.triggered();
    next_ += (arr_ + 1ull) * tick();
    const Picoseconds at = next_ + adc_.scan_time();
    const Picoseconds now = wires_.scheduler.now();
    event_.arm(at > now ? at - now : 0);
}

std::uint32_t Stm32Tim1::load(Addr offset) {
    switch (offset) {
    case 0x00: return cr1_;
    case 0x04: return cr2_;
    case 0x08: return smcr_;
    case 0x0C: return dier_;
    case 0x10: return sr_;
    case 0x14: return 0;
    case 0x1C: return ccmr2_;
    case 0x20: return ccer_;
    case 0x28: return psc_;
    case 0x2C: return arr_;
    case 0x30: return rcr_;
    case 0x3C: return ccr3_;
    case 0x44: return bdtr_;
    default: missing(offset);
    }
}

void Stm32Tim1::store(Addr offset, std::uint32_t value) {
    std::uint32_t allowed = 0;
    switch (offset) {
    case 0x00: allowed = kCounting | kBufferedReload; break;  // up, over and over
    case 0x04:
    case 0x08:
    case 0x0C:
    case 0x30: allowed = 0; break;  // no master, slave, interrupt or repetition
    case 0x10: allowed = 0x1FFF; break;
    case 0x14: allowed = 1; break;
    case 0x1C: allowed = 0x78; break;  // channel 3 an output
    case 0x20: allowed = 0x300; break;
    case 0x24:
    case 0x28:
    case 0x2C:
    case 0x3C: allowed = 0xFFFF; break;
    case 0x44: allowed = kMainOutput; break;
    default: missing(offset);
    }
    if (!only(offset, value, allowed))
        return;
    wires_.later([this, offset, value] { apply(offset, value); });
}

void Stm32Tim1::apply(Addr offset, std::uint32_t value) {
    if (offset == 0x10) {
        sr_ &= value;
        return;
    }
    halt();
    switch (offset) {
    case 0x00: cr1_ = value; break;
    case 0x14:
        if (value & 1) {
            count_ = 0;
            sr_ |= 1;
        }
        break;
    case 0x1C: ccmr2_ = value; break;
    case 0x20: ccer_ = value; break;
    case 0x24: count_ = value; break;
    case 0x28: psc_ = value; break;
    case 0x2C: arr_ = value; break;
    case 0x3C: ccr3_ = value; break;
    case 0x44: bdtr_ = value; break;
    default: break;  // only zeros
    }
    resume();
}

}  // namespace vitaemu
