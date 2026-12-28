#include "hw/arm/core_watch.h"

namespace vitaemu {

namespace {
constexpr Addr kMask = 0x000, kStatus = 0x004, kControl = 0x100, kWays = 0x200, kEnd = 0x400;
constexpr std::uint32_t kOn = 1;
constexpr unsigned kLastShift = 8;

// The fourth word of a branch. The numbers are those of the trace port of ARM's Cortex-A9.
std::uint32_t described(const ArmWay& way) {
    using K = ArmWay::Kind;
    constexpr std::uint32_t kLink = 1u << 8;
    constexpr std::uint32_t kWide = 1u << 9;
    constexpr std::uint32_t kTaken = 1u << 10;
    constexpr std::uint32_t kThumb = 1u << 12;
    constexpr std::uint32_t kValid = 1u << 31;
    std::uint32_t type = 0;
    std::uint32_t exception = 0;
    switch (way.kind) {
    case K::None: return 0;
    case K::Branch: type = 0; break;
    case K::Indirect: type = 1; break;
    case K::Exception: type = 2; break;
    case K::Barrier: type = 3; break;
    }
    switch (way.exception) {
    case 1: exception = 0x9; break;   // undefined instruction
    case 2: exception = 0xA; break;   // svc
    case 3: exception = 0xB; break;   // prefetch abort
    case 4: exception = 0xC; break;   // data abort
    case 5: exception = 0xE; break;   // IRQ
    case 6: exception = 0xF; break;   // FIQ
    case 7: exception = 0xB; break;   // bkpt
    case 13: exception = 0x2; break;  // smc
    default: break;
    }
    return type | exception << 4 | (way.link ? kLink : 0) | (way.wide ? kWide : 0) | (way.taken ? kTaken : 0) |
           (way.to & 1 ? kThumb : 0) | kValid;
}
}  // namespace

std::uint32_t CoreWatch::read(Addr offset, unsigned size) {
    if (size != 4 || offset % 4 || offset >= kEnd)
        throw UnmappedOffset(name(), offset);
    if (offset == kStatus)
        return status_;
    if (offset == kControl) {
        if (!ways)
            return control_;
        const ArmWays now = ways();
        return (now.on ? kOn : 0) | now.last << kLastShift;
    }
    if (offset < kWays)  // the mask too: nobody has seen what it reads as
        throw UnmappedOffset(name(), offset);
    if (!ways)
        return 0;
    const ArmWay way = ways().all[(offset - kWays) / 16];
    switch (offset / 4 % 4) {
    case 0: return way.space;
    case 1: return way.from & ~1u;
    case 2: return way.to & ~1u;
    default: return described(way);
    }
}

void CoreWatch::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    switch (offset) {
    case kMask:
        mask_ = value;
        look();
        break;
    case kStatus:
        if (value & 1) {
            status_ = 0;
            if (on_interrupt)
                on_interrupt(false);
            look();
        }
        break;
    case kControl:
        control_ = value;
        if (watch_ways)
            watch_ways(value & kOn);
        break;
    default: throw UnmappedOffset(name(), offset);
    }
}

void CoreWatch::reset() {
    mask_ = status_ = control_ = 0;
    if (on_interrupt)
        on_interrupt(false);
    if (watch_float)
        watch_float(0);
}

// The core is only to tell of the first exceptions: what comes after them, the status does not show.
void CoreWatch::look() {
    if (!watch_float || status_)
        return;
    if (const std::uint32_t flags = watch_float(mask_))
        float_flags(flags);
}

void CoreWatch::float_flags(std::uint32_t flags) {
    if (status_)
        return;
    status_ = flags;
    watch_float(0);
    if (on_interrupt)
        on_interrupt(true);
}

}  // namespace vitaemu
