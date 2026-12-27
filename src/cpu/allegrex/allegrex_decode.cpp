// The instruction table and what the instructions of the integer unit, the FPU and the
// system do. What an instruction with no result leaves behind (division by zero, a
// conversion out of range, the default NaN) is from general knowledge of the PSP.
#include <algorithm>
#include <bit>
#include <cfenv>
#include <cmath>
#include <vector>

#include "cpu/allegrex/allegrex.h"

#pragma fenv_access(on)

namespace vitaemu {
namespace {

constexpr std::uint32_t kDefaultNan = 0x7FC00000;
constexpr std::uint32_t kFir = 0x3351;  // the FPU's implementation register
// $fcr31
constexpr std::uint32_t kRounding = 3, kCondition = 1u << 23, kFlushToZero = 1u << 24, kCauses = 0x3Fu << 12,
                        kUnimplemented = 1u << 17, kUntrapped = 3u << 7,  // inexact and underflow enables
    kFcrBits = 0x0183FFFF;
constexpr std::uint32_t kInvalid = 1u << 16, kDivideByZero = 1u << 15, kOverflow = 1u << 14;  // causes

unsigned rs(std::uint32_t op) { return op >> 21 & 31; }
unsigned rt(std::uint32_t op) { return op >> 16 & 31; }
unsigned rd(std::uint32_t op) { return op >> 11 & 31; }
unsigned sa(std::uint32_t op) { return op >> 6 & 31; }
std::uint32_t uimm(std::uint32_t op) { return op & 0xFFFF; }
std::uint32_t simm(std::uint32_t op) { return static_cast<std::uint32_t>(static_cast<std::int16_t>(op)); }
std::int32_t s32(std::uint32_t v) { return static_cast<std::int32_t>(v); }
std::uint32_t field_mask(unsigned size) { return size >= 32 ? 0xFFFFFFFF : (1u << size) - 1; }

}  // namespace

#define OP(name) static void name([[maybe_unused]] Allegrex& c, [[maybe_unused]] std::uint32_t op)
#define RS c.gpr[rs(op)]
#define RT c.gpr[rt(op)]
#define RD c.gpr[rd(op)]

struct AllegrexOps {
    OP(unknown) { c.reserved(op); }
    OP(nothing) {}

    // ------------------------------------------------------------ integer
    OP(sll) { RD = RT << sa(op); }
    OP(srl) { RD = RT >> sa(op); }
    OP(sra) { RD = static_cast<std::uint32_t>(s32(RT) >> sa(op)); }
    OP(rotr) { RD = std::rotr(RT, sa(op)); }
    OP(sllv) { RD = RT << (RS & 31); }
    OP(srlv) { RD = RT >> (RS & 31); }
    OP(srav) { RD = static_cast<std::uint32_t>(s32(RT) >> (RS & 31)); }
    OP(rotrv) { RD = std::rotr(RT, RS & 31); }

    OP(movz) {
        if (RT == 0)
            RD = RS;
    }
    OP(movn) {
        if (RT != 0)
            RD = RS;
    }
    OP(mfhi) { RD = c.hi; }
    OP(mthi) { c.hi = RS; }
    OP(mflo) { RD = c.lo; }
    OP(mtlo) { c.lo = RS; }
    OP(clz) { RD = static_cast<std::uint32_t>(std::countl_zero(RS)); }
    OP(clo) { RD = static_cast<std::uint32_t>(std::countl_one(RS)); }
    OP(max) { RD = static_cast<std::uint32_t>(std::max(s32(RS), s32(RT))); }
    OP(min) { RD = static_cast<std::uint32_t>(std::min(s32(RS), s32(RT))); }

    static std::uint64_t accumulator(const Allegrex& c) { return std::uint64_t{c.hi} << 32 | c.lo; }
    static void set_accumulator(Allegrex& c, std::uint64_t v) {
        c.lo = static_cast<std::uint32_t>(v);
        c.hi = static_cast<std::uint32_t>(v >> 32);
    }
    static std::uint64_t signed_product(std::uint32_t a, std::uint32_t b) {
        return static_cast<std::uint64_t>(std::int64_t{s32(a)} * s32(b));
    }
    OP(mult) { set_accumulator(c, signed_product(RS, RT)); }
    OP(multu) { set_accumulator(c, std::uint64_t{RS} * RT); }
    OP(madd) { set_accumulator(c, accumulator(c) + signed_product(RS, RT)); }
    OP(maddu) { set_accumulator(c, accumulator(c) + std::uint64_t{RS} * RT); }
    OP(msub) { set_accumulator(c, accumulator(c) - signed_product(RS, RT)); }
    OP(msubu) { set_accumulator(c, accumulator(c) - std::uint64_t{RS} * RT); }
    OP(div) {
        const std::int32_t a = s32(RS);
        const std::int32_t b = s32(RT);
        if (b == 0) {
            c.lo = a < 0 ? 1 : 0xFFFFFFFF;
            c.hi = RS;
        } else if (RS == 0x80000000 && b == -1) {
            c.lo = 0x80000000;
            c.hi = 0xFFFFFFFF;
        } else {
            c.lo = static_cast<std::uint32_t>(a / b);
            c.hi = static_cast<std::uint32_t>(a % b);
        }
    }
    OP(divu) {
        const std::uint32_t a = RS;
        const std::uint32_t b = RT;
        if (b == 0) {
            c.lo = a <= 0xFFFF ? 0xFFFF : 0xFFFFFFFF;
            c.hi = a;
        } else {
            c.lo = a / b;
            c.hi = a % b;
        }
    }

    OP(addu) { RD = RS + RT; }
    OP(subu) { RD = RS - RT; }
    OP(and_) { RD = RS & RT; }
    OP(or_) { RD = RS | RT; }
    OP(xor_) { RD = RS ^ RT; }
    OP(nor) { RD = ~(RS | RT); }
    OP(slt) { RD = s32(RS) < s32(RT); }
    OP(sltu) { RD = RS < RT; }
    static void add_checked(Allegrex& c, std::uint32_t& to, std::uint32_t a, std::uint32_t b) {
        const std::uint32_t sum = a + b;
        if ((~(a ^ b) & (a ^ sum)) >> 31) {
            c.raise(excode::overflow);
        } else {
            to = sum;
        }
    }
    OP(add) { add_checked(c, RD, RS, RT); }
    OP(sub) {
        const std::uint32_t a = RS;
        const std::uint32_t b = RT;
        const std::uint32_t difference = a - b;
        if (((a ^ b) & (a ^ difference)) >> 31) {
            c.raise(excode::overflow);
        } else {
            RD = difference;
        }
    }
    OP(addi) { add_checked(c, RT, RS, simm(op)); }
    OP(addiu) { RT = RS + simm(op); }
    OP(slti) { RT = s32(RS) < s32(simm(op)); }
    OP(sltiu) { RT = RS < simm(op); }
    OP(andi) { RT = RS & uimm(op); }
    OP(ori) { RT = RS | uimm(op); }
    OP(xori) { RT = RS ^ uimm(op); }
    OP(lui) { RT = op << 16; }

    OP(ext) {
        const unsigned pos = sa(op);
        const unsigned size = rd(op) + 1;
        if (pos + size > 32) {
            c.reserved(op);
        } else {
            RT = (RS >> pos) & field_mask(size);
        }
    }
    OP(ins) {
        const unsigned pos = sa(op);
        const unsigned top = rd(op);
        if (top < pos) {
            c.reserved(op);
            return;
        }
        const std::uint32_t mask = field_mask(top - pos + 1) << pos;
        RT = (RT & ~mask) | ((RS << pos) & mask);
    }
    OP(wsbh) { RD = (RT & 0x00FF00FF) << 8 | (RT >> 8 & 0x00FF00FF); }
    OP(wsbw) { RD = std::rotr((RT & 0x00FF00FF) << 8 | (RT >> 8 & 0x00FF00FF), 16); }
    OP(seb) { RD = static_cast<std::uint32_t>(static_cast<std::int8_t>(RT)); }
    OP(seh) { RD = static_cast<std::uint32_t>(static_cast<std::int16_t>(RT)); }
    OP(bitrev) {
        std::uint32_t v = RT;
        std::uint32_t r = 0;
        for (int i = 0; i < 32; i++)
            r |= (v >> i & 1) << (31 - i);
        RD = r;
    }

    // ------------------------------------------------------------ flow
    // pc_ is the delay slot here, so a branch's target counts from it.
    static std::uint32_t target(const Allegrex& c, std::uint32_t op) { return c.pc_ + (simm(op) << 2); }
    static void conditional(Allegrex& c, std::uint32_t op, bool taken) {
        if (taken) {
            c.branch(target(c, op));
        } else {
            c.branch_ = true;
        }
    }
    static void likely(Allegrex& c, std::uint32_t op, bool taken) {
        if (taken) {
            c.branch(target(c, op));
        } else {
            c.skip_delay_slot();
        }
    }
    OP(beq) { conditional(c, op, RS == RT); }
    OP(bne) { conditional(c, op, RS != RT); }
    OP(blez) { conditional(c, op, s32(RS) <= 0); }
    OP(bgtz) { conditional(c, op, s32(RS) > 0); }
    OP(bltz) { conditional(c, op, s32(RS) < 0); }
    OP(bgez) { conditional(c, op, s32(RS) >= 0); }
    OP(beql) { likely(c, op, RS == RT); }
    OP(bnel) { likely(c, op, RS != RT); }
    OP(blezl) { likely(c, op, s32(RS) <= 0); }
    OP(bgtzl) { likely(c, op, s32(RS) > 0); }
    OP(bltzl) { likely(c, op, s32(RS) < 0); }
    OP(bgezl) { likely(c, op, s32(RS) >= 0); }
    // The link is written whether or not the branch is taken, after rs is looked at.
    static std::uint32_t linked(Allegrex& c, std::uint32_t op) {
        const std::uint32_t v = c.gpr[rs(op)];
        c.gpr[31] = c.pc_ + 4;
        return v;
    }
    OP(bltzal) { conditional(c, op, s32(linked(c, op)) < 0); }
    OP(bgezal) { conditional(c, op, s32(linked(c, op)) >= 0); }
    OP(bltzall) { likely(c, op, s32(linked(c, op)) < 0); }
    OP(bgezall) { likely(c, op, s32(linked(c, op)) >= 0); }
    OP(j) { c.branch((c.pc_ & 0xF0000000) | (op & 0x03FFFFFF) << 2); }
    OP(jal) {
        c.gpr[31] = c.pc_ + 4;
        j(c, op);
    }
    // The two lowest bits of the address count for nothing: the interrupt manager keeps flags
    // there and jumps with them.
    OP(jr) { c.branch(RS & ~3u); }
    OP(jalr) {
        const std::uint32_t to = RS & ~3u;
        RD = c.pc_ + 4;
        c.branch(to);
    }

    // ------------------------------------------------------------ traps and system
    static void trap_if(Allegrex& c, bool condition) {
        if (condition)
            c.raise(excode::trap);
    }
    OP(tge) { trap_if(c, s32(RS) >= s32(RT)); }
    OP(tgeu) { trap_if(c, RS >= RT); }
    OP(tlt) { trap_if(c, s32(RS) < s32(RT)); }
    OP(tltu) { trap_if(c, RS < RT); }
    OP(teq) { trap_if(c, RS == RT); }
    OP(tne) { trap_if(c, RS != RT); }
    OP(tgei) { trap_if(c, s32(RS) >= s32(simm(op))); }
    OP(tgeiu) { trap_if(c, RS >= simm(op)); }
    OP(tlti) { trap_if(c, s32(RS) < s32(simm(op))); }
    OP(tltiu) { trap_if(c, RS < simm(op)); }
    OP(teqi) { trap_if(c, RS == simm(op)); }
    OP(tnei) { trap_if(c, RS != simm(op)); }
    OP(syscall) {
        c.cop0[c0::syscall] = (op >> 6 & 0xFFFFF) << 2;
        c.raise(excode::syscall);
    }
    OP(breakpoint) { c.raise(excode::breakpoint); }

    // Coprocessor 0 and the like are the kernel's, unless CU0 lends them.
    static bool system(Allegrex& c) {
        if (c.kernel() || (c.cop0[c0::status] & c0status::cu0))
            return true;
        c.raise(excode::unusable, 0);
        return false;
    }
    OP(mfc0) {
        if (system(c))
            RT = c.read_cop0(rd(op));
    }
    OP(mtc0) {
        if (system(c))
            c.write_cop0(rd(op), RT);
    }
    OP(cfc0) {
        if (system(c))
            RT = c.ctrl0[rd(op)];
    }
    OP(ctc0) {
        if (system(c))
            c.ctrl0[rd(op)] = RT;
    }
    OP(eret) {
        if (!system(c))
            return;
        std::uint32_t& status = c.cop0[c0::status];
        const bool error = status & c0status::erl;
        c.set_pc(c.cop0[error ? c0::errorepc : c0::epc]);
        status &= ~(error ? c0status::erl : c0status::exl);
        c.ll_ = false;
        c.update_mode();
        c.attention_ = true;
    }
    OP(halt) {
        if (system(c))
            c.sleeping_ = c.attention_ = true;
    }
    // Status's lowest bit by itself: the kernel turns interrupts off with mtic and leaves it
    // to the Status it puts back, at the end of an interrupt or for another thread, to turn
    // them on.
    OP(mfic) {
        if (system(c))
            RT = c.cop0[c0::status] & c0status::ie;
    }
    OP(mtic) {
        if (system(c)) {
            std::uint32_t& status = c.cop0[c0::status];
            status = (status & ~c0status::ie) | (RT & c0status::ie);
            c.attention_ = true;
        }
    }
    OP(cache) {
        if (system(c))
            c.cache_op(rt(op), RS + simm(op));
    }

    // ------------------------------------------------------------ memory
    static std::uint32_t address(const Allegrex& c, std::uint32_t op) { return c.gpr[rs(op)] + simm(op); }
    static void load(Allegrex& c, std::uint32_t op, unsigned size, unsigned sign_from) {
        std::uint32_t v;
        if (!c.load(address(c, op), size, v))
            return;
        if (sign_from)
            v = static_cast<std::uint32_t>(s32(v << sign_from) >> sign_from);
        RT = v;
    }
    OP(lb) { load(c, op, 1, 24); }
    OP(lbu) { load(c, op, 1, 0); }
    OP(lh) { load(c, op, 2, 16); }
    OP(lhu) { load(c, op, 2, 0); }
    OP(lw) { load(c, op, 4, 0); }
    OP(sb) { c.store(address(c, op), 1, RT & 0xFF); }
    OP(sh) { c.store(address(c, op), 2, RT & 0xFFFF); }
    OP(sw) { c.store(address(c, op), 4, RT); }
    // The parts of an unaligned word, little-endian.
    OP(lwl) {
        const std::uint32_t a = address(c, op);
        const std::uint32_t shift = 24 - 8 * (a & 3);
        std::uint32_t v;
        if (c.load(a & ~3u, 4, v))
            RT = (RT & ~(0xFFFFFFFF << shift)) | v << shift;
    }
    OP(lwr) {
        const std::uint32_t a = address(c, op);
        const std::uint32_t shift = 8 * (a & 3);
        std::uint32_t v;
        if (c.load(a & ~3u, 4, v))
            RT = (RT & ~(0xFFFFFFFF >> shift)) | v >> shift;
    }
    OP(swl) {
        const std::uint32_t a = address(c, op);
        const std::uint32_t n = (a & 3) + 1;
        for (std::uint32_t i = 0; i < n; i++) {
            if (!c.store((a & ~3u) + i, 1, RT >> (8 * (4 - n + i)) & 0xFF))
                return;
        }
    }
    OP(swr) {
        const std::uint32_t a = address(c, op);
        const std::uint32_t n = 4 - (a & 3);
        for (std::uint32_t i = 0; i < n; i++) {
            if (!c.store(a + i, 1, RT >> (8 * i) & 0xFF))
                return;
        }
    }
    OP(ll) {
        std::uint32_t v;
        if (c.load(address(c, op), 4, v)) {
            RT = v;
            c.ll_ = true;
        }
    }
    OP(sc) {
        if (!c.ll_) {
            RT = 0;
            return;
        }
        if (c.store(address(c, op), 4, RT))
            RT = 1;
    }

    // ------------------------------------------------------------ FPU
    static bool fpu(Allegrex& c) {
        if (c.cop0[c0::status] & c0status::cu1)
            return true;
        c.raise(excode::unusable, 1);
        return false;
    }
    OP(lwc1) {
        std::uint32_t v;
        if (fpu(c) && c.load(address(c, op), 4, v))
            c.fpr[rt(op)] = v;
    }
    OP(swc1) {
        if (fpu(c))
            c.store(address(c, op), 4, c.fpr[rt(op)]);
    }
    OP(mfc1) {
        if (fpu(c))
            RT = c.fpr[rd(op)];
    }
    OP(mtc1) {
        if (fpu(c))
            c.fpr[rd(op)] = RT;
    }
    OP(cfc1) {
        if (!fpu(c))
            return;
        if (rd(op) == 31) {
            RT = c.fcr31;
        } else if (rd(op) == 0) {
            RT = kFir;
        } else {
            c.stop("unknown register", "read of FPU control register " + std::to_string(rd(op)));
        }
    }
    static bool traps(std::uint32_t fcr) { return (fcr >> 12 & fcr >> 7 & 0x1F) || (fcr & kUnimplemented); }
    OP(ctc1) {
        if (!fpu(c))
            return;
        if (rd(op) == 0)
            return;  // read only
        if (rd(op) != 31) {
            c.stop("unknown register", "write of FPU control register " + std::to_string(rd(op)));
        } else if (RT & kUntrapped) {
            c.stop("unknown value", "the FPU's traps for inexact results and underflow are not modelled");
        } else {
            c.fcr31 = RT & kFcrBits;
            if (traps(c.fcr31))
                c.raise(excode::fpu);
        }
    }
    static void fp_branch(Allegrex& c, std::uint32_t op, bool when, bool skips) {
        if (!fpu(c))
            return;
        const bool taken = static_cast<bool>(c.fcr31 & kCondition) == when;
        if (skips) {
            likely(c, op, taken);
        } else {
            conditional(c, op, taken);
        }
    }
    OP(bc1f) { fp_branch(c, op, false, false); }
    OP(bc1t) { fp_branch(c, op, true, false); }
    OP(bc1fl) { fp_branch(c, op, false, true); }
    OP(bc1tl) { fp_branch(c, op, true, true); }

    static float value(const Allegrex& c, unsigned reg) { return std::bit_cast<float>(c.fpr[reg]); }
    // Notes what happened; false when that traps, and then nothing is written.
    static bool note(Allegrex& c, std::uint32_t causes) {
        c.fcr31 = (c.fcr31 & ~kCauses) | causes;
        if (traps(c.fcr31)) {
            c.raise(excode::fpu);
            return false;
        }
        c.fcr31 |= causes >> 10;  // the sticky flags
        return true;
    }
    // Runs f in the rounding mode of $fcr31.
    template <typename F>
    static float rounded(const Allegrex& c, F&& f) {
        static constexpr int modes[4] = {FE_TONEAREST, FE_TOWARDZERO, FE_UPWARD, FE_DOWNWARD};
        const unsigned mode = c.fcr31 & kRounding;
        if (mode)
            std::fesetround(modes[mode]);
        const volatile float result = f();
        if (mode)
            std::fesetround(FE_TONEAREST);
        return result;
    }
    static void result(Allegrex& c, std::uint32_t op, float r, bool nan_in, std::uint32_t causes) {
        auto bits = std::bit_cast<std::uint32_t>(r);
        if (std::isnan(r) && !nan_in) {
            causes |= kInvalid;
            bits = kDefaultNan;
        }
        if ((c.fcr31 & kFlushToZero) && std::fpclassify(r) == FP_SUBNORMAL)
            bits &= 0x80000000;
        if (note(c, causes))
            c.fpr[sa(op)] = bits;
    }
    template <typename F>
    static void binary(Allegrex& c, std::uint32_t op, F&& f, bool divides = false) {
        if (!fpu(c))
            return;
        const volatile float a = value(c, rd(op));
        const volatile float b = value(c, rt(op));
        const float r = rounded(c, [&] { return f(a, b); });
        const bool finite = std::isfinite(a) && std::isfinite(b);
        std::uint32_t causes = 0;
        if (divides && b == 0 && std::isfinite(a) && a != 0) {
            causes = kDivideByZero;
        } else if (std::isinf(r) && finite) {
            causes = kOverflow;
        }
        result(c, op, r, std::isnan(a) || std::isnan(b), causes);
    }
    OP(add_s) {
        binary(c, op, [](float a, float b) { return a + b; });
    }
    OP(sub_s) {
        binary(c, op, [](float a, float b) { return a - b; });
    }
    OP(mul_s) {
        binary(c, op, [](float a, float b) { return a * b; });
    }
    OP(div_s) {
        binary(c, op, [](float a, float b) { return a / b; }, true);
    }
    OP(sqrt_s) {
        if (!fpu(c))
            return;
        const volatile float a = value(c, rd(op));
        result(c, op, rounded(c, [&] { return std::sqrt(static_cast<float>(a)); }), std::isnan(a), 0);
    }
    OP(abs_s) {
        if (fpu(c))
            c.fpr[sa(op)] = c.fpr[rd(op)] & 0x7FFFFFFF;
    }
    OP(neg_s) {
        if (fpu(c))
            c.fpr[sa(op)] = c.fpr[rd(op)] ^ 0x80000000;
    }
    OP(mov_s) {
        if (fpu(c))
            c.fpr[sa(op)] = c.fpr[rd(op)];
    }
    // mode is numbered as in $fcr31: nearest, towards zero, up, down.
    static void to_word(Allegrex& c, std::uint32_t op, unsigned mode) {
        if (!fpu(c))
            return;
        const double x = value(c, rd(op));
        double r = 0;
        std::uint32_t word = 0x7FFFFFFF;
        std::uint32_t causes = kInvalid;
        if (!std::isnan(x)) {
            r = mode == 0 ? std::nearbyint(x) : mode == 1 ? std::trunc(x) : mode == 2 ? std::ceil(x) : std::floor(x);
            if (r < -2147483648.0) {
                word = 0x80000000;
            } else if (r < 2147483648.0) {
                word = static_cast<std::uint32_t>(static_cast<std::int32_t>(r));
                causes = 0;
            }
        }
        if (note(c, causes))
            c.fpr[sa(op)] = word;
    }
    OP(round_w) { to_word(c, op, 0); }
    OP(trunc_w) { to_word(c, op, 1); }
    OP(ceil_w) { to_word(c, op, 2); }
    OP(floor_w) { to_word(c, op, 3); }
    OP(cvt_w) { to_word(c, op, c.fcr31 & kRounding); }
    OP(cvt_s_w) {
        if (!fpu(c))
            return;
        const volatile std::int32_t i = s32(c.fpr[rd(op)]);
        result(c, op, rounded(c, [&] { return static_cast<float>(i); }), false, 0);
    }
    OP(compare_s) {
        if (!fpu(c))
            return;
        const float a = value(c, rd(op));
        const float b = value(c, rt(op));
        const bool unordered = std::isnan(a) || std::isnan(b);
        const bool holds = unordered ? (op & 1) : ((op & 4) && a < b) || ((op & 2) && a == b);
        if (note(c, unordered && (op & 8) ? kInvalid : 0))
            c.fcr31 = holds ? c.fcr31 | kCondition : c.fcr31 & ~kCondition;
    }
};

#undef OP
#undef RS
#undef RT
#undef RD

std::span<const AllegrexInsn> allegrex_table() {
    static const std::vector<AllegrexInsn> table = [] {
        std::vector<AllegrexInsn> rows = {
#define X(name, mask, match, does) {mask, match, name, &AllegrexOps::does},
#include "allegrex_insn.inc"
#undef X
        };
        const std::span<const AllegrexInsn> vector_unit = vfpu_table();
        rows.insert(rows.end(), vector_unit.begin(), vector_unit.end());
        return rows;
    }();
    return table;
}

const AllegrexInsn* allegrex_decode(std::uint32_t op) {
    // By the top six bits, which every row fixes.
    static const auto by_major = [] {
        std::array<std::vector<const AllegrexInsn*>, 64> lists;
        for (const AllegrexInsn& row : allegrex_table())
            lists[row.match >> 26].push_back(&row);
        return lists;
    }();
    for (const AllegrexInsn* row : by_major[op >> 26]) {
        if ((op & row->mask) == row->match)
            return row;
    }
    return nullptr;
}

void Allegrex::decode(Slot& slot, std::uint32_t op) {
    const AllegrexInsn* insn = allegrex_decode(op);
    slot.exec = insn ? insn->exec : &AllegrexOps::unknown;
    slot.op = op;
}

}  // namespace vitaemu
