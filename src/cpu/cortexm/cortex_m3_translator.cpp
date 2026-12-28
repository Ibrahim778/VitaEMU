#include "cpu/cortexm/cortex_m3_translator.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <deque>
#include <functional>
#include <utility>

#include "cpu/jit/stubs.h"
#include "cpu/jit/x64_emitter.h"

namespace vitaemu {
using cm3::kFlags, cm3::kFlagsOutsideIt, cm3::kLsl, cm3::kAsr, cm3::kRor, cm3::kRrx;
using cm3::kImm, cm3::kIndex, cm3::kAdd, cm3::kWback, cm3::kSign, cm3::kNotInIt, cm3::kCarrySet, cm3::kCarryClear;
using cm3::Op, cm3::Insn, cm3::is_wide, cm3::decode, cm3::divide;
using x64::rax, x64::rcx, x64::rdx, x64::rbx, x64::rbp, x64::r8, x64::r9, x64::r10, x64::r12, x64::r13, x64::r15;
using x64::Reg, x64::If, x64::opposite, x64::Mem, x64::Alu, x64::Shift, x64::Emitter;

namespace {
constexpr std::size_t kRoom = 4 << 20;
constexpr unsigned kMostInsns = 32;
constexpr std::uint32_t kN = 8, kZ = 4, kC = 2, kV = 1, kAll = 15;
constexpr unsigned kTaken = 2;  // cycles more for a change of the PC
// What the PC's registers hold all the time. rbx is the processor's state.
constexpr Reg kLeft = r15, kDone = rbp;  // cycles that are left; instructions since the way in
constexpr Reg kRam = r12, kFlash = r13;  // where address 0 would be, if there were nothing but this memory
constexpr Shift kShifts[] = {Shift::Shl, Shift::Shr, Shift::Sar, Shift::Ror};  // by cm3::kLsl and on

// What a logical instruction combines its operands by.
Alu logic_of(Op op) {
    switch (op) {
    case Op::Orr:
    case Op::Orn: return Alu::Or;
    case Op::Eor:
    case Op::Teq: return Alu::Xor;
    default: return Alu::And;
    }
}

// The quotient, and above it the cycles.
std::uint64_t divide_there(std::uint32_t a, std::uint32_t b, std::uint32_t with_sign) {
    unsigned cycles = 0;
    const std::uint32_t result = divide(a, b, with_sign != 0, cycles);
    return std::uint64_t{cycles} << 32 | result;
}
}  // namespace

// ---- one block

class CortexM3Writer {
public:
    using Out = CortexM3Translator::Out;
    CortexM3Writer(CortexM3Translator& owner, std::uint32_t pc)
        : owner_(owner), cpu_(owner.cpu_), first_(pc), e_(owner.at_, owner.memory_.end()) {}
    const std::uint8_t* write();  // nullptr: its first instruction is for the interpreter
    std::uint8_t* end() const { return e_.here(); }
    std::uint32_t read_to() const { return read_to_; }  // the flash that was looked at

private:
    using Label = Emitter::Label;
    struct Step {
        Insn i;
        std::uint32_t pc = 0;
        std::uint8_t it = 0;  // ITSTATE before it
        // Found out as it is written the first time.
        std::uint32_t uses = 0, sets = 0;  // flags; whoever may leave needs all
        std::uint32_t cycles = 0;          // the most it can take
        std::uint32_t wanted = kAll;       // of those that it sets
        std::uint32_t next() const { return pc + i.size; }
    };

    void gather();
    void attempt();
    static bool goes_elsewhere(const Insn& i);
    bool native();
    void compute();
    void shift_by_register();
    void load_or_store();
    void load_or_store_two();
    void load_or_store_several();

    Mem at(const void* member) const {
        return {rbx,
                static_cast<std::int32_t>(static_cast<const char*>(member) - reinterpret_cast<const char*>(&cpu_))};
    }
    void get(Reg to, unsigned n) {
        if (n == 15) {
            e_.keep(to, now_->pc + 4);
        } else {
            e_.load(to, at(&cpu_.r[n]));
        }
    }
    void put(unsigned n, Reg from) {  // changes `from` for the stack pointer
        if (n == 13)
            e_.alu(Alu::And, from, ~3u);
        e_.store(at(&cpu_.r[n]), from);
    }

    // ---- memory. The address is in eax.
    bool in_flash(std::uint32_t address, unsigned size) const {
        return address >= cpu_.flash.base && address - cpu_.flash.base + std::size_t{size} <= cpu_.flash.bytes.size();
    }
    // Makes sure that all of it is in RAM, or in flash if that will do; r9 is where address 0 would be.
    void reach(unsigned size, bool writes);
    void base_of(const Insn& i, Reg to) {
        if (i.rn == 15) {
            e_.mov(to, (now_->pc + 4) & ~3u);
        } else {
            get(to, i.rn);
        }
    }

    // ---- flags
    bool wanted(std::uint32_t flags) const { return now_->wanted & flags; }
    void uses(std::uint32_t flags) { now_->uses |= flags; }
    void flag(std::uint32_t which, If c);  // from the PC's flags, which it leaves alone. Changes edx.
    void sign_and_zero(Reg r) {
        if (!sets_flags_)
            return;
        now_->sets |= kN | kZ;
        if (!wanted(kN | kZ))
            return;
        e_.test(r, r);
        flag(kN, If::Sign);
        flag(kZ, If::Equal);
    }
    If condition(unsigned cond);  // which condition of the PC's flags then says that it is true

    // ---- ways out
    void later(std::function<void()> f) { stubs_.add(std::move(f)); }
    void hand_over(If c);  // this instruction is for the interpreter
    void hand_over_now();
    void leave(Out why) {
        e_.keep(rax, static_cast<std::uint32_t>(why));
        e_.jump_to(owner_.way_out_);
    }
    void count(unsigned done, std::uint32_t used) {
        if (used)
            e_.alu(Alu::Sub, kLeft, used);
        if (done)
            e_.alu(Alu::Add, kDone, done);
    }
    void go_to(std::uint32_t pc);
    void branch(std::uint32_t to) {  // this instruction ends there
        uses(kAll);
        count(done_ + 1, used_ + cycles_);
        go_to(to);
        went_ = true;
    }
    void branch_if(If c, std::uint32_t to);
    void branch_to_eax() {
        uses(kAll);
        e_.alu(Alu::And, rax, ~1u);
        count(done_ + 1, used_ + cycles_);
        e_.jump_to(owner_.indirect_);
        went_ = true;
    }
    void check_jump(Reg to);  // interworking, and returns from exceptions

    CortexM3Translator& owner_;
    CortexM3::State& cpu_;
    const std::uint32_t first_;
    std::uint32_t read_to_ = 0;
    Emitter e_;
    std::vector<Step> steps_;
    Step* now_ = nullptr;
    unsigned done_ = 0;          // instructions before this one
    std::uint32_t used_ = 0;     // and their cycles
    std::uint32_t cycles_ = 0;   // of this one
    std::uint32_t at_most_ = 0;  // what it may take besides, which it counts itself
    bool sets_flags_ = false;
    bool went_ = false;  // it has its own ways out
    std::uint8_t* entry_ = nullptr;
    std::deque<Label> labels_;
    Stubs stubs_;
};

bool CortexM3Writer::goes_elsewhere(const Insn& i) {
    switch (i.op) {
    case Op::B:
    case Op::Bl:
    case Op::Blx:
    case Op::Bx: return true;
    case Op::Load: return i.rd == 15;
    case Op::Ldm: return i.imm & 0x8000;
    case Op::Add:
    case Op::Mov: return i.rd == 15;  // the only ones that can
    default: return false;
    }
}

void CortexM3Writer::gather() {
    std::uint32_t pc = first_;
    std::uint8_t it = 0;
    read_to_ = pc;
    while (steps_.size() < kMostInsns || it) {  // all of an IT block or nothing
        if (!in_flash(pc, 2))
            break;
        const std::uint8_t* const code = cpu_.flash.bytes.data() + (pc - cpu_.flash.base);
        std::uint16_t first = 0;
        std::uint16_t second = 0;
        std::memcpy(&first, code, 2);
        read_to_ = pc + 2;
        if (is_wide(first)) {
            if (!in_flash(pc, 4))
                break;
            std::memcpy(&second, code + 2, 2);
            read_to_ = pc + 4;
        }
        Step s;
        s.i = decode(first, second);
        s.pc = pc;
        s.it = it;
        steps_.push_back(s);
        it = it & 7 ? static_cast<std::uint8_t>((it & 0xE0) | (it << 1 & 0x1F)) : std::uint8_t{0};
        if (s.i.op == Op::It && !s.it)
            it = static_cast<std::uint8_t>(s.i.imm);
        pc = s.next();
        if (s.i.op == Op::Unknown || (goes_elsewhere(s.i) && !s.it))
            break;
    }
}

const std::uint8_t* CortexM3Writer::write() {
    gather();
    const Emitter from = e_;
    for (int round = 0; round < 2; round++) {
        // The first time only to see where it ends, what it takes and who needs which flags.
        e_ = from;
        labels_.clear();
        stubs_.clear();
        attempt();
        if (steps_.empty())
            return nullptr;
        std::uint32_t needed = kAll;
        for (std::size_t n = steps_.size(); n-- > 0;) {
            Step& s = steps_[n];
            s.wanted = needed;
            needed = s.uses | (s.it ? needed : needed & ~s.sets);
        }
    }
    return entry_;
}

void CortexM3Writer::attempt() {
    e_.align(16);
    entry_ = e_.here();
    Label too_short;
    std::uint32_t most = 0;
    for (const Step& s : steps_)
        most += s.cycles;
    e_.alu(Alu::Cmp, kLeft, most);
    e_.jump(If::Less, too_short);

    used_ = 0;
    for (std::size_t n = 0; n < steps_.size(); n++) {
        Step& s = steps_[n];
        now_ = &s;
        done_ = static_cast<unsigned>(n);
        cycles_ = 1;
        at_most_ = 0;
        went_ = false;
        s.uses = s.sets = 0;
        sets_flags_ = s.i.s == kFlags || (s.i.s == kFlagsOutsideIt && !s.it);

        const Emitter before = e_;
        const std::size_t stubs = stubs_.size();
        Label skipped;
        Label over;
        const unsigned cond = s.it >> 4;
        const bool conditional = s.it && cond < 14;
        if (conditional) {
            const If yes = condition(cond);
            e_.jump(opposite(yes), skipped);
        }
        if (!native()) {
            e_ = before;
            stubs_.shrink(stubs);
            if (n == 0) {
                steps_.clear();
                return;
            }
            steps_.resize(n + 1);
            hand_over_now();
            went_ = true;
            s.cycles = 0;
            break;
        }
        s.cycles = cycles_ + at_most_;
        if (conditional) {
            if (!went_ && cycles_ > 1) {
                e_.jump(over);
                e_.bind(skipped);
                e_.alu(Alu::Add, kLeft, cycles_ - 1);  // it took one only
                e_.bind(over);
            } else {
                e_.bind(skipped);
                if (went_)
                    cycles_ = 1;
            }
            went_ = false;
        }
        used_ += cycles_;
    }
    if (!went_) {
        uses(kAll);
        count(static_cast<unsigned>(steps_.size()), used_);
        go_to(steps_.back().next());
    }
    stubs_.write();
    e_.bind(too_short);
    e_.store(at(&cpu_.pc), first_);
    leave(Out::Short);
}

// ---- ways out

void CortexM3Writer::hand_over_now() {
    uses(kAll);
    count(done_, used_);
    e_.store(at(&cpu_.pc), now_->pc);
    if (now_->it)
        e_.store8(at(&cpu_.itstate), now_->it);
    leave(Out::One);
}

void CortexM3Writer::hand_over(If c) {
    uses(kAll);
    Label& out = labels_.emplace_back();
    e_.jump(c, out);
    later([this, &out, now = now_, done = done_, used = used_] {
        e_.bind(out);
        now_ = now;
        done_ = done;
        used_ = used;
        hand_over_now();
    });
}

void CortexM3Writer::go_to(std::uint32_t pc) {
    if (pc == first_) {
        e_.jump_to(entry_);
        return;
    }
    if (!in_flash(pc, 2)) {
        e_.store(at(&cpu_.pc), pc);
        leave(Out::Next);
        return;
    }
    std::uint8_t* const jump = e_.jump_next();
    e_.store(at(&cpu_.pc), pc);
    e_.address(rcx, jump);
    e_.address(rdx, static_cast<const void*>(&owner_.link_));
    e_.store64(Mem{rdx}, rcx);
    leave(Out::Linked);
}

void CortexM3Writer::branch_if(If c, std::uint32_t to) {
    uses(kAll);
    at_most_ = kTaken;
    Label& out = labels_.emplace_back();
    e_.jump(c, out);
    later([this, &out, to, done = done_ + 1, used = used_ + cycles_ + kTaken] {
        e_.bind(out);
        count(done, used);
        go_to(to);
    });
}

void CortexM3Writer::check_jump(Reg to) {
    e_.test(to, 1u);
    hand_over(If::Equal);
    e_.mov(rdx, to);
    e_.shift(Shift::Shr, rdx, 28);
    e_.alu(Alu::Cmp, rdx, 15u);
    hand_over(If::Equal);
}

// ---- flags

void CortexM3Writer::flag(std::uint32_t which, If c) {
    now_->sets |= which;
    if (!wanted(which))
        return;
    e_.set(c, rdx);
    const auto kept = [&]() -> const bool* {
        switch (which) {
        case kN: return &cpu_.n;
        case kZ: return &cpu_.z;
        case kC: return &cpu_.c;
        default: return &cpu_.v;
        }
    };
    e_.store8(at(kept()), rdx);
}

If CortexM3Writer::condition(unsigned cond) {
    If yes = If::NotEqual;
    const auto one = [&](std::uint32_t which, const bool& member) {
        uses(which);
        e_.load8(rax, at(&member));
        e_.test(rax, rax);
    };
    const auto two = [&](std::uint32_t which, const bool& a, const bool& b) {
        uses(which);
        e_.load8(rax, at(&a));
        e_.load8(rdx, at(&b));
    };
    switch (cond >> 1) {
    case 0: one(kZ, cpu_.z); break;
    case 1: one(kC, cpu_.c); break;
    case 2: one(kN, cpu_.n); break;
    case 3: one(kV, cpu_.v); break;
    case 4:
        two(kC | kZ, cpu_.c, cpu_.z);
        e_.alu(Alu::Cmp, rax, rdx);
        yes = If::Above;
        break;
    case 5:
        two(kN | kV, cpu_.n, cpu_.v);
        e_.alu(Alu::Cmp, rax, rdx);
        yes = If::Equal;
        break;
    default:
        two(kN | kV | kZ, cpu_.n, cpu_.v);
        e_.alu(Alu::Xor, rax, rdx);
        e_.load8(rdx, at(&cpu_.z));
        e_.alu(Alu::Or, rax, rdx);
        yes = If::Equal;
        break;
    }
    return cond & 1 ? opposite(yes) : yes;
}

// ---- memory

void CortexM3Writer::reach(unsigned size, bool writes) {
    const auto distance = [this](Reg to, const CortexM3::Memory& m) {
        e_.lea(to, Mem{rax, static_cast<std::int32_t>(0u - m.base)});
    };
    const auto last = [size](const CortexM3::Memory& m) { return static_cast<std::uint32_t>(m.bytes.size() - size); };
    e_.mov64(r9, kRam);
    distance(rdx, cpu_.ram);
    e_.alu(Alu::Cmp, rdx, last(cpu_.ram));
    if (writes) {
        hand_over(If::Above);
        return;
    }
    uses(kAll);
    Label& other = labels_.emplace_back();
    Label& on = labels_.emplace_back();
    e_.jump(If::Above, other);
    e_.bind(on);
    later([this, &other, &on, distance, last, now = now_, done = done_, used = used_] {
        e_.bind(other);
        e_.mov64(r9, kFlash);
        distance(rdx, cpu_.flash);
        e_.alu(Alu::Cmp, rdx, last(cpu_.flash));
        e_.jump_to(If::NotAbove, on.at);
        now_ = now;
        done_ = done;
        used_ = used;
        hand_over_now();
    });
}

// ---- instructions

bool CortexM3Writer::native() {
    const Insn& i = now_->i;
    if (now_->it && (i.flags & kNotInIt || (goes_elsewhere(i) && (now_->it & 0xF) != 8)))
        return false;
    const std::uint32_t here = now_->pc + 4;
    switch (i.op) {
    case Op::And:
    case Op::Bic:
    case Op::Orr:
    case Op::Orn:
    case Op::Eor:
    case Op::Mov:
    case Op::Mvn:
    case Op::Tst:
    case Op::Teq:
    case Op::Add:
    case Op::Adc:
    case Op::Sbc:
    case Op::Sub:
    case Op::Rsb:
    case Op::Cmp:
    case Op::Cmn: compute(); return true;
    case Op::ShiftReg: shift_by_register(); return true;
    case Op::Adr:
        e_.mov(rax, i.flags & kAdd ? (here & ~3u) + i.imm : (here & ~3u) - i.imm);
        put(i.rd, rax);
        return true;
    case Op::Movt:
        get(rax, i.rd);
        e_.zero16(rax, rax);
        e_.alu(Alu::Or, rax, i.imm << 16);
        put(i.rd, rax);
        return true;
    case Op::Bfi: {
        const std::uint32_t mask = (0xFFFFFFFFu >> (31 - (i.imm - i.amount))) << i.amount;
        get(rax, i.rd);
        e_.alu(Alu::And, rax, ~mask);
        if (i.rn != 15) {
            get(rcx, i.rn);
            e_.shift(Shift::Shl, rcx, i.amount);
            e_.alu(Alu::And, rcx, mask);
            e_.alu(Alu::Or, rax, rcx);
        }
        put(i.rd, rax);
        return true;
    }
    case Op::Mul:
        get(rax, i.rn);
        get(rcx, i.rm);
        e_.imul(rax, rcx);
        sign_and_zero(rax);
        put(i.rd, rax);
        return true;
    case Op::Mla:
    case Op::Mls:
        get(rax, i.rn);
        get(rcx, i.rm);
        e_.imul(rax, rcx);
        get(rcx, i.ra);
        if (i.op == Op::Mls)
            e_.neg(rax);
        e_.alu(Alu::Add, rax, rcx);
        put(i.rd, rax);
        cycles_ = 2;
        return true;
    case Op::Sdiv:
    case Op::Udiv:
        get(rcx, i.rn);
        get(rdx, i.rm);
        e_.mov(r8, i.op == Op::Sdiv ? 1u : 0u);
        e_.call(reinterpret_cast<const void*>(&divide_there));
        put(i.rd, rax);
        // The cycles over one, which every instruction takes.
        e_.shift64(Shift::Shr, rax, 32);
        e_.alu(Alu::Sub, rax, 1u);
        e_.alu(Alu::Sub, kLeft, rax);
        at_most_ = 11;
        return true;
    case Op::Sxtb:
    case Op::Sxth:
    case Op::Uxtb:
    case Op::Uxth:
        get(rax, i.rm);
        if (i.amount)
            e_.shift(Shift::Ror, rax, i.amount);
        switch (i.op) {
        case Op::Sxtb: e_.sign8(rax, rax); break;
        case Op::Sxth: e_.sign16(rax, rax); break;
        case Op::Uxtb: e_.zero8(rax, rax); break;
        default: e_.zero16(rax, rax); break;
        }
        put(i.rd, rax);
        return true;
    case Op::Load:
    case Op::Store: load_or_store(); return true;
    case Op::Ldrd:
    case Op::Strd: load_or_store_two(); return true;
    case Op::Ldm:
    case Op::Stm: load_or_store_several(); return true;
    case Op::B:
        cycles_ += kTaken;
        branch(here + i.imm);
        return true;
    case Op::Bcond: branch_if(condition(i.ra), here + i.imm); return true;
    case Op::Cbz:
    case Op::Cbnz:
        get(rax, i.rn);
        e_.test(rax, rax);
        branch_if(i.op == Op::Cbz ? If::Equal : If::NotEqual, here + i.imm);
        return true;
    case Op::Bl:
        cycles_ += kTaken;
        e_.store(at(&cpu_.r[14]), now_->next() | 1);
        branch(here + i.imm);
        return true;
    case Op::Blx:
        cycles_ += kTaken;
        get(rax, i.rm);
        e_.test(rax, 1u);
        hand_over(If::Equal);
        e_.store(at(&cpu_.r[14]), now_->next() | 1);
        branch_to_eax();
        return true;
    case Op::Bx:
        cycles_ += kTaken;
        get(rax, i.rm);
        check_jump(rax);
        branch_to_eax();
        return true;
    case Op::It:  // gather() has seen it
    case Op::Nop: return true;
    default: return false;
    }
}

// The result is in eax.
void CortexM3Writer::compute() {
    const Insn& i = now_->i;
    const bool arithmetic = i.op == Op::Add || i.op == Op::Cmn || i.op == Op::Adc || i.op == Op::Sub ||
                            i.op == Op::Cmp || i.op == Op::Sbc || i.op == Op::Rsb;
    const bool keeps = i.op != Op::Tst && i.op != Op::Teq && i.op != Op::Cmp && i.op != Op::Cmn;
    // The second operand, in ecx.
    if (i.flags & kImm) {
        e_.mov(rcx, i.imm);
        if (sets_flags_ && !arithmetic && i.flags & (kCarrySet | kCarryClear)) {
            now_->sets |= kC;
            if (wanted(kC))
                e_.store8(at(&cpu_.c), static_cast<std::uint8_t>(i.flags & kCarrySet ? 1 : 0));
        }
    } else {
        get(rcx, i.rm);
        const bool carry = sets_flags_ && !arithmetic;
        if (i.type == kRrx) {
            uses(kC);
            e_.mov(rax, rcx);
            e_.load8(rdx, at(&cpu_.c));
            e_.shift(Shift::Shl, rdx, 31);
            e_.shift(Shift::Shr, rcx, 1);
            e_.alu(Alu::Or, rcx, rdx);
            if (carry) {
                e_.test(rax, 1u);
                flag(kC, If::NotEqual);
            }
        } else if (i.amount == 32) {  // to the right
            e_.mov(rax, rcx);
            if (i.type == kAsr) {
                e_.shift(Shift::Sar, rcx, 31);
            } else {
                e_.mov(rcx, 0u);
            }
            if (carry) {
                e_.test(rax, rax);
                flag(kC, If::Sign);
            }
        } else if (i.amount) {
            if (carry) {
                e_.bit_test(rcx, i.type == kLsl ? 32U - i.amount : i.amount - 1U);  // the last one out
                flag(kC, If::Below);
            }
            e_.shift(kShifts[i.type], rcx, i.amount);
        }
    }
    if (arithmetic) {
        if (i.op == Op::Rsb) {
            e_.mov(rax, rcx);
            get(rcx, i.rn);
        } else {
            get(rax, i.rn);
        }
        if (i.op == Op::Adc || i.op == Op::Sbc) {
            uses(kC);
            e_.load8(rdx, at(&cpu_.c));
            if (i.op == Op::Adc) {
                e_.alu(Alu::Add, rdx, 0xFFFFFFFFu);
            } else {
                e_.alu(Alu::Cmp, rdx, 1u);
            }
        }
        const bool subtracts = i.op != Op::Add && i.op != Op::Cmn && i.op != Op::Adc;
        const auto how = [&] {
            if (i.op == Op::Adc)
                return Alu::Adc;
            if (i.op == Op::Sbc)
                return Alu::Sbb;
            return subtracts ? Alu::Sub : Alu::Add;
        };
        e_.alu(how(), rax, rcx);
        if (sets_flags_) {
            flag(kC, subtracts ? If::NotBelow : If::Below);
            flag(kV, If::Overflow);
            flag(kN, If::Sign);
            flag(kZ, If::Equal);
        }
    } else {
        if (i.op == Op::Bic || i.op == Op::Orn || i.op == Op::Mvn)
            e_.invert(rcx);
        if (i.op == Op::Mov || i.op == Op::Mvn) {
            e_.mov(rax, rcx);
        } else {
            get(rax, i.rn);
            e_.alu(logic_of(i.op), rax, rcx);
        }
        sign_and_zero(rax);
    }
    if (!keeps)
        return;
    if (i.rd == 15) {
        cycles_ += kTaken;
        branch_to_eax();
    } else {
        put(i.rd, rax);
    }
}

// By 0 to 255: from 33 on as by 33. The value is in the half of a register from which nothing gets lost.
void CortexM3Writer::shift_by_register() {
    const Insn& i = now_->i;
    get(rax, i.rn);
    e_.load8(rcx, at(&cpu_.r[i.rm]));
    if (i.type == kRor) {
        e_.shift_cl(Shift::Ror, rax);
        e_.mov(r8, rax);
        e_.shift(Shift::Shr, r8, 31);
    } else {
        e_.mov(rdx, 33u);
        e_.alu(Alu::Cmp, rcx, rdx);
        e_.move_if(If::Above, rcx, rdx);
        if (i.type != kLsl)
            e_.shift64(Shift::Shl, rax, 32);
        e_.shift64_cl(kShifts[i.type], rax);
        e_.mov64(r8, rax);
        e_.shift64(Shift::Shr, r8, i.type == kLsl ? 32 : 31);
        e_.alu(Alu::And, r8, 1u);
        if (i.type != kLsl)
            e_.shift64(Shift::Shr, rax, 32);
    }
    if (sets_flags_) {
        now_->sets |= kC;
        if (wanted(kC)) {  // by 0 leaves it as it was
            uses(kC);
            e_.load8(rdx, at(&cpu_.c));
            e_.test(rcx, rcx);
            e_.move_if(If::Equal, r8, rdx);
            e_.store8(at(&cpu_.c), r8);
        }
    }
    sign_and_zero(rax);
    put(i.rd, rax);
}

void CortexM3Writer::load_or_store() {
    const Insn& i = now_->i;
    const bool stores = i.op == Op::Store;
    base_of(i, rax);
    e_.mov(r8, rax);  // the base with its offset
    if (i.flags & kImm) {
        if (i.imm)
            e_.alu(i.flags & kAdd ? Alu::Add : Alu::Sub, r8, i.imm);
    } else {
        get(rcx, i.rm);
        e_.shift(Shift::Shl, rcx, i.amount);
        e_.alu(i.flags & kAdd ? Alu::Add : Alu::Sub, r8, rcx);
    }
    if (i.flags & kIndex)
        e_.mov(rax, r8);
    if (i.rd == 15) {
        e_.test(rax, 3u);
        hand_over(If::NotEqual);
    }
    if (i.rn == 15 && i.flags & kImm &&
        in_flash(i.flags & kAdd ? ((now_->pc + 4) & ~3u) + i.imm : ((now_->pc + 4) & ~3u) - i.imm, i.type)) {
        e_.mov64(r9, kFlash);  // a number that lies beside the program
    } else {
        reach(i.type, stores);
    }
    const Mem there{r9, 0, rax};
    if (stores) {
        get(rcx, i.rd);
        switch (i.type) {
        case 1: e_.store8(there, rcx); break;
        case 2: e_.store16(there, rcx); break;
        default: e_.store(there, rcx); break;
        }
        if (i.flags & kWback)
            put(i.rn, r8);
        cycles_ = i.flags & kImm ? 1 : 2;
        return;
    }
    if (i.type == 4) {
        e_.load(rcx, there);
    } else if (i.flags & kSign) {
        if (i.type == 2) {
            e_.load16s(rcx, there);
        } else {
            e_.load8s(rcx, there);
        }
    } else {
        if (i.type == 2) {
            e_.load16(rcx, there);
        } else {
            e_.load8(rcx, there);
        }
    }
    cycles_ = 2;
    if (i.rd == 15)
        check_jump(rcx);
    if (i.flags & kWback)
        put(i.rn, r8);
    if (i.rd == 15) {
        cycles_ += kTaken;
        e_.mov(rax, rcx);
        branch_to_eax();
    } else {
        put(i.rd, rcx);
    }
}

void CortexM3Writer::load_or_store_two() {
    const Insn& i = now_->i;
    const bool stores = i.op == Op::Strd;
    base_of(i, rax);
    e_.mov(r8, rax);
    if (i.imm)
        e_.alu(i.flags & kAdd ? Alu::Add : Alu::Sub, r8, i.imm);
    if (i.flags & kIndex)
        e_.mov(rax, r8);
    e_.test(rax, 3u);
    hand_over(If::NotEqual);
    reach(8, stores);
    const Mem first{r9, 0, rax};
    const Mem second{r9, 4, rax};
    if (stores) {
        get(rcx, i.rd);
        get(rdx, i.ra);
        e_.store(first, rcx);
        e_.store(second, rdx);
    } else {
        e_.load(rcx, first);
        e_.load(rdx, second);
        put(i.rd, rcx);
        put(i.ra, rdx);
    }
    if (i.flags & kWback)
        put(i.rn, r8);
    cycles_ = 3;
}

void CortexM3Writer::load_or_store_several() {
    const Insn& i = now_->i;
    const bool stores = i.op == Op::Stm;
    const auto count = static_cast<unsigned>(std::popcount(i.imm));
    get(rax, i.rn);
    e_.lea(r8, Mem{rax, i.flags & kAdd ? static_cast<std::int32_t>(4 * count) : -static_cast<std::int32_t>(4 * count)});
    if (!(i.flags & kAdd))
        e_.mov(rax, r8);
    e_.test(rax, 3u);
    hand_over(If::NotEqual);
    reach(4 * count, stores);
    cycles_ = 1 + count;
    const bool jumps = !stores && i.imm & 0x8000;
    if (jumps) {
        e_.load(r10, Mem{r9, static_cast<std::int32_t>(4 * count - 4), rax});
        check_jump(r10);
    }
    std::int32_t offset = 0;
    for (unsigned k = 0; k < 15; k++) {
        if (!(i.imm >> k & 1))
            continue;
        const Mem there{r9, offset, rax};
        if (stores) {
            get(rcx, k);
            e_.store(there, rcx);
        } else {
            e_.load(rcx, there);
            put(k, rcx);
        }
        offset += 4;
    }
    if (i.flags & kWback)
        put(i.rn, r8);
    if (jumps) {
        cycles_ += kTaken;
        e_.mov(rax, r10);
        branch_to_eax();
    }
}

// ---- the translator

CortexM3Translator::CortexM3Translator(CortexM3::State& cpu)
    : cpu_(cpu), memory_(kRoom), page_is_used_((cpu.flash.bytes.size() + kPage - 1) / kPage) {
    write_common();
}

void CortexM3Translator::write_common() {
    const auto at = [&](const void* member) {
        return Mem{rbx,
                   static_cast<std::int32_t>(static_cast<const char*>(member) - reinterpret_cast<const char*>(&cpu_))};
    };
    Emitter e(memory_.begin(), memory_.end());
    way_in_ = e.here();
    e.address(kRam, cpu_.ram.bytes.data() - cpu_.ram.base);
    e.address(kFlash, cpu_.flash.bytes.data() - cpu_.flash.base);
    e.mov(kDone, 0u);
    e.address(rax, static_cast<const void*>(&go_));
    e.jump(Mem{rax});
    e.align(16);
    way_out_ = e.here();
    e.load64(rcx, at(&cpu_.instructions));
    e.alu64(Alu::Add, rcx, kDone);
    e.store64(at(&cpu_.instructions), rcx);
    e.jump_to(memory_.leave());
    e.align(16);
    indirect_ = e.here();  // eax: where to go on
    places_.write_jump(e);
    e.store(at(&cpu_.pc), rax);
    e.mov(rax, static_cast<std::uint32_t>(Out::Next));
    e.jump_to(way_out_);
    e.align(64);
    start_ = at_ = e.here();
}

void CortexM3Translator::forget_all() {
    places_.forget();
    page_is_used_.assign(page_is_used_.size(), false);
    at_ = start_;
    flushes_++;
}

void CortexM3Translator::flash_changed(std::uint32_t address, std::uint32_t size) {
    const std::uint64_t base = cpu_.flash.base;
    const std::uint64_t end = base + cpu_.flash.bytes.size();
    const std::uint64_t from = std::max<std::uint64_t>(address, base);
    const std::uint64_t to = std::min<std::uint64_t>(std::uint64_t{address} + size, end);
    for (std::uint64_t page = (from - base) / kPage; from < to && page <= (to - 1 - base) / kPage; page++) {
        if (page_is_used_[page]) {
            forget_all();
            return;
        }
    }
}

const std::uint8_t* CortexM3Translator::translate(std::uint32_t pc) {
    for (int attempt = 0; attempt < 2; attempt++) {
        try {
            CortexM3Writer writer(*this, pc);
            const std::uint8_t* const code = writer.write();
            if (code) {
                at_ = writer.end();
                blocks_++;
            }
            for (std::uint32_t page = (pc - cpu_.flash.base) / kPage;
                 page <= (writer.read_to() - 1 - cpu_.flash.base) / kPage; page++)
                page_is_used_[page] = true;
            places_.set(pc, code);
            return code;
        } catch (const Emitter::OutOfRoom&) {
            forget_all();
        }
    }
    return nullptr;
}

CortexM3Translator::Then CortexM3Translator::run(std::int64_t& left) {
    const std::uint64_t before = cpu_.instructions;
    const auto done = [&](Then then) {
        ran_ += cpu_.instructions - before;
        return then;
    };
    std::uint8_t* link = nullptr;
    while (left > 0) {
        const std::uint32_t pc = cpu_.pc;
        if (cpu_.itstate || pc < cpu_.flash.base || pc - cpu_.flash.base >= cpu_.flash.bytes.size())
            return done(Then::One);
        auto& place = places_.find(pc);
        const std::uint8_t* code = place.code;
        if (!code) {
            if (place.seen == vitaemu::Places<1>::kNever)
                return done(Then::One);
            if (place.seen++ < patience)
                return done(Then::One);
            const std::uint64_t flushes = flushes_;
            code = translate(pc);
            if (flushes_ != flushes)
                link = nullptr;  // that jump is no more
            if (!code)
                return done(Then::One);
        }
        if (link)
            Emitter::set_jump(link, code);
        link = nullptr;
        go_ = code;
        const auto given = static_cast<std::int32_t>(std::min<std::int64_t>(left, 1 << 30));
        const CodeMemory::Out out = memory_.enter(&cpu_, static_cast<std::uint32_t>(given), way_in_);
        const std::int32_t used = given - static_cast<std::int32_t>(out.left);
        left -= used;
        switch (static_cast<Out>(out.why)) {
        case Out::Next: break;
        case Out::Linked: link = link_; break;
        case Out::Short:
            if (!used)
                return done(Then::Rest);
            break;
        case Out::One: return done(Then::One);
        }
    }
    return done(Then::Look);
}

}  // namespace vitaemu
