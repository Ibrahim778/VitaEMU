#include "hw/motion/stm32_gpio.h"

#include <string>

namespace vitaemu {
namespace {

constexpr const char* kNames[Stm32Pins::kPorts] = {"GPIOA", "GPIOB", "GPIOC", "GPIOD", "GPIOE", "GPIOF", "GPIOG"};
// The pins that have something at them which the chip may drive: the compass's power, the
// serial output, the compass's bus, the host link, and the lines of port C.
constexpr std::uint16_t kOutputs[Stm32Pins::kPorts] = {0x0202, 0x40C0, 0x1BC0, 0, 0, 0, 0};

}  // namespace

std::optional<bool> Stm32Pins::drives(unsigned port, unsigned pin) const {
    const unsigned c = config(port, pin);
    if (!(c & 3))
        return std::nullopt;
    const bool open_drain = c & 4;
    const bool alternate = c & 8;
    // A peripheral's output idles high.
    const bool high = alternate || (ports_[port].odr >> pin & 1);
    if (open_drain && high)
        return std::nullopt;
    return high;
}

bool Stm32Pins::level(unsigned port, unsigned pin) const {
    const unsigned c = config(port, pin);
    if (c == 0)
        return false;  // analogue: the input is off
    if (const auto out = drives(port, pin))
        return *out;
    if (external_[port][pin])
        return *external_[port][pin];
    if (c == 8)
        return ports_[port].odr >> pin & 1;  // the chip's own pull
    return pulls_[port] >> pin & 1;
}

void Stm32Pins::set_external(unsigned port, unsigned pin, std::optional<bool> level) {
    if (external_[port][pin] == level)
        return;
    external_[port][pin] = level;
    update();
}

void Stm32Pins::update() {
    std::uint16_t lines = 0;
    for (unsigned line = 0; line < 16; ++line) {
        const unsigned port = exticr_[line / 4] >> 4 * (line % 4) & 0xF;
        lines |= static_cast<std::uint16_t>(level(port, line) << line);
    }
    const std::uint16_t changed = lines ^ lines_;
    lines_ = lines;
    for (unsigned line = 0; line < 16; ++line) {
        if (changed >> line & 1 && on_edge)
            on_edge(line, lines >> line & 1);
    }
    if (on_change)
        on_change();
}

void Stm32Pins::reset_port(unsigned port) {
    ports_[port] = {};
    update();
}

void Stm32Pins::reset_ports() {
    ports_ = {};
    exticr_ = {};
    lines_ = 0;
    for (unsigned line = 0; line < 16; ++line)
        lines_ |= static_cast<std::uint16_t>(level(0, line) << line);
    if (on_change)
        on_change();
}

Stm32Gpio::Stm32Gpio(Stm32Wires& wires, Stm32Pins& pins, unsigned port, bool quiet)
    : Stm32Block(wires, kNames[port], false, quiet), pins_(pins), port_(port) {}

void Stm32Gpio::reset() { pins_.reset_port(port_); }

std::uint32_t Stm32Gpio::load(Addr offset) {
    switch (offset) {
    case 0x00: return pins_.ports_[port_].cr[0];
    case 0x04: return pins_.ports_[port_].cr[1];
    case 0x08: {
        std::uint32_t levels = 0;
        for (unsigned pin = 0; pin < 16; ++pin)
            levels |= std::uint32_t{pins_.level(port_, pin)} << pin;
        return levels;
    }
    case 0x0C: return pins_.ports_[port_].odr;
    case 0x10:
    case 0x14: return 0;
    default: missing(offset);
    }
}

void Stm32Gpio::store(Addr offset, std::uint32_t value) {
    Stm32Pins::Port& port = pins_.ports_[port_];
    switch (offset) {
    case 0x00:
    case 0x04:
        for (unsigned i = 0; i < 8; ++i) {
            const unsigned pin = offset / 4 * 8 + i;
            const unsigned c = value >> 4 * i & 0xF;
            if (c == 0xC) {
                stop("the reserved input mode on pin " + std::to_string(pin));
                return;
            }
            if (c & 3 && !(kOutputs[port_] >> pin & 1)) {
                stop("pin " + std::to_string(pin) + " is made an output, with nothing known at it");
                return;
            }
        }
        port.cr[offset / 4] = value;
        break;
    case 0x0C:
        if (!only(offset, value, 0xFFFF))
            return;
        port.odr = value;
        break;
    case 0x10: port.odr = (port.odr & ~(value >> 16)) | (value & 0xFFFF); break;
    case 0x14:
        if (!only(offset, value, 0xFFFF))
            return;
        port.odr &= ~value;
        break;
    default: missing(offset);
    }
    pins_.update();
}

void Stm32Afio::reset() {
    mapr_ = 0;
    pins_.exticr_ = {};
    pins_.update();
}

std::uint32_t Stm32Afio::load(Addr offset) {
    if (offset == 0x04)
        return mapr_ & ~0x07000000u;  // the debug pins' setting reads as nothing
    if (offset >= 0x08 && offset <= 0x14)
        return pins_.exticr_[offset / 4 - 2];
    missing(offset);
}

void Stm32Afio::store(Addr offset, std::uint32_t value) {
    if (offset == 0x04) {
        // Nothing but how much of the debug port keeps its pins.
        if (only(offset, value, 0x07000000))
            mapr_ = value;
        return;
    }
    if (offset < 0x08 || offset > 0x14)
        missing(offset);
    if (!only(offset, value, 0xFFFF))
        return;
    for (unsigned i = 0; i < 4; ++i) {
        if ((value >> 4 * i & 0xF) >= Stm32Pins::kPorts) {
            stop("an EXTI line on a port that is not there");
            return;
        }
    }
    pins_.exticr_[offset / 4 - 2] = value;
    pins_.update();
}

void Stm32Exti::reset() {
    imr_ = rtsr_ = ftsr_ = pr_ = 0;
    lines();
}

void Stm32Exti::edge(unsigned line, bool level) {
    if (!((level ? rtsr_ : ftsr_) >> line & 1))
        return;
    pr_ |= 1u << line;
    lines();
    if (imr_ >> line & 1 && on_pending)
        on_pending();
}

void Stm32Exti::lines() {
    const std::uint32_t asked = pr_ & imr_;
    for (unsigned line = 0; line < 5; ++line)
        wires_.irq(6 + line, asked >> line & 1);
    wires_.irq(23, (asked & 0x03E0) != 0);
    wires_.irq(40, (asked & 0xFC00) != 0);
}

std::uint32_t Stm32Exti::load(Addr offset) {
    switch (offset) {
    case 0x00: return imr_;
    case 0x08: return rtsr_;
    case 0x0C: return ftsr_;
    case 0x14: return pr_;
    default: missing(offset);
    }
}

void Stm32Exti::store(Addr offset, std::uint32_t value) {
    if (offset != 0x00 && offset != 0x08 && offset != 0x0C && offset != 0x14)
        missing(offset);
    if (!only(offset, value, 0x7FFFF))
        return;
    switch (offset) {
    case 0x00: imr_ = value; break;
    case 0x08: rtsr_ = value; break;
    case 0x0C: ftsr_ = value; break;
    default: pr_ &= ~value; break;
    }
    lines();
}

}  // namespace vitaemu
