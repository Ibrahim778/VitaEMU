// A UART, transmit side only. A character is with the PC as it is written; how long it takes to
// go out only shows in the status, if there is a clock (take_time). docs/hardware/cmep-io.md.
#pragma once

#include <cstdint>
#include <functional>
#include <map>
#include <string>

#include "core/device.h"
#include "core/scheduler.h"
#include "hw/event_sink.h"

namespace vitaemu {

class Uart : public Device {  // 0xE2030000 + 0x10000 * port; size 0x100
public:
    Uart(unsigned port, EventSink events);

    const char* name() const override { return "uart"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

    // `character` is how long one takes, 0 if the clock is off. Without this all is gone at once.
    void take_time(std::function<Picoseconds()> now, std::function<Picoseconds()> character);

    const std::string& text() const { return text_; }  // everything sent so far

private:
    unsigned port_;
    EventSink events_;
    std::map<Addr, std::uint32_t> regs_;
    std::string text_, line_;
    std::function<Picoseconds()> now_, character_;
    Picoseconds busy_until_ = 0;
};

}  // namespace vitaemu
