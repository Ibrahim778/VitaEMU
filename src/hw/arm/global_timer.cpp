#include "hw/arm/global_timer.h"

namespace vitaemu {

namespace {
constexpr Addr kLow = 0x00, kHigh = 0x04, kControl = 0x08;
constexpr std::uint32_t kEnable = 1;  // the comparator, its interrupt and the prescaler are not modelled
// 333 ticks every 2000 ns: what DTrace reckons with.
constexpr std::uint64_t kTicks = 333, kPicoseconds = 2'000'000;
}  // namespace

std::uint64_t GlobalTimer::count() const {
    if (!on_)
        return counted_;
    const std::uint64_t ps = now_() - since_;
    return counted_ + ps / kPicoseconds * kTicks + ps % kPicoseconds * kTicks / kPicoseconds;
}

std::uint32_t GlobalTimer::read(Addr offset, unsigned size) {
    if (size != 4 || (offset != kLow && offset != kHigh && offset != kControl))
        throw UnmappedOffset(name(), offset);
    if (offset == kControl)
        return on_;
    return static_cast<std::uint32_t>(offset == kLow ? count() : count() >> 32);
}

void GlobalTimer::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size == 4 && offset == kControl && value <= kEnable) {
        counted_ = count();
        since_ = now_();
        on_ = value;
        return;
    }
    // The architecture has the counter written only while it is off.
    if (size != 4 || on_ || (offset != kLow && offset != kHigh))
        throw UnmappedOffset(name(), offset);
    counted_ = offset == kLow ? (counted_ & ~0xFFFFFFFFull) | value : (counted_ & 0xFFFFFFFF) | static_cast<std::uint64_t>(value) << 32;
}

void GlobalTimer::reset() {
    on_ = false;
    counted_ = 0;
    since_ = 0;
}

}  // namespace vitaemu
