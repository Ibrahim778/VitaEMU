#include "hw/arm/scu.h"

namespace vitaemu {

namespace {
// Control, invalidate-all, diagnostic control, access control, Non-secure access control:
// the words SKBL's reset code touches (docs/hardware/arm-mpcore.md). Storage; nothing else exists.
bool is_storage(Addr o) { return o == 0x00 || o == 0x0C || o == 0x30 || o == 0x50 || o == 0x54; }
}  // namespace

void Scu::reset() { regs_.clear(); }

std::uint32_t Scu::read(Addr offset, unsigned size) {
    if (size != 4 || !is_storage(offset))
        throw UnmappedOffset(name(), offset);
    const auto it = regs_.find(offset);
    return it == regs_.end() ? 0 : it->second;
}

void Scu::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4 || !is_storage(offset))
        throw UnmappedOffset(name(), offset);
    regs_[offset] = value;
}

}  // namespace vitaemu
