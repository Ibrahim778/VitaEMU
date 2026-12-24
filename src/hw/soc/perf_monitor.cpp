#include "hw/soc/perf_monitor.h"

namespace vitaemu {

namespace {
constexpr Addr kTraceStatus = 0x0084, kTimebaseLow = 0x0088, kTimebaseHigh = 0x008C, kEventMask0 = 0x1048, kEventMask1 = 0x1050,
               kControl = 0x10BC, kStartLow = 0x10C0, kStartHigh = 0x10C4;
constexpr std::uint32_t kOn = 1;
constexpr std::uint64_t kTicksPerMicrosecond = 333;  // ScePamgr tells its users so (docs/STANDINS.md)

bool setting(Addr offset) {
    return offset == kEventMask0 || offset == kEventMask1 || offset == kControl || offset == kStartLow || offset == kStartHigh;
}
}  // namespace

std::uint64_t PerfMonitor::timebase() const {
    const auto it = settings_.find(kControl);
    if (it == settings_.end() || !(it->second & kOn))
        return counted_;
    const std::uint64_t ps = now_() - since_;
    return counted_ + ps / 1'000'000 * kTicksPerMicrosecond + ps % 1'000'000 * kTicksPerMicrosecond / 1'000'000;
}

std::uint32_t PerfMonitor::read(Addr offset, unsigned size) {
    if (size == 4 && offset == kTimebaseLow)
        return static_cast<std::uint32_t>(timebase());
    if (size == 4 && offset == kTimebaseHigh)
        return static_cast<std::uint32_t>(timebase() >> 32);
    if (size == 4 && offset == kTraceStatus)
        return 0;  // nothing is traced
    if (size != 4 || !setting(offset))
        throw UnmappedOffset(name(), offset);
    const auto it = settings_.find(offset);
    return it == settings_.end() ? 0 : it->second;
}

void PerfMonitor::write(Addr offset, unsigned size, std::uint32_t value) {
    // What another bit of the control does is not known.
    if (size != 4 || !setting(offset) || (offset == kControl && value > kOn))
        throw UnmappedOffset(name(), offset);
    if (offset == kControl) {
        const bool was_on = settings_[kControl] & kOn;
        counted_ = !was_on && (value & kOn) ? std::uint64_t{settings_[kStartHigh]} << 32 | settings_[kStartLow] : timebase();
        since_ = now_();
    }
    settings_[offset] = value;
}

void PerfMonitor::reset() {
    settings_.clear();
    counted_ = 0;
    since_ = 0;
}

}  // namespace vitaemu
