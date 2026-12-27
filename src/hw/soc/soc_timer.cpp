#include "hw/soc/soc_timer.h"

#include <algorithm>
#include <cstdio>
#include <optional>
#include <utility>

namespace vitaemu {

// Bits 31:24 the divider less one, 23:20 the clock, 10:8 a second choice of clock 2.
// Of the low byte: bit 0 runs, 1 interrupts when a word timer's 32 bits are full, 2 and 3
// with the limit, 4 starts again from 0 there. That is how the kernel's timer module uses
// them; which of 2 and 3 does what is not known (docs/STANDINS.md, 93).
constexpr std::uint32_t kRun = 1, kFull = 2, kLimit = 0x0C, kAgain = 0x10, kModes = 0x1F;

namespace {

constexpr std::uint32_t kStatusBits = 3;
constexpr Picoseconds kMicrosecond = 1'000'000;

std::string hex(std::uint32_t value) {
    char text[11];
    std::snprintf(text, sizeof text, "0x%08x", static_cast<unsigned>(value));
    return text;
}

std::uint64_t with_word(std::uint64_t whole, bool high, std::uint32_t word) {
    return high ? (whole & 0xFFFFFFFF) | std::uint64_t{word} << 32 : (whole & ~std::uint64_t{0xFFFFFFFF}) | word;
}

}  // namespace

// Megahertz of the clock a control word chooses; 0: there is none, and it does not tick. Nothing:
// not modelled. Those are the displays' frames, lines and pixels and the audio clock, which no module asks for.
static std::optional<std::uint32_t> clock_of(std::uint32_t control) {
    switch (control >> 20 & 0xF) {
    case 0: return 222;
    case 1: return 37;
    case 2:
        switch (control >> 8 & 7) {
        case 0: return 27;
        case 1:
        case 6:
        case 7: return 0;
        default: return std::nullopt;
        }
    case 3: return 48;
    case 4:
    case 5:
    case 8:
    case 9: return std::nullopt;
    default: return 0;
    }
}

SocTimer::SocTimer(std::string name, Kind kind, Diagnostics& diag, Scheduler& scheduler,
                   std::function<Picoseconds()> now)
    : name_(std::move(name)), kind_(kind), diag_(diag), scheduler_(scheduler), now_(std::move(now)) {}

SocTimer::~SocTimer() { scheduler_.cancel(event_); }

void SocTimer::reset() {
    scheduler_.cancel(event_);
    event_ = 0;
    running_ = false;
    control_ = 0;
    start_ = rounds_ = limit_ = 0;
    set_status(0);
}

// A processor that is a little behind the one that started the timer sees it as it was
// when it started.
std::uint64_t SocTimer::count() const {
    const Picoseconds now = running_ ? now_() : 0;
    if (!running_ || now <= started_)
        return start_;
    const std::uint64_t ticks =
        (now - started_) / kMicrosecond * mhz_ + (now - started_) % kMicrosecond * mhz_ / kMicrosecond;
    const std::uint64_t whole = start_ + ticks / divider_;
    if ((control_ & kAgain) && limit_)
        return whole % limit_;
    return kind_ == Kind::Word ? whole & 0xFFFFFFFF : whole;
}

// The first moment at which this many counts have passed since started_.
Picoseconds SocTimer::time_of(std::uint64_t ticks) const {
    ticks *= divider_;
    return started_ + ticks / mhz_ * kMicrosecond + (ticks % mhz_ * kMicrosecond + mhz_ - 1) / mhz_;
}

void SocTimer::settle() {
    start_ = count();
    rounds_ = 0;
    if (running_)
        started_ = now_();
}

void SocTimer::arrange() {
    scheduler_.cancel(event_);
    event_ = 0;
    if (!running_ || !mhz_)
        return;
    std::uint64_t ticks;
    if (control_ & kAgain) {
        // Back at 0; without a limit, when the count overflows (docs/STANDINS.md, 196).
        if (!limit_ && kind_ == Kind::Long)
            return;
        ticks = (rounds_ + 1) * (limit_ ? limit_ : std::uint64_t{1} << 32) - start_;
    } else if (control_ & kFull) {
        ticks = (rounds_ + 1) * (std::uint64_t{1} << 32) - start_;
    } else if (!(control_ & kLimit)) {
        return;
    } else {
        // One count after the limit (docs/STANDINS.md, 92). All ones, or a limit that has
        // passed: nothing.
        const std::uint64_t none = kind_ == Kind::Long ? ~std::uint64_t{0} : 0xFFFFFFFF;
        if (limit_ == none || count() > limit_)
            return;
        ticks = limit_ - start_ + 1;
    }
    if (ticks > UINT64_MAX / 2 / kMicrosecond / divider_)
        return;  // months away
    const Picoseconds at = time_of(ticks);
    event_ = scheduler_.schedule(at > scheduler_.now() ? at - scheduler_.now() : 0, [this] { matched(); });
}

void SocTimer::matched() {
    event_ = 0;
    set_status(kStatusBits);
    if (running_ && (control_ & (kAgain | kFull))) {
        rounds_++;
        arrange();
    }
}

void SocTimer::set_status(std::uint32_t status) {
    const bool was = status_ != 0;
    status_ = status;
    if (was != (status != 0) && on_interrupt)
        on_interrupt(status != 0);
}

void SocTimer::unknown(const std::string& what) { diag_.stop("unknown timer setting", name_ + ": " + what); }

std::uint32_t SocTimer::read(Addr offset, unsigned size) {
    if (size == 4 && kind_ == Kind::Long && (offset == 0x00 || offset == 0x04))
        return static_cast<std::uint32_t>(offset ? count() >> 32 : count());
    if (size == 4 && kind_ == Kind::Word && offset == 0x04)
        return static_cast<std::uint32_t>(count());
    if (size == 4 && offset == (kind_ == Kind::Long ? 0x1Cu : 0x08u))
        return control_;
    if (size == 4 && offset == (kind_ == Kind::Long ? 0x18u : 0x14u))
        return status_;
    if (size == 4 && offset == (kind_ == Kind::Long ? 0x08u : 0x00u))
        return static_cast<std::uint32_t>(limit_);
    if (size == 4 && kind_ == Kind::Long && offset == 0x0C)
        return static_cast<std::uint32_t>(limit_ >> 32);
    throw UnmappedOffset(name(), offset);
}

void SocTimer::write(Addr offset, unsigned size, std::uint32_t value) {
    enum class Register { Count, CountHigh, Limit, LimitHigh, Control, Status, Unused, None };
    static constexpr Register kLong[] = {Register::Count,  Register::CountHigh, Register::Limit,  Register::LimitHigh,
                                         Register::Unused, Register::Unused,    Register::Status, Register::Control};
    static constexpr Register kWord[] = {Register::Limit, Register::Count,  Register::Control, Register::Unused,
                                         Register::None,  Register::Status, Register::None,    Register::None};
    const Register which =
        size != 4 || offset % 4 || offset > 0x1C ? Register::None : (kind_ == Kind::Long ? kLong : kWord)[offset / 4];
    switch (which) {
    case Register::None: throw UnmappedOffset(name(), offset);
    case Register::Unused:
        if (value)
            unknown("offset " + hex(offset) + " written with " + hex(value));
        return;
    case Register::Count:
    case Register::CountHigh:
        if (running_) {
            unknown("its count written while it runs");
            return;
        }
        start_ = with_word(start_, which == Register::CountHigh, value);
        return;
    case Register::Limit:
    case Register::LimitHigh:
        if (running_ && (control_ & kAgain))
            settle();
        limit_ = with_word(limit_, which == Register::LimitHigh, value);
        break;
    case Register::Status:
        if (value & ~kStatusBits) {
            unknown("its status written with " + hex(value));
            return;
        }
        // Which of the two bits is the match is not known. Every handler clears bit 1.
        if (value & 2)
            set_status(0);
        return;
    case Register::Control: {
        const std::uint32_t mode = value & 0xFF;
        if ((mode & ~kModes) || (mode & kLimit) == 4 || ((mode & kFull) && (kind_ == Kind::Long || (mode & kLimit))) ||
            ((mode & kAgain) && !(mode & kLimit)) || ((value & kRun) && !clock_of(value))) {
            unknown("control written with " + hex(value));
            return;
        }
        if (value == control_)
            return;
        settle();
        control_ = value;
        running_ = value & kRun;
        mhz_ = clock_of(value).value_or(0);
        divider_ = (value >> 24) + 1;
        started_ = now_();
        break;
    }
    }
    const bool was = event_ != 0;
    arrange();
    if ((was || event_) && on_alarm_set)
        on_alarm_set();
}

}  // namespace vitaemu
