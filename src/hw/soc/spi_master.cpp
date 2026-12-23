#include "hw/soc/spi_master.h"

#include <utility>

namespace vitaemu {

namespace {
constexpr std::size_t kFifo = 128;
constexpr std::uint32_t kReceived = 1, kReadEmpty = 0x100, kOverrun = 0x200, kWroteFull = 0x800;
constexpr std::uint32_t kInterrupts = 0xF01;
}  // namespace

void SpiMaster::reset() {
    if (running_ && device_)
        device_->end();
    running_ = false;
    tx_.clear();
    rx_.clear();
    control_ = divider_ = format_ = trigger_ = enabled_ = latched_ = 0;
    line();
}

std::uint32_t SpiMaster::status() const {
    return latched_ | (trigger_ && rx_.size() >= trigger_ ? kReceived : 0);
}

void SpiMaster::line() {
    const bool level = (status() & enabled_) != 0;
    if (level != std::exchange(level_, level) && on_interrupt)
        on_interrupt(level);
}

void SpiMaster::send() {
    while (running_ && (control_ & 1) && !tx_.empty()) {
        const std::uint32_t mask = (1u << bits_) - 1;
        const std::uint32_t out = tx_.front() & mask;
        tx_.pop_front();
        // With nobody there the line stays where a pull-up holds it.
        const std::uint32_t in = device_ ? device_->exchange(out) & mask : mask;
        if (rx_.size() < kFifo)
            rx_.push_back(in);
        else
            latched_ |= kOverrun;
    }
}

std::uint32_t SpiMaster::read(Addr offset, unsigned size) {
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    switch (offset) {
    case 0x00: {
        std::uint32_t word = 0;
        if (rx_.empty()) {
            latched_ |= kReadEmpty;
        } else {
            word = rx_.front();
            rx_.pop_front();
        }
        line();
        return word;
    }
    case 0x08: return control_;
    case 0x0C: return divider_;
    case 0x10: return running_;
    case 0x14: return format_;
    case 0x18: return 0;
    case 0x1C: return trigger_;
    case 0x20: return enabled_;
    case 0x24: return status();
    case 0x28: return static_cast<std::uint32_t>(rx_.size());
    case 0x2C: return static_cast<std::uint32_t>(tx_.size());
    default: throw UnmappedOffset(name(), offset);
    }
}

void SpiMaster::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    switch (offset) {
    case 0x04:
        if (tx_.size() < kFifo)
            tx_.push_back(value);
        else
            latched_ |= kWroteFull;
        break;
    case 0x08: control_ = value & 0x30001; break;
    case 0x0C: divider_ = value & 0x80000007; break;
    case 0x10:
        if (const bool run = value & 1; run != std::exchange(running_, run) && device_)
            run ? device_->begin() : device_->end();
        break;
    case 0x14: format_ = value & 0x8003001F; break;
    case 0x18:
        if (value & 1)
            tx_.clear();
        if (value & 2)
            rx_.clear();
        break;
    case 0x1C: trigger_ = value & 0xFF; break;
    case 0x20: enabled_ = value & kInterrupts; break;
    case 0x24: latched_ &= ~value; break;
    default: throw UnmappedOffset(name(), offset);
    }
    send();
    line();
}

}  // namespace vitaemu
