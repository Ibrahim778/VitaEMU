#include "cpu/rl78/k0r_translator.h"

#include <algorithm>
#include <cstring>
#include <deque>
#include <functional>
#include <utility>
#ifdef _MSC_VER
#include <intrin.h>
#endif

#include "cpu/jit/stubs.h"
#include "cpu/jit/x64_emitter.h"
#include "cpu/rl78/k0r_table.h"

namespace vitaemu {
using x64::rax, x64::rcx, x64::rdx, x64::rbx, x64::rbp, x64::r12, x64::r13, x64::r14, x64::r15;
using x64::Reg, x64::If, x64::Mem, x64::Alu, x64::Shift, x64::Emitter;

namespace {
constexpr std::size_t kRoom = 8 << 20;
constexpr unsigned kMostInsns = 32;
constexpr std::uint32_t kRam = K0rCpu::kRamBase, kRamEnd = kRam + K0rCpu::kRamSize, kMirror = 0xF1000;
constexpr std::uint32_t kSpl = 0xFFFF8, kSph = 0xFFFF9, kPsw = 0xFFFFA, kCs = 0xFFFFC, kEs = 0xFFFFD, kPmc = 0xFFFFE;
constexpr std::uint32_t kCy = 0x01, kAc = 0x10, kZ = 0x40, kFlags = kCy | kAc | kZ;  // lahf has them at the same bits
// What the PC's registers hold all the time. rbx is the processor.
constexpr Reg kLeft = r15, kStatus = r14;   // clocks that are left; PSW
constexpr Reg kMemory = r12, kFlash = r13;  // where address 0 would be, if RAM were all there is; the flash
constexpr Reg kDone = rbp;                  // instructions since the way in
}  // namespace

// ---- one block

class K0rWriter {
public:
    using Out = K0rTranslator::Out;
    K0rWriter(K0rTranslator& owner, const K0rCpu& cpu, std::uint32_t name)
        : owner_(owner), like_(cpu), name_(name), first_bank_(name >> 20), e_(owner.at_, owner.memory_.end()) {}
    const std::uint8_t* write();  // nullptr: its first instruction is for the interpreter
    std::uint8_t* end() const { return e_.here(); }

private:
    using Label = Emitter::Label;
    struct Insn {
        const K0rInsn* row = nullptr;
        std::uint32_t pc = 0, next = 0;
        K0rMap map = K0rMap::First;
        std::uint8_t op = 0, operand[3] = {};
        bool prefix = false, may_be_skipped = false;
        bool wait = false;  // for a register that it writes: a clock more
        // Found out as it is written the first time.
        std::uint32_t uses = 0, sets = 0;  // flags; whoever may leave needs all
        std::uint32_t clocks = 0;          // when its data is in RAM
        std::uint32_t wanted = kFlags;     // of those that it sets
    };
    enum class At { Saddr, Sfr, Addr16, De, DeByte, Hl, HlByte, HlB, HlC, WordB, WordC, WordBc, SpByte };
    struct Spot {
        enum Kind { Ram, Mirror, Own, Chip, Unknown } kind = Unknown;
        std::uint32_t address = 0;
    };

    bool decode(std::uint32_t pc, Insn& i) const;
    void gather();
    const std::uint8_t* attempt();  // nullptr: it is to be tried again, with fewer instructions
    bool native(const Insn& i);
    bool first_map(const Insn& i);
    bool after_61(const Insn& i);
    bool after_71(const Insn& i);
    bool after_31(const Insn& i);
    static bool goes_elsewhere(const Insn& i);
    static bool skips(const Insn& i);

    Mem at(const void* member) const {
        return {rbx,
                static_cast<std::int32_t>(static_cast<const char*>(member) - reinterpret_cast<const char*>(&like_))};
    }
    Mem reg(unsigned n) const { return {kMemory, static_cast<std::int32_t>(kRamEnd - 0x100 + 0xF8 - 8 * bank_ + n)}; }
    Mem pair(unsigned n) const { return reg(2 * n); }
    static unsigned word(const std::uint8_t* p) { return p[0] | p[1] << 8; }

    // ---- memory. An address that is only known later is in eax, and what comes from memory in ecx.
    Spot find(const Insn& i, At where);  // and makes sure that it is in memory: else hands over
    bool read(const Insn& i, const Spot& s, unsigned size);
    bool write(const Spot& s, unsigned size, Reg value);  // not eax if the address is there
    bool reaches(const Insn& i, At where, unsigned size, bool writes, Spot& s);
    static Mem place(const Spot& s);
    bool load(const Insn& i, At where, unsigned size) {
        Spot s;
        return reaches(i, where, size, false, s) && read(i, s, size);
    }
    bool store(const Insn& i, At where, unsigned size, Reg value) {
        Spot s;
        return reaches(i, where, size, true, s) && write(s, size, value);
    }
    void stack(unsigned size, bool push);  // eax: where

    // ---- flags
    void uses(std::uint32_t flags) { now_->uses |= flags; }
    // Those of the PC, of the last operation. `cleared` become 0. Changes eax.
    void flags(std::uint32_t taken, std::uint32_t cleared = 0);
    void carry_from(Reg r, unsigned bit);  // changes r
    void carry(bool on);
    void arithmetic(unsigned which);    // al = al, cl
    void arithmetic16(unsigned which);  // AX with cx
    void add1(Mem m, bool less);

    // ---- ways out
    void later(std::function<void()> f) { stubs_.add(std::move(f)); }
    void hand_over(If c);  // this instruction is for the interpreter
    void hand_over_now(unsigned done, std::uint32_t used, std::uint32_t pc);
    void leave(Out why);
    void count(unsigned done, std::uint32_t used);
    void go_to(std::uint32_t pc, unsigned bank);
    void go_to_eax() { e_.jump_to(owner_.indirect_); }
    void branch(If c, const Insn& i);
    void to_new_status(const Insn& i);  // PSW has been written as a whole; eax: where it goes on
    std::uint32_t clocks_now() const { return used_ + clocks_; }

    K0rTranslator& owner_;
    const K0rCpu& like_;
    std::uint32_t name_;
    unsigned first_bank_, bank_ = 0;
    Emitter e_;
    std::vector<Insn> insns_;
    Insn* now_ = nullptr;
    unsigned done_ = 0;         // instructions before this one
    std::uint32_t used_ = 0;    // and their clocks
    std::uint32_t clocks_ = 0;  // of this one
    bool went_ = false;         // it has its own ways out
    std::uint8_t* entry_ = nullptr;
    std::deque<Label> labels_;
    Stubs stubs_;
};

bool K0rWriter::decode(std::uint32_t pc, Insn& i) const {
    const ByteSpan flash = like_.flash_;
    if (pc + 6 > flash.size() || (like_.rom_call_ && pc == like_.rom_entry_))
        return false;
    i.pc = pc;
    i.prefix = flash[pc] == 0x11;
    std::uint32_t p = pc + i.prefix;
    i.op = flash[p++];
    i.map = k0r_map_after(i.op);
    if (i.map != K0rMap::First)
        i.op = flash[p++];
    i.row = k0r_decode(i.map, i.op);
    if (!i.row || !i.row->exec || (i.prefix && !i.row->es))
        return false;
    i.next = pc + i.prefix + i.row->length;
    for (unsigned n = 0; p < i.next; n++)
        i.operand[n] = flash[p++];
    i.wait = like_.waits_ && k0r_waits(flash, pc);
    return true;
}

bool K0rWriter::skips(const Insn& i) {
    return i.map == K0rMap::After61 && ((i.op & 0xCF) == 0xC8 || i.op == 0xE3 || i.op == 0xF3);
}

bool K0rWriter::goes_elsewhere(const Insn& i) {
    if (i.map == K0rMap::First)
        return i.op == 0xD7 || (i.op >= 0xEC && i.op <= 0xEF) || (i.op >= 0xFC && i.op <= 0xFE);
    if (i.map != K0rMap::After61)
        return false;
    return (i.op & 0xCF) == 0xCA || ((i.op & 0x8C) == 0x84) || i.op == 0xCC || i.op == 0xCD || i.op == 0xFC ||
           i.op == 0xEC || i.op == 0xCB || i.op == 0xED || i.op == 0xFD;
}

void K0rWriter::gather() {
    std::uint32_t pc = name_ & 0xFFFFF;
    bool may_be_skipped = false;
    while (insns_.size() < kMostInsns + may_be_skipped) {
        Insn i;
        if (!decode(pc, i))
            break;
        i.may_be_skipped = may_be_skipped;
        may_be_skipped = skips(i);
        pc = i.next;
        insns_.push_back(i);
        if (goes_elsewhere(i) && !i.may_be_skipped)
            break;
    }
    while (!insns_.empty() && skips(insns_.back()))  // nothing that it could skip
        insns_.pop_back();
}

const std::uint8_t* K0rWriter::write() {
    gather();
    if (insns_.empty())
        return nullptr;
    const Emitter from = e_;
    for (int round = 0; round < 2; round++) {
        // The first time only to see where it ends, and who needs which flags.
        const std::uint8_t* code = nullptr;
        do {
            e_ = from;
            labels_.clear();
            stubs_.clear();
            code = attempt();
        } while (!code && !insns_.empty());
        if (!code)
            return nullptr;
        if (round)
            return code;
        std::uint32_t needed = kFlags;
        for (std::size_t n = insns_.size(); n-- > 0;) {
            Insn& i = insns_[n];
            i.wanted = needed;
            needed = i.uses | (i.may_be_skipped ? needed : needed & ~i.sets);
        }
    }
    return nullptr;
}

const std::uint8_t* K0rWriter::attempt() {
    e_.align(16);
    entry_ = e_.here();
    Label too_short;
    std::uint32_t most =
        2;  // a branch that is taken, which is the last; a skipped one never takes longer than one that is not
    for (const Insn& i : insns_)
        most += std::max<std::uint32_t>(i.clocks, i.row->flash_clocks + i.prefix + i.wait);
    e_.alu(Alu::Cmp, kLeft, most);
    e_.jump(If::Less, too_short);
    // Interrupts held back until the next instruction: that matters only where run() looks for some
    // (Out::Look), or where the run ends. It cannot end behind an instruction that holds them back:
    // those two clocks are left, and somebody clears it with the next one.
    e_.store8(at(&like_.hold_), std::uint8_t{0});

    bank_ = first_bank_;
    used_ = 0;
    Label* over = nullptr;  // where a skip goes that is taken: behind this instruction
    for (std::size_t n = 0; n < insns_.size(); n++) {
        Insn& i = insns_[n];
        now_ = &i;
        done_ = static_cast<unsigned>(n);
        clocks_ = i.row->clocks + i.prefix + i.wait;
        went_ = false;
        i.uses = i.sets = 0;
        const bool last = n + 1 == insns_.size();
        Label* const behind = std::exchange(over, nullptr);
        if (skips(i)) {
            Insn& next = insns_[n + 1];
            const bool carry_only = i.op == 0xC8 || i.op == 0xD8;
            const bool zero_only = i.op == 0xE8 || i.op == 0xF8;
            std::uint32_t looks_at = kCy | kZ;
            if (carry_only) {
                looks_at = kCy;
            } else if (zero_only) {
                looks_at = kZ;
            }
            uses(looks_at);
            // SKC and SKZ and SKNH: if one of them is set.
            const bool if_set = i.op == 0xC8 || i.op == 0xE8 || i.op == 0xF3;
            Label& taken = labels_.emplace_back();
            Label& to = labels_.emplace_back();
            e_.test(kStatus, looks_at);
            e_.jump(if_set ? If::NotEqual : If::Equal, taken);
            over = &to;
            // As if the next one had been done, but for the difference.
            const std::uint32_t skipping = 1u + next.prefix;
            later([this, &taken, &to, &next, skipping] {
                e_.bind(taken);
                e_.alu(Alu::Add, kLeft, next.clocks - skipping);
                e_.alu(Alu::Sub, kDone, 1u);
                e_.jump(to);
            });
        } else {
            const Emitter before = e_;
            const std::size_t stubs = stubs_.size();
            const unsigned bank = bank_;
            const bool done = native(i) && !(i.may_be_skipped && bank_ != bank);
            if (!done) {
                e_ = before;
                stubs_.shrink(stubs);
                bank_ = bank;
                clocks_ = i.row->clocks + i.prefix + i.wait;
                if (!i.may_be_skipped && !last) {  // here it ends, before this one
                    insns_.resize(n + 1);
                    return nullptr;
                }
                if (n == 0) {
                    insns_.clear();
                    return nullptr;
                }
                uses(kFlags);
                hand_over_now(done_, used_, i.pc);
                went_ = true;
            }
        }
        i.clocks = clocks_;
        used_ += clocks_;
        done_++;
        if (last && !went_) {
            uses(kFlags);
            count(done_, used_);
            go_to(i.next, bank_);
        }
        if (behind) {
            e_.bind(*behind);
            if (last) {
                uses(kFlags);
                count(done_, used_);
                go_to(i.next, bank_);
            }
        }
    }
    stubs_.write();
    e_.bind(too_short);
    e_.store(at(&like_.pc_), name_ & 0xFFFFF);
    leave(Out::Short);
    return entry_;
}

// ---- ways out

void K0rWriter::leave(Out why) {
    e_.mov(rax, static_cast<std::uint32_t>(why));
    e_.jump_to(owner_.way_out_);
}

void K0rWriter::count(unsigned done, std::uint32_t used) {
    if (used)
        e_.alu(Alu::Sub, kLeft, used);
    if (done)
        e_.alu(Alu::Add, kDone, done);
}

void K0rWriter::hand_over_now(unsigned done, std::uint32_t used, std::uint32_t pc) {
    count(done, used);
    e_.store(at(&like_.pc_), pc);
    leave(Out::One);
}

void K0rWriter::hand_over(If c) {
    uses(kFlags);
    Label& out = labels_.emplace_back();
    e_.jump(c, out);
    later([this, &out, done = done_, used = used_, pc = now_->pc] {
        e_.bind(out);
        hand_over_now(done, used, pc);
    });
}

void K0rWriter::go_to(std::uint32_t pc, unsigned bank) {
    const std::uint32_t name = pc | bank << 20;
    if (name == name_) {
        e_.jump_to(entry_);
        return;
    }
    if (pc >= K0rCpu::kFlashSize) {
        e_.store(at(&like_.pc_), pc);
        leave(Out::Next);
        return;
    }
    std::uint8_t* const jump = e_.jump_next();
    e_.store(at(&like_.pc_), pc);
    e_.address(rax, jump);
    e_.store64(at(static_cast<const void*>(&like_.host_.link)), rax);
    leave(Out::Linked);
}

// To where the instruction's last byte says, for two clocks more.
void K0rWriter::branch(If c, const Insn& i) {
    uses(kFlags);
    const auto by = static_cast<std::int8_t>(like_.flash_[i.next - 1]);
    const std::uint32_t to = (i.next + static_cast<std::uint32_t>(std::int32_t{by})) & 0xFFFFF;
    Label& out = labels_.emplace_back();
    e_.jump(c, out);
    later([this, &out, to, done = done_ + 1, used = clocks_now() + 2, bank = bank_] {
        e_.bind(out);
        count(done, used);
        go_to(to, bank);
    });
}

void K0rWriter::to_new_status(const Insn& /*unused*/) {
    count(done_ + 1, clocks_now());
    // The bank's number, and where it is in RAM.
    e_.mov(rcx, kStatus);
    e_.shift(Shift::Shr, rcx, 3);
    e_.alu(Alu::And, rcx, 1u);
    e_.mov(rdx, kStatus);
    e_.shift(Shift::Shr, rdx, 4);
    e_.alu(Alu::And, rdx, 2u);
    e_.alu(Alu::Or, rcx, rdx);
    e_.mov(rdx, rcx);
    e_.shift(Shift::Shl, rdx, 3);
    e_.neg(rdx);
    e_.alu(Alu::Add, rdx, K0rCpu::kRamSize - 8);
    e_.store(at(&like_.bank_), rdx);
    Label look;
    e_.load8(rdx, at(&like_.host_.quiet));
    e_.test(rdx, rdx);
    e_.jump(If::Equal, look);
    e_.shift(Shift::Shl, rcx, 20);
    e_.alu(Alu::Or, rax, rcx);
    go_to_eax();
    e_.bind(look);
    e_.store8(at(&like_.hold_), std::uint8_t{1});
    e_.store(at(&like_.pc_), rax);
    leave(Out::Look);
    went_ = true;
}

// ---- flags

void K0rWriter::flags(std::uint32_t taken, std::uint32_t cleared) {
    now_->sets |= taken | cleared;
    if (!(now_->wanted & (taken | cleared)))
        return;
    e_.flags_into_eax(taken);
    e_.alu(Alu::And, rax, taken);
    e_.alu(Alu::And, kStatus, ~(taken | cleared));
    e_.alu(Alu::Or, kStatus, rax);
}

void K0rWriter::carry_from(Reg r, unsigned bit) {
    now_->sets |= kCy;
    if (!(now_->wanted & kCy))
        return;
    e_.shift(Shift::Shr, r, bit);
    e_.alu(Alu::And, r, 1u);
    e_.alu(Alu::And, kStatus, ~kCy);
    e_.alu(Alu::Or, kStatus, r);
}

void K0rWriter::carry(bool on) {
    now_->sets |= kCy;
    if (on) {
        e_.alu(Alu::Or, kStatus, kCy);
    } else {
        e_.alu(Alu::And, kStatus, ~kCy);
    }
}

namespace {
constexpr Alu kAlu[] = {Alu::Add, Alu::Adc, Alu::Sub, Alu::Sbb, Alu::Cmp, Alu::And, Alu::Or, Alu::Xor};
constexpr Alu kAlu16[] = {Alu::Add, Alu::Sub, Alu::Cmp};  // ADDW, SUBW, CMPW
}  // namespace

// The result is to be stored before flags(), which changes eax, by whoever calls this.
void K0rWriter::arithmetic(unsigned which) {
    if (which == 1 || which == 3) {
        uses(kCy);
        e_.bit_test(kStatus, 0);
    }
    e_.alu8(kAlu[which], rax, rcx);
}

void K0rWriter::arithmetic16(unsigned which) {
    e_.load16(rax, pair(0));
    e_.alu16(kAlu16[which], rax, rcx);
    if (which != 2)
        e_.store16(pair(0), rax);
    flags(kZ | kCy, kAc);
}

void K0rWriter::add1(Mem m, bool less) {
    e_.load8(rdx, m);
    e_.mov(rcx, 1u);
    e_.alu8(less ? Alu::Sub : Alu::Add, rdx, rcx);
    e_.store8(m, rdx);
    flags(kZ | kAc);
}

// ---- memory

Mem K0rWriter::place(const Spot& s) {
    return s.kind == Spot::Ram ? Mem{kMemory, static_cast<std::int32_t>(s.address)}
                               : Mem{kMemory, static_cast<std::int32_t>(s.address), rax};
}

// Where the operand is. For kind Unknown the address is in eax, without what s.address says.
K0rWriter::Spot K0rWriter::find(const Insn& i, At where) {
    const std::uint8_t* const o = i.operand;
    Spot s;
    if (where == At::Saddr || where == At::Sfr || (where == At::Addr16 && !i.prefix)) {
        if (where == At::Sfr) {
            s.address = 0xFFF00u + o[0];
        } else if (where == At::Addr16) {
            s.address = 0xF0000u + word(o);
        } else {
            s.address = (o[0] < 0x20 ? 0xFFF00u : 0xFFE00u) + o[0];
        }
        const auto kind_of = [](std::uint32_t address) {
            if (address >= kRam && address < kRamEnd)
                return Spot::Ram;
            if (address >= kMirror && address < kRam)
                return Spot::Mirror;
            return address >= kSpl && address <= kPmc && address != 0xFFFFB ? Spot::Own : Spot::Chip;
        };
        s.kind = kind_of(s.address);
        return s;
    }
    switch (where) {
    case At::Addr16: e_.mov(rax, word(o)); break;
    case At::De: e_.load16(rax, pair(2)); break;
    case At::DeByte:
        e_.load16(rax, pair(2));
        e_.alu(Alu::Add, rax, o[0]);
        break;
    case At::Hl: e_.load16(rax, pair(3)); break;
    case At::HlByte:
        e_.load16(rax, pair(3));
        e_.alu(Alu::Add, rax, o[0]);
        break;
    case At::HlB:
    case At::HlC:
        e_.load16(rax, pair(3));
        e_.load8(rcx, reg(where == At::HlB ? 3 : 2));
        e_.alu(Alu::Add, rax, rcx);
        break;
    case At::WordB:
        e_.load8(rax, reg(3));
        e_.alu(Alu::Add, rax, word(o));
        break;
    case At::WordC:
        e_.load8(rax, reg(2));
        e_.alu(Alu::Add, rax, word(o));
        break;
    case At::WordBc:
        e_.load16(rax, pair(1));
        e_.alu(Alu::Add, rax, word(o));
        break;
    default:
        e_.load16(rax, at(&like_.sp_));
        e_.alu(Alu::Add, rax, o[0]);
        break;
    }
    if (i.prefix) {
        e_.load8(rcx, at(&like_.es_));
        e_.shift(Shift::Shl, rcx, 16);
        e_.alu(Alu::Add, rax, rcx);
    }
    s.address = i.prefix ? 0 : 0xF0000;
    return s;
}

// False: not for here, whatever the address is.
bool K0rWriter::reaches(const Insn& i, At where, unsigned size, bool writes, Spot& s) {
    s = find(i, where);
    if (s.kind == Spot::Chip || (s.kind == Spot::Mirror && (writes || !i.row->flash_clocks)))
        return false;
    if (s.kind != Spot::Unknown)
        return !(size == 2 && (s.address & 1)) && !(s.kind == Spot::Own && size == 2 && s.address != kSpl);
    if (size == 2) {
        e_.test(rax, 1u);
        hand_over(If::NotEqual);
    }
    e_.lea(rdx, Mem{rax, -static_cast<std::int32_t>(kRam - s.address)});
    e_.alu(Alu::Cmp, rdx, K0rCpu::kRamSize - size);
    if (writes || !i.row->flash_clocks || i.map == K0rMap::After31)  // a branch has other clocks then
        hand_over(If::Above);
    return true;
}

// Into ecx. Right after reaches(): it needs that comparison.
bool K0rWriter::read(const Insn& i, const Spot& s, unsigned size) {
    const auto from = [this, size](Mem m) {
        if (size == 2) {
            e_.load16(rcx, m);
        } else {
            e_.load8(rcx, m);
        }
    };
    const std::uint32_t more = i.row->flash_clocks > i.row->clocks ? i.row->flash_clocks - i.row->clocks : 0u;
    switch (s.kind) {
    case Spot::Ram: from(place(s)); return true;
    case Spot::Mirror:
        e_.load8(rax, at(&like_.pmc_));
        e_.shift(Shift::Shl, rax, 16);
        from(Mem{kFlash, static_cast<std::int32_t>(s.address & 0xFFFF), rax});
        clocks_ += more;
        return true;
    case Spot::Own:
        switch (s.address) {
        case kSpl: from(at(&like_.sp_)); return true;
        case kSph:
            e_.load16(rcx, at(&like_.sp_));
            e_.shift(Shift::Shr, rcx, 8);
            return true;
        case kPsw:
            uses(kFlags);
            e_.mov(rcx, kStatus);
            return true;
        case kCs: from(at(&like_.cs_)); return true;
        case kEs: from(at(&like_.es_)); return true;
        default: from(at(&like_.pmc_)); return true;
        }
    default: break;
    }
    if (!i.row->flash_clocks || i.map == K0rMap::After31) {
        from(place(s));
        return true;
    }
    uses(kFlags);
    Label& other = labels_.emplace_back();
    Label& on = labels_.emplace_back();
    e_.jump(If::Above, other);
    from(place(s));
    e_.bind(on);
    later([this, &other, &on, from, more, prefix = i.prefix, size, done = done_, used = used_, pc = i.pc] {
        Label out;
        e_.bind(other);
        if (prefix) {
            e_.alu(Alu::Cmp, rax, K0rCpu::kFlashSize - size);
        } else {
            e_.lea(rdx, Mem{rax, -static_cast<std::int32_t>(kMirror & 0xFFFF)});
            e_.alu(Alu::Cmp, rdx, kRam - kMirror - size);
        }
        e_.jump(If::Above, out);
        if (!prefix) {
            e_.load8(rdx, at(&like_.pmc_));
            e_.shift(Shift::Shl, rdx, 16);
            e_.alu(Alu::Or, rax, rdx);
        }
        from(Mem{kFlash, 0, rax});
        e_.alu(Alu::Sub, kLeft, more);
        e_.jump(on);
        e_.bind(out);
        hand_over_now(done, used, pc);
    });
    return true;
}

bool K0rWriter::write(const Spot& s, unsigned size, Reg value) {
    if (s.kind != Spot::Own) {
        if (size == 2) {
            e_.store16(place(s), value);
        } else {
            e_.store8(place(s), value);
        }
        return true;
    }
    const auto own = [&](const std::uint8_t& member, std::uint32_t mask) {
        e_.mov(rdx, value);
        e_.alu(Alu::And, rdx, mask);
        e_.store8(at(&member), rdx);
        return true;
    };
    switch (s.address) {
    case kSpl:
        if (size != 2)
            return false;
        e_.mov(rdx, value);
        e_.alu(Alu::And, rdx, 0xFFFEu);
        e_.store16(at(&like_.sp_), rdx);
        return true;
    case kEs: return own(like_.es_, 0x0F);
    case kCs: return own(like_.cs_, 0x0F);
    case kPmc: return own(like_.pmc_, 0x01);
    default: return false;
    }
}

// The new stack pointer is stored; eax is the lower one of the two.
void K0rWriter::stack(unsigned size, bool push) {
    e_.load16(rax, at(&like_.sp_));
    if (push) {
        e_.alu(Alu::Sub, rax, size);
        e_.zero16(rax, rax);
    }
    e_.lea(rdx, Mem{rax, -static_cast<std::int32_t>(kRam & 0xFFFF)});
    e_.alu(Alu::Cmp, rdx, K0rCpu::kRamSize - size);
    hand_over(If::Above);
    if (push) {
        e_.store16(at(&like_.sp_), rax);
    } else {
        e_.lea(rdx, Mem{rax, static_cast<std::int32_t>(size)});
        e_.store16(at(&like_.sp_), rdx);
    }
}

// ---- instructions

bool K0rWriter::native(const Insn& i) {
    switch (i.map) {
    case K0rMap::First: return first_map(i);
    case K0rMap::After61: return after_61(i);
    case K0rMap::After71: return after_71(i);
    default: return after_31(i);
    }
}

bool K0rWriter::first_map(const Insn& i) {
    const std::uint8_t op = i.op;
    const std::uint8_t* const o = i.operand;
    const unsigned low = op & 7;
    const unsigned two = op >> 1 & 3;
    const unsigned row = op >> 4 & 3;
    constexpr Mem kStack{kMemory, 0xF0000, rax};
    const auto move = [&](Mem to, Mem from) {
        e_.load8(rcx, from);
        e_.store8(to, rcx);
        return true;
    };
    const auto move16 = [&](Mem to, Mem from) {
        e_.load16(rcx, from);
        e_.store16(to, rcx);
        return true;
    };
    const auto load_a = [&](At where) {
        if (!load(i, where, 1))
            return false;
        e_.store8(reg(1), rcx);
        return true;
    };
    const auto load_ax = [&](At where, unsigned to = 0) {
        if (!load(i, where, 2))
            return false;
        e_.store16(pair(to), rcx);
        return true;
    };
    // The value goes into ecx after the address, which may need that register.
    const auto store_from = [&](At where, unsigned size, auto&& value) {
        Spot s;
        if (!reaches(i, where, size, true, s))
            return false;
        value();
        return write(s, size, rcx);
    };
    const auto store_a = [&](At where) { return store_from(where, 1, [&] { e_.load8(rcx, reg(1)); }); };
    const auto store_ax = [&](At where) { return store_from(where, 2, [&] { e_.load16(rcx, pair(0)); }); };
    const auto store_number = [&](At where, unsigned size, std::uint32_t v) {
        return store_from(where, size, [&] { e_.mov(rcx, v); });
    };
    const auto with_a = [&](unsigned which) {  // the other one is in ecx
        e_.load8(rax, reg(1));
        arithmetic(which);
        if (which != 4)
            e_.store8(reg(1), rax);
        flags(which < 5 ? kFlags : kZ);
        return true;
    };
    const auto compare0 = [&] {
        e_.alu8(Alu::Cmp, rcx, 0u);
        flags(kFlags);
        return true;
    };
    const auto call = [&](std::uint32_t to) {
        stack(4, true);
        e_.store(kStack, i.next);
        count(done_ + 1, clocks_now());
        go_to(to, bank_);
        went_ = true;
        return true;
    };
    const auto jump = [&](std::uint32_t to) {
        uses(kFlags);
        count(done_ + 1, clocks_now());
        go_to(to, bank_);
        went_ = true;
        return true;
    };
    const auto near = [&] {
        return (i.next + static_cast<std::uint32_t>(std::int32_t{static_cast<std::int16_t>(word(o))})) & 0xFFFFF;
    };
    const std::uint32_t far = word(o) | (o[2] & 0x0Fu) << 16;

    if (op < 0x80 && (op & 15) >= 0x0B) {  // ADD to XOR
        const unsigned which = op >> 4;
        switch (op & 15) {
        case 0x0B: return load(i, At::Saddr, 1) && with_a(which);
        case 0x0C: e_.mov(rcx, o[0]); return with_a(which);
        case 0x0D: return load(i, At::Hl, 1) && with_a(which);
        case 0x0E: return load(i, At::HlByte, 1) && with_a(which);
        default: return load(i, At::Addr16, 1) && with_a(which);
        }
    }
    switch (op) {
    case 0x00: return true;
    case 0x50:
    case 0x51:
    case 0x52:
    case 0x53:
    case 0x54:
    case 0x55:
    case 0x56:
    case 0x57: e_.store8(reg(low), o[0]); return true;
    case 0xCD: return store_number(At::Saddr, 1, o[1]);
    case 0xCE: return store_number(At::Sfr, 1, o[1]);
    case 0xCF: return store_number(At::Addr16, 1, o[2]);
    case 0x60: return move(reg(1), reg(0));
    case 0x62:
    case 0x63:
    case 0x64:
    case 0x65:
    case 0x66:
    case 0x67: return move(reg(1), reg(low));
    case 0x70: return move(reg(0), reg(1));
    case 0x72:
    case 0x73:
    case 0x74:
    case 0x75:
    case 0x76:
    case 0x77: return move(reg(low), reg(1));
    case 0x8D: return load_a(At::Saddr);
    case 0x9D: return store_a(At::Saddr);
    case 0x8E: return load_a(At::Sfr);
    case 0x9E: return store_a(At::Sfr);
    case 0x8F: return load_a(At::Addr16);
    case 0x9F: return store_a(At::Addr16);
    case 0x41: e_.store8(at(&like_.es_), static_cast<std::uint8_t>(o[0] & 0x0F)); return true;
    case 0x89: return load_a(At::De);
    case 0x99: return store_a(At::De);
    case 0xCA: return store_number(At::DeByte, 1, o[1]);
    case 0x8A: return load_a(At::DeByte);
    case 0x9A: return store_a(At::DeByte);
    case 0x8B: return load_a(At::Hl);
    case 0x9B: return store_a(At::Hl);
    case 0xCC: return store_number(At::HlByte, 1, o[1]);
    case 0x8C: return load_a(At::HlByte);
    case 0x9C: return store_a(At::HlByte);
    case 0x19: return store_number(At::WordB, 1, o[2]);
    case 0x09: return load_a(At::WordB);
    case 0x18: return store_a(At::WordB);
    case 0x38: return store_number(At::WordC, 1, o[2]);
    case 0x29: return load_a(At::WordC);
    case 0x28: return store_a(At::WordC);
    case 0x39: return store_number(At::WordBc, 1, o[2]);
    case 0x49: return load_a(At::WordBc);
    case 0x48: return store_a(At::WordBc);
    case 0xC8: return store_number(At::SpByte, 1, o[1]);
    case 0x88: return load_a(At::SpByte);
    case 0x98: return store_a(At::SpByte);
    case 0xD8:
    case 0xE8:
    case 0xF8:
    case 0xD9:
    case 0xE9:
    case 0xF9: {
        static constexpr unsigned kXbc[] = {0, 3, 2};
        if (!load(i, op & 1 ? At::Addr16 : At::Saddr, 1))
            return false;
        e_.store8(reg(kXbc[row - 1]), rcx);
        return true;
    }
    case 0x08:
        e_.load8(rax, reg(1));
        e_.load8(rcx, reg(0));
        e_.store8(reg(0), rax);
        e_.store8(reg(1), rcx);
        return true;
    case 0xE0:
    case 0xE1:
    case 0xE2:
    case 0xE3: e_.store8(reg(low), std::uint8_t{1}); return true;
    case 0xE4: return store_number(At::Saddr, 1, 1);
    case 0xE5: return store_number(At::Addr16, 1, 1);
    case 0xF0:
    case 0xF1:
    case 0xF2:
    case 0xF3: e_.store8(reg(low), std::uint8_t{0}); return true;
    case 0xF4: return store_number(At::Saddr, 1, 0);
    case 0xF5: return store_number(At::Addr16, 1, 0);
    case 0x30:
    case 0x32:
    case 0x34:
    case 0x36:
        e_.mov(rcx, word(o));
        e_.store16(pair(two), rcx);
        return true;
    case 0xC9: return store_number(At::Saddr, 2, word(o + 1));
    case 0xCB: return store_number(At::Sfr, 2, word(o + 1));
    case 0xAD: return load_ax(At::Saddr);
    case 0xBD: return store_ax(At::Saddr);
    case 0xAE: return load_ax(At::Sfr);
    case 0xBE: return store_ax(At::Sfr);
    case 0x13:
    case 0x15:
    case 0x17: return move16(pair(0), pair(two));
    case 0x12:
    case 0x14:
    case 0x16: return move16(pair(two), pair(0));
    case 0xAF: return load_ax(At::Addr16);
    case 0xBF: return store_ax(At::Addr16);
    case 0xA9: return load_ax(At::De);
    case 0xB9: return store_ax(At::De);
    case 0xAA: return load_ax(At::DeByte);
    case 0xBA: return store_ax(At::DeByte);
    case 0xAB: return load_ax(At::Hl);
    case 0xBB: return store_ax(At::Hl);
    case 0xAC: return load_ax(At::HlByte);
    case 0xBC: return store_ax(At::HlByte);
    case 0x59: return load_ax(At::WordB);
    case 0x58: return store_ax(At::WordB);
    case 0x69: return load_ax(At::WordC);
    case 0x68: return store_ax(At::WordC);
    case 0x79: return load_ax(At::WordBc);
    case 0x78: return store_ax(At::WordBc);
    case 0xA8: return load_ax(At::SpByte);
    case 0xB8: return store_ax(At::SpByte);
    case 0xDA:
    case 0xEA:
    case 0xFA: return load_ax(At::Saddr, row);
    case 0xDB:
    case 0xEB:
    case 0xFB: return load_ax(At::Addr16, row);
    case 0x33:
    case 0x35:
    case 0x37:
        e_.load16(rax, pair(0));
        e_.load16(rcx, pair(two));
        e_.store16(pair(two), rax);
        e_.store16(pair(0), rcx);
        return true;
    case 0xE6:
    case 0xE7:
    case 0xF6:
    case 0xF7:
        e_.mov(rcx, op < 0xF0 ? 1u : 0u);
        e_.store16(pair(op & 1), rcx);
        return true;
    case 0x10:
    case 0x20:
        e_.load16(rax, at(&like_.sp_));
        e_.alu(op == 0x10 ? Alu::Add : Alu::Sub, rax, o[0]);
        e_.alu(Alu::And, rax, 0xFFFEu);
        e_.store16(at(&like_.sp_), rax);
        return true;
    case 0xC1:
    case 0xC3:
    case 0xC5:
    case 0xC7:
        stack(2, true);
        e_.load16(rcx, pair(two));
        e_.store16(kStack, rcx);
        return true;
    case 0xC0:
    case 0xC2:
    case 0xC4:
    case 0xC6:
        stack(2, false);
        e_.load16(rcx, kStack);
        e_.store16(pair(two), rcx);
        return true;
    case 0x0A:
    case 0x1A:
    case 0x2A:
    case 0x3A:
    case 0x5A:
    case 0x6A:
    case 0x7A:
    case 0x4A: {
        Spot s;
        if (!reaches(i, At::Saddr, 1, true, s))
            return false;
        e_.load8(rax, place(s));
        e_.mov(rcx, o[1]);
        arithmetic(op >> 4);
        if (op != 0x4A)
            e_.store8(place(s), rax);
        flags(op < 0x50 ? kFlags : kZ);
        return true;
    }
    case 0x40:
        if (!load(i, At::Addr16, 1))
            return false;
        e_.alu8(Alu::Cmp, rcx, o[2]);
        flags(kFlags);
        return true;
    case 0xD0:
    case 0xD1:
    case 0xD2:
    case 0xD3: e_.load8(rcx, reg(low)); return compare0();
    case 0xD4: return load(i, At::Saddr, 1) && compare0();
    case 0xD5: return load(i, At::Addr16, 1) && compare0();
    case 0x01:
        e_.load16(rcx, pair(0));
        arithmetic16(0);
        return true;
    case 0x02:
    case 0x22:
    case 0x42:
        if (!load(i, At::Addr16, 2))
            return false;
        arithmetic16(op >> 5);
        return true;
    case 0x03:
    case 0x05:
    case 0x07:
    case 0x23:
    case 0x25:
    case 0x27:
    case 0x43:
    case 0x45:
    case 0x47:
        e_.load16(rcx, pair(two));
        arithmetic16(op >> 5);
        return true;
    case 0x04:
    case 0x24:
    case 0x44:
        e_.mov(rcx, word(o));
        arithmetic16(op >> 5);
        return true;
    case 0x06:
    case 0x26:
    case 0x46:
        if (!load(i, At::Saddr, 2))
            return false;
        arithmetic16(op >> 5);
        return true;
    case 0xD6:
        e_.load8(rax, reg(0));
        e_.load8(rcx, reg(1));
        e_.imul(rax, rcx);
        e_.store16(pair(0), rax);
        return true;
    case 0x80:
    case 0x81:
    case 0x82:
    case 0x83:
    case 0x84:
    case 0x85:
    case 0x86:
    case 0x87: add1(reg(low), false); return true;
    case 0x90:
    case 0x91:
    case 0x92:
    case 0x93:
    case 0x94:
    case 0x95:
    case 0x96:
    case 0x97: add1(reg(low), true); return true;
    case 0xA4:
    case 0xA0:
    case 0xB4:
    case 0xB0: {
        Spot s;
        if (!reaches(i, low == 4 ? At::Saddr : At::Addr16, 1, true, s) || s.kind == Spot::Own)
            return false;
        add1(place(s), op >= 0xB0);
        return true;
    }
    case 0xA1:
    case 0xA3:
    case 0xA5:
    case 0xA7:
    case 0xB1:
    case 0xB3:
    case 0xB5:
    case 0xB7:
        e_.load16(rax, pair(two));
        e_.alu(op < 0xB0 ? Alu::Add : Alu::Sub, rax, 1u);
        e_.store16(pair(two), rax);
        return true;
    case 0xA6:
    case 0xA2:
    case 0xB6:
    case 0xB2: {
        Spot s;
        if (!reaches(i, low == 6 ? At::Saddr : At::Addr16, 2, true, s) || s.kind == Spot::Own)
            return false;
        e_.load16(rcx, place(s));
        e_.alu(op < 0xB0 ? Alu::Add : Alu::Sub, rcx, 1u);
        e_.store16(place(s), rcx);
        return true;
    }
    case 0xFE: return call(near());
    case 0xFD: return call(word(o));
    case 0xFC: return call(far);
    case 0xD7:
        stack(4, false);
        e_.load(rax, kStack);
        e_.alu(Alu::And, rax, 0xFFFFFu);
        count(done_ + 1, clocks_now());
        if (bank_)
            e_.alu(Alu::Or, rax, bank_ << 20);
        go_to_eax();
        went_ = true;
        return true;
    case 0xEF:
        return jump((i.next + static_cast<std::uint32_t>(std::int32_t{static_cast<std::int8_t>(o[0])})) & 0xFFFFF);
    case 0xEE: return jump(near());
    case 0xED: return jump(word(o));
    case 0xEC: return jump(far);
    case 0xDC:
    case 0xDE:
    case 0xDD:
    case 0xDF:
        e_.test(kStatus, op & 1 ? kZ : kCy);
        branch(op < 0xDE ? If::NotEqual : If::Equal, i);
        return true;
    default: return false;
    }
}

bool K0rWriter::after_61(const Insn& i) {
    const std::uint8_t op = i.op;
    const unsigned low = op & 7;
    const unsigned row = op >> 4 & 3;
    constexpr Mem kStack{kMemory, 0xF0000, rax};
    const auto with_a = [&](unsigned which) {
        e_.load8(rax, reg(1));
        arithmetic(which);
        if (which != 4)
            e_.store8(reg(1), rax);
        flags(which < 5 ? kFlags : kZ);
        return true;
    };
    const auto exchange = [&](At where) {
        Spot s;
        if (!reaches(i, where, 1, true, s) || s.kind == Spot::Own)
            return false;
        e_.load8(rcx, place(s));
        e_.load8(rdx, reg(1));
        e_.store8(reg(1), rcx);
        e_.store8(place(s), rdx);
        return true;
    };
    // To an address in eax, of 20 bits.
    const auto go = [&] {
        count(done_ + 1, clocks_now());
        if (bank_)
            e_.alu(Alu::Or, rax, bank_ << 20);
        go_to_eax();
        went_ = true;
        return true;
    };
    const auto behind_cs = [&](unsigned pair_number) {
        e_.load16(rax, pair(pair_number));
        e_.load8(rcx, at(&like_.cs_));
        e_.shift(Shift::Shl, rcx, 16);
        e_.alu(Alu::Or, rax, rcx);
    };
    const auto rotate = [&](unsigned out, bool left, bool through) {
        // `out`: the bit that goes out, and into CY.
        e_.load8(rax, reg(1));
        e_.mov(rcx, rax);
        if (left) {
            e_.shift(Shift::Shl, rax, 1);
            e_.shift(Shift::Shr, rcx, 7);
        } else {
            e_.shift(Shift::Shr, rax, 1);
            e_.shift(Shift::Shl, rcx, 7);
        }
        if (through) {
            uses(kCy);
            e_.mov(rcx, kStatus);
            e_.alu(Alu::And, rcx, 1u);
            if (!left)
                e_.shift(Shift::Shl, rcx, 7);
        }
        e_.alu(Alu::Or, rax, rcx);
        e_.load8(rdx, reg(1));
        e_.store8(reg(1), rax);
        carry_from(rdx, out);
        return true;
    };

    if (op < 0x80 && low != 1 && (op & 15) != 9) {
        const unsigned which = op >> 4;
        if ((op & 8) == 0) {  // r, A
            e_.load8(rcx, reg(1));
            e_.load8(rax, reg(low));
            arithmetic(which);
            if (which != 4)
                e_.store8(reg(low), rax);
            flags(which < 5 ? kFlags : kZ);
            return true;
        }
        e_.load8(rcx, reg(low));
        return with_a(which);
    }
    if (op < 0x80 && (op & 15) == 1) {  // A, A
        e_.load8(rcx, reg(1));
        return with_a(op >> 4);
    }
    if (op >= 0x80 && ((op & 15) == 0 || (op & 15) == 2))
        return load(i, op & 2 ? At::HlC : At::HlB, 1) && with_a(op >> 4 & 7);
    if ((op & 0x8C) == 0x84) {  // CALLT
        const std::uint32_t entry = 0x80 + 0x10 * (op & 3) + 2 * (op >> 4 & 7);
        owner_.made_from(entry, 2);
        stack(4, true);
        e_.store(kStack, i.next);
        count(done_ + 1, clocks_now());
        go_to(like_.vector(entry), bank_);
        went_ = true;
        return true;
    }
    switch (op) {
    case 0x09:
    case 0x29:
    case 0x49:
        if (!load(i, At::HlByte, 2))
            return false;
        arithmetic16(op >> 5);
        return true;
    case 0x59:
    case 0x69: {
        Spot s;
        if (!reaches(i, At::HlByte, 1, true, s))
            return false;
        e_.load8(rdx, place(s));
        e_.mov(rcx, 1u);
        e_.alu8(op == 0x69 ? Alu::Sub : Alu::Add, rdx, rcx);
        e_.store8(place(s), rdx);
        flags(kZ | kAc);
        return true;
    }
    case 0x79:
    case 0x89: {
        Spot s;
        if (!reaches(i, At::HlByte, 2, true, s))
            return false;
        e_.load16(rcx, place(s));
        e_.alu(op == 0x79 ? Alu::Add : Alu::Sub, rcx, 1u);
        e_.store16(place(s), rcx);
        return true;
    }
    case 0xB8:
        if (!load(i, At::Saddr, 1))
            return false;
        e_.alu(Alu::And, rcx, 0x0Fu);
        e_.store8(at(&like_.es_), rcx);
        return true;
    case 0xC9:
    case 0xE9:
        if (!load(i, op == 0xC9 ? At::HlB : At::HlC, 1))
            return false;
        e_.store8(reg(1), rcx);
        return true;
    case 0xD9:
    case 0xF9: {
        Spot s;
        if (!reaches(i, op == 0xD9 ? At::HlB : At::HlC, 1, true, s))
            return false;
        e_.load8(rcx, reg(1));
        return write(s, 1, rcx);
    }
    case 0x8A:
    case 0x8B:
    case 0x8C:
    case 0x8D:
    case 0x8E:
    case 0x8F:
        e_.load8(rax, reg(1));
        e_.load8(rcx, reg(low));
        e_.store8(reg(low), rax);
        e_.store8(reg(1), rcx);
        return true;
    case 0xA8: return exchange(At::Saddr);
    case 0xAB: return exchange(At::Sfr);
    case 0xAA: return exchange(At::Addr16);
    case 0xAE: return exchange(At::De);
    case 0xAF: return exchange(At::DeByte);
    case 0xAC: return exchange(At::Hl);
    case 0xAD: return exchange(At::HlByte);
    case 0xB9: return exchange(At::HlB);
    case 0xA9: return exchange(At::HlC);
    case 0xCE: {  // MOVS: the flags come from the registers after the store
        Spot s;
        if (!reaches(i, At::HlByte, 1, true, s))
            return false;
        e_.load8(rcx, reg(0));
        e_.store8(place(s), rcx);
        e_.load8(rcx, reg(0));
        e_.load8(rdx, reg(1));
        Label one;
        Label done;
        e_.alu(Alu::And, kStatus, ~(kZ | kCy));
        e_.test(rcx, rcx);
        e_.jump(If::Equal, one);
        e_.test(rdx, rdx);
        e_.jump(If::NotEqual, done);
        e_.alu(Alu::Or, kStatus, kCy);
        e_.jump(done);
        e_.bind(one);
        e_.alu(Alu::Or, kStatus, kZ | kCy);
        e_.bind(done);
        now_->sets |= kZ | kCy;
        return true;
    }
    case 0xDE: {  // CMPS
        if (!load(i, At::HlByte, 1))
            return false;
        e_.load8(rdx, reg(0));
        e_.alu8(Alu::Cmp, rdx, rcx);
        flags(kZ | kAc, kCy);
        if (!(now_->wanted & kFlags))
            return true;
        Label set;
        Label done;
        e_.alu(Alu::Cmp, rdx, rcx);
        e_.jump(If::NotEqual, set);
        e_.test(rcx, rcx);
        e_.jump(If::Equal, set);
        e_.load8(rdx, reg(1));
        e_.test(rdx, rdx);
        e_.jump(If::NotEqual, done);
        e_.bind(set);
        e_.alu(Alu::Or, kStatus, kCy);
        e_.bind(done);
        return true;
    }
    case 0xDD:
        stack(2, true);
        e_.mov(rcx, kStatus);
        e_.shift(Shift::Shl, rcx, 8);
        e_.store16(kStack, rcx);
        return true;
    case 0xCD:
        stack(2, false);
        e_.load16(kStatus, kStack);
        e_.shift(Shift::Shr, kStatus, 8);
        e_.mov(rax, i.next);
        to_new_status(i);
        return true;
    case 0xFC:
    case 0xEC:
        stack(4, false);
        e_.load(rax, kStack);
        e_.mov(kStatus, rax);
        e_.shift(Shift::Shr, kStatus, 24);
        e_.alu(Alu::And, rax, 0xFFFFFu);
        to_new_status(i);
        return true;
    case 0xDB: return rotate(0, false, false);
    case 0xEB: return rotate(7, true, false);
    case 0xFB: return rotate(0, false, true);
    case 0xDC: return rotate(7, true, true);
    case 0xEE:
    case 0xFE:
        uses(kCy);
        e_.load16(rdx, pair(row & 1));
        e_.mov(rcx, kStatus);
        e_.alu(Alu::And, rcx, 1u);
        e_.lea(rax, Mem{rcx, 0, rdx, 1});
        e_.store16(pair(row & 1), rax);
        carry_from(rdx, 15);
        return true;
    case 0xCA:
    case 0xDA:
    case 0xEA:
    case 0xFA: {
        stack(4, true);
        e_.mov(rdx, rax);
        behind_cs(row);  // as it is before the store, which may change it
        e_.store(Mem{kMemory, 0xF0000, rdx}, i.next);
        return go();
    }
    case 0xCB:
        uses(kFlags);
        behind_cs(0);
        return go();
    case 0xC3:
    case 0xD3:
        e_.test(kStatus, kCy | kZ);
        branch(op == 0xC3 ? If::Equal : If::NotEqual, i);
        return true;
    case 0xCF:
    case 0xDF:
    case 0xEF:
    case 0xFF: {
        const std::uint32_t bits = (row & 1) << 3 | (row & 2) << 4;
        e_.alu(Alu::And, kStatus, ~0x28u);
        if (bits)
            e_.alu(Alu::Or, kStatus, bits);
        bank_ = row;
        e_.store(at(&like_.bank_), K0rCpu::kRamSize - 8 - 8 * bank_);
        return true;
    }
    default: return false;
    }
}

bool K0rWriter::after_71(const Insn& i) {
    const unsigned bit = i.op >> 4 & 7;
    const unsigned what = i.op & 15;
    const std::uint32_t mask = 1u << bit;
    const bool upper = i.op & 0x80;
    if (i.op == 0x80 || i.op == 0x88) {
        carry(i.op == 0x80);
        return true;
    }
    if (i.op == 0xC0) {
        uses(kCy);
        e_.alu(Alu::Xor, kStatus, kCy);
        return true;
    }
    if ((what & 7) >= 4) {  // CY with a bit
        if (!upper ? !load(i, what & 8 ? At::Sfr : At::Saddr, 1) : !(what & 8) && !load(i, At::Hl, 1))
            return false;
        if (upper && what & 8)
            e_.load8(rcx, reg(1));
        if ((what & 3) == 0) {
            carry_from(rcx, bit);
            return true;
        }
        uses(kCy);
        e_.shift(Shift::Shr, rcx, bit);
        e_.alu(Alu::And, rcx, 1u);
        if ((what & 3) == 1)
            e_.alu(Alu::Or, rcx, ~kCy);
        switch (what & 3) {
        case 1: e_.alu(Alu::And, kStatus, rcx); break;
        case 2: e_.alu(Alu::Or, kStatus, rcx); break;
        default: e_.alu(Alu::Xor, kStatus, rcx); break;
        }
        return true;
    }
    // A bit gets CY, 1 or 0. In the lower half 0 and 8 are the forms with !addr16.
    unsigned value = what & 3;  // 1: CY, 2: 1, 3: 0
    if (!upper && (what & 7) == 0)
        value = what ? 3 : 2;
    const auto change = [&](Reg r) {
        if (value == 2) {
            e_.alu(Alu::Or, r, mask);
            return;
        }
        if (value == 1) {  // read first: `r` may be PSW
            uses(kCy);
            e_.mov(rdx, kStatus);
            e_.alu(Alu::And, rdx, 1u);
            e_.shift(Shift::Shl, rdx, bit);
        }
        e_.alu(Alu::And, r, ~mask);
        if (value == 1)
            e_.alu(Alu::Or, r, rdx);
    };
    if (upper && what & 8) {
        e_.load8(rcx, reg(1));
        change(rcx);
        e_.store8(reg(1), rcx);
        return true;
    }
    Spot s;
    const auto where = [&] {
        if (upper)
            return At::Hl;
        if ((what & 7) == 0)
            return At::Addr16;
        return what & 8 ? At::Sfr : At::Saddr;
    };
    if (!reaches(i, where(), 1, true, s))
        return false;
    if (s.kind == Spot::Own) {
        // Of PSW all but the bank and the priority, above all EI and DI.
        if (s.address != kPsw || mask & 0x2E)
            return false;
        if (bit == 7 && value != 3 && i.may_be_skipped)
            return false;
        clocks_ += 2;
        change(kStatus);
        if (mask & kFlags)
            now_->uses |= kFlags;
        if (bit == 7 && value != 3) {  // from now on there may be an interrupt to be taken
            uses(kFlags);
            Label& look = labels_.emplace_back();
            e_.load8(rdx, at(&like_.host_.quiet));
            e_.test(rdx, rdx);
            e_.jump(If::Equal, look);
            later([this, &look, done = done_ + 1, used = clocks_now(), next = i.next] {
                e_.bind(look);
                count(done, used);
                e_.store8(at(&like_.hold_), std::uint8_t{1});
                e_.store(at(&like_.pc_), next);
                leave(Out::Look);
            });
        }
        return true;
    }
    e_.load8(rcx, place(s));
    change(rcx);
    e_.store8(place(s), rcx);
    return true;
}

bool K0rWriter::after_31(const Insn& i) {
    const unsigned what = i.op & 15;
    const unsigned bit = i.op >> 4 & 7;
    const unsigned by = i.op >> 4;
    const bool upper = i.op & 0x80;
    if (what >= 7) {
        // C, B, A to the left; A to the right, with its sign; BC, AX to the left; AX to the right, with its sign.
        static constexpr struct {
            std::uint8_t reg;
            bool wide, left, with_sign;
        } kKinds[] = {{2, false, true, false},  {3, false, true, false}, {1, false, true, false},
                      {1, false, false, false}, {1, false, false, true}, {1, true, true, false},
                      {0, true, true, false},   {0, true, false, false}, {0, true, false, true}};
        const auto& k = kKinds[what - 7];
        const Mem m = k.wide ? pair(k.reg) : reg(k.reg);
        const unsigned size = k.wide ? 16 : 8;
        if (k.wide && k.with_sign) {
            e_.load16s(rax, m);
        } else if (k.wide) {
            e_.load16(rax, m);
        } else if (k.with_sign) {
            e_.load8s(rax, m);
        } else {
            e_.load8(rax, m);
        }
        e_.mov(rcx, rax);
        if (k.left)
            e_.shift(Shift::Shl, rcx, by);
        Shift way = k.with_sign ? Shift::Sar : Shift::Shr;
        if (k.left)
            way = Shift::Shl;
        e_.shift(way, rax, by);
        if (k.wide) {
            e_.store16(m, rax);
        } else {
            e_.store8(m, rax);
        }
        carry_from(rcx, k.left ? size : by - 1);
        return true;
    }
    if (what > 5)
        return false;
    const bool clears = what < 2;
    const bool is_a = what & 1 && !upper;
    const If c = what < 4 ? If::NotEqual : If::Equal;
    if (is_a) {
        e_.load8(rcx, reg(1));
        if (clears) {
            e_.mov(rdx, rcx);
            e_.alu(Alu::And, rdx, ~(1u << bit));
            e_.store8(reg(1), rdx);
        }
    } else {
        Spot s;
        At where = upper ? At::Sfr : At::Saddr;
        if (what & 1)
            where = At::Hl;
        if (!reaches(i, where, 1, clears, s) || (clears && s.kind == Spot::Own))
            return false;
        if (!read(i, s, 1))
            return false;
        if (clears) {
            e_.mov(rdx, rcx);
            e_.alu(Alu::And, rdx, ~(1u << bit));
            e_.store8(place(s), rdx);
        }
    }
    e_.test(rcx, 1u << bit);
    branch(c, i);
    return true;
}

// ---- the translator

bool K0rTranslator::possible() {
#ifdef _MSC_VER
    static const bool there = [] {
        int r[4];
        __cpuid(r, static_cast<int>(0x80000001));
        return r[2] & 1;  // LAHF in 64-bit code
    }();
    return there && CodeMemory::possible();
#elif defined(__aarch64__)
    return CodeMemory::possible();
#else
    return false;
#endif
}

K0rTranslator::K0rTranslator(const K0rCpu& cpu)
    : memory_(kRoom),
      flash_(cpu.flash_),
      copy_(cpu.flash_.begin(), cpu.flash_.end()),
      page_is_used_(cpu.flash_.size() / kPage) {
    write_common(cpu);
}

void K0rTranslator::write_common(const K0rCpu& cpu) {
    const auto at = [&](const void* member) {
        return Mem{rbx,
                   static_cast<std::int32_t>(static_cast<const char*>(member) - reinterpret_cast<const char*>(&cpu))};
    };
    Emitter e(memory_.begin(), memory_.end());
    way_in_ = e.here();
    e.address(kMemory, cpu.ram_.data());
    e.alu64(Alu::Sub, kMemory, static_cast<std::int32_t>(kRam));
    e.address(kFlash, cpu.flash_.data());
    e.load8(kStatus, at(&cpu.psw_));
    e.mov(kDone, 0u);
    e.jump(at(static_cast<const void*>(&cpu.host_.go)));
    e.align(16);
    way_out_ = e.here();
    e.store8(at(&cpu.psw_), kStatus);
    e.load64(rcx, at(&cpu.instructions_));
    e.alu64(Alu::Add, rcx, kDone);
    e.store64(at(&cpu.instructions_), rcx);
    e.jump_to(memory_.leave());
    // eax: the name of a place to go on at.
    e.align(16);
    indirect_ = e.here();
    places_.write_jump(e);
    e.alu(Alu::And, rax, 0xFFFFFu);
    e.store(at(&cpu.pc_), rax);
    e.mov(rax, static_cast<std::uint32_t>(Out::Next));
    e.jump_to(way_out_);
    e.align(64);
    start_ = at_ = e.here();
}

void K0rTranslator::forget_all() {
    places_.forget();
    page_is_used_.assign(page_is_used_.size(), false);
    at_ = start_;
    flushes_++;
}

void K0rTranslator::made_from(std::uint32_t address, unsigned size) {
    for (std::uint32_t page = address / kPage; page <= (address + size - 1) / kPage; page++) {
        if (!page_is_used_[page]) {
            page_is_used_[page] = true;
            std::copy_n(flash_.begin() + page * kPage, kPage, copy_.begin() + page * kPage);
        }
    }
}

void K0rTranslator::look_at_flash() {
    for (std::uint32_t page = 0; page < page_is_used_.size(); page++) {
        if (page_is_used_[page] && std::memcmp(&flash_[page * kPage], &copy_[page * kPage], kPage) != 0) {
            forget_all();
            return;
        }
    }
}

const std::uint8_t* K0rTranslator::translate(const K0rCpu& cpu, std::uint32_t name) {
    for (int attempt = 0; attempt < 2; attempt++) {
        try {
            K0rWriter writer(*this, cpu, name);
            made_from(name & 0xFFFFF,
                      std::min<std::uint32_t>(6 * (kMostInsns + 2), K0rCpu::kFlashSize - (name & 0xFFFFF)));
            const std::uint8_t* const code = writer.write();
            if (code) {
                at_ = writer.end();
                blocks_++;
            }
            places_.set(name, code);
            return code;
        } catch (const Emitter::OutOfRoom&) {
            forget_all();
        }
    }
    return nullptr;
}

K0rTranslator::Then K0rTranslator::run(K0rCpu& cpu, std::int64_t& left) {
    cpu.host_.quiet = !cpu.interrupts_ || !cpu.interrupts_->pending();
    const std::uint64_t before = cpu.instructions_;
    const auto done = [&](Then then) {
        ran_ += cpu.instructions_ - before;
        return then;
    };
    std::uint8_t* link = nullptr;
    while (left > 0) {
        if (cpu.pc_ >= K0rCpu::kFlashSize)
            return done(Then::One);
        const std::uint32_t name = cpu.pc_ | bank(cpu.psw_) << 20;
        auto& place = places_.find(name);
        const std::uint8_t* code = place.code;
        if (!code) {
            if (place.seen == vitaemu::Places<0>::kNever)
                return done(Then::One);
            if (place.seen++ < patience)
                return done(Then::One);
            const std::uint64_t flushes = flushes_;
            code = translate(cpu, name);
            if (flushes_ != flushes)
                link = nullptr;  // that jump is no more
            if (!code)
                return done(Then::One);
        }
        if (link)
            Emitter::set_jump(link, code);
        link = nullptr;
        cpu.host_.go = code;
        const std::int32_t given = static_cast<std::int32_t>(std::min<std::int64_t>(left, 1 << 30));
        const CodeMemory::Out out = memory_.enter(&cpu, static_cast<std::uint32_t>(given), way_in_);
        const std::int32_t used = given - static_cast<std::int32_t>(out.left);
        left -= used;
        cpu.cycles_ += static_cast<std::uint64_t>(std::int64_t{used});
        switch (static_cast<Out>(out.why)) {
        case Out::Next: break;
        case Out::Linked: link = cpu.host_.link; break;
        case Out::Short:
            if (given == left + used)
                return done(Then::Rest);
            break;
        case Out::One: return done(Then::One);
        case Out::Look: return done(Then::Look);
        }
    }
    return done(Then::Look);
}

}  // namespace vitaemu
