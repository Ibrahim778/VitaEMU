#include "hw/soc/uart.h"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace vitaemu {

namespace {
constexpr unsigned kFifo = 64;  // assumed: as much as the I2C controllers have
bool is_config(Addr o) {
    return o == 0x04 || o == 0x10 || o == 0x20 || o == 0x30 || o == 0x40 || o == 0x50 || o == 0x60;
}
}  // namespace

Uart::Uart(unsigned port, EventSink events) : port_(port), events_(std::move(events)) {}

void Uart::take_time(std::function<Picoseconds()> now, std::function<Picoseconds()> character) {
    now_ = std::move(now);
    character_ = std::move(character);
}

void Uart::reset() {
    busy_until_ = 0;
    regs_.clear();
}

std::uint32_t Uart::read(Addr offset, unsigned size) {
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    if (is_config(offset)) {
        const auto it = regs_.find(offset);
        return it == regs_.end() ? 0 : it->second;
    }
    if (offset == 0x28) {  // 0x100: room to send; 0x200: nothing in flight
        const Picoseconds each = now_ ? character_() : 0;
        const Picoseconds time = now_ ? now_() : 0;
        if (!each || time >= busy_until_)
            return 0x300;
        return busy_until_ - time > kFifo * each ? 0 : 0x100;
    }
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
        busy_until_ = 0;  // a reset
    } else if (offset == 0x70) {
        const char c = static_cast<char>(value & 0xFF);
        if (now_)
            busy_until_ = std::max(busy_until_, now_()) + character_();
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
