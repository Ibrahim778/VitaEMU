#include "hw/arm/private_timers.h"

#include <algorithm>

#include "hw/arm/periph_clock.h"

namespace vitaemu {

namespace {
constexpr Addr kLoad = 0x00, kCounter = 0x04, kControl = 0x08, kStatus = 0x0C, kWatchdog = 0x20, kResetStatus = 0x30,
               kDisable = 0x34;
constexpr std::uint32_t kEnable = 1, kAgain = 2, kAsk = 4, kGuards = 8, kPrescaler = 0xFF00;
constexpr std::uint32_t kFirstWord = 0x12345678, kSecondWord = 0x87654321;

bool goes_round(std::uint32_t control) { return (control & (kAgain | kGuards)) == kAgain; }
std::uint64_t divider(std::uint32_t control) { return ((control & kPrescaler) >> 8) + 1; }
}  // namespace

// A core that is a little behind the one that made it count sees it as it was then.
std::uint64_t PrivateTimers::ticks(const Countdown& c) const {
    const Picoseconds now = c.control & kEnable ? now_() : 0;
    return now > c.since ? periph_clock::ticks(now - c.since) / divider(c.control) : 0;
}

// It is at 0 for one tick, and with the next one at what it is loaded with.
std::uint32_t PrivateTimers::count(const Countdown& c) const {
    const std::uint64_t gone = ticks(c);
    if (gone <= c.counted)
        return c.counted - static_cast<std::uint32_t>(gone);
    return goes_round(c.control)
               ? c.load - static_cast<std::uint32_t>((gone - c.counted - 1) % (std::uint64_t{c.load} + 1))
               : 0;
}

// One that is at 0 already does not come to it, and with 0 to load it stays there (docs/STANDINS.md, 398).
std::uint64_t PrivateTimers::zeros(const Countdown& c) const {
    const std::uint64_t gone = ticks(c);
    if (gone < c.counted || !(c.control & kEnable))
        return 0;
    return (c.counted ? 1 : 0) +
           (goes_round(c.control) && c.load ? (gone - c.counted) / (std::uint64_t{c.load} + 1) : 0);
}

void PrivateTimers::begin(Countdown& c, std::uint32_t at, Picoseconds now) {
    c.counted = at;
    c.since = now;
    c.seen = 0;
}

void PrivateTimers::settle(Countdown& c) { begin(c, count(c), std::max(c.since, now_())); }

void PrivateTimers::look(unsigned who, bool watchdog) {
    Core& own = cores_[who];
    Countdown& c = watchdog ? own.watchdog : own.timer;
    const std::uint64_t so_often = zeros(c);
    if (so_often <= c.seen)
        return;
    c.seen = so_often;
    if (c.control & kGuards) {
        own.was_reset = true;
        if (on_reset_request)
            on_reset_request(who);
        return;
    }
    if (!std::exchange(c.zero, true) && (c.control & kAsk) && on_zero)
        on_zero(who, watchdog ? kWatchdogInterrupt : kTimerInterrupt);
}

void PrivateTimers::look() {
    for (unsigned n = 0; n < kCores; n++) {
        look(n, false);
        look(n, true);
    }
}

// Of one whose flag is up nothing new can be told until that is cleared.
void PrivateTimers::arrange() {
    scheduler_.cancel(event_);
    event_ = 0;
    Picoseconds next = UINT64_MAX;
    for (const Core& own : cores_) {
        for (const Countdown* const c : {&own.timer, &own.watchdog}) {
            if (!(c->control & kEnable) || (c->zero && !(c->control & kGuards)))
                continue;
            const std::uint64_t round = goes_round(c->control) && c->load ? std::uint64_t{c->load} + 1 : 0;
            const std::uint64_t times = c->seen + (c->counted ? 0 : 1);
            if (times && !round)
                continue;  // it has been there, and stays
            next = std::min(next, c->since + periph_clock::time((c->counted + times * round) * divider(c->control)));
        }
    }
    if (next == UINT64_MAX)
        return;
    event_ = scheduler_.schedule(next > scheduler_.now() ? next - scheduler_.now() : 0, [this] {
        event_ = 0;
        look();
        arrange();
    });
}

std::uint32_t PrivateTimers::read(Addr offset, unsigned size) {
    if (size != 4 || offset % 4)
        throw UnmappedOffset(name(), offset);
    look();
    const Core& own = cores_[core ? core() : 0];
    if (offset == kResetStatus)
        return own.was_reset;
    const Countdown& c = offset >= kWatchdog ? own.watchdog : own.timer;
    switch (offset >= kWatchdog ? offset - kWatchdog : offset) {
    case kLoad: return c.load;
    case kCounter: return count(c);
    case kControl: return c.control;
    case kStatus: return c.zero;
    default: throw UnmappedOffset(name(), offset);
    }
}

void PrivateTimers::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4 || offset % 4)
        throw UnmappedOffset(name(), offset);
    look();
    const unsigned who = core ? core() : 0;
    Core& own = cores_[who];
    const bool watchdog = offset >= kWatchdog;
    const bool second = std::exchange(own.disabling, false);
    Countdown& c = watchdog ? own.watchdog : own.timer;
    if (offset == kResetStatus) {
        if (value & 1)
            own.was_reset = false;
    } else if (offset == kDisable) {
        own.disabling = value == kFirstWord;
        if (second && value == kSecondWord) {
            settle(c);
            c.control &= ~kGuards;
        }
    } else {
        switch (watchdog ? offset - kWatchdog : offset) {
        case kLoad:
            c.load = value;
            begin(c, value, now_());
            break;
        case kCounter:
            if (c.control & kGuards)
                break;  // it is fed by the load register only
            begin(c, value, now_());
            break;
        case kControl: {
            if (value & ~(kEnable | kAgain | kAsk | kPrescaler | (watchdog ? kGuards : 0)))
                throw UnmappedOffset(name(), offset);
            const bool asked = c.zero && (c.control & kAsk);
            const std::uint32_t control = value | (c.control & kGuards);
            if ((control ^ c.control) & ~kAsk)
                settle(c);
            c.control = control;
            if (!asked && c.zero && (control & kAsk) && on_zero)
                on_zero(who, watchdog ? kWatchdogInterrupt : kTimerInterrupt);
            break;
        }
        case kStatus:
            if (value & 1)
                c.zero = false;
            break;
        default: throw UnmappedOffset(name(), offset);
        }
    }
    const bool was = event_ != 0;
    arrange();
    if ((was || event_) && on_alarm_set)
        on_alarm_set();
}

void PrivateTimers::reset() {
    scheduler_.cancel(event_);
    event_ = 0;
    for (Core& own : cores_)
        own = Core{.was_reset = own.was_reset};
}

}  // namespace vitaemu
