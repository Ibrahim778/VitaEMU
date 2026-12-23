#include "hw/syscon/k0r_i2c.h"

#include <cstdio>

#include "hw/syscon/k0r_timers.h"

namespace vitaemu {
namespace {

constexpr std::uint32_t kIica = 0xFFF50, kIics = 0xFFF51, kControl = 0xF0230, kWidthLow = 0xF0232, kWidthHigh = 0xF0233;
constexpr std::uint16_t kOn = 0x80, kGoOn = 0x20, kStopInterrupt = 0x10, kStart = 2, kStop = 1;
constexpr std::uint16_t kMaster = 0x80, kSending = 0x08, kStartSeen = 0x02;

}  // namespace

K0rI2c::K0rI2c(K0rRegisters& registers, K0rInterruptUnit& interrupts, Scheduler& scheduler, Diagnostics& diagnostics)
    : registers_(registers), interrupts_(interrupts), scheduler_(scheduler), diag_(diagnostics) {
    registers_.add(kIica, {.name = "IICA", .write = [this](std::uint16_t v, std::uint16_t) { address(v); }, .readable = false});
    registers_.add(kIics, {.name = "IICS", .write = [this](std::uint16_t, std::uint16_t old) {
                               registers_.set(kIics, old);
                               registers_.unsupported(kIics, "it is a status and cannot be written");
                           }});
    registers_.add(0xFFF52, {.name = "IICF"});
    registers_.add(kControl, {.name = "IICCTL0", .write = [this](std::uint16_t v, std::uint16_t) { control(v); }});
    registers_.add(0xF0231, {.name = "IICCTL1"});
    registers_.add(kWidthLow, {.name = "IICWL", .reset = 0xFF});
    registers_.add(kWidthHigh, {.name = "IICWH", .reset = 0xFF});
    registers_.add(0xF0234, {.name = "SVA"});
}

void K0rI2c::interrupt_after(unsigned bits) {
    scheduler_.cancel(event_);
    const Picoseconds bit = (registers_.value(kWidthLow) + registers_.value(kWidthHigh)) * kK0rClock;
    event_ = scheduler_.schedule(bits * bit, [this] {
        event_ = 0;
        interrupts_.request(0x2A);
    });
}

void K0rI2c::control(std::uint16_t value) {
    registers_.set(kControl, value & ~(kStart | kStop));
    if (value & kGoOn)
        return registers_.unsupported(kControl, "a transfer goes on, and nobody has answered");
    if (!(value & kOn) || value & kStop) {
        registers_.set(kIics, 0);
        started_ = false;
        scheduler_.cancel(event_);
        event_ = 0;
        if (value & kOn && value & kStopInterrupt)
            interrupt_after(1);
    } else if (value & kStart) {
        registers_.set(kIics, kMaster | kStartSeen);
        started_ = true;
    }
}

void K0rI2c::address(std::uint16_t value) {
    if (!started_)
        return registers_.unsupported(kIica, "a byte without a start before it");
    started_ = false;
    registers_.set(kIics, value & 1 ? kMaster : kMaster | kSending);
    char text[40];
    std::snprintf(text, sizeof text, "I2C: no device at 0x%02X", static_cast<unsigned>(value));
    diag_.event(Channel::Syscon, text);
    interrupt_after(9);
}

}  // namespace vitaemu
