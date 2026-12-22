#include "hw/soc/uart.h"

#include <cstdio>

namespace vitaemu {

namespace {
bool is_config(Addr o) { return o == 0x04 || o == 0x10 || o == 0x20 || o == 0x30 || o == 0x40 || o == 0x50 || o == 0x60; }
}  // namespace

Uart::Uart(unsigned port, EventSink events) : port_(port), events_(std::move(events)) {}

void Uart::reset() {
    regs_.clear();
    line_.clear();
}

std::uint32_t Uart::read(Addr offset, unsigned size) {
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    if (is_config(offset)) {
        const auto it = regs_.find(offset);
        return it == regs_.end() ? 0 : it->second;
    }
    if (offset == 0x28)
        return 0x300;  // 0x100: room to send; 0x200: nothing in flight. A byte is gone as it is written
    if (offset == 0x64)
        return 0;  // a reset is over as soon as it is asked for
    throw UnmappedOffset(name(), offset);
}

void Uart::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    if (is_config(offset)) {
        regs_[offset] = value;
    } else if (offset == 0x64) {
        // reset request: nothing to do
    } else if (offset == 0x70) {
        const char c = static_cast<char>(value & 0xFF);
        text_.push_back(c);
        if (c == '\n') {
            if (!line_.empty() && events_)
                events_("uart", line_);
            line_.clear();
        } else if (c == '\r') {
            // dropped from the line shown
        } else if (c >= 0x20 && c < 0x7F && c != '\\') {
            line_.push_back(c);
        } else {
            char escaped[8];
            std::snprintf(escaped, sizeof escaped, "\\x%02x", value & 0xFF);
            line_ += escaped;
        }
    } else {
        throw UnmappedOffset(name(), offset);
    }
}

}  // namespace vitaemu
