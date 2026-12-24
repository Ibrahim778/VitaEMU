// The pins of the motion chip: the ports, the choice of port for each EXTI line, and the
// lines' edge detectors. What the board drives from outside comes in here.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>

#include "hw/motion/stm32_block.h"

namespace vitaemu {

class Stm32Pins {
public:
    static constexpr unsigned kPorts = 7;  // A to G

    // What the board does to a pin: `pull` is its resistor to the supply.
    void set_external(unsigned port, unsigned pin, std::optional<bool> level);
    void set_pull(unsigned port, unsigned pin) { pulls_[port] |= 1u << pin; }

    bool level(unsigned port, unsigned pin) const;
    std::optional<bool> drives(unsigned port, unsigned pin) const;  // by the chip; none: not an output, or released

    std::function<void()> on_change;               // of a level, or perhaps of one
    std::function<void(unsigned, bool)> on_edge;   // of the level that EXTI line 0-15 watches
    void update();
    void reset_ports();  // every port and the choice of lines, with no edge

private:
    friend class Stm32Gpio;
    friend class Stm32Afio;
    struct Port {
        std::uint32_t cr[2] = {0x44444444, 0x44444444};
        std::uint32_t odr = 0;
    };
    unsigned config(unsigned port, unsigned pin) const { return ports_[port].cr[pin / 8] >> 4 * (pin % 8) & 0xF; }
    void reset_port(unsigned port);

    std::array<Port, kPorts> ports_{};
    std::array<std::array<std::optional<bool>, 16>, kPorts> external_{};
    std::array<std::uint16_t, kPorts> pulls_{};
    std::array<std::uint32_t, 4> exticr_{};
    std::uint16_t lines_ = 0;  // what the lines saw last
};

class Stm32Gpio : public Stm32Block {  // 0x40010800 + 0x400 a port
public:
    Stm32Gpio(Stm32Wires& wires, Stm32Pins& pins, unsigned port, bool quiet);
    void reset() override;

private:
    std::uint32_t load(Addr offset) override;
    void store(Addr offset, std::uint32_t value) override;

    Stm32Pins& pins_;
    const unsigned port_;
};

class Stm32Afio : public Stm32Block {  // 0x40010000
public:
    Stm32Afio(Stm32Wires& wires, Stm32Pins& pins) : Stm32Block(wires, "AFIO"), pins_(pins) {}
    void reset() override;

private:
    std::uint32_t load(Addr offset) override;
    void store(Addr offset, std::uint32_t value) override;

    Stm32Pins& pins_;
    std::uint32_t mapr_ = 0;
};

class Stm32Exti : public Stm32Block {  // 0x40010400
public:
    explicit Stm32Exti(Stm32Wires& wires) : Stm32Block(wires, "EXTI") {}
    void edge(unsigned line, bool level);
    bool pending() const { return (pr_ & imr_) != 0; }
    std::function<void()> on_pending;  // a line has asked for its interrupt
    void reset() override;

private:
    std::uint32_t load(Addr offset) override;
    void store(Addr offset, std::uint32_t value) override;
    void lines();

    std::uint32_t imr_ = 0, rtsr_ = 0, ftsr_ = 0, pr_ = 0;
};

}  // namespace vitaemu
