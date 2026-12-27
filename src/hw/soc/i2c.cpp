#include "hw/soc/i2c.h"

#include <algorithm>
#include <cstdio>
#include <stdexcept>
#include <utility>

namespace vitaemu {

namespace {
constexpr std::uint32_t kDone = 1, kNobody = 2, kStopped = 4, kRestarted = 8;
constexpr std::uint32_t kMaskBits = 0x0100F70F;
constexpr std::size_t kFifo = 64;
}  // namespace

void I2c::attach(unsigned address, std::shared_ptr<I2cDevice> device) {
    if (address > 0x7F || !devices_.emplace(address, std::move(device)).second)
        throw std::logic_error("i2c: no such address, or it is taken");
}

void I2c::take_time(Scheduler& scheduler, std::function<Picoseconds()> now, std::function<void()> alarm_set) {
    scheduler_ = &scheduler;
    now_ = std::move(now);
    alarm_set_ = std::move(alarm_set);
}

void I2c::after(Picoseconds time, std::function<void()> what) {
    if (!scheduler_) {
        what();
        return;
    }
    const Picoseconds clock = scheduler_->now();
    const Picoseconds ends = now_() + time;
    event_ = scheduler_->schedule(std::max(ends, clock) - clock, [this, what = std::move(what)] {
        event_ = 0;
        what();
    });
    alarm_set_();
}

void I2c::give_up() {
    if (event_)
        scheduler_->cancel(std::exchange(event_, 0));
    restarted_ = false;
}

void I2c::reset() {
    give_up();
    if (talking_)
        talking_->stop();
    talking_ = nullptr;
    tx_.clear();
    rx_.clear();
    address_ = speed_ = count_ = status_ = 0;
    mask_ = 0x01000000;
    line();
}

void I2c::line() {
    const bool level = (status_ & ~mask_) != 0;
    if (level != std::exchange(level_, level) && on_interrupt)
        on_interrupt(level);
}

void I2c::finish(std::uint32_t status) {
    status_ |= status;
    line();
}

bool I2c::address(bool read) {
    const auto at = devices_.find(address_);
    talking_ = at == devices_.end() ? nullptr : at->second.get();
    if (talking_)
        talking_->start(read);
    return talking_;
}

void I2c::command(std::uint32_t value) {
    const std::uint32_t what = value & 0xFF;
    const std::uint32_t count = value >> 8;
    const auto unknown = [&](const char* why) {
        char text[96];
        std::snprintf(text, sizeof text, "%s: command 0x%08x, %s", name(), static_cast<unsigned>(value), why);
        diag_.stop("unknown i2c command", text);
    };
    if (event_ && what != 0x07) {
        unknown("while another is under way");
        return;
    }
    const bool goes_on = what & 8;
    // Who is not there does not acknowledge the address, and no more is sent.
    const auto transfer = [&](std::function<void()> bytes) {
        const bool somebody = goes_on ? talking_ != nullptr : devices_.contains(address_);
        const Picoseconds begins = goes_on ? 0 : kByte + (std::exchange(restarted_, false) ? 0 : kEdge);
        after(begins + (somebody ? count * kByte : 0),
              [this, goes_on, read = (what & 1) != 0, bytes = std::move(bytes)] {
                  if (goes_on ? !talking_ : !address(read)) {
                      count_ = 0;
                      finish(kNobody);
                      return;
                  }
                  bytes();
                  finish(kDone);
              });
    };
    switch (what) {
    case 0x02:
    case 0x0A:  // write; the second goes on with the same transfer
        if (count == 0 || count > tx_.size()) {
            unknown("with fewer bytes in the FIFO");
            return;
        }
        transfer([this, count] {
            for (std::uint32_t i = 0; i < count; i++) {
                talking_->write(tx_.front());
                tx_.pop_front();
            }
            count_ = count;
        });
        return;
    case 0x03:
    case 0x0B:
    case 0x13:
    case 0x1B:  // read; bit 3 goes on, bit 4 ends it
        if (count == 0 || count + rx_.size() > kFifo) {
            unknown("which does not fit the FIFO");
            return;
        }
        transfer([this, count] {
            for (std::uint32_t i = 0; i < count; i++)
                rx_.push_back(talking_->read());
            count_ = count << 8;
        });
        return;
    case 0x04: {
        after(kEdge, [this] {
            if (talking_)
                std::exchange(talking_, nullptr)->stop();
            finish(kStopped);
        });
        return;
    }
    case 0x05:
        restarted_ = true;
        after(kEdge, [this] { finish(kRestarted); });
        return;
    case 0x07:
        give_up();
        talking_ = nullptr;
        return;
    default: {
        unknown("not one that is modelled");
        return;
    }
    }
}

std::uint32_t I2c::read(Addr offset, unsigned size) {
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    switch (offset) {
    case 0x04: {
        if (rx_.empty())
            throw UnmappedOffset(name(), offset);
        const std::uint8_t byte = rx_.front();
        rx_.pop_front();
        return byte;
    }
    case 0x10: return address_;
    case 0x18: return speed_;
    case 0x1C: return event_ != 0;
    case 0x20: return static_cast<std::uint32_t>(tx_.size() | rx_.size() << 8);
    case 0x24: return count_;
    case 0x28: return status_;
    case 0x2C: return mask_;
    default: throw UnmappedOffset(name(), offset);
    }
}

void I2c::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    switch (offset) {
    case 0x00:
        if (tx_.size() == kFifo)
            throw UnmappedOffset(name(), offset);
        tx_.push_back(static_cast<std::uint8_t>(value));
        return;
    case 0x08: tx_.clear(); return;
    case 0x0C: rx_.clear(); return;
    case 0x10: address_ = value & 0x7F; return;
    case 0x14: {
        command(value);
        return;
    }
    case 0x18: speed_ = value; return;
    case 0x28:
        status_ &= ~value;
        line();
        return;
    case 0x2C:
        mask_ = value & kMaskBits;
        line();
        return;
    default: throw UnmappedOffset(name(), offset);
    }
}

}  // namespace vitaemu
