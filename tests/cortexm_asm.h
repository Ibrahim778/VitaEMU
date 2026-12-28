// A small assembler of our own for the Thumb instructions of the tests (ARMv7-M manual, chapter A7).
#pragma once

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <vector>

namespace vitaemu::cm3asm {

enum Cond : unsigned { EQ, NE, CS, CC, MI, PL, VS, VC, HI, LS, GE, LT, GT, LE, AL };
// The operation field of the 16-bit register forms (010000 oooo).
enum Alu : unsigned {
    kAND,
    kEOR,
    kLSLr,
    kLSRr,
    kASRr,
    kADC,
    kSBC,
    kRORr,
    kTST,
    kRSB,
    kCMP,
    kCMN,
    kORR,
    kMUL,
    kBIC,
    kMVN
};
// And that of the 32-bit data-processing forms.
enum Dp : unsigned { AND = 0, BIC = 1, ORR = 2, ORN = 3, EOR = 4, ADD = 8, ADC = 10, SBC = 11, SUB = 13, RSB = 14 };
enum Shift : unsigned { LSL, LSR, ASR, ROR };
// The 16-bit register offsets (0101 ooo).
enum RegKind : unsigned { kSTR, kSTRH, kSTRB, kLDRSB, kLDR, kLDRH, kLDRB, kLDRSH };
enum Size : unsigned { kByte, kHalf, kWord };

struct Asm {
    std::uint32_t base;
    std::vector<std::uint16_t> code;

    explicit Asm(std::uint32_t at) : base(at) {}
    std::uint32_t here() const { return base + 2 * static_cast<std::uint32_t>(code.size()); }
    std::vector<std::uint8_t> bytes() const {
        std::vector<std::uint8_t> out;
        for (std::uint16_t c : code) {
            out.push_back(static_cast<std::uint8_t>(c));
            out.push_back(static_cast<std::uint8_t>(c >> 8));
        }
        return out;
    }

    void h(unsigned v) { code.push_back(static_cast<std::uint16_t>(v)); }
    void w(unsigned first, unsigned second) {
        h(first);
        h(second);
    }
    void word(std::uint32_t v) { w(v & 0xFFFF, v >> 16); }

    // 16 bits
    void shift_imm(Shift t, unsigned d, unsigned m, unsigned imm5) { h(t << 11 | (imm5 & 31) << 6 | m << 3 | d); }
    void adds(unsigned d, unsigned n, unsigned m) { h(0x1800 | m << 6 | n << 3 | d); }
    void subs(unsigned d, unsigned n, unsigned m) { h(0x1A00 | m << 6 | n << 3 | d); }
    void adds3(unsigned d, unsigned n, unsigned imm) { h(0x1C00 | imm << 6 | n << 3 | d); }
    void subs3(unsigned d, unsigned n, unsigned imm) { h(0x1E00 | imm << 6 | n << 3 | d); }
    void movs(unsigned d, unsigned imm) { h(0x2000 | d << 8 | imm); }
    void cmp(unsigned n, unsigned imm) { h(0x2800 | n << 8 | imm); }
    void adds8(unsigned d, unsigned imm) { h(0x3000 | d << 8 | imm); }
    void subs8(unsigned d, unsigned imm) { h(0x3800 | d << 8 | imm); }
    void alu(Alu op, unsigned dn, unsigned m) { h(0x4000 | op << 6 | m << 3 | dn); }
    void add(unsigned dn, unsigned m) { h(0x4400 | (dn & 8) << 4 | m << 3 | (dn & 7)); }
    void cmp_high(unsigned n, unsigned m) { h(0x4500 | (n & 8) << 4 | m << 3 | (n & 7)); }
    void mov(unsigned d, unsigned m) { h(0x4600 | (d & 8) << 4 | m << 3 | (d & 7)); }
    void bx(unsigned m) { h(0x4700 | m << 3); }
    void blx(unsigned m) { h(0x4780 | m << 3); }
    void ldr_lit(unsigned t, unsigned offset) { h(0x4800 | t << 8 | offset / 4); }
    void reg_offset(RegKind k, unsigned t, unsigned n, unsigned m) { h(0x5000 | k << 9 | m << 6 | n << 3 | t); }
    void str(unsigned t, unsigned n, unsigned offset = 0) { h(0x6000 | offset / 4 << 6 | n << 3 | t); }
    void ldr(unsigned t, unsigned n, unsigned offset = 0) { h(0x6800 | offset / 4 << 6 | n << 3 | t); }
    void strb(unsigned t, unsigned n, unsigned offset = 0) { h(0x7000 | offset << 6 | n << 3 | t); }
    void ldrb(unsigned t, unsigned n, unsigned offset = 0) { h(0x7800 | offset << 6 | n << 3 | t); }
    void strh(unsigned t, unsigned n, unsigned offset = 0) { h(0x8000 | offset / 2 << 6 | n << 3 | t); }
    void ldrh(unsigned t, unsigned n, unsigned offset = 0) { h(0x8800 | offset / 2 << 6 | n << 3 | t); }
    void str_sp(unsigned t, unsigned offset) { h(0x9000 | t << 8 | offset / 4); }
    void ldr_sp(unsigned t, unsigned offset) { h(0x9800 | t << 8 | offset / 4); }
    void adr(unsigned d, unsigned offset) { h(0xA000 | d << 8 | offset / 4); }
    void add_from_sp(unsigned d, unsigned offset) { h(0xA800 | d << 8 | offset / 4); }
    void add_sp(unsigned offset) { h(0xB000 | offset / 4); }
    void sub_sp(unsigned offset) { h(0xB080 | offset / 4); }
    void cbz(unsigned n, std::uint32_t target, bool non_zero = false) {
        const unsigned offset = target - (here() + 4);
        h(0xB100 | (non_zero ? 0x800 : 0) | (offset >> 6 & 1) << 9 | (offset >> 1 & 31) << 3 | n);
    }
    void sxth(unsigned d, unsigned m) { h(0xB200 | m << 3 | d); }
    void sxtb(unsigned d, unsigned m) { h(0xB240 | m << 3 | d); }
    void uxth(unsigned d, unsigned m) { h(0xB280 | m << 3 | d); }
    void uxtb(unsigned d, unsigned m) { h(0xB2C0 | m << 3 | d); }
    void push(unsigned low, bool lr = false) { h(0xB400 | (lr ? 0x100 : 0) | low); }
    void pop(unsigned low, bool pc = false) { h(0xBC00 | (pc ? 0x100 : 0) | low); }
    void cpsie() { h(0xB662); }
    void cpsid() { h(0xB672); }
    void bkpt(unsigned imm = 0) { h(0xBE00 | imm); }
    // `pattern` is the letters after "IT": "", "T", "E", "TE", ...
    void it(Cond first, const char* pattern = "") {
        unsigned mask = 0;
        unsigned n = 0;
        for (; pattern[n]; n++)
            mask |= ((first & 1) ^ (pattern[n] == 'E' ? 1u : 0u)) << (3 - n);
        mask |= 1u << (3 - n);
        h(0xBF00 | first << 4 | mask);
    }
    void nop() { h(0xBF00); }
    void wfe() { h(0xBF20); }
    void wfi() { h(0xBF30); }
    void stm(unsigned n, unsigned list) { h(0xC000 | n << 8 | list); }
    void ldm(unsigned n, unsigned list) { h(0xC800 | n << 8 | list); }
    void b_cond(Cond c, std::uint32_t target) { h(0xD000 | c << 8 | ((target - (here() + 4)) >> 1 & 0xFF)); }
    void b(std::uint32_t target) { h(0xE000 | ((target - (here() + 4)) >> 1 & 0x7FF)); }
    void forever() { b(here()); }

    // 32 bits
    // imm12 is the encoded form: i:imm3:imm8.
    void dp_imm(Dp op, bool s, unsigned d, unsigned n, unsigned imm12) {
        w(0xF000 | (imm12 >> 11 & 1) << 10 | op << 5 | (s ? 16 : 0) | n,
          (imm12 >> 8 & 7) << 12 | d << 8 | (imm12 & 0xFF));
    }
    void dp_reg(Dp op, bool s, unsigned d, unsigned n, unsigned m, Shift type = LSL, unsigned amount = 0) {
        w(0xEA00 | op << 5 | (s ? 16 : 0) | n, (amount >> 2 & 7) << 12 | d << 8 | (amount & 3) << 6 | type << 4 | m);
    }
    void plain(unsigned op, unsigned d, unsigned n, unsigned imm12) {
        w(0xF200 | (imm12 >> 11 & 1) << 10 | op << 4 | n, (imm12 >> 8 & 7) << 12 | d << 8 | (imm12 & 0xFF));
    }
    void addw(unsigned d, unsigned n, unsigned imm) { plain(0x00, d, n, imm); }
    void subw(unsigned d, unsigned n, unsigned imm) { plain(0x0A, d, n, imm); }
    void movw(unsigned d, unsigned imm16) { plain(0x04, d, imm16 >> 12, imm16 & 0xFFF); }
    void movt(unsigned d, unsigned imm16) { plain(0x0C, d, imm16 >> 12, imm16 & 0xFFF); }
    void load32(unsigned d, std::uint32_t value) {
        movw(d, value & 0xFFFF);
        movt(d, value >> 16);
    }
    void bfi(unsigned d, unsigned n, unsigned lsb, unsigned width) {
        w(0xF360 | n, (lsb >> 2) << 12 | d << 8 | (lsb & 3) << 6 | (lsb + width - 1));
    }
    void bfc(unsigned d, unsigned lsb, unsigned width) { bfi(d, 15, lsb, width); }
    void shift_reg(Shift t, bool s, unsigned d, unsigned n, unsigned m) {
        w(0xFA00 | t << 5 | (s ? 16 : 0) | n, 0xF000 | d << 8 | m);
    }
    // op: 0 SXTH, 1 UXTH, 4 SXTB, 5 UXTB; rotate in bytes
    void extend(unsigned op, unsigned d, unsigned m, unsigned rotate) {
        w(0xFA0F | op << 4, 0xF080 | d << 8 | rotate << 4 | m);
    }
    void mla(unsigned d, unsigned n, unsigned m, unsigned a) { w(0xFB00 | n, a << 12 | d << 8 | m); }
    void mul(unsigned d, unsigned n, unsigned m) { mla(d, n, m, 15); }
    void mls(unsigned d, unsigned n, unsigned m, unsigned a) { w(0xFB00 | n, a << 12 | d << 8 | 0x10 | m); }
    void sdiv(unsigned d, unsigned n, unsigned m) { w(0xFB90 | n, 0xF0F0 | d << 8 | m); }
    void udiv(unsigned d, unsigned n, unsigned m) { w(0xFBB0 | n, 0xF0F0 | d << 8 | m); }
    static unsigned single(bool load, Size size, bool sign) {
        return 0xF800 | (sign ? 0x100 : 0) | size << 5 | (load ? 16 : 0);
    }
    void ls_imm12(bool load, Size size, bool sign, unsigned t, unsigned n, unsigned offset) {
        w(single(load, size, sign) | 0x80 | n, t << 12 | offset);
    }
    void ls_imm8(bool load, Size size, bool sign, unsigned t, unsigned n, int offset, bool index, bool wback) {
        const unsigned add = offset >= 0;
        const auto imm = static_cast<unsigned>(offset >= 0 ? offset : -offset);
        w(single(load, size, sign) | n, t << 12 | 0x800 | (index ? 0x400 : 0) | add << 9 | (wback ? 0x100 : 0) | imm);
    }
    void ls_reg(bool load, Size size, bool sign, unsigned t, unsigned n, unsigned m, unsigned shift) {
        w(single(load, size, sign) | n, t << 12 | shift << 4 | m);
    }
    void ls_lit(Size size, bool sign, unsigned t, int offset) {
        const auto imm = static_cast<unsigned>(offset >= 0 ? offset : -offset);
        w(single(true, size, sign) | (offset >= 0 ? 0x80 : 0) | 15, t << 12 | imm);
    }
    void dual(bool load, unsigned t, unsigned t2, unsigned n, int offset, bool index, bool wback) {
        const unsigned add = offset >= 0;
        const auto imm = static_cast<unsigned>(offset >= 0 ? offset : -offset);
        w(0xE840 | (index ? 0x100 : 0) | add << 7 | (wback ? 0x20 : 0) | (load ? 16 : 0) | n,
          t << 12 | t2 << 8 | imm / 4);
    }
    void multiple(bool load, bool decrement_before, unsigned n, bool wback, unsigned list) {
        w((decrement_before ? 0xE900 : 0xE880) | (wback ? 0x20 : 0) | (load ? 16 : 0) | n, list);
    }
    void branch_long(unsigned kind, std::uint32_t target) {  // 0x9000: B.W, 0xD000: BL
        const std::uint32_t offset = target - (here() + 4);
        const unsigned s = offset >> 24 & 1;
        const unsigned j1 = ~((offset >> 23) ^ s) & 1;
        const unsigned j2 = ~((offset >> 22) ^ s) & 1;
        w(0xF000 | s << 10 | (offset >> 12 & 0x3FF), kind | j1 << 13 | j2 << 11 | (offset >> 1 & 0x7FF));
    }
    void b_w(std::uint32_t target) { branch_long(0x9000, target); }
    void bl(std::uint32_t target) { branch_long(0xD000, target); }
    void b_cond_w(Cond c, std::uint32_t target) {
        const std::uint32_t offset = target - (here() + 4);
        w(0xF000 | (offset >> 20 & 1) << 10 | c << 6 | (offset >> 12 & 0x3F),
          0x8000 | (offset >> 18 & 1) << 13 | (offset >> 19 & 1) << 11 | (offset >> 1 & 0x7FF));
    }
    void nop_w() { w(0xF3AF, 0x8000); }
    void wfe_w() { w(0xF3AF, 0x8002); }
    void wfi_w() { w(0xF3AF, 0x8003); }
};

}  // namespace vitaemu::cm3asm
