#include "hw/soc/spi_master.h"

#include <algorithm>
#include <utility>

namespace vitaemu {

namespace {
constexpr std::size_t kFifo = 128;
constexpr std::uint32_t kReceived = 1, kReadEmpty = 0x100, kOverrun = 0x200, kWroteFull = 0x800;
constexpr std::uint32_t kInterrupts = 0xF01;
constexpr std::uint64_t kSource = 48'000'000;  // Hz, before the divider
}  // namespace

void SpiMaster::take_time(Scheduler& scheduler, std::function<Picoseconds()> now, std::function<void()> alarm_set) {
    scheduler_ = &scheduler;
    now_ = std::move(now);
    alarm_set_ = std::move(alarm_set);
}

void SpiMaster::reset() {
    if (event_)
        scheduler_->cancel(std::exchange(event_, 0));
    stop();
    tx_.clear();
    rx_.clear();
    control_ = divider_ = format_ = trigger_ = enabled_ = latched_ = 0;
    line();
}

std::uint32_t SpiMaster::status() const { return latched_ | (trigger_ && rx_.size() >= trigger_ ? kReceived : 0); }

void SpiMaster::line() {
    const bool level = (status() & enabled_) != 0;
    if (level != std::exchange(level_, level) && on_interrupt)
        on_interrupt(level);
}

void SpiMaster::stop() {
    stopping_ = false;
    if (std::exchange(running_, false) && device_)
        device_->end();
}

void SpiMaster::transfer(std::uint32_t out) {
    // With nobody there the line stays where a pull-up holds it.
    const std::uint32_t mask = (1u << bits_) - 1;
    const std::uint32_t in = device_ ? device_->exchange(out & mask) & mask : mask;
    if (rx_.size() < kFifo) {
        rx_.push_back(in);
    } else {
        latched_ |= kOverrun;
    }
}

void SpiMaster::send() {
    while (running_ && !stopping_ && !event_ && (control_ & 1) && !tx_.empty()) {
        const std::uint32_t out = tx_.front();
        tx_.pop_front();
        if (!scheduler_) {
            transfer(out);
            continue;
        }
        const Picoseconds clock = scheduler_->now();
        const Picoseconds ends = now_() + bits_ * 1'000'000'000'000 / (kSource >> (divider_ & 7));
        event_ = scheduler_->schedule(std::max(ends, clock) - clock, [this, out] {
            event_ = 0;
            transfer(out);
            if (stopping_)
                stop();
            send();
            line();
        });
        alarm_set_();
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
        if (tx_.size() < kFifo) {
            tx_.push_back(value);
        } else {
            latched_ |= kWroteFull;
        }
        break;
    case 0x08: control_ = value & 0x30001; break;
    case 0x0C: divider_ = value & 0x80000007; break;
    case 0x10:
        if (!(value & 1)) {
            stopping_ = running_ && event_;  // the word that is on its way comes first
            if (!stopping_)
                stop();
        } else {
            stopping_ = false;
            if (!std::exchange(running_, true) && device_)
                device_->begin();
        }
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
