#include "hw/soc/cmep_control.h"

#include <format>
#include <string>
#include <utility>

namespace vitaemu {

CmepControl::CmepControl(Diagnostics& diag, std::function<std::uint32_t()> boot_status)
    : diag_(diag), boot_status_(std::move(boot_status)) {}

std::uint32_t CmepControl::read(Addr offset, unsigned size) {
    if (size == 4 && offset == 0)
        return held_ ? 1 : 0;
    if (size == 4 && offset == 4)
        return boot_status_();
    throw UnmappedOffset(name(), offset);
}

void CmepControl::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4 || offset != 0)
        throw UnmappedOffset(name(), offset);
    if (value > 1) {
        diag_.stop("unknown reset setting",
                   std::format("Cmep reset register written with 0x{:08x}: only 1 (held) and 0 (released) are modelled",
                               value));
        return;
    }
    const bool was = std::exchange(held_, value == 1);
    if ((held_ || was) && on_reset)
        on_reset(held_);
}

}  // namespace vitaemu
