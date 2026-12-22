#include "hw/arm/pl310.h"

namespace vitaemu {

namespace {
constexpr Addr kControl = 0x100;  // bit 0 turns the cache on; storage here
}

void Pl310::reset() { control_ = 0; }

std::uint32_t Pl310::read(Addr offset, unsigned size) {
    if (size != 4 || offset != kControl)
        throw UnmappedOffset(name(), offset);
    return control_;
}

void Pl310::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4 || offset != kControl)
        throw UnmappedOffset(name(), offset);
    control_ = value;
}

}  // namespace vitaemu
