#include "hw/arm/scu.h"

namespace vitaemu {

namespace {
// Control, invalidate-all, diagnostic control, access control, Non-secure access control:
// the words SKBL's reset code touches (docs/hardware/arm-mpcore.md). Storage; nothing else exists.
constexpr Addr kInvalidate = 0x0C, kAccess = 0x50;
bool is_storage(Addr o) { return o == 0x00 || o == kInvalidate || o == 0x30 || o == kAccess || o == 0x54; }
}  // namespace

// As the A9 MPCore's manual has it: every core may use the unit, all else is 0.
void Scu::reset() { regs_ = {{kAccess, 0xF}}; }

std::uint32_t Scu::read(Addr offset, unsigned size) {
    if (size != 4 || !is_storage(offset))
        throw UnmappedOffset(name(), offset);
    const auto it = regs_.find(offset);
    return it == regs_.end() ? 0 : it->second;
}

void Scu::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4 || !is_storage(offset))
        throw UnmappedOffset(name(), offset);
    if (offset != kInvalidate)  // write only
        regs_[offset] = value;
}

}  // namespace vitaemu
