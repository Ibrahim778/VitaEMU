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
}  // namespace

void Pl310::reset() { settings_.clear(); }

std::uint32_t Pl310::read(Addr offset, unsigned size) {
    if (size == 4 && offset == kCacheId)
        return kCacheIdValue;
    if (size == 4 && is_operation(offset))
        return 0;
    if (size != 4 || !is_setting(offset))
        throw UnmappedOffset(name(), offset);
    const auto it = settings_.find(offset);
    return it == settings_.end() ? 0 : it->second;
}

void Pl310::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size == 4 && is_operation(offset))
        return;
    if (size != 4 || !is_setting(offset))
        throw UnmappedOffset(name(), offset);
    settings_[offset] = value;
}

}  // namespace vitaemu
