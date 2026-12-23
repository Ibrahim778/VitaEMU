#include "hw/soc/long_timer.h"

#include <cstdio>
#include <string>
#include <utility>

namespace vitaemu {

namespace {
constexpr Addr kCountLow = 0x00, kCountHigh = 0x04, kLimitLow = 0x08, kLimitHigh = 0x0C, kControl = 0x1C;
// The two settings the kernel boot loader uses. What their bits mean is not known.
constexpr std::uint32_t kStop = 0x2F345008, kRun = 0x2F34500D;
constexpr Picoseconds kTick = 1'000'000;  // a microsecond

std::string hex(std::uint32_t value) {
    char text[11];
    std::snprintf(text, sizeof text, "0x%08x", static_cast<unsigned>(value));
    return text;
}

std::uint64_t with_word(std::uint64_t whole, bool high, std::uint32_t word) {
    return high ? (whole & 0xFFFFFFFF) | std::uint64_t{word} << 32 : (whole & ~std::uint64_t{0xFFFFFFFF}) | word;
}
}  // namespace

LongTimer::LongTimer(const char* name, Diagnostics& diag, std::function<Picoseconds()> now)
    : name_(name), diag_(diag), now_(std::move(now)) {}

void LongTimer::reset() {
    count_ = limit_ = 0;
    running_ = false;
}

// A processor that is a little behind the one that started the timer sees it as it was
// when it started.
std::uint64_t LongTimer::count() const {
    const Picoseconds now = running_ ? now_() : 0;
    return running_ && now > started_ ? count_ + (now - started_) / kTick : count_;
}

std::uint32_t LongTimer::read(Addr offset, unsigned size) {
    if (size != 4 || (offset != kCountLow && offset != kCountHigh))
        throw UnmappedOffset(name_, offset);
    return static_cast<std::uint32_t>(offset == kCountHigh ? count() >> 32 : count());
}

void LongTimer::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4 || (offset > kLimitHigh && offset != kControl) || offset % 4 != 0)
        throw UnmappedOffset(name_, offset);
    const auto unknown = [&](const std::string& what) {
        diag_.stop("unknown timer setting", std::string(name_) + ": " + what);
    };
    if (offset != kControl) {
        if (running_)
            unknown("offset " + hex(offset) + " written while it runs");
        else if (offset <= kCountHigh)
            count_ = with_word(count_, offset == kCountHigh, value);
        else
            limit_ = with_word(limit_, offset == kLimitHigh, value);
    } else if (value == kStop) {
        count_ = count();
        running_ = false;
    } else if (value != kRun) {
        unknown("control written with " + hex(value));
    } else if (limit_ != ~std::uint64_t{0}) {
        unknown("started with a limit that is not all ones");
    } else if (!running_) {
        running_ = true;
        started_ = now_();
    }
}

}  // namespace vitaemu
