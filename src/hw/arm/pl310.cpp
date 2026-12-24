#include "hw/arm/pl310.h"

namespace vitaemu {

namespace {
constexpr Addr kCacheId = 0x000;
constexpr std::uint32_t kCacheIdValue = 0x410000C7;  // docs/STANDINS.md, 56

bool is_setting(Addr o) {
    switch (o) {
    case 0x100:  // control: bit 0 turns the cache on
    case 0x104:  // auxiliary control
    case 0x108:  // tag RAM latency
    case 0x10C:  // data RAM latency
    case 0xF60:  // prefetch control
    case 0xF80:  // power control
    case 0x204:  // what event counter 1 counts
    case 0x208:  // what event counter 0 counts
        return true;
    default:
        return false;
    }
}

// Reading one of these says whether it is still at work: never.
bool is_operation(Addr o) {
    switch (o) {
    case 0x730:  // sync
    case 0x770:  // invalidate a line by physical address
    case 0x77C:  // invalidate by way
    case 0x7B0:  // clean a line by physical address
    case 0x7F0:  // clean and invalidate a line by physical address
    case 0x7FC:  // clean and invalidate by way
        return true;
    default:
        return false;
    }
}
// The event counters. They count requests that reach the level 2 cache and what becomes of them,
// and there is no such cache here: they stand at what was written (docs/STANDINS.md, 320).
constexpr Addr kCounterControl = 0x200, kCounter1 = 0x20C, kCounter0 = 0x210;
constexpr std::uint32_t kCount = 1, kClear0 = 2, kClear1 = 4, kEvent = 0x3C;
bool is_counter(Addr o) { return o == kCounter1 || o == kCounter0; }
}  // namespace

void Pl310::reset() { settings_.clear(); }

std::uint32_t Pl310::read(Addr offset, unsigned size) {
    if (size == 4 && offset == kCacheId)
        return kCacheIdValue;
    if (size == 4 && is_operation(offset))
        return 0;
    if (size != 4 || (!is_setting(offset) && !is_counter(offset) && offset != kCounterControl))
        throw UnmappedOffset(name(), offset);
    const auto it = settings_.find(offset);
    return it == settings_.end() ? 0 : it->second;
}

void Pl310::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size == 4 && is_operation(offset))
        return;
    if (size == 4 && offset == kCounterControl && !(value & ~(kCount | kClear0 | kClear1))) {
        if (value & kClear0)
            settings_[kCounter0] = 0;
        if (value & kClear1)
            settings_[kCounter1] = 0;
        settings_[offset] = value & kCount;
        return;
    }
    if (size == 4 && is_counter(offset)) {  // written only while they are off
        if (!settings_[kCounterControl])
            settings_[offset] = value;
        return;
    }
    // The two lowest bits of what a counter counts would have it interrupt.
    if (size != 4 || !is_setting(offset) || ((offset == 0x204 || offset == 0x208) && (value & ~kEvent)))
        throw UnmappedOffset(name(), offset);
    settings_[offset] = value;
}

}  // namespace vitaemu
