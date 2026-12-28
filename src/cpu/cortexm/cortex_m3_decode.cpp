#include "cpu/cortexm/cortex_m3_decode.h"

#include <bit>

namespace vitaemu::cm3 {
namespace {

constexpr std::uint32_t field(std::uint32_t v, unsigned high, unsigned low) {
    return v >> low & ((1u << (high - low + 1)) - 1);
}
constexpr std::uint32_t sign_extend(std::uint32_t v, unsigned bits) {
    const std::uint32_t sign = 1u << (bits - 1);
    return (v ^ sign) - sign;
}
constexpr bool sp_or_pc(unsigned r) { return r == 13 || r == 15; }

Insn unknown() {
    Insn i;
    i.op = Op::Unknown;
    return i;
}

Insn make(Op op, unsigned rd = 0, unsigned rn = 0, unsigned rm = 0) {
    Insn i;
    i.op = op;
    i.rd = static_cast<std::uint8_t>(rd);
    i.rn = static_cast<std::uint8_t>(rn);
    i.rm = static_cast<std::uint8_t>(rm);
    return i;
}

Insn make_imm(Op op, unsigned rd, unsigned rn, std::uint32_t imm, std::uint8_t s = kNoFlags) {
    Insn i = make(op, rd, rn);
    i.imm = imm;
    i.flags = kImm;
    i.s = s;
    return i;
}

Insn make_reg(Op op, unsigned rd, unsigned rn, unsigned rm, std::uint8_t s, unsigned type = kLsl, unsigned amount = 0) {
    Insn i = make(op, rd, rn, rm);
    i.s = s;
    i.type = static_cast<std::uint8_t>(type);
    i.amount = static_cast<std::uint8_t>(amount);
    return i;
}

// DecodeImmShift.
void imm_shift(Insn& i, unsigned type, unsigned imm5) {
    i.type = static_cast<std::uint8_t>(type);
    i.amount = static_cast<std::uint8_t>(imm5);
    if ((type == kLsr || type == kAsr) && !imm5)
        i.amount = 32;
    if (type == kRor && !imm5) {
        i.type = kRrx;
        i.amount = 1;
    }
}

Insn memory(Op op, unsigned rt, unsigned rn, unsigned width, std::uint32_t offset, bool sign = false) {
    Insn i = make(op, rt, rn);
    i.type = static_cast<std::uint8_t>(width);
    i.imm = offset;
    i.flags = kImm | kIndex | kAdd | (sign ? kSign : 0);
    return i;
}

Insn memory_reg(Op op, unsigned rt, unsigned rn, unsigned rm, unsigned width, unsigned shift, bool sign) {
    Insn i = make(op, rt, rn, rm);
    i.type = static_cast<std::uint8_t>(width);
    i.amount = static_cast<std::uint8_t>(shift);
    i.flags = kIndex | kAdd | (sign ? kSign : 0);
    return i;
}

Insn multiple(Op op, unsigned rn, std::uint32_t list, bool increment, bool wback) {
    Insn i = make(op, 0, rn);
    i.imm = list;
    i.flags = (increment ? kAdd : 0) | (wback ? kWback : 0);
    return i;
}

Insn decode16(std::uint16_t w) {
    const unsigned r0 = field(w, 2, 0);
    const unsigned r3 = field(w, 5, 3);
    const unsigned r6 = field(w, 8, 6);
    const unsigned r8 = field(w, 10, 8);
    const std::uint32_t imm8 = field(w, 7, 0);
    const std::uint32_t imm5 = field(w, 10, 6);
    switch (w >> 11) {
    case 0x00:
    case 0x01:
    case 0x02: {  // LSL, LSR, ASR (immediate); LSL #0 is MOVS
        Insn i = make_reg(Op::Mov, r0, 0, r3, kFlagsOutsideIt);
        imm_shift(i, w >> 11, imm5);
        if (w >> 11 == 0 && !imm5)
            i.flags |= kNotInIt;
        return i;
    }
    case 0x03: {
        const Op op = w & 0x200 ? Op::Sub : Op::Add;
        if (w & 0x400)
            return make_imm(op, r0, r3, r6, kFlagsOutsideIt);
        return make_reg(op, r0, r3, r6, kFlagsOutsideIt);
    }
    case 0x04: return make_imm(Op::Mov, r8, 0, imm8, kFlagsOutsideIt);
    case 0x05: return make_imm(Op::Cmp, 0, r8, imm8, kFlags);
    case 0x06: return make_imm(Op::Add, r8, r8, imm8, kFlagsOutsideIt);
    case 0x07: return make_imm(Op::Sub, r8, r8, imm8, kFlagsOutsideIt);
    case 0x08: {
        if (!(w & 0x400)) {
            switch (field(w, 9, 6)) {
            case 0x0: return make_reg(Op::And, r0, r0, r3, kFlagsOutsideIt);
            case 0x1: return make_reg(Op::Eor, r0, r0, r3, kFlagsOutsideIt);
            case 0x2: return make_reg(Op::ShiftReg, r0, r0, r3, kFlagsOutsideIt, kLsl);
            case 0x3: return make_reg(Op::ShiftReg, r0, r0, r3, kFlagsOutsideIt, kLsr);
            case 0x4: return make_reg(Op::ShiftReg, r0, r0, r3, kFlagsOutsideIt, kAsr);
            case 0x5: return make_reg(Op::Adc, r0, r0, r3, kFlagsOutsideIt);
            case 0x6: return make_reg(Op::Sbc, r0, r0, r3, kFlagsOutsideIt);
            case 0x7: return make_reg(Op::ShiftReg, r0, r0, r3, kFlagsOutsideIt, kRor);
            case 0x8: return make_reg(Op::Tst, 0, r0, r3, kFlags);
            case 0x9: return make_imm(Op::Rsb, r0, r3, 0, kFlagsOutsideIt);
            case 0xA: return make_reg(Op::Cmp, 0, r0, r3, kFlags);
            case 0xB: return make_reg(Op::Cmn, 0, r0, r3, kFlags);
            case 0xC: return make_reg(Op::Orr, r0, r0, r3, kFlagsOutsideIt);
            case 0xD: return make_reg(Op::Mul, r0, r3, r0, kFlagsOutsideIt);
            case 0xE: return make_reg(Op::Bic, r0, r0, r3, kFlagsOutsideIt);
            default: return make_reg(Op::Mvn, r0, 0, r3, kFlagsOutsideIt);
            }
        }
        const unsigned dn = r0 | (w >> 4 & 8);
        const unsigned m = field(w, 6, 3);
        switch (field(w, 9, 8)) {
        case 0:
            if (dn == 15 && m == 15)
                return unknown();
            return make_reg(Op::Add, dn, dn, m, kNoFlags);
        case 1:
            if ((dn < 8 && m < 8) || dn == 15 || m == 15)
                return unknown();
            return make_reg(Op::Cmp, 0, dn, m, kFlags);
        case 2: return make_reg(Op::Mov, dn, 0, m, kNoFlags);
        default:
            if (r0 || (w & 0x80 && m == 15))
                return unknown();
            return make(w & 0x80 ? Op::Blx : Op::Bx, 0, 0, m);
        }
    }
    case 0x09: return memory(Op::Load, r8, 15, 4, imm8 << 2);
    case 0x0A:
    case 0x0B: {
        const unsigned kind = field(w, 11, 9);
        static constexpr unsigned kWidth[8] = {4, 2, 1, 1, 4, 2, 1, 2};
        return memory_reg(kind < 3 ? Op::Store : Op::Load, r0, r3, r6, kWidth[kind], 0, kind == 3 || kind == 7);
    }
    case 0x0C: return memory(Op::Store, r0, r3, 4, imm5 << 2);
    case 0x0D: return memory(Op::Load, r0, r3, 4, imm5 << 2);
    case 0x0E: return memory(Op::Store, r0, r3, 1, imm5);
    case 0x0F: return memory(Op::Load, r0, r3, 1, imm5);
    case 0x10: return memory(Op::Store, r0, r3, 2, imm5 << 1);
    case 0x11: return memory(Op::Load, r0, r3, 2, imm5 << 1);
    case 0x12: return memory(Op::Store, r8, 13, 4, imm8 << 2);
    case 0x13: return memory(Op::Load, r8, 13, 4, imm8 << 2);
    case 0x14: {
        Insn i = make_imm(Op::Adr, r8, 15, imm8 << 2);
        i.flags |= kAdd;
        return i;
    }
    case 0x15: return make_imm(Op::Add, r8, 13, imm8 << 2);
    case 0x16:
    case 0x17: {
        if ((w & 0xFF00) == 0xB000)
            return make_imm(w & 0x80 ? Op::Sub : Op::Add, 13, 13, field(w, 6, 0) << 2);
        if ((w & 0x0500) == 0x0100) {  // CBZ, CBNZ
            Insn i = make(w & 0x800 ? Op::Cbnz : Op::Cbz, 0, r0);
            i.imm = field(w, 9, 9) << 6 | field(w, 7, 3) << 1;
            i.flags = kNotInIt;
            return i;
        }
        if ((w & 0xFF00) == 0xB200) {
            static constexpr Op kExtend[4] = {Op::Sxth, Op::Sxtb, Op::Uxth, Op::Uxtb};
            return make(kExtend[field(w, 7, 6)], r0, 0, r3);
        }
        if ((w & 0xFE00) == 0xB400 || (w & 0xFE00) == 0xBC00) {  // PUSH, POP
            const bool pop = w & 0x800;
            const std::uint32_t list = imm8 | (w & 0x100 ? 1u << (pop ? 15 : 14) : 0);
            if (!list)
                return unknown();
            return multiple(pop ? Op::Ldm : Op::Stm, 13, list, pop, true);
        }
        if ((w & 0xFFEF) == 0xB662) {  // CPSIE i, CPSID i
            Insn i = make(Op::Cps);
            i.imm = field(w, 4, 4);
            i.flags = kNotInIt;
            return i;
        }
        if ((w & 0xFF00) == 0xBE00)
            return make(Op::Bkpt);
        if ((w & 0xFF00) == 0xBF00) {
            const unsigned first = field(w, 7, 4);
            const unsigned mask = field(w, 3, 0);
            if (mask) {
                if (first == 15 || (first == 14 && std::popcount(mask) != 1))
                    return unknown();
                Insn i = make(Op::It);
                i.imm = imm8;
                i.flags = kNotInIt;
                return i;
            }
            if (first == 0)
                return make(Op::Nop);
            if (first == 2)
                return make(Op::Wfe);
            if (first == 3)
                return make(Op::Wfi);
        }
        return unknown();
    }
    case 0x18:
        if (!imm8 || (imm8 >> r8 & 1 && std::countr_zero(imm8) != static_cast<int>(r8)))
            return unknown();
        return multiple(Op::Stm, r8, imm8, true, true);
    case 0x19:
        if (!imm8)
            return unknown();
        return multiple(Op::Ldm, r8, imm8, true, !(imm8 >> r8 & 1));
    case 0x1A:
    case 0x1B: {
        const unsigned cond = field(w, 11, 8);
        if (cond >= 14)  // UDF, SVC
            return unknown();
        Insn i = make(Op::Bcond);
        i.ra = static_cast<std::uint8_t>(cond);
        i.imm = sign_extend(imm8 << 1, 9);
        i.flags = kNotInIt;
        return i;
    }
    case 0x1C: {
        Insn i = make(Op::B);
        i.imm = sign_extend(field(w, 10, 0) << 1, 12);
        return i;
    }
    default: return unknown();
    }
}

// LDM, STM and their decrement-before forms.
Insn load_store_multiple(std::uint16_t a, std::uint16_t b) {
    const unsigned op = field(a, 8, 7);
    const unsigned rn = field(a, 3, 0);
    const bool wback = a & 0x20;
    const bool load = a & 0x10;
    if ((op != 1 && op != 2) || rn == 15 || b & 0x2000 || std::popcount(std::uint32_t{b}) < 2 || (wback && b >> rn & 1))
        return unknown();
    if (load ? (b & 0xC000) == 0xC000 : (b & 0x8000) != 0)
        return unknown();
    return multiple(load ? Op::Ldm : Op::Stm, rn, b, op == 1, wback);
}

Insn load_store_dual(std::uint16_t a, std::uint16_t b) {
    const bool index = a & 0x100;
    const bool add = a & 0x80;
    const bool wback = a & 0x20;
    const bool load = a & 0x10;
    const unsigned rn = field(a, 3, 0);
    const unsigned rt = field(b, 15, 12);
    const unsigned rt2 = field(b, 11, 8);
    if (!index && !wback)  // exclusives and table branches
        return unknown();
    if (sp_or_pc(rt) || sp_or_pc(rt2) || (load && rt == rt2) || (wback && (rn == rt || rn == rt2)))
        return unknown();
    if (rn == 15 && (!load || wback))
        return unknown();
    Insn i = make(load ? Op::Ldrd : Op::Strd, rt, rn);
    i.ra = static_cast<std::uint8_t>(rt2);
    i.imm = field(b, 7, 0) << 2;
    i.flags = kImm | (index ? kIndex : 0) | (add ? kAdd : 0) | (wback ? kWback : 0);
    return i;
}

// The operation field that the shifted-register and the modified-immediate forms share.
// Rd 15 with S makes a comparison of four of them, Rn 15 a move of two.
Op data_op(unsigned op, unsigned& rd, unsigned rn, bool s) {
    const bool compare = rd == 15 && s;
    switch (op) {
    case 0x0: return compare ? Op::Tst : Op::And;
    case 0x1: return Op::Bic;
    case 0x2: return rn == 15 ? Op::Mov : Op::Orr;
    case 0x3: return rn == 15 ? Op::Mvn : Op::Orn;
    case 0x4: return compare ? Op::Teq : Op::Eor;
    case 0x8: return compare ? Op::Cmn : Op::Add;
    case 0xA: return Op::Adc;
    case 0xB: return Op::Sbc;
    case 0xD: return compare ? Op::Cmp : Op::Sub;
    case 0xE: return Op::Rsb;
    default: return Op::Unknown;
    }
}

constexpr bool is_compare(Op op) { return op == Op::Tst || op == Op::Teq || op == Op::Cmp || op == Op::Cmn; }
constexpr bool takes_sp(Op op) { return op == Op::Add || op == Op::Sub || op == Op::Cmp || op == Op::Cmn; }

Insn data_shifted(std::uint16_t a, std::uint16_t b) {
    const bool s = a & 0x10;
    const unsigned rn = field(a, 3, 0);
    const unsigned rm = field(b, 3, 0);
    const unsigned type = field(b, 5, 4);
    const unsigned imm5 = field(b, 14, 12) << 2 | field(b, 7, 6);
    unsigned rd = field(b, 11, 8);
    const Op op = data_op(field(a, 8, 5), rd, rn, s);
    if (op == Op::Unknown || b & 0x8000)
        return unknown();
    Insn i = make_reg(op, rd, rn, rm, s ? kFlags : kNoFlags);
    imm_shift(i, type, imm5);
    if (op == Op::Mov) {
        const bool plain = !imm5 && type == kLsl;
        if (rd == 15 || rm == 15)
            return unknown();
        if (plain && !s ? rd == 13 && rm == 13 : rd == 13 || rm == 13)
            return unknown();
        return i;
    }
    if (sp_or_pc(rm) || (!is_compare(op) && rd == 15) || (op != Op::Mvn && rn == 15))
        return unknown();
    if (rn == 13 && !takes_sp(op))
        return unknown();
    if (!is_compare(op) && rd == 13 && (rn != 13 || !takes_sp(op) || type != kLsl || imm5 > 3))
        return unknown();
    return i;
}

Insn data_modified(std::uint16_t a, std::uint16_t b) {
    const bool s = a & 0x10;
    const unsigned rn = field(a, 3, 0);
    unsigned rd = field(b, 11, 8);
    const Op op = data_op(field(a, 8, 5), rd, rn, s);
    if (op == Op::Unknown)
        return unknown();
    if (!is_compare(op) && (rd == 15 || (rd == 13 && (rn != 13 || !takes_sp(op)))))
        return unknown();
    if (op != Op::Mov && op != Op::Mvn && (rn == 15 || (rn == 13 && !takes_sp(op))))
        return unknown();
    // ThumbExpandImm_C.
    const std::uint32_t imm12 = field(a, 10, 10) << 11 | field(b, 14, 12) << 8 | field(b, 7, 0);
    const std::uint32_t byte = imm12 & 0xFF;
    std::uint32_t value = 0;
    std::uint8_t carry = 0;
    if (imm12 >> 10 == 0) {
        const unsigned pattern = imm12 >> 8;
        if (pattern && !byte)
            return unknown();
        static constexpr std::uint32_t kSpread[4] = {0x00000001, 0x00010001, 0x01000100, 0x01010101};
        value = byte * kSpread[pattern];
    } else {
        value = std::rotr(0x80u | (imm12 & 0x7F), static_cast<int>(imm12 >> 7));
        carry = value >> 31 ? kCarrySet : kCarryClear;
    }
    Insn i = make_imm(op, rd, rn, value, s ? kFlags : kNoFlags);
    i.flags |= carry;
    return i;
}

Insn data_plain(std::uint16_t a, std::uint16_t b) {
    const unsigned op = field(a, 8, 4);
    const unsigned rn = field(a, 3, 0);
    const unsigned rd = field(b, 11, 8);
    const std::uint32_t imm12 = field(a, 10, 10) << 11 | field(b, 14, 12) << 8 | field(b, 7, 0);
    Insn i;
    switch (op) {
    case 0x00:
    case 0x0A: {  // ADDW, SUBW, and ADR with the PC
        if (rd == 15 || (rd == 13 && rn != 13))
            return unknown();
        if (rn == 15) {
            i = make_imm(Op::Adr, rd, 15, imm12);
            i.flags |= op ? 0 : kAdd;
        } else {
            i = make_imm(op ? Op::Sub : Op::Add, rd, rn, imm12);
        }
        break;
    }
    case 0x04:
    case 0x0C:  // MOVW, MOVT
        if (sp_or_pc(rd))
            return unknown();
        i = make_imm(op == 4 ? Op::Mov : Op::Movt, rd, 0, rn << 12 | imm12);
        break;
    case 0x16: {  // BFI, BFC
        const unsigned msb = field(b, 4, 0);
        const unsigned lsb = field(b, 14, 12) << 2 | field(b, 7, 6);
        if (a & 0x400 || b & 0x20 || sp_or_pc(rd) || rn == 13 || msb < lsb)
            return unknown();
        i = make_imm(Op::Bfi, rd, rn, msb);
        i.amount = static_cast<std::uint8_t>(lsb);
        break;
    }
    default: return unknown();
    }
    return i;
}

Insn branches(std::uint16_t a, std::uint16_t b) {
    const std::uint32_t s = field(a, 10, 10);
    const std::uint32_t j1 = field(b, 13, 13);
    const std::uint32_t j2 = field(b, 11, 11);
    const std::uint32_t imm11 = field(b, 10, 0);
    Insn i;
    if (b & 0x1000) {  // B.W, BL
        const std::uint32_t i1 = ~(j1 ^ s) & 1;
        const std::uint32_t i2 = ~(j2 ^ s) & 1;
        i = make(b & 0x4000 ? Op::Bl : Op::B);
        i.imm = sign_extend(s << 24 | i1 << 23 | i2 << 22 | field(a, 9, 0) << 12 | imm11 << 1, 25);
    } else if (b & 0x4000) {  // BLX to ARM code: not on this processor
        return unknown();
    } else if (field(a, 9, 7) != 7) {  // B<c>.W
        i = make(Op::Bcond);
        i.ra = static_cast<std::uint8_t>(field(a, 9, 6));
        i.imm = sign_extend(s << 20 | j2 << 19 | j1 << 18 | field(a, 5, 0) << 12 | imm11 << 1, 21);
        i.flags = kNotInIt;
    } else {
        // Of the rest only the hints NOP, WFE and WFI are here.
        if (a != 0xF3AF)
            return unknown();
        if (b == 0x8000) {
            i = make(Op::Nop);
        } else if (b == 0x8002) {
            i = make(Op::Wfe);
        } else if (b == 0x8003) {
            i = make(Op::Wfi);
        } else {
            return unknown();
        }
    }
    return i;
}

// LDR, LDRB, LDRH, LDRSB, LDRSH and the stores, 32 bits.
Insn load_store_single(std::uint16_t a, std::uint16_t b) {
    const bool sign = a & 0x100;
    const bool long_offset = a & 0x80;
    const bool load = a & 0x10;
    const unsigned size = field(a, 6, 5);
    const unsigned rn = field(a, 3, 0);
    const unsigned rt = field(b, 15, 12);
    if (size == 3 || (sign && (!load || size == 2)))
        return unknown();
    const unsigned width = 1u << size;
    const Op op = load ? Op::Load : Op::Store;
    // PC as the target of a byte or halfword load is a memory hint.
    if (width < 4 ? sp_or_pc(rt) : !load && rt == 15)
        return unknown();
    Insn i;
    if (rn == 15) {
        if (!load)
            return unknown();
        i = memory(op, rt, 15, width, field(b, 11, 0), sign);
        if (!long_offset)
            i.flags &= static_cast<std::uint8_t>(~kAdd);
    } else if (long_offset) {
        i = memory(op, rt, rn, width, field(b, 11, 0), sign);
    } else if (b & 0x800) {
        const bool index = b & 0x400;
        const bool add = b & 0x200;
        const bool wback = b & 0x100;
        // P U and no W is the unprivileged form.
        if ((!index && !wback) || (index && add && !wback) || (wback && rn == rt))
            return unknown();
        i = memory(op, rt, rn, width, field(b, 7, 0), sign);
        i.flags = static_cast<std::uint8_t>(kImm | (index ? kIndex : 0) | (add ? kAdd : 0) | (wback ? kWback : 0) |
                                            (sign ? kSign : 0));
    } else {
        const unsigned rm = field(b, 3, 0);
        if (field(b, 11, 6) || sp_or_pc(rm))
            return unknown();
        i = memory_reg(op, rt, rn, rm, width, field(b, 5, 4), sign);
    }
    return i;
}

// Shifts by a register and the extends.
Insn data_register(std::uint16_t a, std::uint16_t b) {
    const unsigned rn = field(a, 3, 0);
    const unsigned rd = field(b, 11, 8);
    const unsigned rm = field(b, 3, 0);
    if ((b & 0xF000) != 0xF000 || sp_or_pc(rd) || sp_or_pc(rm))
        return unknown();
    Insn i;
    if (!(a & 0x80) && !(b & 0xF0)) {
        if (sp_or_pc(rn))
            return unknown();
        i = make_reg(Op::ShiftReg, rd, rn, rm, a & 0x10 ? kFlags : kNoFlags, field(a, 6, 5));
    } else if ((b & 0xC0) == 0x80 && rn == 15) {
        switch (field(a, 7, 4)) {
        case 0x0: i = make(Op::Sxth, rd, 0, rm); break;
        case 0x1: i = make(Op::Uxth, rd, 0, rm); break;
        case 0x4: i = make(Op::Sxtb, rd, 0, rm); break;
        case 0x5: i = make(Op::Uxtb, rd, 0, rm); break;
        default: return unknown();
        }
        i.amount = static_cast<std::uint8_t>(field(b, 5, 4) * 8);
    } else {
        return unknown();
    }
    return i;
}

Insn multiply_divide(std::uint16_t a, std::uint16_t b) {
    const unsigned op1 = field(a, 6, 4);
    const unsigned op2 = field(b, 7, 4);
    const unsigned rn = field(a, 3, 0);
    const unsigned ra = field(b, 15, 12);
    const unsigned rd = field(b, 11, 8);
    const unsigned rm = field(b, 3, 0);
    if (sp_or_pc(rn) || sp_or_pc(rd) || sp_or_pc(rm))
        return unknown();
    Insn i;
    if (!(a & 0x80)) {
        if (op1 || op2 > 1 || ra == 13 || (op2 && ra == 15))
            return unknown();
        const auto which = [&] {
            if (op2)
                return Op::Mls;
            return ra == 15 ? Op::Mul : Op::Mla;
        };
        i = make(which(), rd, rn, rm);
        i.ra = static_cast<std::uint8_t>(ra);
    } else {
        if ((op1 != 1 && op1 != 3) || op2 != 15 || ra != 15)
            return unknown();
        i = make(op1 == 1 ? Op::Sdiv : Op::Udiv, rd, rn, rm);
    }
    return i;
}

Insn decode32(std::uint16_t a, std::uint16_t b) {
    switch (field(a, 12, 11)) {
    case 1:
        if ((a & 0x0640) == 0x0000)
            return load_store_multiple(a, b);
        if ((a & 0x0640) == 0x0040)
            return load_store_dual(a, b);
        if ((a & 0x0600) == 0x0200)
            return data_shifted(a, b);
        return unknown();  // coprocessors
    case 2:
        if (b & 0x8000)
            return branches(a, b);
        return a & 0x200 ? data_plain(a, b) : data_modified(a, b);
    default:
        if ((a & 0x0600) == 0x0000)
            return load_store_single(a, b);
        if ((a & 0x0700) == 0x0200)
            return data_register(a, b);
        if ((a & 0x0700) == 0x0300)
            return multiply_divide(a, b);
        return unknown();
    }
}

}  // namespace

Insn decode(std::uint16_t first, std::uint16_t second) {
    if (!is_wide(first))
        return decode16(first);
    Insn i = decode32(first, second);
    i.size = 4;
    return i;
}

}  // namespace vitaemu::cm3
