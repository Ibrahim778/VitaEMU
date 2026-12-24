#include "hw/arm/global_timer.h"

#include <algorithm>

namespace vitaemu {

namespace {
constexpr Addr kLow = 0x00, kHigh = 0x04, kControl = 0x08, kStatus = 0x0C, kAtLow = 0x10, kAtHigh = 0x14, kStep = 0x18;
// Of the control register. The first and the prescaler are there once, the others for each core.
constexpr std::uint32_t kEnable = 1, kCompare = 2, kAsk = 4, kAgain = 8, kPrescaler = 0xFF00, kShared = kEnable | kPrescaler, kOwn = kCompare | kAsk | kAgain;
// 333 ticks every 2000 ns: what DTrace reckons with.
constexpr std::uint64_t kTicks = 333, kPicoseconds = 2'000'000;

std::uint64_t with_word(std::uint64_t whole, bool high, std::uint32_t word) {
    return high ? (whole & 0xFFFFFFFF) | std::uint64_t{word} << 32 : (whole & ~std::uint64_t{0xFFFFFFFF}) | word;
}
}  // namespace

// A core that is a little behind the one that started it sees it as it was then.
std::uint64_t GlobalTimer::count() const {
    const Picoseconds now = control_ & kEnable ? now_() : 0;
    if (now <= since_)
        return counted_;
    const std::uint64_t ps = now - since_;
    return counted_ + (ps / kPicoseconds * kTicks + ps % kPicoseconds * kTicks / kPicoseconds) / ((control_ >> 8) + 1);
}

// Reached or passed: a comparator that is set too late matches at once (docs/STANDINS.md, 317).
void GlobalTimer::look() {
    if (!(control_ & kEnable))
        return;
    const std::uint64_t now = count();
    for (unsigned n = 0; n < kCores; n++) {
        Comparator& c = comparators_[n];
        if (!(c.control & kCompare) || now < c.at)
            continue;
        if ((c.control & kAgain) && c.step)
            c.at += ((now - c.at) / c.step + 1) * c.step;
        if (std::exchange(c.reached, true) || !(c.control & kAsk))
            continue;
        if (on_match)
            on_match(n);
    }
}

void GlobalTimer::arrange() {
    scheduler_.cancel(event_);
    event_ = 0;
    if (!(control_ & kEnable))
        return;
    std::uint64_t next = UINT64_MAX;
    for (const Comparator& c : comparators_)
        if ((c.control & kCompare) && c.at > counted_ && (!c.reached || (c.control & kAgain)))
            next = std::min(next, c.at - counted_);
    const std::uint64_t divider = (control_ >> 8) + 1;
    if (next > UINT64_MAX / 2 / kPicoseconds / divider)
        return;  // months away, or nothing
    next *= divider;
    // The first moment at which so many ticks have passed.
    const Picoseconds at = since_ + next / kTicks * kPicoseconds + (next % kTicks * kPicoseconds + kTicks - 1) / kTicks;
    event_ = scheduler_.schedule(at > scheduler_.now() ? at - scheduler_.now() : 0, [this] {
        event_ = 0;
        look();
        arrange();
    });
}

std::uint32_t GlobalTimer::read(Addr offset, unsigned size) {
    if (size != 4 || offset % 4 || offset > kStep)
        throw UnmappedOffset(name(), offset);
    look();
    const Comparator& c = comparators_[core ? core() : 0];
    switch (offset) {
    case kLow: return static_cast<std::uint32_t>(count());
    case kHigh: return static_cast<std::uint32_t>(count() >> 32);
    case kControl: return control_ | c.control;
    case kStatus: return c.reached;
    case kAtLow: return static_cast<std::uint32_t>(c.at);
    case kAtHigh: return static_cast<std::uint32_t>(c.at >> 32);
    default: return c.step;
    }
}

void GlobalTimer::write(Addr offset, unsigned size, std::uint32_t value) {
    // The architecture has the counter written only while it is off.
    if (size != 4 || offset % 4 || offset > kStep || ((offset == kLow || offset == kHigh) && (control_ & kEnable)) || (offset == kControl && (value & ~(kShared | kOwn))) ||
        (offset == kStatus && value > 1))
        throw UnmappedOffset(name(), offset);
    look();
    Comparator& c = comparators_[core ? core() : 0];
    switch (offset) {
    case kLow:
    case kHigh: counted_ = with_word(counted_, offset == kHigh, value); break;
    case kControl: {
        if ((value & kShared) != control_) {
            counted_ = count();
            since_ = now_();
            control_ = value & kShared;
        }
        const bool asked = c.reached && (c.control & kAsk);
        c.control = value & kOwn;
        if (!asked && c.reached && (c.control & kAsk) && on_match)
            on_match(core ? core() : 0);
        break;
    }
    case kStatus:
        if (value)
            c.reached = false;
        break;
    case kAtLow:
    case kAtHigh: c.at = with_word(c.at, offset == kAtHigh, value); break;
    default: c.step = value; break;
    }
    look();
    const bool was = event_ != 0;
    arrange();
    if ((was || event_) && on_alarm_set)
        on_alarm_set();
}

void GlobalTimer::reset() {
    scheduler_.cancel(event_);
    event_ = 0;
    control_ = 0;
    counted_ = 0;
    since_ = 0;
    comparators_ = {};
}

}  // namespace vitaemu
