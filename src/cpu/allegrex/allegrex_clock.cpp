#include "cpu/allegrex/allegrex_clock.h"

#include <algorithm>
#include <utility>

#include "cpu/allegrex/allegrex.h"

namespace vitaemu {
namespace {

constexpr std::uint32_t kPhysical = 0x1FFF'FFFF;
constexpr std::uint32_t kRow = 1024;            // bytes of main memory that are reached one after the other
constexpr unsigned kOtherRow = 16;              // clocks more for another
constexpr unsigned kWriteBack = 48;             // more for a line that has to go first
constexpr unsigned kRestOfLine = 9;             // a line that has just come is wholly there so much later
constexpr unsigned kWaiting = 4;                // stores that can wait for memory while the program goes on
constexpr unsigned kDivide = 34, kShortDivide = 18;
constexpr unsigned kFpr = 32, kVector = 128;

using Unit = AllegrexUses::Unit;

// What a row of the table says of the vector unit's results: clocks between two, and until one is there.
struct Pace {
    unsigned busy, late;
};

AllegrexUses vector_uses(std::uint32_t op, std::uint32_t match) {
    const unsigned d = op & 127, s = op >> 8 & 127, t = op >> 16 & 127, n = (op >> 7 & 1) + (op >> 15 & 1) * 2 + 1;
    AllegrexUses u;
    u.unit = Unit::Vector;
    u.computes = true;
    const auto vector = [](AllegrexSet& set, unsigned name, unsigned size) {
        unsigned regs[4];
        vfpu_vector(name, size, regs);
        for (unsigned i = 0; i < size; i++)
            set.add(kVector + regs[i]);
    };
    const auto matrix = [](AllegrexSet& set, unsigned name, unsigned size) {
        unsigned regs[4][4];
        vfpu_matrix(name, size, regs);
        for (unsigned j = 0; j < size; j++)
            for (unsigned i = 0; i < size; i++)
                set.add(kVector + regs[j][i]);
    };
    const auto pace = [&](Pace p) { u.busy = static_cast<std::uint8_t>(p.busy), u.late = static_cast<std::uint8_t>(p.late); };
    constexpr Pace kArithmetic{1, 5}, kSum{1, 7}, kMove{1, 3};
    const Pace of_each{n, n + 6};

    switch (op >> 26) {
    case 0x18: case 0x19: case 0x1B:  // two operands
        vector(u.needs, s, n);
        if (match == 0x65000000)  // vscl
            vector(u.needs, t, 1);
        else
            vector(u.needs, t, n);
        switch (match) {
        case 0x64800000: case 0x66000000: case 0x67000000:  // vdot, vhdp, vdet
            pace(kSum);
            vector(u.gives, d, 1);
            return u;
        case 0x63800000:  // vdiv
            pace({14 * n, 14 * n + 3});
            break;
        case 0x6C000000:  // vcmp
            u.gives.add(AllegrexSet::vector_condition);
            u.late = 8, u.sooner = 4;
            u.computes = false;
            return u;
        default:
            pace(kArithmetic);
        }
        vector(u.gives, d, n);
        return u;
    case 0x34: break;
    case 0x37:
        if ((op >> 24 & 3) < 3)  // a prefix, which goes with the next instruction
            return {};
        pace(kArithmetic);  // viim, vfim
        vector(u.gives, t, 1);
        return u;
    case 0x3C:
        switch (match) {
        case 0xF0000000:  // vmmul
            matrix(u.needs, s, n), matrix(u.needs, t, n), matrix(u.gives, d, n);
            pace({n * n, n * n + 6});
            return u;
        case 0xF0800000: case 0xF1000000: case 0xF1800000: {  // vtfm, whose size is in its name
            const unsigned size = (match >> 23 & 3) + 1;
            matrix(u.needs, s, size), vector(u.needs, t, size), vector(u.gives, d, size);
            pace({size, size + 6});
            return u;
        }
        case 0xF2000000:  // vmscl
            matrix(u.needs, s, n), vector(u.needs, t, 1), matrix(u.gives, d, n);
            pace({n, n + 4});
            return u;
        case 0xF2800000:  // vcrsp, vqmul
            vector(u.needs, s, n), vector(u.needs, t, n), vector(u.gives, d, n);
            pace(of_each);
            return u;
        case 0xF3A00000:  // vrot
            vector(u.needs, s, 1), vector(u.gives, d, n);
            pace({2, 8});
            return u;
        default:  // a matrix that is moved, or made
            if (match == 0xF3800000)
                matrix(u.needs, s, n);
            matrix(u.gives, d, n);
            pace({n, n + 2});
            return u;
        }
    default:  // vnop, vsync, vflush
        return {};
    }

    // One operand.
    const unsigned kind = op >> 16 & 0x3FF;
    if (kind == 0x50 || kind == 0x51) {  // vmfvc, vmtvc
        u.computes = false;
        u.unit = Unit::None;
        vector(kind == 0x50 ? u.gives : u.moves, kind == 0x50 ? d : s, 1);
        (kind == 0x50 ? u.moves : u.gives).add(AllegrexSet::vector_control);
        u.late = kind == 0x50 ? 3 : 5;
        return u;
    }
    unsigned from = n, to = n;
    if (kind >= 0x10 && kind <= 0x1C) {
        pace(of_each);
    } else if (kind >= 0x20 && kind <= 0x23) {  // random numbers
        pace({3 * n, 3 * n + 2});
        if (kind != 0x20)
            from = 0;
    } else if (kind < 0x08 || (kind >= 0x38 && kind <= 0x3F) || (kind >= 0x59 && kind <= 0x5B) || (kind >= 0x60 && kind < 0x80)) {
        pace(kMove);
    } else {
        pace(kind == 0x46 || kind == 0x47 ? kSum : kArithmetic);
    }
    switch (kind) {
    case 0x03: case 0x06: case 0x07: from = 0; break;                                     // vidt, vzero, vone
    case 0x20: to = 0; break;                                                             // vrnds
    case 0x32: case 0x3E: case 0x3F: to = std::max(n / 2, 1u); break;                     // vf2h, vi2us, vi2s
    case 0x33: case 0x3A: case 0x3B: case 0x45: to = std::min(2 * n, 4u); break;          // vh2f, vus2i, vs2i, vsocp
    case 0x38: case 0x39: to = 4; break;                                                  // vuc2i, vc2i
    case 0x3C: case 0x3D: case 0x46: case 0x47: to = 1; break;                            // vi2uc, vi2c, vfad, vavg
    case 0x59: case 0x5A: case 0x5B: to = 2; break;                                       // vt4444, vt5551, vt5650
    default:
        if (kind >= 0x60 && kind < 0x80)
            from = 0;                                                                     // vcst
        else if (kind >= 0x2A0 && kind < 0x2B0)
            u.moves.add(AllegrexSet::vector_condition), vector(u.needs, d, n);            // vcmov
    }
    if (from)
        vector(u.needs, s, from);
    if (to)
        vector(u.gives, d, to);
    return u;
}

}  // namespace

AllegrexUses allegrex_uses(std::uint32_t op) {
    const AllegrexInsn* const insn = allegrex_decode(op);
    const unsigned rs = op >> 21 & 31, rt = op >> 16 & 31, rd = op >> 11 & 31, sa = op >> 6 & 31, major = op >> 26;
    AllegrexUses u;
    if (!insn)
        return u;
    const auto gives = [&](unsigned reg, unsigned late, unsigned sooner = 0) {
        u.gives.add(reg);
        u.late = static_cast<std::uint8_t>(late), u.sooner = static_cast<std::uint8_t>(sooner);
    };
    const auto loads = [&](unsigned late, unsigned sooner) {
        u.needs.add(rs);
        u.unit = Unit::Load;
        u.late = static_cast<std::uint8_t>(late), u.sooner = static_cast<std::uint8_t>(sooner);
    };
    const auto stores = [&](unsigned busy, unsigned before_load) {
        u.needs.add(rs);
        u.unit = Unit::Store;
        u.busy = static_cast<std::uint8_t>(busy), u.before_load = static_cast<std::uint8_t>(before_load);
    };
    const auto quad = [&](AllegrexSet& set) {
        unsigned regs[4];
        vfpu_vector(rt | (op & 1) << 5, 4, regs);
        for (unsigned reg : regs)
            set.add(kVector + reg);
    };
    switch (major) {
    case 0x00:
        switch (op & 63) {
        case 0x08: u.needs.add(rs), u.jumps = true; break;
        case 0x09: u.needs.add(rs), gives(rd, 1), u.jumps = true; break;
        case 0x0A: case 0x0B: u.needs.add(rs), u.needs.add(rt), u.needs.add(rd), gives(rd, 1); break;  // movz, movn
        case 0x10: case 0x12: u.moves.add(AllegrexSet::product), gives(rd, 1); break;
        case 0x11: case 0x13: u.needs.add(rs), u.moves.add(AllegrexSet::product), gives(AllegrexSet::product, 3, 1); break;
        case 0x1C: case 0x1D: case 0x2E: case 0x2F:  // madd and its kin go on from what is there
            u.needs.add(AllegrexSet::product);
            [[fallthrough]];
        case 0x18: case 0x19:
            u.needs.add(rs), u.needs.add(rt), gives(AllegrexSet::product, 4, 1);
            break;
        case 0x1A: case 0x1B:
            u.needs.add(rs), u.needs.add(rt), gives(AllegrexSet::product, kDivide);
            u.divides = true, u.with_sign = !(op & 1);
            break;
        case 0x0C: case 0x0D: case 0x0F: break;
        case 0x00: case 0x02: case 0x03: u.needs.add(rt), gives(rd, 1); break;
        default:
            u.needs.add(rs), u.needs.add(rt);
            if ((op & 63) < 0x30)
                gives(rd, 1);
        }
        break;
    case 0x01:
        u.needs.add(rs);
        if (rt & 0x10)
            gives(31, 1);
        break;
    case 0x02: u.jumps = true; break;
    case 0x03: u.jumps = true, gives(31, 1); break;
    case 0x04: case 0x05: case 0x14: case 0x15: u.needs.add(rs), u.needs.add(rt); break;
    case 0x06: case 0x07: case 0x16: case 0x17: u.needs.add(rs); break;
    case 0x08: case 0x09: case 0x0A: case 0x0B: case 0x0C: case 0x0D: case 0x0E: case 0x0F: u.needs.add(rs), gives(rt, 1); break;
    case 0x10:
        if (rs == 0 || rs == 2)
            gives(rt, 1);
        else if (rs == 4 || rs == 6)
            u.needs.add(rt);
        break;
    case 0x11:
        switch (rs) {
        case 0: u.moves.add(kFpr + rd), gives(rt, 3); break;
        case 2: u.needs.add(AllegrexSet::fpu_condition), gives(rt, 3); break;
        case 4: u.needs.add(rt), gives(kFpr + rd, 4, 1); break;
        case 6: u.needs.add(rt), gives(AllegrexSet::fpu_condition, 1); break;
        case 8: u.needs.add(AllegrexSet::fpu_condition); break;
        default:
            u.unit = Unit::Fpu;
            u.needs.add(kFpr + rd);
            if (rs == 16 && ((op & 63) <= 3 || (op & 63) >= 0x30))
                u.needs.add(kFpr + rt);
            if ((op & 63) >= 0x30) {
                gives(AllegrexSet::fpu_condition, 1);
            } else {
                gives(kFpr + sa, 5);
                if (rs == 16 && (op & 63) == 3)
                    u.late = 31, u.busy = 29;
                else if (rs == 16 && (op & 63) == 4)
                    u.late = 29, u.busy = 28;
            }
        }
        break;
    case 0x12:
        if (rs == 8) {
            u.needs.add(AllegrexSet::vector_condition);
        } else {
            const unsigned reg = op & 0x80 ? unsigned{AllegrexSet::vector_control} : kVector + (op & 127);
            if (rs == 3)
                u.moves.add(reg), gives(rt, 8, 2), u.hold = 6;
            else
                u.moves.add(rt), gives(reg, 5, 2);
        }
        break;
    case 0x1C:
        if (op == 0x70000000)
            u.halts = true;
        else if ((op & 63) == 0x24)
            gives(rt, 1);
        else
            u.needs.add(rt);
        break;
    case 0x1F:
        if ((op & 63) < 0x20) {
            u.needs.add(rs), gives(rt, 1);
            if (op & 4)
                u.needs.add(rt);  // ins
        } else {
            u.needs.add(rt), gives(rd, 1);
        }
        break;
    case 0x22: case 0x26: loads(3, 2), u.moves.add(rt), u.gives.add(rt); break;  // lwl, lwr
    case 0x20: case 0x21: case 0x23: case 0x24: case 0x25: case 0x30: loads(3, 2), u.gives.add(rt); break;
    case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2E: stores(3, 3), u.moves.add(rt); break;
    case 0x2F: u.needs.add(rs), u.command = static_cast<std::uint8_t>(rt); break;
    case 0x31: loads(4, 0), u.gives.add(kFpr + rt); break;
    case 0x32: loads(5, 2), u.gives.add(kVector + (rt | (op & 3) << 5)); break;
    case 0x35: loads(5, 2), quad(u.moves), quad(u.gives); break;  // lvl.q, lvr.q
    case 0x36: loads(5, 2), quad(u.gives); break;
    case 0x38: stores(3, 3), u.moves.add(rt), u.gives.add(rt); break;  // sc
    case 0x39: stores(3, 3), u.moves.add(kFpr + rt); break;
    case 0x3A: stores(7, 5), u.moves.add(kVector + (rt | (op & 3) << 5)); break;
    case 0x3D: case 0x3E: stores(7, 5), quad(u.moves); break;
    default: u = vector_uses(op, insn->match);
    }
    for (AllegrexSet* set : {&u.needs, &u.moves, &u.gives})
        set->bits[0] &= ~1ull;  // register 0 is nobody's
    return u;
}

// ---- which lines are there

bool AllegrexClock::Lines::use(std::uint32_t line, bool write, bool& lost) {
    auto& set = sets_[line % kSets];
    lost = false;
    if (set[0].line != line) {
        std::swap(set[0], set[1]);
        if (set[0].line != line) {
            lost = set[0].line != kNone && set[0].changed;
            set[0] = {line, write};
            return false;
        }
    }
    set[0].changed |= write;
    return true;
}

bool AllegrexClock::Lines::has(std::uint32_t line) const {
    const auto& set = sets_[line % kSets];
    return set[0].line == line || set[1].line == line;
}

bool AllegrexClock::Lines::drop(std::uint32_t line) {
    auto& set = sets_[line % kSets];
    if (set[0].line == line)
        std::swap(set[0], set[1]);
    return set[1].line == line && std::exchange(set[1], {}).changed;
}

bool AllegrexClock::Lines::clean(std::uint32_t line) {
    for (Way& way : sets_[line % kSets])
        if (way.line == line)
            return std::exchange(way.changed, false);
    return false;
}

bool AllegrexClock::Lines::drop_oldest_of(std::uint32_t number) {
    auto& set = sets_[number % kSets];
    return std::exchange(set[set[1].line == kNone ? 0 : 1], {}).changed;
}

// ---- memory

const AllegrexClock::Memory& AllegrexClock::at(Addr phys) const {
    for (const Memory& m : memory_)
        if (phys - m.base < m.size)
            return m;
    return memory_.back();
}

unsigned AllegrexClock::row(const Memory& memory, Addr phys) {
    return memory.rows && std::exchange(row_, phys / kRow) != phys / kRow ? kOtherRow : 0;
}

std::uint64_t AllegrexClock::bring(Lines& lines, std::uint32_t vaddr, bool write) {
    const Addr phys = vaddr & kPhysical;
    bool lost = false;
    if (lines.use(phys / kLine, write, lost))
        return 0;
    const Memory& memory = at(phys);
    return memory.miss + row(memory, phys) + (lost ? kWriteBack : 0);
}

void AllegrexClock::reaches(std::uint32_t vaddr, bool write) {
    if (reaches_ && (reached_[reaches_ - 1].vaddr ^ vaddr) < 4)
        return;  // a part of the same word
    if (reaches_ < reached_.size())
        reached_[reaches_++] = {vaddr, write};
}

// The time at which the program can go on, if it reaches memory at `now`.
std::uint64_t AllegrexClock::reach(std::uint64_t now, const Reached& what) {
    const Addr phys = what.vaddr & kPhysical;
    if (cached(what.vaddr)) {
        const std::uint32_t line = phys / kLine;
        if (data_.has(line)) {
            bring(data_, what.vaddr, what.write);
            return line == filled_ ? std::max(now, filled_at_) : now;
        }
        now = std::max(now, written_at_);
        now += bring(data_, what.vaddr, what.write);
        filled_ = line, filled_at_ = now + kRestOfLine;
        return now;
    }
    const Memory& memory = at(phys);
    if (!what.write)
        return std::max(now, written_at_) + memory.load + row(memory, phys) - 1;
    const std::uint64_t waiting = std::uint64_t{kWaiting - 1} * memory.store;
    if (written_at_ > now + waiting)
        now = written_at_ - waiting;
    written_at_ = std::max(written_at_, now) + memory.store;
    return now;
}

unsigned AllegrexClock::obey(unsigned command, std::uint32_t vaddr) {
    const std::uint32_t line = (vaddr & kPhysical) / kLine;
    fetched_ = kNone;
    bool lost = false;
    switch (command) {
    case 0x04: return code_.drop_oldest_of(line), 13;
    case 0x08: return code_.drop(line), 11;
    case 0x0A: case 0x0B: return code_.use(line, false, lost) ? 8 : 64;
    case 0x14: return data_.drop_oldest_of(line) ? 21 : 6;
    case 0x18: case 0x1C: return data_.use(line, true, lost), lost ? 6 + kWriteBack : 6;
    case 0x19: return data_.drop(line), 6;
    case 0x1A: return data_.clean(line) ? 19 : 6;
    case 0x1B: return data_.drop(line) ? 19 : 6;
    case 0x1E: case 0x1F: return data_.use(line, false, lost) ? 8 : lost ? 60 + kWriteBack : 60;
    default: return 6;  // the locks, which nobody has timed
    }
}

// ---- an instruction

const AllegrexUses& AllegrexClock::uses(std::uint32_t op) {
    Known& known = known_[(op * 0x9E37'79B1u) >> 20];
    if (!known.filled || known.op != op)
        known = {op, true, allegrex_uses(op)};
    return known.uses;
}

unsigned AllegrexClock::ran(std::uint32_t pc, std::uint32_t op, const std::uint32_t (&gpr)[32], Went went) {
    const std::uint64_t before = now_;
    const AllegrexUses& u = uses(op);
    if (!cached(pc)) {
        const Memory& memory = at(pc & kPhysical);
        now_ += memory.code + row(memory, pc & kPhysical) - 1;
    } else if ((pc & kPhysical) / kLine != fetched_) {
        fetched_ = (pc & kPhysical) / kLine;
        now_ += bring(code_, pc, false);
    }

    std::uint64_t start = now_;
    std::erase_if(under_way_, [&](const Result& r) { return r.ready <= now_; });
    for (const Result& r : under_way_) {
        if (r.what.touches(u.needs))  // right behind the other, an instruction of the vector unit gets it a clock early
            start = std::max(start, r.ready - (u.computes && r.computed && r.number + 1 == number_ ? 1 : 0));
        if (r.what.touches(u.moves))
            start = std::max(start, r.ready - r.sooner);
        if (u.unit == Unit::Fpu && r.what.touches(u.gives))
            start = std::max(start, r.ready);  // the older result goes first
    }
    switch (u.unit) {
    case Unit::Fpu:
        start = std::max(start, fpu_free_);
        fpu_free_ = start + u.busy;
        break;
    case Unit::Vector:
        start = std::max(start, vector_free_);
        vector_free_ = start + u.busy;
        break;
    case Unit::Load: start = std::max(start, load_free_); break;
    case Unit::Store: start = std::max(start, store_free_); break;
    default: break;
    }
    bool around = false;
    for (unsigned n = 0; n < reaches_; n++) {
        start = reach(start, reached_[n]);
        around |= !cached(reached_[n].vaddr);
    }
    reaches_ = 0;
    if (u.unit == Unit::Store) {
        store_free_ = start + (around ? 1 : u.busy);
        load_free_ = start + (around ? 1 : u.before_load);
    }
    now_ = start + u.hold;
    if (u.command != 0xFF)
        now_ = start + obey(u.command, commanded_);
    if (went == Went::Away)
        now_ += u.jumps ? 1 : 2;
    else if (went == Went::OverTheSlot)
        now_++;

    if (u.gives.any()) {
        unsigned late = u.late;
        if (u.divides) {
            const std::uint32_t number = gpr[op >> 21 & 31];
            if ((u.with_sign && number >> 31 ? 0 - number : number) < 0x10000)
                late = kShortDivide;
        }
        for (Result& r : under_way_)
            r.what.drop(u.gives);
        if (late > 1)
            under_way_.push_back({u.gives, start + late, number_, u.sooner, u.computes});
    }
    if (u.halts)
        under_way_.clear();
    number_++;
    return static_cast<unsigned>(now_ - before);
}

}  // namespace vitaemu
