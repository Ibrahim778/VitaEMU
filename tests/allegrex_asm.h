// A small Allegrex assembler for tests: one function per instruction, labels and data.
// Encodings follow src/cpu/allegrex/allegrex_insn.inc.
#pragma once

#include <bit>
#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "common/bytes.h"

namespace vitaemu::allegrexasm {

enum Reg {
    zero,
    at,
    v0,
    v1,
    a0,
    a1,
    a2,
    a3,
    t0,
    t1,
    t2,
    t3,
    t4,
    t5,
    t6,
    t7,
    s0,
    s1,
    s2,
    s3,
    s4,
    s5,
    s6,
    s7,
    t8,
    t9,
    k0,
    k1,
    gp,
    sp,
    fp,
    ra
};

class Asm {
public:
    explicit Asm(std::uint32_t base) : base_(base) {}

    std::uint32_t here() const { return base_ + static_cast<std::uint32_t>(words_.size() * 4); }
    void label(const std::string& name) { labels_[name] = here(); }
    std::uint32_t address_of(const std::string& name) const { return labels_.at(name); }
    void word(std::uint32_t w) { words_.push_back(w); }
    void org(std::uint32_t address) {  // pads with nop up to address
        if (address < here() || (address & 3))
            throw std::logic_error("org goes backwards");
        while (here() < address)
            nop();
    }

    static std::uint32_t r(unsigned op, unsigned rs, unsigned rt, unsigned rd, unsigned sa, unsigned funct) {
        return op << 26 | rs << 21 | rt << 16 | rd << 11 | sa << 6 | funct;
    }
    static std::uint32_t i(unsigned op, unsigned rs, unsigned rt, std::int64_t imm) {
        return op << 26 | rs << 21 | rt << 16 | (static_cast<std::uint32_t>(imm) & 0xFFFF);
    }
    void sp0(unsigned funct, unsigned rd, unsigned rs, unsigned rt, unsigned sa = 0) {
        word(r(0, rs, rt, rd, sa, funct));
    }

    // shifts
    void nop() { word(0); }
    void sll(int rd, int rt, int sa) { sp0(0x00, rd, 0, rt, sa); }
    void srl(int rd, int rt, int sa) { sp0(0x02, rd, 0, rt, sa); }
    void rotr(int rd, int rt, int sa) { sp0(0x02, rd, 1, rt, sa); }
    void sra(int rd, int rt, int sa) { sp0(0x03, rd, 0, rt, sa); }
    void sllv(int rd, int rt, int rs) { sp0(0x04, rd, rs, rt); }
    void srlv(int rd, int rt, int rs) { sp0(0x06, rd, rs, rt); }
    void rotrv(int rd, int rt, int rs) { sp0(0x06, rd, rs, rt, 1); }
    void srav(int rd, int rt, int rs) { sp0(0x07, rd, rs, rt); }
    // register arithmetic
    void movz(int rd, int rs, int rt) { sp0(0x0A, rd, rs, rt); }
    void movn(int rd, int rs, int rt) { sp0(0x0B, rd, rs, rt); }
    void add(int rd, int rs, int rt) { sp0(0x20, rd, rs, rt); }
    void addu(int rd, int rs, int rt) { sp0(0x21, rd, rs, rt); }
    void sub(int rd, int rs, int rt) { sp0(0x22, rd, rs, rt); }
    void subu(int rd, int rs, int rt) { sp0(0x23, rd, rs, rt); }
    void and_(int rd, int rs, int rt) { sp0(0x24, rd, rs, rt); }
    void or_(int rd, int rs, int rt) { sp0(0x25, rd, rs, rt); }
    void xor_(int rd, int rs, int rt) { sp0(0x26, rd, rs, rt); }
    void nor(int rd, int rs, int rt) { sp0(0x27, rd, rs, rt); }
    void slt(int rd, int rs, int rt) { sp0(0x2A, rd, rs, rt); }
    void sltu(int rd, int rs, int rt) { sp0(0x2B, rd, rs, rt); }
    void max(int rd, int rs, int rt) { sp0(0x2C, rd, rs, rt); }
    void min(int rd, int rs, int rt) { sp0(0x2D, rd, rs, rt); }
    void clz(int rd, int rs) { sp0(0x16, rd, rs, 0); }
    void clo(int rd, int rs) { sp0(0x17, rd, rs, 0); }
    // multiply and divide
    void mfhi(int rd) { sp0(0x10, rd, 0, 0); }
    void mthi(int rs) { sp0(0x11, 0, rs, 0); }
    void mflo(int rd) { sp0(0x12, rd, 0, 0); }
    void mtlo(int rs) { sp0(0x13, 0, rs, 0); }
    void mult(int rs, int rt) { sp0(0x18, 0, rs, rt); }
    void multu(int rs, int rt) { sp0(0x19, 0, rs, rt); }
    void div(int rs, int rt) { sp0(0x1A, 0, rs, rt); }
    void divu(int rs, int rt) { sp0(0x1B, 0, rs, rt); }
    void madd(int rs, int rt) { sp0(0x1C, 0, rs, rt); }
    void maddu(int rs, int rt) { sp0(0x1D, 0, rs, rt); }
    void msub(int rs, int rt) { sp0(0x2E, 0, rs, rt); }
    void msubu(int rs, int rt) { sp0(0x2F, 0, rs, rt); }
    // fields
    void ext(int rt, int rs, int pos, int size) { word(r(0x1F, rs, rt, size - 1, pos, 0x00)); }
    void ins(int rt, int rs, int pos, int size) { word(r(0x1F, rs, rt, pos + size - 1, pos, 0x04)); }
    void wsbh(int rd, int rt) { word(r(0x1F, 0, rt, rd, 0x02, 0x20)); }
    void wsbw(int rd, int rt) { word(r(0x1F, 0, rt, rd, 0x03, 0x20)); }
    void seb(int rd, int rt) { word(r(0x1F, 0, rt, rd, 0x10, 0x20)); }
    void bitrev(int rd, int rt) { word(r(0x1F, 0, rt, rd, 0x14, 0x20)); }
    void seh(int rd, int rt) { word(r(0x1F, 0, rt, rd, 0x18, 0x20)); }
    // immediates
    void addi(int rt, int rs, int imm) { word(i(0x08, rs, rt, imm)); }
    void addiu(int rt, int rs, int imm) { word(i(0x09, rs, rt, imm)); }
    void slti(int rt, int rs, int imm) { word(i(0x0A, rs, rt, imm)); }
    void sltiu(int rt, int rs, int imm) { word(i(0x0B, rs, rt, imm)); }
    void andi(int rt, int rs, int imm) { word(i(0x0C, rs, rt, imm)); }
    void ori(int rt, int rs, int imm) { word(i(0x0D, rs, rt, imm)); }
    void xori(int rt, int rs, int imm) { word(i(0x0E, rs, rt, imm)); }
    void lui(int rt, int imm) { word(i(0x0F, 0, rt, imm)); }
    void li(int rt, std::uint32_t value) {  // always two instructions
        lui(rt, static_cast<int>(value >> 16));
        ori(rt, rt, static_cast<int>(value & 0xFFFF));
    }
    void move(int rd, int rs) { addu(rd, rs, zero); }

    // memory
    void lb(int rt, int off, int rs) { word(i(0x20, rs, rt, off)); }
    void lh(int rt, int off, int rs) { word(i(0x21, rs, rt, off)); }
    void lwl(int rt, int off, int rs) { word(i(0x22, rs, rt, off)); }
    void lw(int rt, int off, int rs) { word(i(0x23, rs, rt, off)); }
    void lbu(int rt, int off, int rs) { word(i(0x24, rs, rt, off)); }
    void lhu(int rt, int off, int rs) { word(i(0x25, rs, rt, off)); }
    void lwr(int rt, int off, int rs) { word(i(0x26, rs, rt, off)); }
    void sb(int rt, int off, int rs) { word(i(0x28, rs, rt, off)); }
    void sh(int rt, int off, int rs) { word(i(0x29, rs, rt, off)); }
    void swl(int rt, int off, int rs) { word(i(0x2A, rs, rt, off)); }
    void sw(int rt, int off, int rs) { word(i(0x2B, rs, rt, off)); }
    void swr(int rt, int off, int rs) { word(i(0x2E, rs, rt, off)); }
    void cache(int op, int off, int rs) { word(i(0x2F, rs, op, off)); }
    void ll(int rt, int off, int rs) { word(i(0x30, rs, rt, off)); }
    void lwc1(int ft, int off, int rs) { word(i(0x31, rs, ft, off)); }
    void sc(int rt, int off, int rs) { word(i(0x38, rs, rt, off)); }
    void swc1(int ft, int off, int rs) { word(i(0x39, rs, ft, off)); }

    // control flow; targets are labels, the delay slot is the caller's next instruction
    void beq(int rs, int rt, const std::string& t) {
        fix(t);
        word(i(0x04, rs, rt, 0));
    }
    void bne(int rs, int rt, const std::string& t) {
        fix(t);
        word(i(0x05, rs, rt, 0));
    }
    void blez(int rs, const std::string& t) {
        fix(t);
        word(i(0x06, rs, 0, 0));
    }
    void bgtz(int rs, const std::string& t) {
        fix(t);
        word(i(0x07, rs, 0, 0));
    }
    void beql(int rs, int rt, const std::string& t) {
        fix(t);
        word(i(0x14, rs, rt, 0));
    }
    void bnel(int rs, int rt, const std::string& t) {
        fix(t);
        word(i(0x15, rs, rt, 0));
    }
    void blezl(int rs, const std::string& t) {
        fix(t);
        word(i(0x16, rs, 0, 0));
    }
    void bgtzl(int rs, const std::string& t) {
        fix(t);
        word(i(0x17, rs, 0, 0));
    }
    void regimm(int code, int rs, const std::string& t) {
        fix(t);
        word(i(0x01, rs, code, 0));
    }
    void bltz(int rs, const std::string& t) { regimm(0x00, rs, t); }
    void bgez(int rs, const std::string& t) { regimm(0x01, rs, t); }
    void bltzl(int rs, const std::string& t) { regimm(0x02, rs, t); }
    void bgezl(int rs, const std::string& t) { regimm(0x03, rs, t); }
    void bltzal(int rs, const std::string& t) { regimm(0x10, rs, t); }
    void bgezal(int rs, const std::string& t) { regimm(0x11, rs, t); }
    void bltzall(int rs, const std::string& t) { regimm(0x12, rs, t); }
    void bgezall(int rs, const std::string& t) { regimm(0x13, rs, t); }
    void b(const std::string& t) { beq(zero, zero, t); }
    void j(const std::string& t) {
        jump(t);
        word(0x02u << 26);
    }
    void jal(const std::string& t) {
        jump(t);
        word(0x03u << 26);
    }
    void jr(int rs) { sp0(0x08, 0, rs, 0); }
    void jalr(int rd, int rs) { sp0(0x09, rd, rs, 0); }
    void la(int rt, const std::string& t) {  // two instructions
        absolute_.push_back({words_.size(), t});
        li(rt, 0);
    }

    // system
    void syscall(int code) { word(static_cast<std::uint32_t>(code) << 6 | 0x0C); }
    void brk(int code) { word(static_cast<std::uint32_t>(code) << 6 | 0x0D); }
    void sync() { word(0x0F); }
    void teq(int rs, int rt) { sp0(0x34, 0, rs, rt); }
    void tne(int rs, int rt) { sp0(0x36, 0, rs, rt); }
    void halt() { word(0x70000000); }
    void mfic(int rt) { word(0x70000024u | rt << 16); }
    void mtic(int rt) { word(0x70000026u | rt << 16); }
    void mfc0(int rt, int rd) { word(r(0x10, 0, rt, rd, 0, 0)); }
    void cfc0(int rt, int rd) { word(r(0x10, 2, rt, rd, 0, 0)); }
    void mtc0(int rt, int rd) { word(r(0x10, 4, rt, rd, 0, 0)); }
    void ctc0(int rt, int rd) { word(r(0x10, 6, rt, rd, 0, 0)); }
    void eret() { word(0x42000018); }

    // FPU
    void mfc1(int rt, int fs) { word(r(0x11, 0, rt, fs, 0, 0)); }
    void cfc1(int rt, int fs) { word(r(0x11, 2, rt, fs, 0, 0)); }
    void mtc1(int rt, int fs) { word(r(0x11, 4, rt, fs, 0, 0)); }
    void ctc1(int rt, int fs) { word(r(0x11, 6, rt, fs, 0, 0)); }
    void bc1f(const std::string& t) {
        fix(t);
        word(0x45000000);
    }
    void bc1t(const std::string& t) {
        fix(t);
        word(0x45010000);
    }
    void bc1fl(const std::string& t) {
        fix(t);
        word(0x45020000);
    }
    void bc1tl(const std::string& t) {
        fix(t);
        word(0x45030000);
    }
    void fpu_s(int funct, int fd, int fs, int ft) { word(r(0x11, 0x10, ft, fs, fd, funct)); }
    void add_s(int fd, int fs, int ft) { fpu_s(0x00, fd, fs, ft); }
    void sub_s(int fd, int fs, int ft) { fpu_s(0x01, fd, fs, ft); }
    void mul_s(int fd, int fs, int ft) { fpu_s(0x02, fd, fs, ft); }
    void div_s(int fd, int fs, int ft) { fpu_s(0x03, fd, fs, ft); }
    void sqrt_s(int fd, int fs) { fpu_s(0x04, fd, fs, 0); }
    void abs_s(int fd, int fs) { fpu_s(0x05, fd, fs, 0); }
    void mov_s(int fd, int fs) { fpu_s(0x06, fd, fs, 0); }
    void neg_s(int fd, int fs) { fpu_s(0x07, fd, fs, 0); }
    void round_w_s(int fd, int fs) { fpu_s(0x0C, fd, fs, 0); }
    void trunc_w_s(int fd, int fs) { fpu_s(0x0D, fd, fs, 0); }
    void ceil_w_s(int fd, int fs) { fpu_s(0x0E, fd, fs, 0); }
    void floor_w_s(int fd, int fs) { fpu_s(0x0F, fd, fs, 0); }
    void cvt_w_s(int fd, int fs) { fpu_s(0x24, fd, fs, 0); }
    void cvt_s_w(int fd, int fs) { word(r(0x11, 0x14, 0, fs, fd, 0x20)); }
    void c_s(int cond, int fs, int ft) { fpu_s(0x30 | cond, 0, fs, ft); }

    // VFPU. A register is named by a number: bits 0-1 the column, 2-4 the matrix, 5-6 the row
    // (of a single); in a vector's or matrix's name bit 5 turns rows and columns.
    static int S(int m, int c, int r) { return r << 5 | m << 2 | c; }
    static int C(int m, int c) { return m << 2 | c; }       // column c, from row 0
    static int R(int m, int r) { return 32 | m << 2 | r; }  // row r, from column 0
    static int M(int m) { return m << 2; }
    static int E(int m) { return 32 | m << 2; }  // the same matrix, transposed
    static std::uint32_t sized(unsigned size) { return ((size - 1) & 1) << 7 | ((size - 1) >> 1 & 1) << 15; }
    // Three operands, two, one. `top` is the instruction's fixed part.
    void v3(std::uint32_t top, unsigned size, int vd, int vs, int vt) {
        word(top | sized(size) | vt << 16 | vs << 8 | vd);
    }
    void v2(std::uint32_t top, unsigned size, int vd, int vs) { word(top | sized(size) | vs << 8 | vd); }
    void v1(std::uint32_t top, unsigned size, int vd) { word(top | sized(size) | vd); }
    void mfv(int rt, int reg) { word(0x48600000u | rt << 16 | reg); }  // reg 128 and up: control
    void mtv(int rt, int reg) { word(0x48E00000u | rt << 16 | reg); }
    void bvf(int bit, const std::string& t) {
        fix(t);
        word(0x49000000u | bit << 18);
    }
    void bvt(int bit, const std::string& t) {
        fix(t);
        word(0x49010000u | bit << 18);
    }
    void bvfl(int bit, const std::string& t) {
        fix(t);
        word(0x49020000u | bit << 18);
    }
    void bvtl(int bit, const std::string& t) {
        fix(t);
        word(0x49030000u | bit << 18);
    }
    void lv_s(int vt, int off, int rs) { word(i(0x32, rs, vt & 31, (off & ~3) | vt >> 5)); }
    void sv_s(int vt, int off, int rs) { word(i(0x3A, rs, vt & 31, (off & ~3) | vt >> 5)); }
    void lv_q(int vt, int off, int rs) { word(i(0x36, rs, vt & 31, (off & ~3) | vt >> 5)); }
    void sv_q(int vt, int off, int rs) { word(i(0x3E, rs, vt & 31, (off & ~3) | vt >> 5)); }
    void lvl_q(int vt, int off, int rs) { word(i(0x35, rs, vt & 31, (off & ~3) | vt >> 5)); }
    void lvr_q(int vt, int off, int rs) { word(i(0x35, rs, vt & 31, (off & ~3) | 2 | vt >> 5)); }
    void svl_q(int vt, int off, int rs) { word(i(0x3D, rs, vt & 31, (off & ~3) | vt >> 5)); }
    void svr_q(int vt, int off, int rs) { word(i(0x3D, rs, vt & 31, (off & ~3) | 2 | vt >> 5)); }
    void vpfxs(std::uint32_t p) { word(0xDC000000 | p); }
    void vpfxt(std::uint32_t p) { word(0xDD000000 | p); }
    void vpfxd(std::uint32_t p) { word(0xDE000000 | p); }
    void viim(int vd, int imm) { word(0xDF000000u | vd << 16 | (imm & 0xFFFF)); }
    void vfim(int vd, int half) { word(0xDF800000u | vd << 16 | (half & 0xFFFF)); }

    // Resolves the labels and returns the bytes.
    Bytes bytes() const {
        std::vector<std::uint32_t> out = words_;
        for (const Fix& f : fixes_) {
            const std::int64_t d =
                (std::int64_t{target(f.target)} - (std::int64_t{base_} + std::int64_t(f.index) * 4 + 4)) / 4;
            if (d < -32768 || d > 32767)
                throw std::logic_error("branch to " + f.target + " is out of range");
            out[f.index] |= static_cast<std::uint32_t>(d) & 0xFFFF;
        }
        for (const Fix& f : jumps_)
            out[f.index] |= (target(f.target) >> 2) & 0x03FFFFFF;
        for (const Fix& f : absolute_) {
            out[f.index] |= target(f.target) >> 16;
            out[f.index + 1] |= target(f.target) & 0xFFFF;
        }
        Bytes bytes;
        for (std::uint32_t w : out) {
            for (int b = 0; b < 4; b++)
                bytes.push_back(static_cast<std::uint8_t>(w >> (8 * b)));
        }
        return bytes;
    }

private:
    struct Fix {
        std::size_t index;
        std::string target;
    };
    std::uint32_t target(const std::string& name) const {
        const auto it = labels_.find(name);
        if (it == labels_.end())
            throw std::logic_error("undefined label " + name);
        return it->second;
    }
    void fix(const std::string& t) { fixes_.push_back({words_.size(), t}); }
    void jump(const std::string& t) { jumps_.push_back({words_.size(), t}); }

    std::uint32_t base_;
    std::vector<std::uint32_t> words_;
    std::map<std::string, std::uint32_t> labels_;
    std::vector<Fix> fixes_, jumps_, absolute_;
};

}  // namespace vitaemu::allegrexasm
