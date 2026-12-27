// Exceptions, the interrupt controller, SysTick and the system control block.
#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <string>

#include "cpu/cortexm/cortex_m3_state.h"

namespace vitaemu {
namespace {

constexpr std::uint32_t kReturnToHandler = 0xFFFFFFF1, kReturnToThread = 0xFFFFFFF9;
constexpr std::uint32_t kThumb = 1u << 24, kPadded = 1u << 9;
constexpr unsigned kEntryCycles = 12, kReturnCycles = 12, kChainCycles = 6;
constexpr std::uint64_t kSysTickBit = std::uint64_t{1} << 15;
constexpr std::uint64_t kAllLines = ((std::uint64_t{1} << 43) - 1) << 16;

constexpr std::uint32_t kTickControl = 0xE000E010, kTickReload = 0xE000E014, kTickCurrent = 0xE000E018;
constexpr std::uint32_t kSetEnable = 0xE000E100, kClearEnable = 0xE000E180, kClearPending = 0xE000E280;
constexpr std::uint32_t kPriorities = 0xE000E400, kPrioritiesEnd = 0xE000E42C;
constexpr std::uint32_t kVtor = 0xE000ED08, kAircr = 0xE000ED0C, kScr = 0xE000ED10;
constexpr std::uint32_t kSystemPriorities = 0xE000ED18, kSystemPrioritiesEnd = 0xE000ED24;

std::string hex8(std::uint32_t value) {
    char text[12];
    std::snprintf(text, sizeof text, "%08x", value);
    return text;
}

}  // namespace

void CortexM3::State::reset() {
    std::memset(r, 0, sizeof r);
    pc = next = 0;
    n = z = c = v = false;
    itstate = it = 0;
    ipsr = 0;
    primask = false;
    enabled = kSysTickBit;
    pending = active = level = 0;
    std::memset(priority, 0, sizeof priority);
    vtor = 0;
    prigroup = 0;
    sleepdeep = false;
    asleep = in_wfe = event = reset_request = exit = false;
    attention = true;
    tick_on = tick_int = tick_core = tick_flag = false;
    tick_reload = tick_value = tick_period = 0;
    zero_at = kNever;
    cache.clear();
}

std::uint32_t CortexM3::State::xpsr() const {
    return std::uint32_t{n} << 31 | std::uint32_t{z} << 30 | std::uint32_t{c} << 29 | std::uint32_t{v} << 28 |
           std::uint32_t{itstate & 3u} << 25 | kThumb | std::uint32_t{itstate & 0xFCu} << 8 | ipsr;
}

// ---------------------------------------------------------------- exceptions

unsigned CortexM3::State::running_priority() const {
    unsigned lowest = 256;
    for (std::uint64_t left = active; left; left &= left - 1)
        lowest = std::min(lowest, group(priority[std::countr_zero(left)]));
    return lowest;
}

unsigned CortexM3::State::waiting() const {
    unsigned best = 0;
    for (std::uint64_t left = pending & enabled; left; left &= left - 1) {
        const auto number = static_cast<unsigned>(std::countr_zero(left));
        if (!best || priority[number] < priority[best])
            best = number;
    }
    return best;
}

void CortexM3::State::check_wake() {
    if (!asleep)
        return;
    // WFI wakes for what PRIMASK holds back, WFE does not.
    if ((in_wfe && event) || (preempts(waiting()) && !(in_wfe && primask))) {
        if (in_wfe)
            event = false;
        asleep = false;
        attention = true;
    }
}

void CortexM3::State::service() {
    attention = false;
    check_wake();
    if (asleep || primask)
        return;
    const unsigned number = waiting();
    if (preempts(number))
        stack_and_enter(number);
}

void CortexM3::State::stack_and_enter(unsigned number) {
    const std::uint32_t sp = r[13];
    const std::uint32_t frame = (sp - 0x20) & ~7u;  // CCR.STKALIGN
    const std::uint32_t words[8] = {r[0], r[1], r[2], r[3], r[12], r[14], pc, xpsr() | (sp & 4 ? kPadded : 0)};
    for (unsigned k = 0; k < 8; k++) {
        if (!write(frame + 4 * k, 4, words[k]))
            return;
    }
    r[13] = frame;
    r[14] = ipsr ? kReturnToHandler : kReturnToThread;
    cost += kEntryCycles;
    enter(number);
}

void CortexM3::State::enter(unsigned number) {
    const std::uint64_t bit = std::uint64_t{1} << number;
    pending &= ~bit;
    active |= bit;
    ipsr = number;
    itstate = 0;
    event = true;
    std::uint32_t vector = 0;
    if (!read(vtor + 4 * number, 4, vector))
        return;
    if (!(vector & 1)) {
        stop("guest failure", "exception " + std::to_string(number) + " has a vector into ARM code");
        return;
    }
    pc = next = vector & ~1u;
    attention = true;
}

void CortexM3::State::exception_return(std::uint32_t value) {
    const std::uint64_t bit = std::uint64_t{1} << ipsr;
    const bool to_thread = value == kReturnToThread;
    if ((value != kReturnToThread && value != kReturnToHandler) || !(active & bit) ||
        to_thread != (std::popcount(active) == 1)) {
        stop("guest failure", "an exception return with " + hex8(value) + " that does not fit what is active");
        return;
    }
    active &= ~bit;
    pending |= level & bit;  // a line that is still high asks again
    event = true;
    attention = true;
    const unsigned chained = primask ? 0 : waiting();
    if (preempts(chained)) {
        r[14] = value;
        cost += kChainCycles;
        enter(chained);
        return;
    }
    const std::uint32_t frame = r[13];
    std::uint32_t words[8] = {};
    for (unsigned k = 0; k < 8; k++) {
        if (!read(frame + 4 * k, 4, words[k]))
            return;
    }
    const std::uint32_t psr = words[7];
    const unsigned back = psr & 0x1FF;
    const bool fits = to_thread ? back == 0 : back < kExceptions && back && active >> back & 1;
    if (!fits || !(psr & kThumb)) {
        stop("guest failure", "an exception return to a damaged frame at " + hex8(frame));
        return;
    }
    for (unsigned k = 0; k < 4; k++)
        r[k] = words[k];
    r[12] = words[4];
    r[14] = words[5];
    r[13] = (frame + 0x20) | (psr & kPadded ? 4 : 0);
    n = psr >> 31 & 1;
    z = psr >> 30 & 1;
    c = psr >> 29 & 1;
    v = psr >> 28 & 1;
    itstate = static_cast<std::uint8_t>((psr >> 25 & 3) | (psr >> 8 & 0xFC));
    ipsr = back;
    next = words[6] & ~1u;
    cost += kReturnCycles;
}

// ---------------------------------------------------------------- SysTick

std::uint32_t CortexM3::State::tick_count() const {
    if (!tick_on)
        return tick_value;
    if (zero_at == kNever)
        return 0;
    const std::uint64_t left = (zero_at - now + (std::uint64_t{1} << tick_shift()) - 1) >> tick_shift();
    // One more than the reload: it has just come to 0, or was just cleared.
    return left > tick_period ? 0 : static_cast<std::uint32_t>(left);
}

void CortexM3::State::tick_arm(std::uint32_t value) {
    tick_period = std::max(tick_reload, value);
    const std::uint64_t ticks = value ? value : std::uint64_t{tick_reload} + 1;
    zero_at = !value && !tick_reload ? kNever : now + (ticks << tick_shift());
}

void CortexM3::State::tick_expire() {
    tick_flag = true;
    if (tick_int) {
        pending |= kSysTickBit;
        attention = true;
        check_wake();
    }
    if (!tick_reload) {
        zero_at = kNever;
        return;
    }
    const std::uint64_t period = (std::uint64_t{tick_reload} + 1) << tick_shift();
    tick_period = tick_reload;
    zero_at += ((now - zero_at) / period + 1) * period;
}

// ---------------------------------------------------------------- registers

bool CortexM3::State::system_read(std::uint32_t address, unsigned size, std::uint32_t& value) {
    // The priorities are bytes, and may be read as such.
    const auto bytes = [&](unsigned number) {
        value = 0;
        for (unsigned k = 0; k < size; k++) {
            if (number + k < kExceptions)
                value |= std::uint32_t{priority[number + k]} << (8 * k);
        }
        return true;
    };
    if (address >= kPriorities && address < kPrioritiesEnd)
        return bytes(16 + (address - kPriorities));
    if (address >= kSystemPriorities && address < kSystemPrioritiesEnd)
        return bytes(4 + (address - kSystemPriorities));
    if (size == 4) {
        const unsigned high = address & 4 ? 48 : 16;  // the first exception of the second or first word
        switch (address) {
        case kTickControl:
            value = std::uint32_t{tick_on} | std::uint32_t{tick_int} << 1 | std::uint32_t{tick_core} << 2 |
                    std::uint32_t{tick_flag} << 16;
            tick_flag = false;
            return true;
        case kTickReload: value = tick_reload; return true;
        case kTickCurrent: value = tick_count(); return true;
        case kSetEnable:
        case kSetEnable + 4:
        case kClearEnable:
        case kClearEnable + 4: value = static_cast<std::uint32_t>((enabled & kAllLines) >> high); return true;
        case kClearPending:
        case kClearPending + 4: value = static_cast<std::uint32_t>((pending & kAllLines) >> high); return true;
        case kVtor: value = vtor; return true;
        case kAircr: value = 0xFA050000u | prigroup << 8; return true;
        case kScr: value = std::uint32_t{sleepdeep} << 2; return true;
        default: break;
        }
    }
    stop("unknown register", "read of " + hex8(address) + ", size " + std::to_string(size));
    return false;
}

bool CortexM3::State::system_write(std::uint32_t address, unsigned size, std::uint32_t value) {
    const auto unknown = [&](const char* what) {
        stop("unknown register", std::string(what) + " " + hex8(address) + ", size " + std::to_string(size));
        return false;
    };
    attention = true;
    // Only the upper four bits of a priority are there.
    const auto bytes = [&](unsigned number) {
        for (unsigned k = 0; k < size; k++, number++) {
            const auto byte = static_cast<std::uint8_t>(value >> (8 * k));
            // The system handlers 7 to 10 and 13, and lines past the last, are not there.
            const bool there = number < kExceptions && !(number >= 7 && number <= 10) && number != 13;
            if (there) {
                priority[number] = byte & 0xF0;
            } else if (byte) {
                return unknown("an unknown bit written to");
            }
        }
        return true;
    };
    if (address >= kPriorities && address < kPrioritiesEnd)
        return bytes(16 + (address - kPriorities));
    if (address >= kSystemPriorities && address < kSystemPrioritiesEnd)
        return bytes(4 + (address - kSystemPriorities));
    if (size != 4)
        return unknown("write to");
    const bool second = address & 4;
    const std::uint64_t lines = std::uint64_t{value} << (second ? 48 : 16);
    switch (address) {
    case kTickControl: {
        if (value & ~0x00010007u)
            return unknown("an unknown bit written to");
        const bool on = value & 1;
        const bool core = value & 4;
        tick_int = value & 2;
        if (on != tick_on || core != tick_core) {
            tick_value = tick_count();
            tick_on = on;
            tick_core = core;
            zero_at = kNever;
            if (on)
                tick_arm(tick_value);
        }
        return true;
    }
    case kTickReload: {
        if (value >> 24)
            return unknown("an unknown bit written to");
        const bool at_zero = tick_on && !tick_count();
        tick_reload = value;
        if (at_zero)
            tick_arm(0);
        return true;
    }
    case kTickCurrent:
        tick_value = 0;
        tick_flag = false;
        if (tick_on)
            tick_arm(0);
        return true;
    case kSetEnable:
    case kSetEnable + 4:
    case kClearEnable:
    case kClearEnable + 4:
    case kClearPending:
    case kClearPending + 4:
        if (second && value >> (State::kLines - 32))
            return unknown("an unknown bit written to");
        if (address - kSetEnable < 8) {
            enabled |= lines;
        } else if (address - kClearEnable < 8) {
            enabled &= ~lines;
        } else {
            pending = (pending & ~lines) | (level & lines & ~active);  // a high line stays pending
        }
        return true;
    case kVtor:
        if (value & 0xC000007F)
            return unknown("an unknown bit written to");
        vtor = value;
        return true;
    case kAircr:
        if (value >> 16 != 0x05FA)
            return unknown("a write without its key to");
        if (value & 0xF8FB)
            return unknown("an unknown bit written to");
        prigroup = value >> 8 & 7;
        if (value & 4) {
            reset_request = true;
            exit = true;
        }
        return true;
    case kScr:
        if (value & ~4u)
            return unknown("an unknown bit written to");
        sleepdeep = value & 4;
        return true;
    default: return unknown("write to");
    }
}

}  // namespace vitaemu
