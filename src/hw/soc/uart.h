// A UART, transmit side only. docs/hardware/cmep-io.md.
#pragma once

#include <cstdint>
#include <map>
#include <string>

#include "core/device.h"
#include "hw/event_sink.h"

namespace vitaemu {

class Uart : public Device {  // 0xE2030000 + 0x10000 * port; size 0x100
public:
    Uart(unsigned port, EventSink events);

    const char* name() const override { return "uart"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

    const std::string& text() const { return text_; }  // everything sent so far

private:
    unsigned port_;
    EventSink events_;
    std::map<Addr, std::uint32_t> regs_;
    std::string text_, line_;
};

}  // namespace vitaemu
