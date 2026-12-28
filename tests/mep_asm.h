// A very small MeP assembler for tests: one function per instruction form, labels
// with fix-ups. Encodings follow the table in src/cpu/mep/mep_insn.inc; halfwords are
// stored little-endian.
#pragma once

#include <cstdint>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#include "common/bytes.h"

namespace vitaemu::mepasm {

enum Reg { r0, r1, r2, r3, r4, r5, r6, r7, r8, r9, r10, r11, r12, tp, gp, sp };
enum Csr {
    c_pc = 0,
    c_lp = 1,
    c_sar = 2,
    c_rpb = 4,
    c_rpe = 5,
    c_rpc = 6,
    c_hi = 7,
    c_lo = 8,
    c_psw = 16,
    c_id = 17,
    c_tmp = 18,
    c_epc = 19,
    c_exc = 20,
    c_cfg = 21,
    c_npc = 23,
    c_opt = 26,
    c_rcfg = 27,
    c_ccfg = 28
};

class Asm {
public:
    explicit Asm(std::uint32_t base) : base_(base) {}

    std::uint32_t here() const { return base_ + static_cast<std::uint32_t>(words_.size() * 2); }
    void label(const std::string& name) { labels_[name] = here(); }
    std::uint32_t address_of(const std::string& name) const { return labels_.at(name); }
    void w(std::uint32_t word) { words_.push_back(static_cast<std::uint16_t>(word)); }
    void w2(std::uint32_t a, std::uint32_t b) {
        w(a);
        w(b);
    }
    void org(std::uint32_t address) {  // pads with nop up to address
        if (address < here() || (address & 1))
            throw std::logic_error("org goes backwards");
        while (here() < address)
            nop();
    }

    // moves and arithmetic
    void nop() { w(0x0000); }
    void mov(int n, int m) { w(0x0000 | n << 8 | m << 4); }
    void movi8(int n, int imm) { w(0x5000 | n << 8 | (imm & 0xFF)); }
    void movi16(int n, int imm) { w2(0xC001 | n << 8, imm & 0xFFFF); }
    void movu16(int n, std::uint32_t imm) { w2(0xC011 | n << 8, imm & 0xFFFF); }
    void movh(int n, std::uint32_t imm) { w2(0xC021 | n << 8, imm & 0xFFFF); }
    void movu24(int n, std::uint32_t imm) { w2(0xD000 | n << 8 | (imm & 0xFF), (imm >> 8) & 0xFFFF); }
    // any 32-bit constant, in two instructions (8 bytes)
    void li(int n, std::uint32_t value) {
        movh(n, value >> 16);
        or3(n, n, value & 0xFFFF);
    }
    void addi(int n, int imm6) { w(0x6000 | n << 8 | (imm6 & 0x3F) << 2); }
    void add3(int l, int n, int m) { w(0x9000 | n << 8 | m << 4 | l); }
    void add3sp(int n, int imm7) { w(0x4000 | n << 8 | (imm7 & 0x7C)); }
    void add3i(int n, int m, int imm16) { w2(0xC000 | n << 8 | m << 4, imm16 & 0xFFFF); }
    void sub(int n, int m) { w(0x0004 | n << 8 | m << 4); }
    void neg(int n, int m) { w(0x0001 | n << 8 | m << 4); }
    void and_(int n, int m) { w(0x1001 | n << 8 | m << 4); }
    void or_(int n, int m) { w(0x1000 | n << 8 | m << 4); }
    void xor_(int n, int m) { w(0x1002 | n << 8 | m << 4); }
    void nor(int n, int m) { w(0x1003 | n << 8 | m << 4); }
    void and3(int n, int m, std::uint32_t imm) { w2(0xC005 | n << 8 | m << 4, imm & 0xFFFF); }
    void or3(int n, int m, std::uint32_t imm) { w2(0xC004 | n << 8 | m << 4, imm & 0xFFFF); }
    void xor3(int n, int m, std::uint32_t imm) { w2(0xC006 | n << 8 | m << 4, imm & 0xFFFF); }
    void slt3(int n, int m) { w(0x0002 | n << 8 | m << 4); }
    void sltu3(int n, int m) { w(0x0003 | n << 8 | m << 4); }
    void slt3i5(int n, int imm) { w(0x6001 | n << 8 | (imm & 31) << 3); }
    void sltu3i5(int n, int imm) { w(0x6005 | n << 8 | (imm & 31) << 3); }
    void slt3i16(int n, int m, int imm) { w2(0xC002 | n << 8 | m << 4, imm & 0xFFFF); }
    void sltu3i16(int n, int m, int imm) { w2(0xC003 | n << 8 | m << 4, imm & 0xFFFF); }
    void sra(int n, int m) { w(0x200D | n << 8 | m << 4); }
    void srl(int n, int m) { w(0x200C | n << 8 | m << 4); }
    void sll(int n, int m) { w(0x200E | n << 8 | m << 4); }
    void srai(int n, int imm) { w(0x6003 | n << 8 | (imm & 31) << 3); }
    void srli(int n, int imm) { w(0x6002 | n << 8 | (imm & 31) << 3); }
    void slli(int n, int imm) { w(0x6006 | n << 8 | (imm & 31) << 3); }
    void sll3(int n, int imm) { w(0x6007 | n << 8 | (imm & 31) << 3); }
    void extb(int n) { w(0x100D | n << 8); }
    void exth(int n) { w(0x102D | n << 8); }
    void extub(int n) { w(0x108D | n << 8); }
    void extuh(int n) { w(0x10AD | n << 8); }
    void advck3(int n, int m) { w(0x0007 | n << 8 | m << 4); }
    void sbvck3(int n, int m) { w(0x0005 | n << 8 | m << 4); }
    void sl1ad3(int n, int m) { w(0x2006 | n << 8 | m << 4); }
    void sl2ad3(int n, int m) { w(0x2007 | n << 8 | m << 4); }
    void fsft(int n, int m) { w(0x200F | n << 8 | m << 4); }
    void ssarb(int disp2, int m) { w(0x100C | (disp2 & 3) << 8 | m << 4); }

    // memory
    void sb(int n, int m) { w(0x0008 | n << 8 | m << 4); }
    void sh(int n, int m) { w(0x0009 | n << 8 | m << 4); }
    void sw(int n, int m) { w(0x000A | n << 8 | m << 4); }
    void lbu(int n, int m) { w(0x000B | n << 8 | m << 4); }
    void lb(int n, int m) { w(0x000C | n << 8 | m << 4); }
    void lh(int n, int m) { w(0x000D | n << 8 | m << 4); }
    void lw(int n, int m) { w(0x000E | n << 8 | m << 4); }
    void lhu(int n, int m) { w(0x000F | n << 8 | m << 4); }
    void sb16(int n, int d, int m) { w2(0xC008 | n << 8 | m << 4, d & 0xFFFF); }
    void sh16(int n, int d, int m) { w2(0xC009 | n << 8 | m << 4, d & 0xFFFF); }
    void sw16(int n, int d, int m) { w2(0xC00A | n << 8 | m << 4, d & 0xFFFF); }
    void lbu16(int n, int d, int m) { w2(0xC00B | n << 8 | m << 4, d & 0xFFFF); }
    void lb16(int n, int d, int m) { w2(0xC00C | n << 8 | m << 4, d & 0xFFFF); }
    void lh16(int n, int d, int m) { w2(0xC00D | n << 8 | m << 4, d & 0xFFFF); }
    void lw16(int n, int d, int m) { w2(0xC00E | n << 8 | m << 4, d & 0xFFFF); }
    void lhu16(int n, int d, int m) { w2(0xC00F | n << 8 | m << 4, d & 0xFFFF); }
    void sw_sp(int n, int d) { w(0x4002 | n << 8 | (d & 0x7C)); }
    void lw_sp(int n, int d) { w(0x4003 | n << 8 | (d & 0x7C)); }
    void sw_tp(int n, int d) { w(0x4082 | n << 8 | (d & 0x7C)); }  // n: 0 to 7
    void lw_tp(int n, int d) { w(0x4083 | n << 8 | (d & 0x7C)); }
    void sb_tp(int n, int d) { w(0x8000 | n << 8 | (d & 0x7F)); }
    void sh_tp(int n, int d) { w(0x8080 | n << 8 | (d & 0x7E)); }
    void lb_tp(int n, int d) { w(0x8800 | n << 8 | (d & 0x7F)); }
    void lh_tp(int n, int d) { w(0x8880 | n << 8 | (d & 0x7E)); }
    void lhu_tp(int n, int d) { w(0x8881 | n << 8 | (d & 0x7E)); }
    void lbu_tp(int n, int d) { w(0x4880 | n << 8 | (d & 0x7F)); }
    void sw_abs(int n, std::uint32_t a) { w2(0xE002 | n << 8 | (a & 0xFC), (a >> 8) & 0xFFFF); }
    void lw_abs(int n, std::uint32_t a) { w2(0xE003 | n << 8 | (a & 0xFC), (a >> 8) & 0xFFFF); }

    // control flow; targets are labels
    void bra(const std::string& t) {
        fix(t, 12);
        w(0xB000);
    }
    void bsr12(const std::string& t) {
        fix(t, 12);
        w(0xB001);
    }
    void beqz(int n, const std::string& t) {
        fix(t, 8);
        w(0xA000 | n << 8);
    }
    void bnez(int n, const std::string& t) {
        fix(t, 8);
        w(0xA001 | n << 8);
    }
    void beqi(int n, int i, const std::string& t) {
        fix(t, 17);
        w2(0xE000 | n << 8 | (i & 15) << 4, 0);
    }
    void bnei(int n, int i, const std::string& t) {
        fix(t, 17);
        w2(0xE004 | n << 8 | (i & 15) << 4, 0);
    }
    void bgei(int n, int i, const std::string& t) {
        fix(t, 17);
        w2(0xE008 | n << 8 | (i & 15) << 4, 0);
    }
    void blti(int n, int i, const std::string& t) {
        fix(t, 17);
        w2(0xE00C | n << 8 | (i & 15) << 4, 0);
    }
    void beq(int n, int m, const std::string& t) {
        fix(t, 17);
        w2(0xE001 | n << 8 | m << 4, 0);
    }
    void bne(int n, int m, const std::string& t) {
        fix(t, 17);
        w2(0xE005 | n << 8 | m << 4, 0);
    }
    void bsr24(const std::string& t) {
        fix(t, 24);
        w2(0xD809, 0);
    }
    void jmp24(std::uint32_t target) { w2(0xD808 | ((target >> 1) & 0x7F) << 4, (target >> 8) & 0xFFFF); }
    void jmp(int m) { w(0x100E | m << 4); }
    void jsr(int m) { w(0x100F | m << 4); }
    void ret() { w(0x7002); }
    void reti() { w(0x7012); }
    void repeat(int n, const std::string& t) {
        fix(t, 17);
        w2(0xE009 | n << 8, 0);
    }
    void erepeat(const std::string& t) {
        fix(t, 17);
        w2(0xE019, 0);
    }

    // system
    void stc(int n, int csr) { w(0x7008 | n << 8 | (csr & 15) << 4 | (csr >> 4)); }
    void ldc(int n, int csr) { w(0x700A | n << 8 | (csr & 15) << 4 | (csr >> 4)); }
    void stcb(int n, int reg) { w2(0xF004 | n << 8, reg & 0xFFFF); }
    void ldcb(int n, int reg) { w2(0xF014 | n << 8, reg & 0xFFFF); }
    void stcb_r(int n, int m) { w(0x700C | n << 8 | m << 4); }
    void ldcb_r(int n, int m) { w(0x700D | n << 8 | m << 4); }
    void di() { w(0x7000); }
    void ei() { w(0x7010); }
    void sleep() { w(0x7062); }
    void halt() { w(0x7022); }
    void brk() { w(0x7032); }
    void swi(int i) { w(0x7006 | (i & 3) << 4); }
    void syncm() { w(0x7011); }

    // optional groups
    void mul(int n, int m) { w(0x1004 | n << 8 | m << 4); }
    void mulu(int n, int m) { w(0x1005 | n << 8 | m << 4); }
    void mulr(int n, int m) { w(0x1006 | n << 8 | m << 4); }
    void mulru(int n, int m) { w(0x1007 | n << 8 | m << 4); }
    void div(int n, int m) { w(0x1008 | n << 8 | m << 4); }
    void divu(int n, int m) { w(0x1009 | n << 8 | m << 4); }
    void bsetm(int m, int bit) { w(0x2000 | (bit & 7) << 8 | m << 4); }
    void bclrm(int m, int bit) { w(0x2001 | (bit & 7) << 8 | m << 4); }
    void bnotm(int m, int bit) { w(0x2002 | (bit & 7) << 8 | m << 4); }
    void btstm(int m, int bit) { w(0x2003 | (bit & 7) << 8 | m << 4); }
    void tas(int n, int m) { w(0x2004 | n << 8 | m << 4); }
    void ext(int n, int m, std::uint32_t second) { w2(0xF001 | n << 8 | m << 4, second); }
    void ldz(int n, int m) { ext(n, m, 0x0000); }
    void ave(int n, int m) { ext(n, m, 0x0002); }
    void abs(int n, int m) { ext(n, m, 0x0003); }
    void min(int n, int m) { ext(n, m, 0x0004); }
    void max(int n, int m) { ext(n, m, 0x0005); }
    void minu(int n, int m) { ext(n, m, 0x0006); }
    void maxu(int n, int m) { ext(n, m, 0x0007); }
    void sadd(int n, int m) { ext(n, m, 0x0008); }
    void saddu(int n, int m) { ext(n, m, 0x0009); }
    void ssub(int n, int m) { ext(n, m, 0x000A); }
    void ssubu(int n, int m) { ext(n, m, 0x000B); }
    void clip(int n, int bits) { ext(n, 0, 0x1000 | (bits & 31) << 3); }
    void clipu(int n, int bits) { ext(n, 0, 0x1001 | (bits & 31) << 3); }
    void madd(int n, int m) { ext(n, m, 0x3004); }
    void maddu(int n, int m) { ext(n, m, 0x3005); }
    void maddr(int n, int m) { ext(n, m, 0x3006); }
    void maddru(int n, int m) { ext(n, m, 0x3007); }
    void casb3(int l, int n, int m) { ext(n, m, 0x2000 | l << 8); }
    void cash3(int l, int n, int m) { ext(n, m, 0x2001 | l << 8); }
    void casw3(int l, int n, int m) { ext(n, m, 0x2002 | l << 8); }

    // Resolves the labels and returns the bytes.
    Bytes bytes() const {
        std::vector<std::uint16_t> out = words_;
        for (const Fix& f : fixes_) {
            const auto it = labels_.find(f.target);
            if (it == labels_.end())
                throw std::logic_error("undefined label " + f.target);
            const std::int64_t d = std::int64_t{it->second} - (std::int64_t{base_} + std::int64_t(f.index) * 2);
            const std::int64_t limit = std::int64_t{1} << (f.bits - 1);
            if (d < -limit || d >= limit || (d & 1))
                throw std::logic_error("branch to " + f.target + " is out of range");
            const auto u = static_cast<std::uint32_t>(d);
            switch (f.bits) {
            case 8: out[f.index] |= u & 0xFE; break;
            case 12: out[f.index] |= u & 0xFFE; break;
            case 17: out[f.index + 1] = static_cast<std::uint16_t>(u >> 1); break;
            case 24:
                out[f.index] |= ((u >> 1) & 0x7F) << 4;
                out[f.index + 1] = static_cast<std::uint16_t>(u >> 8);
                break;
            default: break;
            }
        }
        Bytes b;
        for (std::uint16_t word : out) {
            b.push_back(static_cast<std::uint8_t>(word));
            b.push_back(static_cast<std::uint8_t>(word >> 8));
        }
        return b;
    }

private:
    struct Fix {
        std::size_t index;
        std::string target;
        int bits;
    };
    void fix(const std::string& target, int bits) { fixes_.push_back({words_.size(), target, bits}); }

    std::uint32_t base_;
    std::vector<std::uint16_t> words_;
    std::map<std::string, std::uint32_t> labels_;
    std::vector<Fix> fixes_;
};

}  // namespace vitaemu::mepasm
