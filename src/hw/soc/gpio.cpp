#include "hw/soc/gpio.h"

#include <cstdio>
#include <stdexcept>

namespace vitaemu {

namespace {
constexpr std::uint32_t kProgressMask = 0x00FF0000;  // port 0, bits 16-23: the progress display
}

Gpio::Gpio(unsigned port, EventSink events) : port_(port), events_(std::move(events)) { int_mask_.fill(~0u); }

void Gpio::reset() {
    direction_ = outputs_ = 0;
    enable_ = 0;
    inputs_ = 0;  // whoever drives a line drives it again after a reset
    int_mode_.fill(0);
    int_mask_.fill(~0u);  // everything masked (docs/STANDINS.md, 94)
    status_.fill(0);
    lines();
}

std::uint32_t Gpio::asking() const {
    std::uint32_t out = 0;
    for (unsigned pin = 0; pin < 32; pin++) {
        const std::uint32_t mode = int_mode_[pin / 16] >> (2 * (pin % 16)) & 3;
        if (mode < 2 && !is_output(pin) && level(pin) == (mode == 0))
            out |= 1u << pin;
    }
    return out;
}

void Gpio::lines() {
    const std::uint32_t now = asking();
    for (unsigned word = 0; word < status_.size(); word++) {
        const bool level = ((status_[word] | now) & ~int_mask_[word]) != 0;
        if (level == ((lines_ >> word & 1) != 0))
            continue;
        lines_ ^= 1u << word;
        if (on_interrupt)
            on_interrupt(word, level);
    }
}

void Gpio::drive(std::uint32_t new_outputs) {
    const std::uint32_t changed = (outputs_ ^ new_outputs) & direction_;
    outputs_ = new_outputs;
    if (!on_output)
        return;
    for (unsigned pin = 0; pin < 32; pin++)
        if ((changed >> pin) & 1)
            on_output(pin, (outputs_ >> pin) & 1);
}

void Gpio::set_input(unsigned pin, bool level) {
    if (pin >= 32)
        throw std::out_of_range("gpio: a port has 32 pins");
    const std::uint32_t bit = 1u << pin;
    if (((inputs_ & bit) != 0) == level)
        return;
    inputs_ = level ? (inputs_ | bit) : (inputs_ & ~bit);
    // Two mode bits a pin: 2 latches a rising edge, 3 a falling one. 0 and 1 are levels,
    // which latch nothing.
    const std::uint32_t mode = (int_mode_[pin / 16] >> (2 * (pin % 16))) & 3;
    if (mode == (level ? 2u : 3u))
        for (std::uint32_t& status : status_)
            status |= bit;
    lines();
}

std::uint32_t Gpio::read(Addr offset, unsigned size) {
    if (size != 4 || (offset & 3))
        throw UnmappedOffset(name(), offset);
    if (offset == 0x00)
        return direction_;
    if (offset == 0x04 || offset == 0x34) {
        if (on_look)
            on_look();
        return levels();
    }
    if (offset == 0x10 && port_ == 0)
        return enable_;
    if (offset == 0x14 || offset == 0x18)
        return int_mode_[(offset - 0x14) / 4];
    if (offset >= 0x1C && offset <= 0x2C)
        return int_mask_[(offset - 0x1C) / 4];
    if (offset >= 0x38 && offset <= 0x48)
        return status_[(offset - 0x38) / 4] | asking();
    throw UnmappedOffset(name(), offset);
}

void Gpio::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4 || (offset & 3))
        throw UnmappedOffset(name(), offset);
    if (offset == 0x00) {
        // A pin whose latch is already high starts driving when it becomes an output.
        const std::uint32_t rising = value & ~direction_ & outputs_;
        direction_ = value;
        if (on_output)
            for (unsigned pin = 0; pin < 32; pin++)
                if ((rising >> pin) & 1)
                    on_output(pin, true);
        lines();
    } else if (offset == 0x08) {
        drive(outputs_ | value);
        if (port_ == 0 && (value & kProgressMask) && events_) {
            char text[8];
            std::snprintf(text, sizeof text, "0x%02x", (value & kProgressMask) >> 16);
            events_("progress", text);
        }
    } else if (offset == 0x0C) {
        drive(outputs_ & ~value);
    } else if (offset == 0x10 && port_ == 0) {
        // The ARM boot loader enables the progress pins here. What the word gates is not
        // known: pins are driven whatever it holds (STANDINS).
        enable_ = value;
    } else if (offset == 0x14 || offset == 0x18) {
        int_mode_[(offset - 0x14) / 4] = value;
        lines();
    } else if (offset >= 0x1C && offset <= 0x2C) {
        int_mask_[(offset - 0x1C) / 4] = value;
        lines();
    } else if (offset >= 0x38 && offset <= 0x48) {
        status_[(offset - 0x38) / 4] &= ~value;
        lines();
    } else {
        throw UnmappedOffset(name(), offset);
    }
}

}  // namespace vitaemu
