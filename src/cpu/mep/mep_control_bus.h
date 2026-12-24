// What sits on the MeP core's control bus (ldcb / stcb) in the Cmep: the interrupt
// controller on registers 0 and 2 to 7, and timer channel 0 on 0x400 to 0x405.
// Described in docs/hardware/mep.md. Anything else is not modelled and reports so.
#pragma once

#include <cstdint>

namespace vitaemu {

class MepControlBus {
public:
    void reset();

    // false: there is no such register (or the value asks for something not modelled).
    bool read(std::uint32_t reg, std::uint32_t& value) const;
    bool write(std::uint32_t reg, std::uint32_t value);

    // Interrupt controller.
    void set_line(unsigned line, bool level);
    // The channel asking for the processor: its line is high, it is enabled, and its
    // level is above the current mask level. Highest level first, then lowest number.
    // -1 if none.
    int request() const { return request_; }
    std::uint32_t enabled() const { return enable_; }  // register 2: one bit a channel
    // The processor took the interrupt: register 0 now names the channel and its level.
    void accept(unsigned channel);

    // Timer channel 0: one count per processor cycle (divided by 2^divider).
    bool timer_enabled() const { return (timer_enable_ & 1) != 0; }
    void tick() {
        if (++timer_prescale_ >= (1u << timer_divider_))
            count();
    }

private:
    void evaluate();
    void count();
    unsigned level_of(unsigned channel) const;

    std::uint32_t lines_ = 0;
    std::uint32_t enable_ = 0;        // register 2
    std::uint32_t levels_[4] = {};    // registers 4 to 7: four bits a channel
    std::uint32_t vector_ = 0;        // register 0: 15:12 level, 11:8 mask level, 7:3 channel
    int request_ = -1;

    std::uint32_t timer_count_ = 1;   // 0x400
    std::uint32_t timer_compare_ = 0; // 0x401
    std::uint32_t timer_enable_ = 0;  // 0x402
    std::uint32_t timer_status_ = 0;  // 0x404
    std::uint32_t timer_divider_ = 0; // 0x405
    std::uint32_t timer_prescale_ = 0;
};

}  // namespace vitaemu
