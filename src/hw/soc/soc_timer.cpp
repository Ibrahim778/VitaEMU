#include "hw/soc/soc_timer.h"

#include <algorithm>
#include <cstdio>
#include <utility>

namespace vitaemu {

// Bits 31:24 the divider less one, 23:20 the clock, bit 0 "run". The rest is not
// understood, so only the words that were seen are taken (docs/STANDINS.md, 93).
struct SocTimer::Setting {
    std::uint32_t control;
    std::uint32_t mhz;  // counts in a microsecond
    bool run, repeats;
};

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

const SocTimer::Setting* SocTimer::setting(std::uint32_t control) {
    static constexpr Setting kKnown[] = {
        {0, 1, false, false},
        {0x2F345008, 1, false, false}, {0x2F34500D, 1, true, false},   // 48 MHz / 48
        {0xDD00000D, 1, true, false},                                  // 222 MHz / 222
        {0x00200000, 27, false, false}, {0x0020001D, 27, true, true},
    };
    const auto at = std::find_if(std::begin(kKnown), std::end(kKnown), [&](const Setting& s) { return s.control == control; });
    return at == std::end(kKnown) ? nullptr : at;
}

SocTimer::SocTimer(std::string name, Kind kind, Diagnostics& diag, Scheduler& scheduler, std::function<Picoseconds()> now)
    : name_(std::move(name)), kind_(kind), diag_(diag), scheduler_(scheduler), now_(std::move(now)) {}

SocTimer::~SocTimer() { scheduler_.cancel(event_); }

void SocTimer::reset() {
    scheduler_.cancel(event_);
    event_ = 0;
    running_ = nullptr;
    start_ = rounds_ = limit_ = 0;
    set_status(0);
}

// A processor that is a little behind the one that started the timer sees it as it was
// when it started.
std::uint64_t SocTimer::count() const {
    const Picoseconds now = running_ ? now_() : 0;
    if (!running_ || now <= started_)
        return start_;
    const std::uint64_t whole = start_ + (now - started_) / kMicrosecond * running_->mhz +
                                (now - started_) % kMicrosecond * running_->mhz / kMicrosecond;
    if (running_->repeats && limit_)
        return whole % limit_;
    return kind_ == Kind::Word ? whole & 0xFFFFFFFF : whole;
}

// The first moment at which this many counts have passed since started_.
Picoseconds SocTimer::time_of(std::uint64_t ticks) const {
    const std::uint32_t mhz = running_->mhz;
    return started_ + ticks / mhz * kMicrosecond + (ticks % mhz * kMicrosecond + mhz - 1) / mhz;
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
    if (!running_)
        return;
    std::uint64_t ticks;
    if (running_->repeats) {
        if (!limit_)
            return unknown("started to repeat with a limit of 0");
        ticks = (rounds_ + 1) * limit_ - start_;  // back at 0
    } else {
        // One count after the limit (docs/STANDINS.md, 92). All ones, or a limit that has
        // passed: nothing.
        const std::uint64_t none = kind_ == Kind::Long ? ~std::uint64_t{0} : 0xFFFFFFFF;
        if (limit_ == none || count() > limit_)
            return;
        ticks = limit_ - start_ + 1;
        if (ticks > UINT64_MAX / 2 / kMicrosecond)
            return;  // months away
    }
    const Picoseconds at = time_of(ticks);
    event_ = scheduler_.schedule(at > scheduler_.now() ? at - scheduler_.now() : 0, [this] { matched(); });
}

void SocTimer::matched() {
    event_ = 0;
    set_status(kStatusBits);
    if (running_ && running_->repeats) {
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
    throw UnmappedOffset(name(), offset);  // nobody has read the others
}

void SocTimer::write(Addr offset, unsigned size, std::uint32_t value) {
    enum class Register { Count, CountHigh, Limit, LimitHigh, Control, Status, Unused, None };
    static constexpr Register kLong[] = {Register::Count, Register::CountHigh, Register::Limit, Register::LimitHigh,
                                         Register::Unused, Register::Unused, Register::Status, Register::Control};
    static constexpr Register kWord[] = {Register::Limit, Register::Count, Register::Control, Register::Unused,
                                         Register::None, Register::Status, Register::None, Register::None};
    const Register which = size != 4 || offset % 4 || offset > 0x1C ? Register::None : (kind_ == Kind::Long ? kLong : kWord)[offset / 4];
    switch (which) {
    case Register::None: throw UnmappedOffset(name(), offset);
    case Register::Unused:
        if (value)
            unknown("offset " + hex(offset) + " written with " + hex(value));
        return;
    case Register::Count:
    case Register::CountHigh:
        if (running_)
            return unknown("its count written while it runs");
        start_ = with_word(start_, which == Register::CountHigh, value);
        return;
    case Register::Limit:
    case Register::LimitHigh:
        if (running_ && running_->repeats)
            settle();
        limit_ = with_word(limit_, which == Register::LimitHigh, value);
        break;
    case Register::Status:
        if (value & ~kStatusBits)
            return unknown("its status written with " + hex(value));
        // Which of the two bits is the match is not known. Every handler clears bit 1.
        if (value & 2)
            set_status(0);
        return;
    case Register::Control: {
        const Setting* next = setting(value);
        if (!next)
            return unknown("control written with " + hex(value));
        if (next == running_)
            return;
        settle();
        running_ = next->run ? next : nullptr;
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
