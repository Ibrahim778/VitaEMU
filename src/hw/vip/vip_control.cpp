#include "hw/vip/vip_control.h"

#include <algorithm>

namespace vitaemu {
namespace {
constexpr std::uint32_t kPending = 1, kEdges = 3;
constexpr std::uint32_t kDmaStart = 0x1000, kDmaTells = 0x1001, kDmaFirst = 0x1002;
constexpr std::uint32_t kTimerEnable = 0x4000, kTimerRun = 0x4002, kTimerCount = 0x4004, kDisplayField = 0x4030;
// Kept, and nothing more: the cache's control, the timer's mode and reload, the stream unit
// and a spare, the units' clocks.
constexpr std::uint32_t kOnlyKept[] = {kEdges, 0x800, kTimerEnable, 0x4001, kTimerRun, 0x4003, 0x6000, 0x6010, 0x6800, 0x6801, 0x8000};
constexpr unsigned kDmaInterrupt = 0;

// How the engine moves. The source can be in pieces that lie a step apart, and so can the
// destination; a step of 0 is how it fills.
constexpr std::uint32_t kToLocal = 1, kInBank1 = 2, kBetweenBanks = 4, kDestinationSteps = 0x100, kSourceSteps = 0x200, kList = 0x800,
                        kWorkMemory = 0x3'1000;
constexpr std::uint32_t kKnown = kToLocal | kInBank1 | kBetweenBanks | kDestinationSteps | kSourceSteps | kList | kWorkMemory;
constexpr std::uint32_t kUnit = 8;
}  // namespace

VipControl::VipControl(unsigned core, Bus& bus, Ram& bank0, Ram& bank1, std::array<Addr, 2> work)
    : core_(core), bus_(bus), bank_{bank0.bytes(), bank1.bytes()}, work_(work) {
    for (const std::uint32_t reg : kOnlyKept)
        kept_[reg] = 0;
}

void VipControl::raise(unsigned interrupt) {
    pending_ |= 1u << interrupt;
    if (on_interrupt)
        on_interrupt(interrupt, true);
}

std::uint32_t VipControl::timer() const {
    const bool runs = (kept_.at(kTimerEnable) & 1) && (kept_.at(kTimerRun) & 1);
    return runs ? count_ - static_cast<std::uint32_t>(clock() - counts_from_) : count_;
}

bool VipControl::read(std::uint32_t reg, std::uint32_t& value) {
    if (reg == kPending)
        value = pending_;
    else if (reg == kDmaStart)
        value = 0;
    else if (reg == kDmaTells)
        value = dma_tells_;
    else if (reg >= kDmaFirst && reg < kDmaFirst + kDmaRegisters)
        value = dma_[reg - kDmaFirst];
    else if (reg == kTimerCount)
        value = timer();
    else if (reg == kDisplayField)
        value = 0;
    else if (const auto it = kept_.find(reg); it != kept_.end())
        value = it->second;
    else
        return units && units->read(reg, value);
    return true;
}

bool VipControl::write(std::uint32_t reg, std::uint32_t value) {
    if (reg == kPending) {  // zeros end them
        const std::uint32_t over = pending_ & ~value;
        pending_ &= value;
        for (unsigned n = 0; n < 32; n++)
            if (over >> n & 1 && on_interrupt)
                on_interrupt(n, false);
        return true;
    }
    if (reg == kDmaStart)
        return value == 1 && transfer();
    if (reg == kDmaTells) {
        dma_tells_ = value & 1;
        return value <= 1;
    }
    if (reg >= kDmaFirst && reg < kDmaFirst + kDmaRegisters) {
        dma_[reg - kDmaFirst] = value;
        return true;
    }
    if (reg == kTimerCount || reg == kTimerEnable || reg == kTimerRun) {
        count_ = reg == kTimerCount ? value : timer();
        counts_from_ = clock ? clock() : 0;
        if (reg != kTimerCount)
            kept_[reg] = value;
        return true;
    }
    if (const auto it = kept_.find(reg); it != kept_.end()) {
        it->second = value;
        return true;
    }
    return units && units->write(reg, value);
}

std::uint8_t* VipControl::external_at(std::uint32_t at, bool& turned) {
    if ((dma_[kFlags] & kWorkMemory) && !(dma_[kFlags] & kBetweenBanks)) {
        if (at >> 30)
            return nullptr;
        return bus_.ram(work_[at >> 29] + linear(at), kUnit);
    }
    const Addr view = kBank1 + kTurnedView;
    if (core_ == 0 && at >= view && at < view + kTurnedSize) {
        turned = true;
        at -= kTurnedView - kTurned;
    }
    return bus_.ram(at, kUnit);
}

std::uint8_t* VipControl::local_at(std::uint32_t at, bool bank1) {
    const auto& bank = bank_[bank1];
    return at + kUnit <= bank.size() ? bank.data() + at : nullptr;
}

// One request, or one of its list. All is done at once.
bool VipControl::move(std::uint32_t external, std::uint32_t local, std::uint32_t length) {
    const std::uint32_t flags = dma_[kFlags];
    const bool banks = flags & kBetweenBanks, from_external = banks || (flags & kToLocal);
    const bool bank1 = banks ? !(flags & kToLocal) : (flags & kInBank1) != 0;
    const bool steps = flags & (kDestinationSteps | kSourceSteps);
    const std::uint32_t piece = steps ? dma_[kPiece] : length, pieces = steps ? length : 1, columns = dma_[kStep] >> 16;
    const bool external_steps = steps && ((flags & kSourceSteps) != 0) == from_external;
    if ((external | local | piece) % kUnit || (dma_[kStep] & 0xFFFF) || (steps && piece == 0))
        return false;
    // Only columns of the work memory have been seen to be stepped over.
    if (steps && columns && !(external_steps && (flags & kWorkMemory)))
        return false;
    if (units && !from_external && bank1)
        units->before_sending(external, local);
    for (std::uint32_t n = 0; n < pieces; n++) {
        const std::uint32_t e = external_steps ? external + n * (columns << 19) : external + n * piece;
        const std::uint32_t l = steps && !external_steps ? local : local + n * piece;
        for (std::uint32_t i = 0; i < piece; i += kUnit) {
            bool turned = false;
            std::uint8_t *a = external_at(e + i, turned), *b = local_at(l + i, bank1);
            if (!a || !b)
                return false;
            if (!from_external)
                std::swap(a, b);
            if (turned)
                std::reverse_copy(a, a + kUnit, b);
            else
                std::copy(a, a + kUnit, b);
        }
    }
    return true;
}

bool VipControl::transfer() {
    const std::uint32_t flags = dma_[kFlags], local = dma_[kLocal] >> 16, length = dma_[kLocal] & 0xFFFF;
    if ((flags & ~kKnown) || ((flags & kWorkMemory) && (flags & kWorkMemory) != kWorkMemory) || (flags & (kDestinationSteps | kSourceSteps)) == (kDestinationSteps | kSourceSteps))
        return false;
    if (flags & kList) {
        if (length % kUnit || local % kUnit)
            return false;
        for (std::uint32_t at = 0; at < length; at += kUnit) {
            const std::uint8_t* entry = local_at(local + at, false);
            if (!entry)
                return false;
            // As a core reads two words: the first is in the upper half.
            const auto word = [&](unsigned i) { return entry[i] | entry[i + 1] << 8 | entry[i + 2] << 16 | static_cast<std::uint32_t>(entry[i + 3]) << 24; };
            if (const std::uint32_t second = word(0); !move(word(4), second >> 16, second & 0xFFFF))
                return false;
        }
    } else if (!move(dma_[kExternal], local, length)) {
        return false;
    }
    if (dma_tells_)
        raise(kDmaInterrupt);
    return true;
}

}  // namespace vitaemu
