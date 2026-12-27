// The MeP core's instructions in the PC's. What each does is in mep_insn.inc; those that are not
// here are done by the interpreter's functions.
#include <bit>

#include "cpu/mep/mep_writer.h"

namespace vitaemu {
using x64::rax, x64::rcx, x64::rdx;
using x64::Reg, x64::If, x64::Mem, x64::Alu, x64::Shift, x64::Emitter;

namespace {
constexpr std::uint32_t sext(std::uint32_t value, unsigned bits) {
    const std::uint32_t sign = 1u << (bits - 1);
    value &= (sign << 1) - 1;
    return (value ^ sign) - sign;
}
constexpr unsigned control_number(std::uint32_t op) { return (op & 1) << 4 | (op >> 4 & 15); }
}  // namespace

bool MepWriter::natively(const Insn& i) {
    if (!i.step.vector && i.op != MepOp::vector_op)
        return core_insn(i) || memory_insn(i) || vector_memory(i) || control_flow(i);
    if (!like_.media_core || !VectorWriter::possible())
        return false;
    // Nothing of it stays if one part of it is not for here.
    const Emitter e = e_;
    const Homes homes = homes_;
    const std::uint32_t access = access_;
    const std::size_t stubs = stubs_.size();
    if (bundle(i))
        return true;
    e_ = e;
    homes_ = homes;
    access_ = access;
    stubs_.shrink(stubs);
    vector_.forget();
    return false;
}

bool MepWriter::bundle(const Insn& i) {
    Ivc2::Slot slot = i.part.slot;
    if (i.step.vector)
        return vector_insn(slot, i.part.first, i.part.second, slot == Ivc2::Slot::P0 && i.part.first ? nullptr : &i);
    std::uint32_t insn = 0;
    if (!Ivc2::from_core_form(i.step.op, i.step.ext, slot, insn))
        return false;
    return slot == Ivc2::Slot::P1 ? vector_insn(slot, 0, insn, nullptr) : vector_insn(slot, insn, 0, nullptr);
}

// All parts see the registers as they are before: so first both slots are worked out, then the
// core's instruction, which may still be handed over as a whole, and then the results are kept.
bool MepWriter::vector_insn(Ivc2::Slot slot, std::uint32_t first, std::uint32_t second, const Insn* beside) {
    const bool move = slot == Ivc2::Slot::P0 && (first >> 8 & 0xFEF) == 0xF00;
    if (move) {
        Ivc2::Writes out;
        if (!Ivc2{}.work_out(slot, first, like_.gpr, out) || (second && out.controls))
            return false;  // both slots may change the same one
    } else if (first && !vector_.work_out(slot, first)) {
        return false;
    }
    if (second && !vector_.work_out(Ivc2::Slot::P1, second))
        return false;
    if (move)
        vector_move(first);
    if (!beside) {
        vector_.commit();
        return true;
    }
    if (core_insn(*beside) || memory_insn(*beside) || vector_memory(*beside)) {
        vector_.commit();
        return true;
    }
    // These may leave: before that the results are kept.
    if (((beside->op == MepOp::bcpeq || beside->op == MepOp::bcpne) && vector_.changes_flags()) ||
        beside->op == MepOp::repeat || beside->op == MepOp::erepeat)
        return false;
    vector_.commit();
    return control_flow(*beside);
}

void MepWriter::vector_move(std::uint32_t insn) {
    const unsigned low = insn >> 24;
    const unsigned m = insn >> 20 & 15;
    const bool out_of = insn & 0x10;
    if (insn & 0x20) {
        const unsigned n = (insn >> 6 & 3) << 4 | low;
        if (out_of) {
            e_.load(set(m), vector_.control(n));
            return;
        }
        e_.mov(rax, get(m));
        if (n == Ivc2::kCsar0 || n == Ivc2::kCsar1 || n == Ivc2::kCc)
            e_.alu(Alu::And, rax, n == Ivc2::kCc ? 0xFFu : 7u);
        e_.store(vector_.control(n), rax);
        return;
    }
    Mem half = vector_.reg((insn >> 7 & 1) << 4 | low);
    if (insn & 0x1000)
        half.disp += 4;
    if (out_of) {
        e_.load(set(m), half);
    } else {
        e_.store(half, get(m));
    }
}

void MepWriter::set_flag(If c, unsigned g) {
    e_.set(c, rax);
    e_.zero8(set(g), rax);
}

// rax becomes the product, 64 bits of it.
void MepWriter::product(bool with_sign, unsigned n, unsigned m) {
    const Reg a = get(n);
    const Reg b = get(m);
    if (with_sign) {
        e_.sign32(rax, a);
    } else {
        e_.mov(rax, a);
    }
    if (with_sign) {
        e_.sign32(rdx, b);
    } else {
        e_.mov(rdx, b);
    }
    e_.imul64(rax, rdx);
}

// $hi and $lo, or with them n too, from rax.
void MepWriter::set_hi_lo(bool to_register, unsigned n) {
    e_.store(ctrl(mepreg::lo), rax);
    e_.mov64(rdx, rax);
    e_.shift64(Shift::Shr, rdx, 32);
    e_.store(ctrl(mepreg::hi), rdx);
    if (to_register)
        e_.mov(set(n), rax);
}

bool MepWriter::core_insn(const Insn& i) {
    const std::uint32_t op = i.step.op;
    const std::uint32_t ext = i.step.ext;
    const unsigned n = op >> 8 & 15;
    const unsigned m = op >> 4 & 15;
    const unsigned l = op & 15;
    const unsigned imm5 = op >> 3 & 31;
    const auto two = [&](Alu what) {
        const Reg a = change(n);
        const Reg b = get(m);
        e_.alu(what, a, b);
    };
    const auto number = [&](Alu what) {
        const Reg b = get(m);
        const Reg a = set(n);
        e_.mov(a, b);
        e_.alu(what, a, ext);
    };
    const auto compare = [&](If c) {
        const Reg a = get(n);
        const Reg b = get(m);
        e_.alu(Alu::Cmp, a, b);
        set_flag(c, 0);
    };
    const auto shift_by_register = [&](Shift what) {
        const Reg a = change(n);
        const Reg b = get(m);
        e_.mov(rcx, b);
        e_.shift_cl(what, a);
    };
    const auto choose = [&](If c) {
        const Reg a = change(n);
        const Reg b = get(m);
        e_.alu(Alu::Cmp, b, a);
        e_.move_if(c, a, b);
    };
    const auto saturate = [&](Alu what) {
        const Reg a = change(n);
        const Reg b = get(m);
        e_.mov(rdx, a);  // what a result too far off becomes: the end on a's side
        e_.shift(Shift::Sar, rdx, 31);
        e_.alu(Alu::Xor, rdx, 0x7FFFFFFF);
        e_.mov(rax, a);
        e_.alu(what, rax, b);
        e_.move_if(If::Overflow, rax, rdx);
        e_.mov(a, rax);
    };
    const auto accumulate = [&] {
        e_.load(rcx, ctrl(mepreg::lo));
        e_.load(rdx, ctrl(mepreg::hi));
        e_.shift64(Shift::Shl, rdx, 32);
        e_.alu64(Alu::Or, rdx, rcx);
        e_.alu64(Alu::Add, rax, rdx);
    };
    switch (i.op) {
    case MepOp::syncm:
    case MepOp::pref:
    case MepOp::prefd: return true;
    case MepOp::mov_rm: {
        const Reg b = get(m);
        e_.mov(set(n), b);
        return true;
    }
    case MepOp::mov_imm8: e_.mov(set(n), sext(op, 8)); return true;
    case MepOp::mov_imm16: e_.mov(set(n), sext(ext, 16)); return true;
    case MepOp::movu_imm16: e_.mov(set(n), ext); return true;
    case MepOp::movh: e_.mov(set(n), ext << 16); return true;
    case MepOp::movu_imm24: e_.mov(set(n & 7), ext << 8 | (op & 0xFF)); return true;
    case MepOp::add: e_.alu(Alu::Add, change(n), sext(op >> 2, 6)); return true;
    case MepOp::add3_sp: {
        const Reg b = get(15);
        e_.lea(set(n), Mem{b, static_cast<std::int32_t>(op & 0x7C)});
        return true;
    }
    case MepOp::add3_rl: {
        const Reg a = get(n);
        const Reg b = get(m);
        e_.lea(set(l), Mem{a, 0, b});
        return true;
    }
    case MepOp::add3_imm16: {
        const Reg b = get(m);
        e_.lea(set(n), Mem{b, static_cast<std::int32_t>(sext(ext, 16))});
        return true;
    }
    case MepOp::sub: two(Alu::Sub); return true;
    case MepOp::neg: {
        const Reg b = get(m);
        const Reg a = set(n);
        e_.mov(a, b);
        e_.neg(a);
        return true;
    }
    case MepOp::and_rm: two(Alu::And); return true;
    case MepOp::or_rm: two(Alu::Or); return true;
    case MepOp::xor_rm: two(Alu::Xor); return true;
    case MepOp::nor:
        two(Alu::Or);
        e_.invert(change(n));
        return true;
    case MepOp::and3: number(Alu::And); return true;
    case MepOp::or3: number(Alu::Or); return true;
    case MepOp::xor3: number(Alu::Xor); return true;
    case MepOp::slt3_r0: compare(If::Less); return true;
    case MepOp::sltu3_r0: compare(If::Below); return true;
    case MepOp::slt3_imm5:
        e_.alu(Alu::Cmp, get(n), imm5);
        set_flag(If::Less, 0);
        return true;
    case MepOp::sltu3_imm5:
        e_.alu(Alu::Cmp, get(n), imm5);
        set_flag(If::Below, 0);
        return true;
    case MepOp::slt3_imm16:
        e_.alu(Alu::Cmp, get(m), sext(ext, 16));
        set_flag(If::Less, n);
        return true;
    case MepOp::sltu3_imm16:
        e_.alu(Alu::Cmp, get(m), ext);
        set_flag(If::Below, n);
        return true;
    case MepOp::sra_rm: shift_by_register(Shift::Sar); return true;
    case MepOp::srl_rm: shift_by_register(Shift::Shr); return true;
    case MepOp::sll_rm: shift_by_register(Shift::Shl); return true;
    case MepOp::sra_imm5: e_.shift(Shift::Sar, change(n), imm5); return true;
    case MepOp::srl_imm5: e_.shift(Shift::Shr, change(n), imm5); return true;
    case MepOp::sll_imm5: e_.shift(Shift::Shl, change(n), imm5); return true;
    case MepOp::sll3: {
        const Reg a = get(n);
        const Reg to = set(0);
        e_.mov(to, a);
        e_.shift(Shift::Shl, to, imm5);
        return true;
    }
    case MepOp::extb: {
        const Reg a = change(n);
        e_.sign8(a, a);
        return true;
    }
    case MepOp::exth: {
        const Reg a = change(n);
        e_.sign16(a, a);
        return true;
    }
    case MepOp::extub: {
        const Reg a = change(n);
        e_.zero8(a, a);
        return true;
    }
    case MepOp::extuh: {
        const Reg a = change(n);
        e_.zero16(a, a);
        return true;
    }
    case MepOp::sl1ad3:
    case MepOp::sl2ad3: {
        const Reg a = get(n);
        const Reg b = get(m);
        e_.lea(set(0), Mem{b, 0, a, static_cast<std::uint8_t>(i.op == MepOp::sl1ad3 ? 1 : 2)});
        return true;
    }
    case MepOp::advck3: {
        const Reg a = get(n);
        const Reg b = get(m);
        e_.mov(rcx, a);
        e_.alu(Alu::Add, rcx, b);
        set_flag(If::Overflow, 0);
        return true;
    }
    case MepOp::sbvck3: compare(If::Overflow); return true;
    case MepOp::ssarb:
        e_.lea(rax, Mem{get(m), static_cast<std::int32_t>(op >> 8 & 3)});
        e_.alu(Alu::And, rax, 3u);
        e_.shift(Shift::Shl, rax, 3);
        if (!like_.swapped_lanes) {
            e_.neg(rax);
            e_.alu(Alu::Add, rax, 32u);
        }
        e_.store(ctrl(mepreg::sar), rax);
        return true;
    case MepOp::fsft: {
        const Reg a = get(n);
        const Reg b = get(m);
        e_.mov(rax, a);
        e_.shift64(Shift::Shl, rax, 32);
        e_.mov(rdx, b);
        e_.alu64(Alu::Or, rax, rdx);
        e_.load(rcx, ctrl(mepreg::sar));
        e_.shift64_cl(Shift::Shl, rax);
        e_.shift64(Shift::Shr, rax, 32);
        e_.mov(set(n), rax);
        return true;
    }
    case MepOp::ldc: {
        const unsigned c = control_number(op);
        if (c == mepreg::pc) {
            e_.mov(set(n), i.pc + 2);
        } else {
            e_.load(set(n), ctrl(c));
        }
        return true;
    }
    case MepOp::stc: {
        if (ends(i))
            return false;
        const unsigned c = control_number(op);
        const std::uint32_t may = MepCpu::writable(c, 0, like_.media_core);
        if (may == 0)
            return true;
        const Reg a = get(n);
        if (may == 0xFFFFFFFF) {
            e_.store(ctrl(c), a);
            return true;
        }
        e_.mov(rax, a);
        e_.alu(Alu::And, rax, may);
        e_.load(rcx, ctrl(c));
        e_.alu(Alu::And, rcx, ~may);
        e_.alu(Alu::Or, rax, rcx);
        e_.store(ctrl(c), rax);
        return true;
    }
    case MepOp::mul:
        product(true, n, m);
        set_hi_lo(false, n);
        return true;
    case MepOp::mulu:
        product(false, n, m);
        set_hi_lo(false, n);
        return true;
    case MepOp::mulr:
        product(true, n, m);
        set_hi_lo(true, n);
        return true;
    case MepOp::mulru:
        product(false, n, m);
        set_hi_lo(true, n);
        return true;
    case MepOp::madd:
        product(true, n, m);
        accumulate();
        set_hi_lo(false, n);
        return true;
    case MepOp::maddu:
        product(false, n, m);
        accumulate();
        set_hi_lo(false, n);
        return true;
    case MepOp::maddr:
        product(true, n, m);
        accumulate();
        set_hi_lo(true, n);
        return true;
    case MepOp::maddru:
        product(false, n, m);
        accumulate();
        set_hi_lo(true, n);
        return true;
    case MepOp::div:
    case MepOp::divu: {
        const Reg a = get(n);
        const Reg b = get(m);
        e_.test(b, b);
        hand_over(If::Equal);
        e_.mov(rax, a);
        if (i.op == MepOp::divu) {
            e_.mov(rdx, 0u);
            e_.divide(b);
        } else {
            Label by_minus_one;
            Label done;  // which the PC refuses for the lowest number
            e_.alu(Alu::Cmp, b, 0xFFFFFFFF);
            e_.jump(If::Equal, by_minus_one);
            e_.sign_into_edx();
            e_.divide_signed(b);
            e_.jump(done);
            e_.bind(by_minus_one);
            e_.neg(rax);
            e_.mov(rdx, 0u);
            e_.bind(done);
        }
        e_.store(ctrl(mepreg::lo), rax);
        e_.store(ctrl(mepreg::hi), rdx);
        return true;
    }
    case MepOp::ldz: {
        const Reg b = get(m);
        e_.keep(rax, 63);
        e_.highest_bit(rcx, b);
        e_.move_if(If::Equal, rcx, rax);
        e_.alu(Alu::Xor, rcx, 31u);
        e_.mov(set(n), rcx);
        return true;
    }
    case MepOp::ave: {
        const Reg a = change(n);
        const Reg b = get(m);
        e_.lea(a, Mem{a, 1, b});
        e_.shift(Shift::Sar, a, 1);
        return true;
    }
    case MepOp::abs: {
        const Reg a = change(n);
        const Reg b = get(m);
        e_.mov(rax, a);
        e_.alu(Alu::Sub, rax, b);
        e_.mov(rdx, rax);
        e_.neg(rdx);
        e_.test(rax, rax);
        e_.move_if(If::Sign, rax, rdx);
        e_.mov(a, rax);
        return true;
    }
    case MepOp::min: choose(If::Less); return true;
    case MepOp::max: choose(If::Greater); return true;
    case MepOp::minu: choose(If::Below); return true;
    case MepOp::maxu: choose(If::Above); return true;
    case MepOp::sadd: saturate(Alu::Add); return true;
    case MepOp::ssub: saturate(Alu::Sub); return true;
    case MepOp::saddu: {
        const Reg a = change(n);
        const Reg b = get(m);
        e_.mov(rcx, 0xFFFFFFFF);
        e_.mov(rax, a);
        e_.alu(Alu::Add, rax, b);
        e_.move_if(If::Below, rax, rcx);
        e_.mov(a, rax);
        return true;
    }
    case MepOp::ssubu: {
        const Reg a = change(n);
        const Reg b = get(m);
        e_.mov(rcx, 0u);
        e_.mov(rax, a);
        e_.alu(Alu::Sub, rax, b);
        e_.move_if(If::Below, rax, rcx);
        e_.mov(a, rax);
        return true;
    }
    case MepOp::clip:
    case MepOp::clipu: {
        const unsigned bits = ext >> 3 & 31;
        if (bits == 0) {
            e_.mov(set(n), 0u);
            return true;
        }
        const bool with_sign = i.op == MepOp::clip;
        const std::uint32_t high = (1u << (with_sign ? bits - 1 : bits)) - 1;
        const std::uint32_t low = with_sign ? 0u - high - 1 : 0;
        const Reg a = change(n);
        for (const auto& [end, beyond] : {std::pair{high, If::Greater}, {low, If::Less}}) {
            e_.mov(rax, end);
            e_.alu(Alu::Cmp, a, rax);
            e_.move_if(beyond, a, rax);
        }
        return true;
    }
    default: return false;
    }
}

// ---- memory

void MepWriter::reach(unsigned rm, std::int32_t disp, unsigned size, bool to_write) {
    const Reg base = get(rm);
    if (disp) {
        e_.lea(rax, Mem{base, disp});
    } else {
        e_.mov(rax, base);
    }
    reach_eax(size, to_write);
}

// eax is the address, whose lowest bits do not count.
void MepWriter::reach_eax(unsigned size, bool to_write) {
    if (size > 1)
        e_.alu(Alu::And, rax, 0u - size);
    if (like_.swapped_lanes)
        e_.alu(Alu::Xor, rax, 8 - size);
    Label* const elsewhere = &labels_.emplace_back();
    Label* const found = &labels_.emplace_back();
    e_.mov(rdx, rax);
    e_.alu(Alu::Sub, rdx, at(&like_.host_.window[0].base));
    e_.alu(Alu::Cmp, rdx, at(&like_.host_.window[0].size));
    e_.jump(If::NotBelow, *elsewhere);
    e_.alu64(Alu::Add, rdx, at(&like_.host_.window[0].bytes));
    e_.bind(*found);
    later([this, elsewhere, found, before = before_this()] {
        e_.bind(*elsewhere);
        e_.call_to(owner_.find_window_);
        e_.jump(If::NotBelow, *found);
        hand_over_now(before);
    });
    if (to_write) {  // into the program that is running?
        e_.mov64(rcx, 0 - reinterpret_cast<std::uint64_t>(code_));
        e_.alu64(Alu::Add, rcx, rdx);
        e_.alu64(Alu::Cmp, rcx, static_cast<std::int32_t>(8 * words_.size()));
        hand_over(If::Below);
    }
    access_ = insns_[now_].pc;
}

void MepWriter::load(Reg to, unsigned size, bool with_sign) {
    const Mem from{rdx};
    if (size == 4) {
        e_.load(to, from);
    } else if (size == 2) {
        if (with_sign) {
            e_.load16s(to, from);
        } else {
            e_.load16(to, from);
        }
    } else {
        if (with_sign) {
            e_.load8s(to, from);
        } else {
            e_.load8(to, from);
        }
    }
}

void MepWriter::store(unsigned size, Reg from) {
    const Mem to{rdx};
    if (size == 4) {
        e_.store(to, from);
    } else if (size == 2) {
        e_.store16(to, from);
    } else {
        e_.store8(to, from);
    }
}

bool MepWriter::memory_insn(const Insn& i) {
    const std::uint32_t op = i.step.op;
    const std::uint32_t ext = i.step.ext;
    const unsigned n = op >> 8 & 15;
    const unsigned n3 = n & 7;
    const unsigned m = op >> 4 & 15;
    const auto disp16 = static_cast<std::int32_t>(sext(ext, 16));
    const auto in = [&](unsigned to, unsigned from, std::int32_t disp, unsigned size, bool with_sign = false) {
        reach(from, disp, size, false);
        load(set(to), size, with_sign);
        return true;
    };
    const auto out = [&](unsigned from, unsigned to, std::int32_t disp, unsigned size) {
        reach(to, disp, size, true);
        store(size, get(from));
        return true;
    };
    const auto low = [&](unsigned mask) { return static_cast<std::int32_t>(op & mask); };
    switch (i.op) {
    case MepOp::sb: return out(n, m, 0, 1);
    case MepOp::sh_rm: return out(n, m, 0, 2);
    case MepOp::sw_rm: return out(n, m, 0, 4);
    case MepOp::lbu_rm: return in(n, m, 0, 1);
    case MepOp::lb_rm: return in(n, m, 0, 1, true);
    case MepOp::lh_rm: return in(n, m, 0, 2, true);
    case MepOp::lw_rm: return in(n, m, 0, 4);
    case MepOp::lhu_rm: return in(n, m, 0, 2);
    case MepOp::sb_disp16: return out(n, m, disp16, 1);
    case MepOp::sh_disp16: return out(n, m, disp16, 2);
    case MepOp::sw_disp16: return out(n, m, disp16, 4);
    case MepOp::lbu_disp16: return in(n, m, disp16, 1);
    case MepOp::lb_disp16: return in(n, m, disp16, 1, true);
    case MepOp::lh_disp16: return in(n, m, disp16, 2, true);
    case MepOp::lw_disp16: return in(n, m, disp16, 4);
    case MepOp::lhu_disp16: return in(n, m, disp16, 2);
    case MepOp::sw_sp: return out(n, 15, low(0x7C), 4);
    case MepOp::lw_sp: return in(n, 15, low(0x7C), 4);
    case MepOp::sw_tp: return out(n3, 13, low(0x7C), 4);
    case MepOp::lw_tp: return in(n3, 13, low(0x7C), 4);
    case MepOp::lbu_disp7: return in(n3, 13, low(0x7F), 1);
    case MepOp::sb_disp7: return out(n3, 13, low(0x7F), 1);
    case MepOp::sh_disp7: return out(n3, 13, low(0x7E), 2);
    case MepOp::lb_disp7: return in(n3, 13, low(0x7F), 1, true);
    case MepOp::lh_disp7: return in(n3, 13, low(0x7E), 2, true);
    case MepOp::lhu_disp7: return in(n3, 13, low(0x7E), 2);
    case MepOp::sw_abs24:
    case MepOp::lw_abs24: {
        const bool to_write = i.op == MepOp::sw_abs24;
        e_.mov(rax, ext << 8 | (op & 0xFC));
        reach_eax(4, to_write);
        if (to_write) {
            store(4, get(n));
        } else {
            load(set(n), 4, false);
        }
        return true;
    }
    case MepOp::bsetm:
    case MepOp::bclrm:
    case MepOp::bnotm: {
        const std::uint32_t bit = 1u << n3;
        reach(m, 0, 1, true);
        load(rax, 1, false);
        switch (i.op) {
        case MepOp::bsetm: e_.alu(Alu::Or, rax, bit); break;
        case MepOp::bclrm: e_.alu(Alu::And, rax, ~bit); break;
        default: e_.alu(Alu::Xor, rax, bit); break;
        }
        store(1, rax);
        return true;
    }
    case MepOp::btstm: {
        reach(m, 0, 1, false);
        load(rax, 1, false);
        e_.alu(Alu::And, rax, 1u << n3);
        e_.mov(set(0), rax);
        return true;
    }
    case MepOp::tas:
        reach(m, 0, 1, true);
        load(rax, 1, false);
        e_.store8(Mem{rdx}, std::uint8_t{1});
        e_.mov(set(n), rax);
        return true;
    case MepOp::casb3:
    case MepOp::cash3:
    case MepOp::casw3: {
        unsigned size = 4;
        if (i.op == MepOp::casb3) {
            size = 1;
        } else if (i.op == MepOp::cash3) {
            size = 2;
        }
        const unsigned l = ext >> 8 & 15;
        reach(m, 0, size, true);
        const Reg expected = get(l);
        const Reg wanted = get(n);
        load(rcx, size, false);
        e_.mov(rax, rcx);
        e_.alu(Alu::Cmp, expected, rcx);
        e_.move_if(If::Equal, rax, wanted);
        store(size, rax);
        e_.mov(set(l), rcx);
        return true;
    }
    default: return false;
    }
}

// The vector unit's loads and stores.
bool MepWriter::vector_memory(const Insn& i) {
    if (!like_.media_core || like_.swapped_lanes)
        return false;
    const std::uint32_t op = i.step.op;
    const std::uint32_t ext = i.step.ext;
    const unsigned n = op >> 8 & 15;
    const unsigned m = op >> 4 & 15;
    const auto in = [&](std::int32_t disp, unsigned size, bool with_sign = true) {
        reach(m, disp, size, false);
        if (size == 8) {
            e_.load64(rax, Mem{rdx});
        } else {
            load(rax, size, with_sign);
            if (with_sign)
                e_.sign32(rax, rax);
        }
        e_.store64(vreg(n), rax);
    };
    const auto out = [&](std::int32_t disp, unsigned size) {
        reach(m, disp, size, true);
        e_.load64(rax, vreg(n));
        if (size == 8) {
            e_.store64(Mem{rdx}, rax);
        } else {
            store(size, rax);
        }
    };
    const auto step = [&](std::uint32_t by) {
        if (by)
            e_.alu(Alu::Add, change(m), by);
        return true;
    };
    const auto disp16 = static_cast<std::int32_t>(sext(ext, 16));
    const auto disp12 = static_cast<std::int32_t>(sext(ext, 12));
    const std::uint32_t disp10 = sext(ext & 0x80 ? ext ^ 0x300 : ext, 10);
    switch (i.op) {
    case MepOp::swcpi: out(0, 4); return step(4);
    case MepOp::lwcpi: in(0, 4); return step(4);
    case MepOp::smcpi: out(0, 8); return step(8);
    case MepOp::lmcpi: in(0, 8); return step(8);
    case MepOp::swcp: out(0, 4); return true;
    case MepOp::lwcp: in(0, 4); return true;
    case MepOp::smcp: out(0, 8); return true;
    case MepOp::lmcp: in(0, 8); return true;
    case MepOp::swcp_disp16: out(disp16, 4); return true;
    case MepOp::lwcp_disp16: in(disp16, 4); return true;
    case MepOp::smcp_disp16: out(disp16, 8); return true;
    case MepOp::lmcp_disp16: in(disp16, 8); return true;
    case MepOp::sbcp: out(disp12, 1); return true;
    case MepOp::shcp: out(disp12, 2); return true;
    case MepOp::lbcp: in(disp12, 1); return true;
    case MepOp::lhcp: in(disp12, 2); return true;
    case MepOp::lbucp: in(disp12, 1, false); return true;
    case MepOp::lhucp: in(disp12, 2, false); return true;
    case MepOp::lbucpa: in(0, 1, false); return step(disp10);
    case MepOp::lhucpa: in(0, 2, false); return step(disp10);
    case MepOp::sbcpa:
    case MepOp::shcpa:
    case MepOp::swcpa:
    case MepOp::smcpa:
    case MepOp::lbcpa:
    case MepOp::lhcpa:
    case MepOp::lwcpa:
    case MepOp::lmcpa: {
        const unsigned size = 1u << (ext >> 12 & 3);
        const unsigned ring = ext >> 10 & 3;
        if (ring == 1)
            return false;
        const Mem begin = ctrl(ring == 2 ? mepreg::mb0 : mepreg::mb1);
        const Mem end = ctrl(ring == 2 ? mepreg::me0 : mepreg::me1);
        if (ring) {
            e_.load(rax, begin);
            e_.alu(Alu::Or, rax, end);
            hand_over(If::Equal);  // nobody has set it
        }
        i.op == MepOp::lbcpa || i.op == MepOp::lhcpa || i.op == MepOp::lwcpa || i.op == MepOp::lmcpa ? in(0, size)
                                                                                                     : out(0, size);
        if (!ring)
            return step(disp10);
        // See step_address: only the bits up to the highest one in either end count.
        Label on;
        Label done;
        const Reg a = change(m);
        e_.load(rax, begin);
        e_.alu(Alu::Or, rax, end);
        e_.highest_bit(rcx, rax);
        e_.mov(rdx, 2u);
        e_.shift_cl(Shift::Shl, rdx);
        e_.alu(Alu::Sub, rdx, 1u);
        e_.mov(rax, a);
        e_.alu(Alu::And, rax, rdx);
        e_.alu(Alu::Cmp, rax, end);
        e_.jump(If::NotEqual, on);
        e_.invert(rdx);
        e_.alu(Alu::And, a, rdx);
        e_.alu(Alu::Or, a, begin);
        e_.jump(done);
        e_.bind(on);
        e_.alu(Alu::Add, a, disp10);
        e_.bind(done);
        return true;
    }
    default: return false;
    }
}

// ---- where to go on

bool MepWriter::control_flow(const Insn& i) {
    const std::uint32_t op = i.step.op;
    const std::uint32_t ext = i.step.ext;
    const std::uint32_t next = i.pc + i.step.length;
    const unsigned n = op >> 8 & 15;
    const unsigned m = op >> 4 & 15;
    const std::uint32_t disp17 = i.pc + sext(ext << 1, 17);
    const std::uint32_t target24 = ext << 8 | (op >> 4 & 0x7F) << 1;
    const auto zero = [&](If c) {
        const Reg a = get(n);
        e_.test(a, a);
        go_to_if(c, target(i.pc + sext(op & 0xFE, 8)));
        return true;
    };
    const auto number = [&](If c) {
        e_.alu(Alu::Cmp, get(n), op >> 4 & 15);
        go_to_if(c, target(disp17));
        return true;
    };
    const auto two = [&](If c) {
        const Reg a = get(n);
        const Reg b = get(m);
        e_.alu(Alu::Cmp, a, b);
        go_to_if(c, target(disp17));
        return true;
    };
    const auto flag = [&](If c) {
        if (!like_.media_core)
            return false;
        e_.test(vctrl(Ivc2::kCc), 1u);
        go_to_if(c, target(disp17));
        return true;
    };
    const auto leave_for = [&](std::uint32_t name) {
        write_back();
        note_access();
        go_to(name);
        return true;
    };
    // eax is an address whose lowest bit says whether the mode changes, on a core that has two.
    const auto leave_for_eax = [&] {
        write_back();
        note_access();
        if (!like_.media_core) {
            e_.alu(Alu::And, rax, ~1u);
        } else {
            e_.mov(rdx, rax);
            e_.alu(Alu::And, rdx, 1u);
            e_.mov(rcx, rdx);
            e_.shift(Shift::Shl, rcx, std::countr_zero(meppsw::om));
            e_.alu(Alu::Xor, ctrl(mepreg::psw), rcx);
            if (mode())
                e_.alu(Alu::Xor, rdx, 1u);  // whether bundles come next
            e_.lea(rcx, Mem{rdx, 0, rdx, 1});
            e_.shift(Shift::Shl, rcx, 1);  // 6 or 0
            e_.alu(Alu::Or, rcx, 1u);
            e_.invert(rcx);
            e_.alu(Alu::And, rax, rcx);
            e_.alu(Alu::Or, rax, rdx);
        }
        go_to_eax();
        return true;
    };
    switch (i.op) {
    case MepOp::beqz: return zero(If::Equal);
    case MepOp::bnez: return zero(If::NotEqual);
    case MepOp::beqi: return number(If::Equal);
    case MepOp::bnei: return number(If::NotEqual);
    case MepOp::bgei: return number(If::NotLess);
    case MepOp::blti: return number(If::Less);
    case MepOp::beq: return two(If::Equal);
    case MepOp::bne: return two(If::NotEqual);
    case MepOp::bcpeq: return flag(If::Equal);
    case MepOp::bcpne: return flag(If::NotEqual);
    case MepOp::bra: return leave_for(target(i.pc + sext(op & 0xFFE, 12)));
    case MepOp::jmp_target24: return leave_for(target((i.pc & 0xF0000000) | target24));
    case MepOp::bsr_disp12:
    case MepOp::bsr_disp24:
        e_.store(ctrl(mepreg::lp), next);
        return leave_for(target(i.pc + (i.op == MepOp::bsr_disp12 ? sext(op & 0xFFE, 12) : sext(target24, 24))));
    case MepOp::jsr:
        e_.mov(rax, get(m));
        e_.store(ctrl(mepreg::lp), next);
        write_back();
        note_access();
        e_.alu(Alu::And, rax, mode() ? ~7u : ~1u);
        if (mode())
            e_.alu(Alu::Or, rax, 1u);
        go_to_eax();
        return true;
    case MepOp::jmp_rm: e_.mov(rax, get(m)); return leave_for_eax();
    case MepOp::ret: e_.load(rax, ctrl(mepreg::lp)); return leave_for_eax();
    case MepOp::jsrv:
    case MepOp::bsrv: {
        if (!like_.media_core)
            return false;
        const std::uint32_t other = mode() ^ 1;
        const std::uint32_t mask = other ? ~7u : ~1u;
        if (i.op == MepOp::jsrv)
            e_.mov(rax, get(m));
        e_.store(ctrl(mepreg::lp), next | 1);
        e_.alu(Alu::Xor, ctrl(mepreg::psw), meppsw::om);
        if (i.op == MepOp::bsrv)
            return leave_for(((i.pc + sext(target24, 24)) & mask) | other);
        write_back();
        note_access();
        e_.alu(Alu::And, rax, mask);
        if (other)
            e_.alu(Alu::Or, rax, 1u);
        go_to_eax();
        return true;
    }
    case MepOp::repeat:
    case MepOp::erepeat: {
        const std::uint32_t end = disp17 & (mode() ? ~7u : ~1u);
        if (in_tail_ || end == i.pc || i.pc == (loop_end_ & ~1u))
            return false;  // run() looks at the new end after it
        const bool endless = i.op == MepOp::erepeat;
        e_.store(ctrl(mepreg::rpb), next);
        e_.store(ctrl(mepreg::rpe), end | (endless ? 1u : 0u));
        if (endless) {
            e_.store(ctrl(mepreg::rpc), 1u);
        } else {
            e_.store(ctrl(mepreg::rpc), get(n));
        }
        return leave_for(next | mode());
    }
    default: return false;
    }
}

}  // namespace vitaemu
