#include "cpu/mep/mep_clock.h"

namespace vitaemu {
namespace {
constexpr unsigned kLoad = 1, kMultiply = 2, kControlBus = 2, kDivide = 33;  // clocks more than one
constexpr unsigned kJump = 1;
constexpr std::uint32_t bit(std::uint32_t reg) { return 1u << (reg & 15); }
constexpr std::uint32_t kTp = bit(13), kSp = bit(15);
}  // namespace

void MepCacheLines::drop(std::uint32_t addr) {
    std::uint32_t* const set = &lines_[addr / kLine % sets_ * ways_];
    unsigned to = 0;
    for (unsigned way = 0; way < ways_; way++) {
        if (set[way] != addr / kLine)
            set[to++] = set[way];
    }
    for (; to < ways_; to++)
        set[to] = kNone;
}

// By the first four bits, as the instructions are laid out (mep_insn.inc).
MepUses mep_uses(std::uint32_t op, std::uint32_t ext) {
    const std::uint32_t n = bit(op >> 8);
    const std::uint32_t m = bit(op >> 4);
    const std::uint32_t n3 = bit(op >> 8 & 7);
    const std::uint32_t low = op & 15;
    const auto loads = [](std::uint32_t reads, std::uint32_t late) { return MepUses{reads, late, kLoad, 0}; };
    switch (op >> 12) {
    case 0x0:
        if (low < 2)
            return {m};
        return low >= 11 ? loads(m, n) : MepUses{n | m};
    case 0x1:
        switch (low) {
        case 4:
        case 5: return {n | m, MepUses::kProduct, kMultiply, 0};
        case 6:
        case 7: return {n | m, n | MepUses::kProduct, kMultiply, 0};
        case 8:
        case 9: return {n | m, 0, 0, kDivide};
        case 12:
        case 14:
        case 15: return {m};
        case 13: return {n};
        default: return {n | m};
        }
    case 0x2:
        if (low < 3)
            return {m};
        if (low == 3)
            return loads(m, bit(0));
        return low == 4 ? loads(m, n) : MepUses{n | m};
    case 0x3: return {m};
    case 0x4:
        if (!(op & 0x80)) {
            if ((op & 3) == 0)
                return {kSp};
            return (op & 3) == 2 ? MepUses{n | kSp} : loads(kSp, n);
        }
        return op & 0x800 || (op & 3) == 3 ? loads(kTp, n3) : MepUses{n3 | kTp};
    case 0x6: return {n};
    case 0x7:
        switch (low) {
        case 8:
        case 9: return {n};                                                                            // stc
        case 10: return loads((op >> 4 & 15) == 7 || (op >> 4 & 15) == 8 ? MepUses::kProduct : 0, n);  // ldc
        case 11: return loads(0, n);
        case 12: return {n | m};
        case 13: return {m, n, kControlBus, 0};
        case 4:
        case 5: return {m};
        default: return {};
        }
    case 0x8: return op & 0x800 ? loads(kTp, n3) : MepUses{n3 | kTp};
    case 0x9: return {n | m};
    case 0xA: return {n};
    case 0xC:
        if (low == 1)
            return {};
        if (low >= 11)
            return loads(m, n);
        return low >= 8 ? MepUses{n | m} : MepUses{m};
    case 0xE:
        if ((op & 3) == 3)
            return loads(0, n);
        if (low == 1 || low == 5)
            return {n | m};
        return op == 0xE019 ? MepUses{} : MepUses{n};  // erepeat reads none
    case 0xF:
        if (low == 1) {
            if (ext >> 12 == 3)
                return {n | m | MepUses::kProduct, MepUses::kProduct | (ext & 2 ? n : 0), kMultiply, 0};
            if (ext >> 12 == 2)
                return loads(n | m | bit(ext >> 8), bit(ext >> 8));
            return ext == 0 ? MepUses{m} : MepUses{n | m};
        }
        if (low == 4)
            return op & 0x10 ? MepUses{0, n, kControlBus, 0} : MepUses{n};
        return low == 7 ? MepUses{} : MepUses{m};
    default: return {};
    }
}

// By address. 5 writes a line back, which costs nothing here; the others make the core read it anew.
void MepClock::command(unsigned what, std::uint32_t addr) {
    if (what != 5 && kind_.cache)
        lines_.drop(addr);
}

void MepClock::prefetch(std::uint32_t addr) {
    if (kind_.reach(addr) == kCached)
        lines_.use(addr);
}

unsigned MepClock::ran(unsigned length, std::uint32_t op, std::uint32_t ext, bool jumped) {
    unsigned clocks = 1 + waited_;
    waited_ = 0;
    // A first halfword of the vector unit's own form: the core has no part in the bundle.
    const MepUses uses = length == 8 && (op & 0xF00F) == 0xF007 ? MepUses{} : mep_uses(op, ext);
    unsigned late = 0;  // waits for what was loaded just before
    if (uses.reads & late_[1]) {
        late = 2;
    } else if (uses.reads & late_[0]) {
        late = 1;
    }
    clocks += uses.busy + (jumped ? kJump : 0) + late;
    late_[0] = (clocks == 1 ? late_[1] : 0) | (uses.delay == 1 ? uses.late : 0);
    late_[1] = uses.delay == 2 ? uses.late : 0;
    return clocks;
}

}  // namespace vitaemu
