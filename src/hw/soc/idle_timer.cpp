#include "hw/soc/idle_timer.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <utility>

namespace vitaemu {

IdleTimer::IdleTimer(const char* name, Diagnostics& diag, std::vector<Addr> zeros, Addr interrupt)
    : name_(name), diag_(diag), zeros_(std::move(zeros)), interrupt_(interrupt) {}

std::uint32_t IdleTimer::read(Addr offset, unsigned) { throw UnmappedOffset(name_, offset); }

void IdleTimer::write(Addr offset, unsigned size, std::uint32_t value) {
    const bool clears = std::find(zeros_.begin(), zeros_.end(), offset) != zeros_.end();
    if (size != 4 || (!clears && offset != interrupt_))
        throw UnmappedOffset(name_, offset);
    if (value == (clears ? 0u : 3u))
        return;
    char what[64];
    std::snprintf(what, sizeof what, ": offset 0x%08x written with 0x%08x", static_cast<unsigned>(offset), static_cast<unsigned>(value));
    diag_.stop("unknown timer setting", name_ + std::string(what));
}

}  // namespace vitaemu
