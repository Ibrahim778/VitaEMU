#include "hw/motion/stm32_i2c.h"

#include <algorithm>

namespace vitaemu {
namespace {

constexpr std::uint32_t kEnable = 1, kStart = 0x100, kStop = 0x200, kAck = 0x400, kSoftwareReset = 0x8000;
constexpr std::uint32_t kErrorInterrupt = 0x100, kEventInterrupt = 0x200, kBufferInterrupt = 0x400, kDma = 0x800,
                        kLast = 0x1000;
constexpr std::uint32_t kSb = 1, kAddr = 2, kBtf = 4, kStopF = 0x10, kRxne = 0x40, kTxe = 0x80, kAf = 0x400,
                        kErrors = 0xDF00;
constexpr std::uint32_t kMaster = 1, kBusy = 2, kTransmit = 4;
constexpr Addr kDataRegister = 0x40005410;

}  // namespace

void Stm32I2c::reset() {
    release();
    cr1_ = cr2_ = oar1_ = oar2_ = ccr_ = 0;
    trise_ = 2;
    dr_ = shift_ = 0;
    line();
}

void Stm32I2c::release() {
    event_.cancel();
    if (phase_ != Phase::Idle)
        slave_.stop();
    phase_ = Phase::Idle;
    step_ = Step::None;
    sr1_ = sr2_ = seen_ = 0;
    full_ = more_ = held_ = false;
}

void Stm32I2c::line() {
    const std::uint32_t event = kSb | kAddr | kBtf | kStopF | (cr2_ & kBufferInterrupt ? kTxe | kRxne : 0);
    wires_.irq(31, (cr2_ & kEventInterrupt) && (sr1_ & event));
    wires_.irq(32, (cr2_ & kErrorInterrupt) && (sr1_ & kErrors));
}

void Stm32I2c::arm(Step step, unsigned bits) {
    step_ = step;
    const unsigned divider = std::max(ccr_ & 0xFFF, 1u);
    const unsigned clocks = ccr_ & 0x8000 ? (ccr_ & 0x4000 ? 25 : 3) * divider : 2 * divider;
    event_.arm(stm32_cycles(std::uint64_t{clocks} * bits, wires_.clocks.pclk1));
}

void Stm32I2c::kick() {
    if (event_.armed())
        return;
    if (cr1_ & kStop) {
        if (sr2_ & kMaster) {
            arm(Step::Stop, 1);
        } else {
            cr1_ &= ~kStop;
        }
    }
    if (!event_.armed() && cr1_ & kStart)
        arm(Step::Start, 1);
}

void Stm32I2c::receive() { arm(Step::Received, 9); }

void Stm32I2c::step() {
    const Step step = step_;
    step_ = Step::None;
    switch (step) {
    case Step::Start:
        cr1_ &= ~kStart;
        sr1_ = (sr1_ & ~(kTxe | kBtf | kAddr)) | kSb;
        sr2_ = kMaster | kBusy;
        phase_ = Phase::Address;
        full_ = held_ = false;
        break;
    case Step::Address:
        if (!slave_.start(shift_)) {
            sr1_ |= kAf;
            phase_ = Phase::Over;
            line();
            kick();
            return;
        }
        reads_ = shift_ & 1;
        sr1_ |= reads_ ? kAddr : kAddr | kTxe;
        if (!reads_)
            sr2_ |= kTransmit;
        phase_ = Phase::Addressed;
        break;
    case Step::Sent:
        if (!slave_.write(shift_)) {
            sr1_ |= kAf;
            phase_ = Phase::Over;
            line();
            kick();
            return;
        }
        if (cr1_ & (kStop | kStart)) {
            line();
            kick();
            return;
        }
        if (full_) {
            full_ = false;
            shift_ = dr_;
            sr1_ |= kTxe;
            arm(Step::Sent, 9);
        } else {
            sr1_ |= kTxe | kBtf;  // nothing to shift
        }
        break;
    case Step::Received: {
        const std::uint8_t byte = slave_.read();
        // With LAST, the byte that ends the DMA's count is not acknowledged.
        more_ = (cr1_ & kAck) && !((cr2_ & kDma) && (cr2_ & kLast) && dma_.remaining(7) == 1);
        if (sr1_ & kRxne) {
            shift_ = byte;
            held_ = true;
            sr1_ |= kBtf;
        } else {
            dr_ = byte;
            sr1_ |= kRxne;
        }
        line();
        pump();
        if (!more_)
            phase_ = Phase::Over;
        if (cr1_ & (kStop | kStart)) {
            kick();
        } else if (more_ && !held_) {
            receive();
        }
        return;
    }
    case Step::Stop:
        cr1_ &= ~kStop;
        slave_.stop();
        phase_ = Phase::Idle;
        sr1_ &= ~(kSb | kAddr | kTxe | kBtf);
        sr2_ = 0;
        full_ = false;
        line();
        kick();
        return;
    case Step::None: return;
    }
    line();
    pump();
    kick();
}

void Stm32I2c::addressed() {
    sr1_ &= ~kAddr;
    if (reads_) {
        phase_ = Phase::Receiving;
        line();
        receive();
        kick();
    } else {
        phase_ = Phase::Sending;
        line();
        pump();
    }
}

void Stm32I2c::data(std::uint8_t value) {
    if (phase_ == Phase::Address) {
        if (!(seen_ & kSb)) {
            stop("an address is written before the start has been seen");
            return;
        }
        sr1_ &= ~kSb;
        shift_ = value;
        phase_ = Phase::AddressNext;
        line();
        arm(Step::Address, 9);
        return;
    }
    if (!(sr2_ & kTransmit) || phase_ != Phase::Sending) {
        stop("data is written where nothing sends it");
        return;
    }
    // DR is taken at once by a free shift register, and TXE falls and rises again.
    sr1_ &= ~(kTxe | kBtf);
    line();
    if (step_ == Step::Sent) {
        dr_ = value;
        full_ = true;
        return;
    }
    shift_ = value;
    phase_ = Phase::Sending;
    sr1_ |= kTxe;
    arm(Step::Sent, 9);
    line();
}

std::uint32_t Stm32I2c::take() {
    const std::uint32_t value = dr_;
    sr1_ &= ~(kRxne | kBtf);
    line();
    if (held_) {
        held_ = false;
        dr_ = shift_;
        sr1_ |= kRxne;
        line();
        if (more_ && !(cr1_ & (kStop | kStart)) && !event_.armed())
            receive();
    }
    return value;
}

void Stm32I2c::pump() {
    if (!(cr2_ & kDma))
        return;
    if (phase_ == Phase::Sending) {
        while (sr1_ & kTxe && !full_ && dma_.ready(6, kDataRegister, false))
            data(static_cast<std::uint8_t>(dma_.take(6)));
    }
    if (phase_ == Phase::Receiving || phase_ == Phase::Over) {
        while (sr1_ & kRxne && dma_.ready(7, kDataRegister, true))
            dma_.put(7, take());
    }
}

std::uint32_t Stm32I2c::load(Addr offset) {
    switch (offset) {
    case 0x00: return cr1_;
    case 0x04: return cr2_;
    case 0x08: return oar1_;
    case 0x0C: return oar2_;
    case 0x10: {
        const std::uint32_t value = take();
        pump();
        return value;
    }
    case 0x14: seen_ = sr1_; return sr1_;
    case 0x18: {
        const std::uint32_t value = sr2_;
        if (phase_ == Phase::Addressed && sr1_ & kAddr && seen_ & kAddr)
            addressed();
        return value;
    }
    case 0x1C: return ccr_;
    case 0x20: return trise_;
    default: missing(offset);
    }
}

void Stm32I2c::control(std::uint32_t value) {
    // No SMBus, PEC, general call or POS.
    if (!only(0x00, value, kEnable | kStart | kStop | kAck | kSoftwareReset))
        return;
    if (value & kSoftwareReset) {
        reset();
        cr1_ = kSoftwareReset;
        return;
    }
    cr1_ = value;
    if (!(value & kEnable)) {
        release();
        cr1_ &= ~(kStart | kStop);
        line();
        return;
    }
    kick();
}

void Stm32I2c::store(Addr offset, std::uint32_t value) {
    switch (offset) {
    case 0x00: control(value); return;
    case 0x04:
        if (!only(offset, value, 0x3F | kErrorInterrupt | kEventInterrupt | kBufferInterrupt | kDma | kLast))
            return;
        cr2_ = value;
        line();
        pump();
        return;
    case 0x08:
        if (only(offset, value, 0xC3FF))
            oar1_ = value;
        return;
    case 0x0C:
        if (only(offset, value, 0xFF))
            oar2_ = value;
        return;
    case 0x10:
        if (only(offset, value, 0xFF)) {
            data(static_cast<std::uint8_t>(value));
            pump();
        }
        return;
    case 0x14:
        // The errors are cleared by writing 0; the rest is read only.
        sr1_ &= value | ~kErrors;
        line();
        return;
    case 0x1C:
        if (only(offset, value, 0xCFFF))
            ccr_ = value;
        return;
    case 0x20:
        if (only(offset, value, 0x3F))
            trise_ = value;
        return;
    default: missing(offset);
    }
}

}  // namespace vitaemu
