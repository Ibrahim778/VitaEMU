// A GPIO port. docs/hardware/cmep-io.md.
#pragma once

#include <array>
#include <cstdint>
#include <functional>

#include "core/device.h"
#include "hw/event_sink.h"

namespace vitaemu {

class Gpio : public Device {  // 0xE20A0000 (port 0), 0xE0100000 (port 1); size 0x100
public:
    Gpio(unsigned port, EventSink events);

    const char* name() const override { return port_ == 0 ? "gpio0" : "gpio1"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;  // what drives its pins from outside goes on

    // A line driven from outside. An edge latches the pin's status bits when the pin's
    // interrupt mode asks for it: 2 rising, 3 falling. In the modes 0 and 1 the bits are
    // there for as long as the pin is high, or low.
    void set_input(unsigned pin, bool level);
    // The port's five interrupts, one for each status word: high while a bit is set there
    // whose mask bit is not.
    std::function<void(unsigned word, bool level)> on_interrupt;
    // The pins are about to be read: whoever drives one from a clock of its own catches up.
    std::function<void()> on_look;
    // Called when an output pin changes.
    std::function<void(unsigned pin, bool level)> on_output;

    bool is_output(unsigned pin) const { return (direction_ >> pin) & 1; }
    bool level(unsigned pin) const { return (levels() >> pin) & 1; }

private:
    std::uint32_t levels() const { return (outputs_ & direction_) | (inputs_ & ~direction_); }
    std::uint32_t asking() const;  // the pins of modes 0 and 1 whose level is the one
    void drive(std::uint32_t new_outputs);
    void lines();

    unsigned port_;
    EventSink events_;
    std::uint32_t direction_ = 0, outputs_ = 0, inputs_ = 0;
    std::uint32_t enable_ = 0;  // +0x10, port 0 only: storage
    std::array<std::uint32_t, 2> int_mode_{};
    std::array<std::uint32_t, 5> int_mask_{}, status_{};
    unsigned lines_ = 0;
};

}  // namespace vitaemu
