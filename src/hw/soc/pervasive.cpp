#include "hw/soc/pervasive.h"

#include <cstdio>

namespace vitaemu {

namespace {
std::string hex32(std::uint32_t v) {
    char text[16];
    std::snprintf(text, sizeof text, "0x%08x", v);
    return text;
}
}  // namespace

Pervasive::Pervasive(Diagnostics& diag, EventSink events, std::uint32_t revision)
    : diag_(diag), events_(std::move(events)), revision_(revision) {}

void Pervasive::reset() { regs_.clear(); }

// The registers the loaders are known to use (docs/hardware/pervasive.md). Each is
// plain storage that reads back what was written; nothing else exists.
bool Pervasive::is_storage(Addr o) {
    switch (o) {
    case 0x0030: case 0x0044: case 0x0050: case 0x0124: case 0x0180: case 0x0194:  // misc
    case 0x1000: case 0x10A0: case 0x1100: case 0x1160: case 0x1184: case 0x1190:  // resets
    case 0x2000: case 0x20A0: case 0x2100: case 0x2160: case 0x2180:               // gates
    case 0x3000: case 0x3040: case 0x3050: case 0x3090:                            // clocks
    case 0x10C00:
        return true;
    default:
        break;
    }
    if (o & 3)
        return false;
    return (o >= 0x1120 && o <= 0x113C)     // UART resets
           || (o >= 0x2120 && o <= 0x213C)  // UART gates
           || (o >= 0x5000 && o <= 0x501C); // UART clock generators
}

bool Pervasive::poke(Addr offset, std::uint32_t value) {
    if (!is_storage(offset))
        return false;
    regs_[offset] = value;
    return true;
}

std::uint32_t Pervasive::peek(Addr offset) const {
    const auto it = regs_.find(offset);
    return it == regs_.end() ? 0 : it->second;
}

std::uint32_t Pervasive::read(Addr offset, unsigned size) {
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    if (offset == kRevision)
        return revision_;
    if (!is_storage(offset))
        throw UnmappedOffset(name(), offset);
    return peek(offset);
}

void Pervasive::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4 || !is_storage(offset))
        throw UnmappedOffset(name(), offset);
    if (offset == kCmepClock) {
        // The low nibble selects the clock the control-bus timer counts at.
        unsigned mhz = 0;
        switch (value & 0xF) {
        case 4: mhz = 56; break;
        case 6: mhz = 111; break;
        default:
            diag_.stop("unknown clock setting", "Cmep clock register written with " + hex32(value));
            return;
        }
        regs_[offset] = value;
        if (on_cmep_clock)
            on_cmep_clock(mhz);
        return;
    }
    regs_[offset] = value;
    if (offset == kArmReset && events_)
        events_("arm reset", hex32(value));
}

}  // namespace vitaemu
