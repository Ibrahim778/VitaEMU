// The motion chip's processor: small programs of ours, assembled by cortexm_asm.h, and a walk
// through the chip's own program. Expected values are from the ARMv7-M manual.
#include <array>
#include <bit>
#include <cstdio>
#include <functional>
#include <memory>
#include <set>
#include <string>
#include <vector>

#include "common/io.h"
#include "cortexm_rig.h"
#include "cpu/cortexm/cortex_m3_decode.h"
#include "test_util.h"

namespace vitaemu {

using namespace cm3asm;
using namespace cm3rig;

namespace {

// Runs `body` and a WFI, with the registers set up first.
template <typename F>
void program(Rig& rig, const F& body, std::initializer_list<std::pair<unsigned, std::uint32_t>> regs = {}) {
    rig.main([&](Asm& a) {
        body(a);
        a.wfi();
    });
    for (const auto& [n, value] : regs)
        rig.cpu.set_reg(n, value);
    rig.halt();
}

// Stops with this kind at the instruction `at` bytes into main.
template <typename F>
void stops(const char* kind, const F& body, std::uint32_t at = 0,
           std::initializer_list<std::pair<unsigned, std::uint32_t>> regs = {}) {
    Rig rig;
    rig.main([&](Asm& a) {
        body(a);
        a.wfi();
    });
    for (const auto& [n, value] : regs)
        rig.cpu.set_reg(n, value);
    const RunResult result = rig.cpu.run(1000);
    if (!rig.diag.stopped() || rig.diag.report().kind != kind || rig.diag.report().pc != kMain + at) {
        throw TestFailure(std::string("expected a ") + kind + " at " + std::to_string(at) + ", got " +
                          (rig.diag.stopped()
                               ? rig.diag.report().kind + " at " + std::to_string(rig.diag.report().pc - kMain) + ": " +
                                     rig.diag.report().detail
                               : std::string("no stop")));
    }
    CHECK(result.reason == StopReason::Fault);
}

// One instruction: its result in r0 and the flags it leaves, from the given ones.
struct Case {
    std::function<void(Asm&)> op;
    std::uint32_t r1, r2, result, flags;
    std::uint32_t before = 0;  // NZCV: 0, kC or kZ | kC
};

void check(const std::vector<Case>& cases) {
    for (std::size_t k = 0; k < cases.size(); k++) {
        const Case& c = cases[k];
        Rig rig;
        rig.main([&](Asm& a) {
            a.movs(7, 0);
            if (c.before == (kZ | kC)) {
                a.alu(kCMP, 7, 7);  // 0 - 0
            } else if (c.before == kC) {
                a.movs(6, 1);
                a.cmp(6, 0);  // 1 - 0
            } else {
                a.movs(6, 1);
                a.alu(kCMN, 6, 7);  // 1 + 0
            }
            c.op(a);
            a.wfi();
        });
        rig.cpu.set_reg(1, c.r1);
        rig.cpu.set_reg(2, c.r2);
        rig.halt();
        if (rig.r(0) != c.result || rig.nzcv() != c.flags) {
            throw TestFailure("case " + std::to_string(k) + ": " + std::to_string(rig.r(0)) + " with flags " +
                              std::to_string(rig.nzcv()));
        }
    }
}

// ---------------------------------------------------------------- data processing

TEST(cortexm_moves_and_arithmetic) {
    check({
        {[](Asm& a) { a.movs(0, 0); }, 0, 0, 0, kZ},
        {[](Asm& a) { a.movs(0, 0); }, 0, 0, 0, kZ | kC, kC},  // the carry stays
        {[](Asm& a) { a.movs(0, 255); }, 0, 0, 255, 0},
        {[](Asm& a) { a.shift_imm(LSL, 0, 1, 0); }, 0x80000000, 0, 0x80000000, kN | kC, kC},  // MOVS
        {[](Asm& a) { a.mov(0, 1); }, 0x80000000, 0, 0x80000000, 0},
        {[](Asm& a) { a.adds(0, 1, 2); }, 0x7FFFFFFF, 1, 0x80000000, kN | kV},
        {[](Asm& a) { a.adds(0, 1, 2); }, 0xFFFFFFFF, 1, 0, kZ | kC},
        {[](Asm& a) { a.adds(0, 1, 2); }, 0x80000000, 0x80000000, 0, kZ | kC | kV},
        {[](Asm& a) { a.adds3(0, 1, 7); }, 1, 0, 8, 0},
        {[](Asm& a) { a.subs(0, 1, 2); }, 5, 3, 2, kC},
        {[](Asm& a) { a.subs(0, 1, 2); }, 0, 1, 0xFFFFFFFF, kN},
        {[](Asm& a) { a.subs(0, 1, 2); }, 0x80000000, 1, 0x7FFFFFFF, kC | kV},
        {[](Asm& a) { a.subs3(0, 1, 5); }, 5, 0, 0, kZ | kC},
        {[](Asm& a) { a.alu(kRSB, 0, 1); }, 1, 0, 0xFFFFFFFF, kN},
        {[](Asm& a) {
             a.movs(0, 3);
             a.alu(kADC, 0, 1);
         },
         10, 0, 13, 0, 0},
        {[](Asm& a) {
             a.mov(0, 1);
             a.alu(kADC, 0, 2);
         },
         10, 3, 14, 0, kC},
        {[](Asm& a) {
             a.mov(0, 1);
             a.alu(kSBC, 0, 2);
         },
         10, 3, 6, kC, 0},
        {[](Asm& a) {
             a.mov(0, 1);
             a.alu(kSBC, 0, 2);
         },
         10, 3, 7, kC, kC},
        {[](Asm& a) {
             a.movs(0, 5);
             a.adds8(0, 250);
         },
         0, 0, 255, 0},
        {[](Asm& a) {
             a.movs(0, 5);
             a.subs8(0, 6);
         },
         0, 0, 0xFFFFFFFF, kN},
        {[](Asm& a) {
             a.mov(0, 1);
             a.add(0, 2);
         },
         0xFFFFFFFF, 2, 1, 0},  // no flags
        {[](Asm& a) { a.cmp(1, 5); }, 5, 0, 0, kZ | kC},
        {[](Asm& a) { a.alu(kCMP, 1, 2); }, 3, 5, 0, kN},
        {[](Asm& a) { a.cmp_high(1, 8); }, 0, 0, 0, kZ | kC},
        {[](Asm& a) { a.alu(kCMN, 1, 2); }, 0xFFFFFFFF, 1, 0, kZ | kC},
        {[](Asm& a) { a.addw(0, 1, 0xFFF); }, 1, 0, 0x1000, 0},
        {[](Asm& a) { a.subw(0, 1, 0xABC); }, 0x1000, 0, 0x544, 0},
        {[](Asm& a) { a.movw(0, 0xBEEF); }, 0, 0, 0xBEEF, 0},
        {[](Asm& a) {
             a.movw(0, 0x1234);
             a.movt(0, 0xABCD);
         },
         0, 0, 0xABCD1234, 0},
        {[](Asm& a) { a.dp_reg(ADD, false, 0, 1, 2, LSL, 4); }, 1, 2, 33, 0},
        {[](Asm& a) { a.dp_reg(ADD, true, 0, 1, 2, LSR, 0); }, 1, 0xFFFFFFFF, 1, 0},  // LSR #32
        {[](Asm& a) { a.dp_reg(SUB, true, 0, 1, 2, ASR, 1); }, 1, 0x80000000, 0x40000001, 0},
        {[](Asm& a) { a.dp_reg(RSB, true, 0, 1, 2); }, 3, 10, 7, kC},
        {[](Asm& a) { a.dp_reg(ADC, true, 0, 1, 2); }, 0xFFFFFFFF, 0, 0, kZ | kC, kC},
        {[](Asm& a) { a.dp_reg(SBC, true, 0, 1, 2); }, 5, 5, 0xFFFFFFFF, kN, 0},
        {[](Asm& a) { a.dp_reg(SUB, true, 15, 1, 2); }, 2, 2, 0, kZ | kC},           // CMP.W
        {[](Asm& a) { a.dp_reg(ADD, true, 15, 1, 2); }, 0x7FFFFFFF, 1, 0, kN | kV},  // CMN.W
    });
}

TEST(cortexm_logic_and_shifts) {
    check({
        {[](Asm& a) {
             a.mov(0, 1);
             a.alu(kAND, 0, 2);
         },
         0xF0F0, 0xFF00, 0xF000, kC, kC},
        {[](Asm& a) {
             a.mov(0, 1);
             a.alu(kEOR, 0, 2);
         },
         0x80000000, 1, 0x80000001, kN, 0},
        {[](Asm& a) {
             a.mov(0, 1);
             a.alu(kORR, 0, 2);
         },
         0x10, 0x01, 0x11, 0},
        {[](Asm& a) {
             a.mov(0, 1);
             a.alu(kBIC, 0, 2);
         },
         0xFF, 0x0F, 0xF0, 0},
        {[](Asm& a) { a.alu(kMVN, 0, 1); }, 0, 0, 0xFFFFFFFF, kN},
        {[](Asm& a) { a.alu(kTST, 1, 2); }, 1, 2, 0, kZ | kC, kC},
        {[](Asm& a) { a.shift_imm(LSL, 0, 1, 1); }, 0x80000000, 0, 0, kZ | kC},
        {[](Asm& a) { a.shift_imm(LSL, 0, 1, 31); }, 3, 0, 0x80000000, kN | kC},
        {[](Asm& a) { a.shift_imm(LSR, 0, 1, 1); }, 3, 0, 1, kC},
        {[](Asm& a) { a.shift_imm(LSR, 0, 1, 32); }, 0x80000000, 0, 0, kZ | kC},
        {[](Asm& a) { a.shift_imm(ASR, 0, 1, 4); }, 0x80000018, 0, 0xF8000001, kN | kC},
        {[](Asm& a) { a.shift_imm(ASR, 0, 1, 32); }, 0x80000000, 0, 0xFFFFFFFF, kN | kC},
        {[](Asm& a) {
             a.mov(0, 1);
             a.alu(kLSLr, 0, 2);
         },
         1, 32, 0, kZ | kC},
        {[](Asm& a) {
             a.mov(0, 1);
             a.alu(kLSLr, 0, 2);
         },
         1, 33, 0, kZ, kC},
        {[](Asm& a) {
             a.mov(0, 1);
             a.alu(kLSLr, 0, 2);
         },
         1, 0x100, 1, kC, kC},  // by the low byte: none
        {[](Asm& a) {
             a.mov(0, 1);
             a.alu(kLSRr, 0, 2);
         },
         0x80000000, 32, 0, kZ | kC},
        {[](Asm& a) {
             a.mov(0, 1);
             a.alu(kLSRr, 0, 2);
         },
         0x80000000, 33, 0, kZ, kC},
        {[](Asm& a) {
             a.mov(0, 1);
             a.alu(kASRr, 0, 2);
         },
         0x80000000, 200, 0xFFFFFFFF, kN | kC},
        {[](Asm& a) {
             a.mov(0, 1);
             a.alu(kRORr, 0, 2);
         },
         0x0000000F, 4, 0xF0000000, kN | kC},
        {[](Asm& a) {
             a.mov(0, 1);
             a.alu(kRORr, 0, 2);
         },
         0x80000001, 32, 0x80000001, kN | kC},
        {[](Asm& a) {
             a.mov(0, 1);
             a.alu(kRORr, 0, 2);
         },
         0x80000001, 0, 0x80000001, kN, 0},
        {[](Asm& a) { a.shift_reg(LSL, true, 0, 1, 2); }, 0x40000000, 2, 0, kZ | kC},
        {[](Asm& a) { a.shift_reg(LSR, false, 0, 1, 2); }, 0x80000000, 31, 1, 0},
        {[](Asm& a) { a.shift_reg(ASR, true, 0, 1, 2); }, 0x80000000, 1, 0xC0000000, kN},
        {[](Asm& a) { a.shift_reg(ROR, true, 0, 1, 2); }, 1, 1, 0x80000000, kN | kC},
        {[](Asm& a) { a.dp_reg(ORR, true, 0, 15, 2); }, 0, 0, 0, kZ | kC, kC},                   // MOVS.W
        {[](Asm& a) { a.dp_reg(ORR, true, 0, 15, 2, LSL, 4); }, 0, 0xF0000001, 0x10, kC},        // LSLS.W
        {[](Asm& a) { a.dp_reg(ORR, false, 0, 15, 2, LSR, 8); }, 0, 0xAB00, 0xAB, 0},            // LSR.W
        {[](Asm& a) { a.dp_reg(ORR, true, 0, 15, 2, ROR, 8); }, 0, 0x80, 0x80000000, kN | kC},   // RORS.W
        {[](Asm& a) { a.dp_reg(ORR, true, 0, 15, 2, ROR, 0); }, 0, 3, 0x80000001, kN | kC, kC},  // RRXS
        {[](Asm& a) { a.dp_reg(ORN, false, 0, 15, 2); }, 0, 0, 0xFFFFFFFF, 0},                   // MVN.W
        {[](Asm& a) { a.dp_reg(ORN, true, 0, 1, 2); }, 1, 0xFFFFFFFF, 1, 0},
        {[](Asm& a) { a.dp_reg(AND, true, 0, 1, 2, LSR, 1); }, 0xFF, 3, 1, kC},
        {[](Asm& a) { a.dp_reg(BIC, false, 0, 1, 2); }, 0xFF, 0x0F, 0xF0, 0},
        {[](Asm& a) { a.dp_reg(EOR, true, 0, 1, 2); }, 5, 5, 0, kZ},
        {[](Asm& a) { a.dp_reg(AND, true, 15, 1, 2); }, 4, 4, 0, 0},   // TST.W
        {[](Asm& a) { a.dp_reg(EOR, true, 15, 1, 2); }, 4, 4, 0, kZ},  // TEQ.W
    });
}

// ThumbExpandImm_C.
TEST(cortexm_modified_immediates) {
    check({
        {[](Asm& a) { a.dp_imm(ORR, true, 0, 15, 0x0AB); }, 0, 0, 0xAB, kC, kC},  // the carry stays
        {[](Asm& a) { a.dp_imm(ORR, false, 0, 15, 0x1AB); }, 0, 0, 0x00AB00AB, 0},
        {[](Asm& a) { a.dp_imm(ORR, false, 0, 15, 0x2AB); }, 0, 0, 0xAB00AB00, 0},
        {[](Asm& a) { a.dp_imm(ORR, false, 0, 15, 0x3AB); }, 0, 0, 0xABABABAB, 0},
        {[](Asm& a) { a.dp_imm(ORR, true, 0, 15, 0x400); }, 0, 0, 0x80000000, kN | kC},  // rotated: the carry is bit 31
        {[](Asm& a) { a.dp_imm(ORR, true, 0, 15, 0xF80); }, 0, 0, 0x100, 0, kC},
        {[](Asm& a) { a.dp_imm(AND, true, 0, 1, 0x400); }, 0xFFFFFFFF, 0, 0x80000000, kN | kC},
        {[](Asm& a) { a.dp_imm(BIC, false, 0, 1, 0x0FF); }, 0x1234, 0, 0x1200, 0},
        {[](Asm& a) { a.dp_imm(ORN, false, 0, 1, 0x0FF); }, 1, 0, 0xFFFFFF01, 0},
        {[](Asm& a) { a.dp_imm(ORN, false, 0, 15, 0x000); }, 0, 0, 0xFFFFFFFF, 0},  // MVN
        {[](Asm& a) { a.dp_imm(EOR, true, 0, 1, 0x001); }, 1, 0, 0, kZ},
        {[](Asm& a) { a.dp_imm(ADD, true, 0, 1, 0x001); }, 0xFFFFFFFF, 0, 0, kZ | kC},
        {[](Asm& a) { a.dp_imm(ADC, false, 0, 1, 0x001); }, 1, 0, 3, kC, kC},
        {[](Asm& a) { a.dp_imm(SBC, false, 0, 1, 0x001); }, 5, 0, 3, 0},
        {[](Asm& a) { a.dp_imm(SUB, true, 0, 1, 0x001); }, 1, 0, 0, kZ | kC},
        {[](Asm& a) { a.dp_imm(RSB, false, 0, 1, 0x000); }, 5, 0, 0xFFFFFFFB, 0},
        {[](Asm& a) { a.dp_imm(AND, true, 15, 1, 0x001); }, 2, 0, 0, kZ},                // TST
        {[](Asm& a) { a.dp_imm(EOR, true, 15, 1, 0x001); }, 1, 0, 0, kZ},                // TEQ
        {[](Asm& a) { a.dp_imm(SUB, true, 15, 1, 0x001); }, 0, 0, 0, kN},                // CMP
        {[](Asm& a) { a.dp_imm(ADD, true, 15, 1, 0x001); }, 0xFFFFFFFF, 0, 0, kZ | kC},  // CMN
    });
}

TEST(cortexm_bit_fields_and_extends) {
    check({
        {[](Asm& a) {
             a.mov(0, 1);
             a.bfi(0, 2, 8, 8);
         },
         0xFFFFFFFF, 0x55, 0xFFFF55FF, 0},
        {[](Asm& a) {
             a.mov(0, 1);
             a.bfi(0, 2, 0, 32);
         },
         0xFFFFFFFF, 0x12345678, 0x12345678, 0},
        {[](Asm& a) {
             a.mov(0, 1);
             a.bfi(0, 2, 31, 1);
         },
         0, 3, 0x80000000, 0},
        {[](Asm& a) {
             a.mov(0, 1);
             a.bfc(0, 4, 24);
         },
         0xFFFFFFFF, 0, 0xF000000F, 0},
        {[](Asm& a) { a.sxtb(0, 1); }, 0x180, 0, 0xFFFFFF80, 0},
        {[](Asm& a) { a.sxth(0, 1); }, 0x18000, 0, 0xFFFF8000, 0},
        {[](Asm& a) { a.uxtb(0, 1); }, 0x1FF, 0, 0xFF, 0},
        {[](Asm& a) { a.uxth(0, 1); }, 0x1FFFF, 0, 0xFFFF, 0},
        {[](Asm& a) { a.extend(4, 0, 1, 2); }, 0x00FF0000, 0, 0xFFFFFFFF, 0},
        {[](Asm& a) { a.extend(5, 0, 1, 1); }, 0x11223344, 0, 0x33, 0},
        {[](Asm& a) { a.extend(0, 0, 1, 3); }, 0x44000091, 0, 0xFFFF9144, 0},
        {[](Asm& a) { a.extend(1, 0, 1, 1); }, 0x11223344, 0, 0x2233, 0},
    });
}

TEST(cortexm_multiply_and_divide) {
    check({
        {[](Asm& a) {
             a.mov(0, 1);
             a.alu(kMUL, 0, 2);
         },
         0x10000, 0x10000, 0, kZ | kC, kC},
        {[](Asm& a) {
             a.mov(0, 1);
             a.alu(kMUL, 0, 2);
         },
         3, 0xFFFFFFFF, 0xFFFFFFFD, kN},
        {[](Asm& a) { a.mul(0, 1, 2); }, 7, 6, 42, 0},
        {[](Asm& a) {
             a.movs(0, 100);
             a.mla(0, 1, 2, 0);
         },
         7, 6, 142, 0},
        {[](Asm& a) {
             a.movs(0, 100);
             a.mls(0, 1, 2, 0);
         },
         7, 6, 58, 0},
        {[](Asm& a) { a.sdiv(0, 1, 2); }, 0xFFFFFFF9, 2, 0xFFFFFFFD, 0},  // -7 / 2 towards zero
        {[](Asm& a) { a.sdiv(0, 1, 2); }, 0x80000000, 0xFFFFFFFF, 0x80000000, 0},
        {[](Asm& a) { a.sdiv(0, 1, 2); }, 5, 0, 0, 0},
        {[](Asm& a) { a.udiv(0, 1, 2); }, 0xFFFFFFF9, 2, 0x7FFFFFFC, 0},
        {[](Asm& a) { a.udiv(0, 1, 2); }, 5, 0, 0, 0},
    });
}

// ---------------------------------------------------------------- loads and stores

void fill(Rig& rig) {
    for (unsigned k = 0; k < 64; k++)
        rig.ram[kData - kRam + k] = static_cast<std::uint8_t>(0x81 + k);
}

TEST(cortexm_loads_and_stores) {
    Rig rig;
    fill(rig);
    program(rig,
            [](Asm& a) {
                a.ldr(0, 1, 4);
                a.ldrb(2, 1, 1);
                a.ldrh(3, 1, 2);
                a.reg_offset(kLDRSB, 4, 1, 7);
                a.reg_offset(kLDRSH, 5, 1, 7);
                a.reg_offset(kLDR, 6, 1, 7);  // unaligned
            },
            {{1, kData}, {7, 1}});
    CHECK(rig.r(0) == 0x88878685 && rig.r(2) == 0x82 && rig.r(3) == 0x8483);
    CHECK(rig.r(4) == 0xFFFFFF82 && rig.r(5) == 0xFFFF8382 && rig.r(6) == 0x85848382);
    Rig more;
    fill(more);
    program(more,
            [](Asm& a) {
                a.reg_offset(kLDRH, 0, 1, 7);
                a.reg_offset(kLDRB, 2, 1, 7);
                a.str(3, 1, 8);
                a.strb(3, 1, 13);
                a.strh(3, 1, 14);
                a.reg_offset(kSTR, 3, 1, 4);
                a.reg_offset(kSTRH, 3, 1, 5);
                a.reg_offset(kSTRB, 3, 1, 6);
            },
            {{1, kData}, {7, 2}, {3, 0x11223344}, {4, 21}, {5, 26}, {6, 29}});
    CHECK(more.r(0) == 0x8483 && more.r(2) == 0x83);
    CHECK(more.mem32(kData + 8) == 0x11223344 && more.mem32(kData + 12) == 0x3344448D);
    CHECK(more.mem32(kData + 21) == 0x11223344 && (more.mem32(kData + 26) & 0xFFFF) == 0x3344);
    CHECK(more.ram[kData - kRam + 29] == 0x44 && more.ram[kData - kRam + 30] == 0x9F);
}

TEST(cortexm_literals_and_addresses) {
    // Both at an address that is 2 more than a multiple of 4.
    Rig rig;
    program(rig, [](Asm& a) {
        a.nop();
        a.ldr_lit(0, 16);               // at +2: from Align(+6, 4) + 16 = +20
        a.adr(1, 16);                   // at +4: Align(+8, 4) + 16 = +24
        a.nop();                        // +6
        a.ls_lit(kByte, false, 2, 9);   // +8: Align(+12) + 9 = +21
        a.ls_lit(kWord, false, 3, -4);  // +12: Align(+16) - 4 = +12, itself
        a.b(a.here() + 8);              // +16, over the data
        a.nop();                        // +18
        a.word(0x11223344);             // +20
        a.plain(0x0A, 4, 15, 4);        // +24: ADR with subtraction: Align(+28) - 4 = +24
        a.plain(0x00, 5, 15, 8);        // +28: ADR.W: Align(+32) + 8 = +40
    });
    CHECK(rig.r(0) == 0x11223344 && rig.r(1) == kMain + 24 && rig.r(2) == 0x33);
    CHECK(rig.r(3) == 0x3004F85F);  // the two halfwords of that load
    CHECK(rig.r(4) == kMain + 24 && rig.r(5) == kMain + 40);
}

TEST(cortexm_wide_loads_and_stores) {
    Rig rig;
    fill(rig);
    program(rig,
            [](Asm& a) {
                a.ls_imm12(true, kWord, false, 0, 1, 0x20);
                a.ls_imm12(true, kByte, false, 2, 1, 3);
                a.ls_imm12(true, kHalf, false, 3, 1, 4);
                a.ls_imm12(true, kByte, true, 4, 1, 5);
                a.ls_imm12(true, kHalf, true, 5, 1, 6);
                a.ls_imm8(true, kWord, false, 6, 8, -4, true, false);   // r8 stays
                a.ls_imm8(true, kWord, false, 9, 10, 4, true, true);    // pre-indexed
                a.ls_imm8(true, kWord, false, 11, 12, 8, false, true);  // post-indexed
            },
            {{1, kData}, {8, kData + 8}, {10, kData}, {12, kData}});
    CHECK(rig.r(0) == 0xA4A3A2A1 && rig.r(2) == 0x84 && rig.r(3) == 0x8685);
    CHECK(rig.r(4) == 0xFFFFFF86 && rig.r(5) == 0xFFFF8887);
    CHECK(rig.r(6) == 0x88878685 && rig.r(8) == kData + 8);
    CHECK(rig.r(9) == 0x88878685 && rig.r(10) == kData + 4);
    CHECK(rig.r(11) == 0x84838281 && rig.r(12) == kData + 8);
    Rig more;
    fill(more);
    program(more,
            [](Asm& a) {
                a.ls_reg(true, kWord, false, 0, 1, 2, 2);
                a.ls_imm12(false, kWord, false, 3, 1, 0x10);
                a.ls_imm12(false, kByte, false, 3, 1, 0x14);
                a.ls_imm12(false, kHalf, false, 3, 1, 0x16);
                a.ls_imm8(false, kWord, false, 3, 4, -4, true, true);
                a.ls_imm8(false, kHalf, false, 3, 5, -2, false, true);
                a.ls_imm8(false, kByte, false, 3, 6, 1, true, true);
                a.ls_reg(false, kWord, false, 3, 1, 2, 3);
            },
            {{1, kData}, {2, 4}, {3, 0xCAFEF00D}, {4, kData + 0x2C}, {5, kData + 0x2C}, {6, kData + 0x2F}});
    CHECK(more.r(0) == 0x94939291);
    CHECK(more.mem32(kData + 0x10) == 0xCAFEF00D && more.ram[kData - kRam + 0x14] == 0x0D);
    CHECK(more.mem32(kData + 0x16) == 0x9A99F00D);
    CHECK(more.r(4) == kData + 0x28 && more.mem32(kData + 0x28) == 0xCAFEF00D);
    CHECK(more.r(5) == kData + 0x2A && more.ram[kData - kRam + 0x2C] == 0x0D && more.ram[kData - kRam + 0x2D] == 0xF0);
    CHECK(more.r(6) == kData + 0x30 && more.ram[kData - kRam + 0x30] == 0x0D);
    CHECK(more.mem32(kData + 0x20) == 0xCAFEF00D);
}

TEST(cortexm_load_and_store_several) {
    Rig rig;
    fill(rig);
    program(rig,
            [](Asm& a) {
                a.ldm(1, 0x0C);                             // r1 moves
                a.ldm(4, 0x30);                             // r4 is in the list: it takes the loaded word
                a.multiple(true, false, 6, false, 0x0C00);  // LDM.W without writeback: r10, r11
                a.multiple(true, true, 7, true, 0x0300);    // LDMDB: r8, r9
            },
            {{1, kData}, {4, kData + 8}, {6, kData + 16}, {7, kData + 8}});
    CHECK(rig.r(2) == 0x84838281 && rig.r(3) == 0x88878685 && rig.r(1) == kData + 8);
    CHECK(rig.r(4) == 0x8C8B8A89 && rig.r(5) == 0x908F8E8D);
    CHECK(rig.r(10) == 0x94939291 && rig.r(11) == 0x98979695 && rig.r(6) == kData + 16);
    CHECK(rig.r(8) == 0x84838281 && rig.r(9) == 0x88878685 && rig.r(7) == kData);
    Rig more;
    program(more,
            [](Asm& a) {
                a.stm(1, 0x0E);                             // r1 is the lowest: its old value is stored
                a.multiple(false, false, 4, true, 0x000C);  // STM.W
                a.multiple(false, true, 5, true, 0x000C);   // STMDB
                a.multiple(false, false, 6, false, 0x000C);
            },
            {{1, kData}, {2, 2}, {3, 3}, {4, kData + 16}, {5, kData + 40}, {6, kData + 48}});
    CHECK(more.mem32(kData) == kData && more.mem32(kData + 4) == 2 && more.mem32(kData + 8) == 3);
    CHECK(more.r(1) == kData + 12 && more.r(4) == kData + 24 && more.mem32(kData + 20) == 3);
    CHECK(more.r(5) == kData + 32 && more.mem32(kData + 32) == 2 && more.mem32(kData + 36) == 3);
    CHECK(more.r(6) == kData + 48 && more.mem32(kData + 52) == 3);
}

TEST(cortexm_push_pop_and_sp) {
    Rig rig;
    program(rig,
            [](Asm& a) {
                a.push(0x03, true);  // r0, r1, lr
                a.str_sp(2, 4);      // over r1
                a.ldr_sp(3, 4);
                a.add_from_sp(4, 8);
                a.sub_sp(16);
                a.mov(5, 13);
                a.add_sp(16);
                a.pop(0xC0);  // r6, r7
                a.pop(0x01);
                a.multiple(false, true, 13, true, 0x4100);              // PUSH.W {r8, lr}
                a.multiple(true, false, 13, true, 0x1200);              // POP.W {r9, r12}
                a.ls_imm8(false, kWord, false, 2, 13, -4, true, true);  // PUSH {r2}
                a.ls_imm8(true, kWord, false, 10, 13, 4, false, true);  // POP {r10}
                a.add(13, 1);                                           // SP + 0x103: the low bits stay 0
                a.mov(11, 13);
            },
            {{0, 10}, {1, 0x103}, {2, 12}, {8, 88}, {14, 0x1234}});
    CHECK(rig.r(3) == 12 && rig.r(4) == kStack - 12 + 8 && rig.r(5) == kStack - 12 - 16);
    CHECK(rig.r(6) == 10 && rig.r(7) == 12 && rig.r(0) == 0x1234);
    CHECK(rig.r(9) == 88 && rig.r(12) == 0x1234 && rig.r(10) == 12);
    CHECK(rig.r(13) == kStack + 0x100 && rig.r(11) == kStack + 0x100);
}

TEST(cortexm_load_and_store_double) {
    Rig rig;
    fill(rig);
    program(rig,
            [](Asm& a) {
                a.dual(true, 0, 1, 2, 8, true, false);
                a.dual(true, 3, 4, 5, -8, true, true);
                a.dual(true, 6, 7, 8, 16, false, true);
                a.dual(true, 9, 10, 15, 8, true, false);  // literal: at +12, Align(+16) + 8 = +24
                a.b(kMain + 32);                          // +16
                a.nop();
                a.nop();
                a.nop();
                a.word(0x01020304);
                a.word(0x05060708);  // +24
            },
            {{2, kData}, {5, kData + 16}, {8, kData + 32}});
    CHECK(rig.r(0) == 0x8C8B8A89 && rig.r(1) == 0x908F8E8D && rig.r(2) == kData);
    CHECK(rig.r(3) == 0x8C8B8A89 && rig.r(4) == 0x908F8E8D && rig.r(5) == kData + 8);
    CHECK(rig.r(6) == 0xA4A3A2A1 && rig.r(7) == 0xA8A7A6A5 && rig.r(8) == kData + 48);
    CHECK(rig.r(9) == 0x01020304 && rig.r(10) == 0x05060708);
    Rig more;
    program(more,
            [](Asm& a) {
                a.dual(false, 0, 1, 2, 0, true, false);
                a.dual(false, 0, 1, 3, -8, true, true);
                a.dual(false, 1, 1, 4, 8, false, true);
            },
            {{0, 100}, {1, 101}, {2, kData}, {3, kData + 24}, {4, kData + 32}});
    CHECK(more.mem32(kData) == 100 && more.mem32(kData + 4) == 101);
    CHECK(more.mem32(kData + 16) == 100 && more.mem32(kData + 20) == 101 && more.r(3) == kData + 16);
    CHECK(more.mem32(kData + 32) == 101 && more.mem32(kData + 36) == 101 && more.r(4) == kData + 40);
}

// ---------------------------------------------------------------- flow

// Whether B<c>, B<c>.W and an IT block agree on each condition, for every setting of the flags
// that subtraction of small numbers can give.
TEST(cortexm_conditions) {
    // lhs, rhs, and the flags of lhs - rhs
    const std::uint32_t pairs[][3] = {
        {0, 0, kZ | kC}, {1, 0, kC}, {0, 1, kN}, {0x80000000, 1, kC | kV}, {0x7FFFFFFF, 0xFFFFFFFF, kN | kV}};
    for (const auto& pair : pairs) {
        const bool n = pair[2] & kN;
        const bool z = pair[2] & kZ;
        const bool c = pair[2] & kC;
        const bool v = pair[2] & kV;
        const bool holds[14] = {z,  !z,      c,       !c,     n,      !n,           v,
                                !v, c && !z, !c || z, n == v, n != v, !z && n == v, z || n != v};
        for (unsigned cond = 0; cond < 14; cond++) {
            Rig rig;
            program(rig,
                    [&](Asm& a) {
                        a.movs(3, 1);
                        a.movs(4, 1);
                        a.movs(5, 0);
                        a.alu(kCMP, 1, 2);
                        a.b_cond(static_cast<Cond>(cond), a.here() + 4);
                        a.movs(3, 0);
                        a.alu(kCMP, 1, 2);
                        a.b_cond_w(static_cast<Cond>(cond), a.here() + 6);
                        a.movs(4, 0);
                        a.alu(kCMP, 1, 2);
                        a.it(static_cast<Cond>(cond));
                        a.movs(5, 1);
                    },
                    {{1, pair[0]}, {2, pair[1]}});
            const std::uint32_t want = holds[cond];
            CHECK(rig.r(3) == want && rig.r(4) == want && rig.r(5) == want);
        }
    }
}

TEST(cortexm_branches_and_calls) {
    Rig rig;
    program(rig, [](Asm& a) {
        a.movs(0, 0);
        a.b(kMain + 8);  // +2
        a.movs(0, 1);
        a.movs(0, 1);
        a.bl(kMain + 0x40);  // +8
        a.mov(1, 14);        // +12: back from the call
        a.load32(3, (kMain + 0x50) | 1);
        a.blx(3);  // +22
        a.load32(3, (kMain + 0x60) | 1);
        a.bx(3);  // +32
        while (a.here() < kMain + 0x40)
            a.bkpt();
        a.movs(4, 4);
        a.bx(14);  // +0x40
        while (a.here() < kMain + 0x50)
            a.bkpt();
        a.mov(2, 14);
        a.mov(15, 2);  // +0x50: MOV PC returns
        while (a.here() < kMain + 0x60)
            a.bkpt();
        a.movs(5, 5);
        a.b_w(kMain + 0x70);
        while (a.here() < kMain + 0x70)
            a.bkpt();
    });
    CHECK(rig.r(0) == 0 && rig.r(4) == 4 && rig.r(5) == 5);
    CHECK(rig.r(1) == ((kMain + 12) | 1) && rig.r(2) == ((kMain + 24) | 1));
    // CBZ and CBNZ, taken and not.
    Rig more;
    program(more,
            [](Asm& a) {
                a.movs(2, 0);
                a.movs(3, 0);
                a.cbz(0, a.here() + 4);
                a.adds8(2, 1);  // taken: skips
                a.cbz(1, a.here() + 4);
                a.adds8(2, 2);  // not taken
                a.cbz(0, a.here() + 4, true);
                a.adds8(3, 1);  // not taken
                a.cbz(1, a.here() + 4, true);
                a.adds8(3, 2);             // taken
                a.cbz(0, a.here() + 100);  // a far one: the upper bit of the offset
                while (a.here() < kMain + 0x78)
                    a.bkpt();
            },
            {{0, 0}, {1, 1}});
    CHECK(more.r(2) == 2 && more.r(3) == 1);
    // Branches into the PC: LDR, ADD, POP, LDM.
    Rig loads;
    loads.poke(kData, (kMain + 0x40) | 1);
    loads.poke(kData + 4, (kMain + 0x50) | 1);
    program(loads,
            [](Asm& a) {
                a.ls_imm12(true, kWord, false, 15, 1, 0);  // LDR PC
                while (a.here() < kMain + 0x40)
                    a.bkpt();
                a.movs(4, 1);
                a.load32(0, kData + 4);
                a.mov(13, 0);
                a.pop(0, true);  // POP {PC}
                while (a.here() < kMain + 0x50)
                    a.bkpt();
                a.movs(5, 2);
                a.movs(6, 4);
                a.add(15, 6);  // ADD PC, r6: PC + 4 + 4
                a.bkpt();
                a.bkpt();
                a.bkpt();
            },
            {{1, kData}});
    CHECK(loads.r(4) == 1 && loads.r(5) == 2 && loads.r(13) == kData + 8);
}

TEST(cortexm_if_then) {
    Rig rig;
    program(rig, [](Asm& a) {
        a.movs(0, 0);
        a.movs(1, 0);
        a.movs(2, 0);
        a.movs(3, 0);
        a.cmp(0, 0);  // EQ
        a.it(EQ, "TEE");
        a.movs(0, 1);   // runs; a 16-bit instruction sets no flags in a block
        a.adds8(1, 2);  // runs
        a.movs(2, 3);   // not
        a.movs(3, 4);   // not
    });
    CHECK(rig.r(0) == 1 && rig.r(1) == 2 && rig.r(2) == 0 && rig.r(3) == 0);
    CHECK(rig.nzcv() == (kZ | kC));
    // A comparison inside a block changes what follows; a wide S form sets flags there too.
    Rig more;
    program(more, [](Asm& a) {
        a.movs(0, 0);
        a.movs(1, 0);
        a.movs(2, 0);
        a.cmp(0, 0);
        a.it(EQ, "TT");
        a.cmp(0, 1);   // runs, now NE
        a.movs(1, 1);  // not
        a.movs(2, 1);  // not
        a.cmp(0, 0);
        a.it(EQ, "T");
        a.dp_imm(ADD, true, 1, 1, 0);   // ADDS.W r1, #0 with r1 = 0: Z, C clear
        a.dp_imm(ADD, false, 2, 2, 1);  // still EQ
        a.it(NE, "E");
        a.b(a.here() + 4);  // not
        a.b(a.here() + 4);  // the last: runs
        a.bkpt();
        a.it(NE);
        a.bl(kMain + 0x80);  // not, and a wide instruction is skipped whole
        a.movs(3, 7);
    });
    CHECK(more.r(1) == 0 && more.r(2) == 1 && more.r(3) == 7);
    // The branches that may not be in a block, or not before its end.
    const auto unknown = [](auto&& body, std::uint32_t at) { stops("unknown instruction", body, at); };
    unknown(
        [](Asm& a) {
            a.it(AL, "T");
            a.b(a.here());
            a.nop();
        },
        2);
    unknown(
        [](Asm& a) {
            a.cmp(0, 0);
            a.it(EQ, "T");
            a.b(a.here());
            a.nop();
        },
        4);
    unknown(
        [](Asm& a) {
            a.it(AL);
            a.b_cond(EQ, a.here());
        },
        2);
    unknown(
        [](Asm& a) {
            a.it(AL);
            a.b_cond_w(EQ, a.here());
        },
        2);
    unknown(
        [](Asm& a) {
            a.it(AL);
            a.cbz(0, a.here() + 8);
        },
        2);
    unknown(
        [](Asm& a) {
            a.it(AL);
            a.it(AL);
        },
        2);
    unknown(
        [](Asm& a) {
            a.it(AL);
            a.cpsid();
        },
        2);
    unknown(
        [](Asm& a) {
            a.it(AL);
            a.shift_imm(LSL, 0, 1, 0);
        },
        2);
    stops(
        "guest failure",
        [](Asm& a) {
            a.cmp(0, 1);
            a.it(EQ);
            a.bkpt();
        },
        4);  // BKPT takes no condition
}

// ---------------------------------------------------------------- what stops

TEST(cortexm_unknown_encodings) {
    const std::vector<std::pair<unsigned, unsigned>> narrow_and_wide = {
        {0xDE00, 0},      {0xDF00, 0},      {0xBA00, 0},      {0xBF10, 0},      {0xBF40, 0},      {0xB650, 0},
        {0xB661, 0},      {0xC103, 0},      {0x4704, 0},      {0xE8D0, 0xF000}, {0xF3EF, 0x8000}, {0xF380, 0x8800},
        {0xE850, 0x0F00}, {0xE840, 0x0000}, {0xFBA0, 0x0100}, {0xFBE0, 0x0100}, {0xEE30, 0x0A00}, {0xED90, 0x0A00},
        {0xF850, 0x1E00}, {0xF3BF, 0x8F5F}, {0xFAB1, 0xF181}, {0xF341, 0x0007}, {0xF3C1, 0x0007}, {0xF890, 0xF000},
        {0xF3AF, 0x8001}, {0xF3AF, 0x8004}, {0xF7F0, 0xA000}, {0xFA01, 0xF081}, {0xFB10, 0x0000}, {0xEAC0, 0x0000},
        {0xF000, 0xC000}, {0xF1A0, 0x0F00}, {0xF44F, 0x0D00}, {0xEA4F, 0x0F01}, {0xF8C0, 0xF000}, {0xE8BD, 0x2000},
        {0xE92D, 0x8001}, {0xF830, 0xF000}};
    for (const auto& [first, second] : narrow_and_wide) {
        Rig rig;
        rig.main([&](Asm& a) {
            a.nop();
            a.h(first);
            if (first >= 0xE800)
                a.h(second);
            a.wfi();
        });
        rig.cpu.run(100);
        if (!rig.diag.stopped() || rig.diag.report().kind != "unknown instruction" || rig.diag.report().pc != kMain + 2)
            throw TestFailure("ran the encoding number " + std::to_string(first));
        // Nothing of the encoding in the report.
        CHECK(rig.diag.report().detail == "not an instruction this processor runs here");
    }
}

TEST(cortexm_faults) {
    stops("guest failure", [](Asm& a) { a.bkpt(3); });
    stops("guest failure", [](Asm& a) { a.ldm(1, 0x0C); }, 0, {{1, kData + 2}});
    stops("guest failure", [](Asm& a) { a.stm(1, 0x0C); }, 0, {{1, kData + 2}});
    stops("guest failure", [](Asm& a) { a.dual(true, 0, 1, 2, 0, true, false); }, 0, {{2, kData + 2}});
    stops("guest failure", [](Asm& a) { a.dual(false, 0, 1, 2, 0, true, false); }, 0, {{2, kData + 2}});
    stops("guest failure", [](Asm& a) { a.bx(1); }, 0, {{1, kMain}});
    stops("guest failure", [](Asm& a) { a.blx(1); }, 0, {{1, kMain}});
    stops("unmapped access", [](Asm& a) { a.pop(0, true); });  // the top of the RAM is beyond
    stops("guest failure", [](Asm& a) { a.ldr(0, 1); }, 0, {{1, kDevice + 1}});
    stops("guest failure", [](Asm& a) { a.str(0, 1); }, 0, {{1, kDevice + 2}});
    stops("unmapped access", [](Asm& a) { a.ldr(0, 1); }, 0, {{1, 0x10000000}});
    stops("unmapped access", [](Asm& a) { a.str(0, 1); }, 0, {{1, kRam + 0x5000}});
    stops("guest failure", [](Asm& a) { a.ldr(0, 1); }, 0, {{1, kRam + 0x4FFE}});
    stops("unmapped access", [](Asm& a) { a.ldr(0, 1); }, 0, {{1, kDevice + 0x800}});
    stops("unmapped access", [](Asm& a) { a.ldr(0, 1); }, 0, {{1, 0x22000000}});
    stops("unmapped access", [](Asm& a) { a.str(0, 1); }, 0, {{1, 0x22000000}});
    for (const std::uint32_t target : {kDevice, 0x08010000u, 0x22000000u, 0x42000000u}) {
        Rig rig;
        rig.main([](Asm& a) { a.bx(1); });
        rig.cpu.set_reg(1, target | 1);
        rig.cpu.run(100);
        CHECK(rig.diag.stopped() && rig.diag.report().kind == "unmapped access" && rig.diag.report().pc == target);
    }
    // A stopped run stays stopped.
    Rig rig;
    rig.main([](Asm& a) {
        a.bkpt();
        a.nop();
    });
    CHECK(rig.cpu.run(100).reason == StopReason::Fault);
    const RunResult after = rig.cpu.run(100);
    CHECK(after.reason == StopReason::Fault && after.cycles == 0 && rig.cpu.instructions() == 1);
}

TEST(cortexm_code_in_ram_and_flash) {
    Rig rig;
    Asm in_ram(kRam + 0x1000);
    in_ram.movs(0, 9);
    in_ram.bx(14);
    rig.load(in_ram);
    program(rig, [](Asm& a) { a.blx(1); }, {{1, (kRam + 0x1000) | 1}});
    CHECK(rig.r(0) == 9);
    // Writes to the flash go to the bus, and a change of it must be told.
    Rig flash;
    flash.main([](Asm& a) {
        a.strh(0, 1);
        a.str(0, 1, 4);
        a.movw(2, 1);
        a.wfe();
    });
    flash.cpu.set_reg(1, kFlash + 0x8000);
    flash.cpu.set_reg(0, 0xABCD1234);
    flash.halt();
    CHECK(flash.programmed->seen.size() == 2);
    CHECK((flash.programmed->seen[0] == std::array<std::uint32_t, 3>{0x8000, 2, 0x1234}));
    CHECK((flash.programmed->seen[1] == std::array<std::uint32_t, 3>{0x8004, 4, 0xABCD1234}));
    CHECK(flash.r(2) == 1);
    // The second half of the MOVW, then its first: each is enough to drop what was kept.
    const std::uint32_t movw = kMain + 4;
    flash.flash[movw - kFlash + 2] = 2;  // imm8
    flash.cpu.flash_changed(movw + 2, 2);
    flash.cpu.set_reg(15, movw);
    flash.cpu.wake_event();
    flash.halt();
    CHECK(flash.r(2) == 2);
    flash.flash[movw - kFlash] = 0x41;  // imm4 = 1: 0x1002
    flash.cpu.flash_changed(movw, 1);
    flash.cpu.set_reg(15, movw);
    flash.cpu.wake_event();
    flash.halt();
    CHECK(flash.r(2) == 0x1002);
}

// ---------------------------------------------------------------- the peripherals' side

TEST(cortexm_bit_band) {
    Rig rig;
    rig.dev->words[1] = 0x100;
    program(rig,
            [](Asm& a) {
                a.str(2, 1);  // sets bit 3 of the word at +4
                a.ldr(3, 1);
                a.ldr(4, 1, 4 * 4);  // bit 7
                a.ldr(5, 1, 4 * 5);  // bit 8
                a.str(6, 1, 4 * 5);  // clears it: only bit 0 of what is written counts
            },
            {{1, 0x42000000 + 4 * 32 + 3 * 4}, {2, 0xFFFFFFFF}, {6, 2}});
    CHECK(rig.r(3) == 1 && rig.r(4) == 0 && rig.r(5) == 1 && rig.dev->words[1] == 0x08);
    CHECK((rig.dev->log == std::vector<std::string>{"r4/4", "w4/4", "r4/4", "r4/4", "r4/4", "r4/4", "w4/4"}));
}

TEST(cortexm_ends_a_run) {
    Rig rig;
    rig.dev->end_on_write = true;
    rig.main([](Asm& a) {
        a.str(0, 1);
        a.str(0, 1);
        a.wfi();
    });
    rig.cpu.set_reg(1, kDevice);
    RunResult result = rig.run();
    CHECK(result.reason == StopReason::Requested && rig.cpu.pc() == kMain + 2);
    result = rig.run();
    CHECK(result.reason == StopReason::Requested && rig.cpu.pc() == kMain + 4);
    CHECK(rig.run().reason == StopReason::Sleep);
}

// ---------------------------------------------------------------- cycles and slices

TEST(cortexm_cycles) {
    Rig rig;
    rig.main([](Asm& a) {
        a.movs(0, 1);                           // 1
        a.ldr(2, 1);                            // 2
        a.str(2, 1, 4);                         // 1
        a.reg_offset(kSTR, 2, 1, 0);            // 2
        a.push(0x07);                           // 4
        a.pop(0x38);                            // 4
        a.dual(true, 2, 3, 1, 0, true, false);  // 3
        a.mla(2, 3, 4, 5);                      // 2
        a.mul(2, 3, 4);                         // 1
        a.cmp(0, 1);                            // 1
        a.b_cond(NE, a.here() + 4);             // 1, not taken
        a.b_cond(EQ, a.here() + 4);             // 3, taken
        a.nop();
        a.it(NE);            // 1
        a.ldr(2, 1);         // 1, skipped
        a.bl(a.here() + 4);  // 3
        a.wfi();             // 1
    });
    rig.cpu.set_reg(1, kData);
    const RunResult result = rig.run();
    CHECK(result.reason == StopReason::Sleep && result.cycles == 31 && rig.cpu.instructions() == 16);
    CHECK(rig.cpu.run(10).cycles == 0);
    // A budget ends the run after the instruction that uses it up.
    Rig loop;
    loop.main([](Asm& a) { a.forever(); });
    CHECK(loop.run(1).cycles == 3 && loop.run(0).cycles == 3 && loop.run(10).cycles == 12);
    CHECK(loop.run(10).reason == StopReason::Budget);
}

// The same whether it runs at once or instruction by instruction, interrupts included.
TEST(cortexm_slices) {
    const auto set_up = [](Rig& rig) {
        rig.handler(15, [](Asm& a) {
            a.load32(0, kData);
            a.ldr(1, 0);
            a.adds8(1, 1);
            a.str(1, 0);
            a.bx(14);
        });
        rig.main([](Asm& a) {
            a.load32(0, 0xE000E014);
            a.movs(1, 61);
            a.str(1, 0);
            a.movs(1, 7);
            a.subs8(0, 4);
            a.str(1, 0);
            a.movs(2, 0);
            const std::uint32_t top = a.here();
            a.adds8(2, 1);
            a.cmp(2, 200);
            a.b_cond(NE, top);
            a.wfi();
        });
    };
    Rig whole;
    Rig parts;
    set_up(whole);
    set_up(parts);
    std::uint64_t used = 0;
    std::uint64_t total = 0;
    for (unsigned k = 0; k < 100000 && !(whole.cpu.sleeping() && whole.cpu.instructions() > 100); k++)
        used += whole.run().cycles;
    for (unsigned k = 0; k < 100000 && !(parts.cpu.sleeping() && parts.cpu.instructions() > 100); k++)
        total += parts.run(1).cycles;
    CHECK(used == total && whole.ram == parts.ram && whole.r(2) == 200 && parts.r(2) == 200);
    CHECK(whole.mem32(kData) > 5 && whole.cpu.instructions() == parts.cpu.instructions());
}

// ---------------------------------------------------------------- exceptions

constexpr std::uint32_t kIser = 0xE000E100, kIcpr = 0xE000E280, kIpr = 0xE000E400, kAircr = 0xE000ED0C;

// Writes a word of a system register; uses r0 and r1.
void set_word(Asm& a, std::uint32_t address, std::uint32_t value) {
    a.load32(0, address);
    a.load32(1, value);
    a.str(1, 0);
}
// Appends a byte to the record at kData + 4, whose length is at kData; uses r0 to r2.
void note(Asm& a, char what) {
    a.load32(0, kData);
    a.ldr(1, 0);
    a.movs(2, static_cast<unsigned char>(what));
    a.adds(1, 1, 0);
    a.strb(2, 1, 4);
    a.subs(1, 1, 0);
    a.adds8(1, 1);
    a.str(1, 0);
}
std::string record(const Rig& rig) {
    std::string out;
    for (std::uint32_t k = 0; k < rig.mem32(kData); k++)
        out.push_back(static_cast<char>(rig.ram[kData - kRam + 4 + k]));
    return out;
}
// What the program writes to the test device's line registers.
constexpr std::uint32_t kRaise = 0xF00, kLower = 0xF04, kPulse = 0xF08;
void line_write(Asm& a, std::uint32_t what, unsigned line) {
    a.load32(0, kDevice + what);
    a.movs(1, line);
    a.str(1, 0);
}
void raise(Asm& a, unsigned line) { line_write(a, kPulse, line); }

TEST(cortexm_entry_and_return) {
    Rig rig;
    rig.handler(16 + 6, [](Asm& a) {
        a.nop();
        a.movs(0, 0);
        a.movs(1, 0);
        a.movs(2, 0);
        a.movs(3, 0);
        a.mov(12, 0);
        a.cmp(0, 0);
        a.bx(14);
    });
    rig.main([](Asm& a) {
        set_word(a, kIser, 1u << 6);
        a.cmp(0, 0);
        a.load32(0, 0x100);
        a.load32(1, 0x101);
        a.load32(2, 0x102);
        a.load32(3, 0x103);
        a.load32(4, 0x10C);
        a.mov(12, 4);
        a.load32(4, 0x10E);
        a.mov(14, 4);
        a.movs(4, 1);
        a.subs8(4, 2);  // N
        a.forever();
    });
    rig.run(60);
    const std::uint32_t at = rig.cpu.pc();
    rig.cpu.set_reg(13, kStack - 4);  // not 8-byte aligned
    rig.cpu.set_irq(6, true);
    rig.cpu.set_irq(6, false);
    const RunResult entry = rig.run(1);
    CHECK(entry.cycles == 13);  // 12 and the NOP
    const std::uint32_t frame = kStack - 0x28;
    CHECK(rig.r(13) == frame && rig.r(14) == 0xFFFFFFF9 && (rig.cpu.xpsr() & 0x1FF) == 22);
    CHECK(rig.cpu.pc() == kHandlers + 0x80 * 22 + 2);
    const std::uint32_t words[8] = {0x100, 0x101, 0x102, 0x103, 0x10C, 0x10E, at, 0x81000200};  // N, T, padded
    for (unsigned k = 0; k < 8; k++)
        CHECK(rig.mem32(frame + 4 * k) == words[k]);
    rig.step(6);
    const RunResult back = rig.run(1);
    CHECK(back.cycles == 13 && rig.cpu.pc() == at && rig.r(13) == kStack - 4);  // BX and 12
    CHECK(rig.r(0) == 0x100 && rig.r(1) == 0x101 && rig.r(2) == 0x102 && rig.r(3) == 0x103);
    CHECK(rig.r(12) == 0x10C && rig.r(14) == 0x10E && rig.nzcv() == kN && (rig.cpu.xpsr() & 0x1FF) == 0);
}

// An interrupt in the middle of an IT block: the handler runs without it, and it goes on after.
TEST(cortexm_interrupted_if_then) {
    Rig rig;
    rig.handler(16, [](Asm& a) {
        a.movs(5, 1);  // the block is not the handler's: this runs and sets flags
        a.cmp(5, 2);
        a.bx(14);
    });
    rig.main([](Asm& a) {
        set_word(a, kIser, 1);
        a.movs(4, 0);
        a.movs(5, 0);
        a.load32(2, kDevice + kPulse);
        a.movs(3, 0);
        a.cmp(4, 0);
        a.it(EQ, "TT");
        a.str(3, 2);  // raises line 0
        a.adds8(4, 1);
        a.adds8(4, 2);
        a.wfi();
    });
    rig.halt();
    CHECK(rig.r(4) == 3 && rig.r(5) == 1 && rig.nzcv() == (kZ | kC));
}

// Two lines; `first` raises `second` in the middle. What the record shows.
std::string nesting(std::uint32_t first_priority, std::uint32_t second_priority, unsigned group) {
    Rig rig;
    rig.handler(16 + 6, [](Asm& a) {
        a.push(0, true);
        note(a, 'a');
        raise(a, 7);
        note(a, 'c');
        a.pop(0, true);  // a return by POP
    });
    rig.handler(16 + 7, [](Asm& a) {
        note(a, 'b');
        a.mov(6, 14);
        a.bx(14);
    });
    program(rig, [&](Asm& a) {
        set_word(a, kAircr, 0x05FA0000 | group << 8);
        set_word(a, kIpr + 4, first_priority << 16 | second_priority << 24);
        set_word(a, kIser, 0xC0);
        raise(a, 6);
    });
    // The second handler returns to the first, or to the thread.
    CHECK(rig.r(6) == (record(rig) == "abc" ? 0xFFFFFFF1 : 0xFFFFFFF9));
    CHECK(rig.r(13) == kStack);
    return record(rig);
}

TEST(cortexm_priorities_and_nesting) {
    CHECK(nesting(0x80, 0x40, 0) == "abc");
    CHECK(nesting(0x40, 0x80, 0) == "acb");
    CHECK(nesting(0x80, 0x80, 0) == "acb");  // equal does not preempt
    CHECK(nesting(0xA0, 0x90, 0) == "abc");
    CHECK(nesting(0xA0, 0x90, 5) == "acb");  // PRIGROUP 5: two bits of group, the same here
    CHECK(nesting(0x80, 0x40, 5) == "abc");
    CHECK(nesting(0x80, 0x00, 7) == "acb");  // no group bits at all
    CHECK(nesting(0x8F, 0x80, 0) == "acb");  // only the upper four bits are there
}

// Both pending at once: the lower priority value first, and of equals the lower number, the
// second entered without unstacking.
TEST(cortexm_pending_together) {
    for (const auto& [ipr, order] :
         {std::pair<std::uint32_t, const char*>{0x40400000, "ab"}, {0x40800000, "ba"}, {0x80400000, "ab"}}) {
        Rig rig;
        rig.handler(16 + 6, [](Asm& a) {
            note(a, 'a');
            a.bx(14);
        });
        rig.handler(16 + 7, [](Asm& a) {
            note(a, 'b');
            a.bx(14);
        });
        program(rig, [&](Asm& a) {
            set_word(a, kIpr + 4, ipr);
            a.cpsid();
            raise(a, 7);
            raise(a, 6);
            set_word(a, kIser, 0xC0);
            a.cpsie();
        });
        CHECK(record(rig) == order && rig.r(13) == kStack);
    }
    Rig rig;
    rig.handler(16 + 6, [](Asm& a) { a.bx(14); });
    rig.handler(16 + 7, [](Asm& a) { a.bx(14); });
    rig.main([](Asm& a) {
        set_word(a, kIser, 0xC0);
        a.forever();
    });
    rig.step(5);
    for (const unsigned line : {6u, 7u}) {
        rig.cpu.set_irq(line, true);
        rig.cpu.set_irq(line, false);
    }
    CHECK(rig.run(1).cycles == 12 + 1 + 6);  // in, BX, the chain
    CHECK((rig.cpu.xpsr() & 0x1FF) == 23 && rig.r(14) == 0xFFFFFFF9 && rig.r(13) == kStack - 0x20);
    CHECK(rig.run(1).cycles == 1 + 12);
    CHECK((rig.cpu.xpsr() & 0x1FF) == 0 && rig.r(13) == kStack);
}

TEST(cortexm_lines_and_masks) {
    // A line that stays high is pending again when its handler returns.
    Rig rig;
    rig.handler(16 + 42, [](Asm& a) {
        note(a, 'x');
        a.load32(0, kData);
        a.ldr(1, 0);
        a.cmp(1, 3);
        a.it(NE);
        a.bx(14);
        line_write(a, kLower, 42);
        a.bx(14);
    });
    program(rig, [](Asm& a) {
        set_word(a, kIser + 4, 1u << 10);
        line_write(a, kRaise, 42);
    });
    CHECK(record(rig) == "xxx");
    // Not enabled, or held back by PRIMASK, it waits; ICPR drops it, unless the line is still high.
    const auto held = [](bool enable, bool clear, bool high, bool masked) {
        Rig r;
        r.handler(16 + 3, [](Asm& a) {
            note(a, 'x');
            line_write(a, kLower, 3);
            a.bx(14);
        });
        r.main([&](Asm& a) {
            if (masked)
                a.cpsid();
            line_write(a, high ? kRaise : kPulse, 3);
            if (clear)
                set_word(a, kIcpr, 8);
            if (enable)
                set_word(a, kIser, 8);
            a.forever();  // a WFI would not wait for what PRIMASK holds back
        });
        r.run(200);
        return record(r);
    };
    CHECK(held(true, false, false, false) == "x");  // a pulse is remembered
    CHECK(held(false, false, false, false).empty());
    CHECK(held(true, false, false, true).empty());
    CHECK(held(true, true, false, false).empty());
    CHECK(held(true, true, true, false) == "x");
    // ICER takes the enable away again; the registers read back.
    Rig back;
    back.handler(16 + 3, [](Asm& a) {
        note(a, 'x');
        a.bx(14);
    });
    program(back, [](Asm& a) {
        set_word(a, kIser, 0x0C);
        set_word(a, kIser + 4, 2);
        set_word(a, 0xE000E180, 0x08);
        a.load32(0, kIser);
        a.ldr(3, 0);
        a.ldr(4, 0, 4);
        raise(a, 3);
        a.load32(0, kIcpr);
        a.ldr(5, 0);
        a.load32(0, kIpr);
        a.load32(1, 0x00345678);
        a.str(1, 0, 40);
        a.ldr(6, 0, 40);
        a.ls_imm12(true, kByte, false, 7, 0, 1);
        a.ls_imm12(false, kByte, false, 1, 0, 1);
        a.ls_imm12(true, kByte, false, 8, 0, 1);
    });
    CHECK(record(back).empty() && back.r(3) == 0x04 && back.r(4) == 2 && back.r(5) == 0x08);
    CHECK(back.r(6) == 0x00305070 && back.r(7) == 0 && back.r(8) == 0x70);
}

TEST(cortexm_primask_in_a_handler) {
    Rig rig;
    rig.handler(16, [](Asm& a) {
        a.push(0, true);
        a.cpsid();
        raise(a, 1);
        note(a, 'a');
        a.cpsie();
        note(a, 'c');
        a.pop(0, true);
    });
    rig.handler(16 + 1, [](Asm& a) {
        note(a, 'b');
        a.bx(14);
    });
    program(rig, [](Asm& a) {
        set_word(a, kIpr, 0x0080);  // line 0 at 0x80, line 1 at 0
        set_word(a, kIser, 3);
        raise(a, 0);
    });
    CHECK(record(rig) == "abc");
}

TEST(cortexm_bad_returns) {
    const auto with = [](std::uint32_t value) {
        Rig rig;
        rig.handler(16, [&](Asm& a) {
            a.load32(0, value);
            a.bx(0);
        });
        rig.main([](Asm& a) {
            set_word(a, kIser, 1);
            raise(a, 0);
            a.wfi();
        });
        rig.cpu.run(1000);
        return rig.diag.stopped() && rig.diag.report().kind == "guest failure";
    };
    CHECK(with(0xFFFFFFFD));  // the process stack
    CHECK(with(0xFFFFFFF1));  // to a handler, with none below
    CHECK(with(0xFFFFFFE9));
    CHECK(with(kMain));  // ARM state
    // A frame that says it was a handler, returned to as a thread.
    Rig rig;
    rig.handler(16, [](Asm& a) {
        a.load32(0, 0x01000016);
        a.str_sp(0, 28);
        a.bx(14);
    });
    rig.main([](Asm& a) {
        set_word(a, kIser, 1);
        raise(a, 0);
        a.wfi();
    });
    rig.cpu.run(1000);
    CHECK(rig.diag.stopped() && rig.diag.report().kind == "guest failure");
    // A value of that form is an ordinary address in a thread.
    Rig thread;
    thread.main([](Asm& a) {
        a.load32(0, 0xFFFFFFF9);
        a.bx(0);
    });
    thread.cpu.run(100);
    CHECK(thread.diag.stopped() && thread.diag.report().kind == "unmapped access");
}

// ---------------------------------------------------------------- SysTick and sleep

constexpr std::uint32_t kSysTick = 0xE000E010, kScr = 0xE000ED10;

// Starts SysTick with this reload and control, then does `after`.
template <typename F>
void ticking(Rig& rig, std::uint32_t reload, std::uint32_t control, const F& after) {
    rig.handler(15, [](Asm& a) {
        note(a, 't');
        a.bx(14);
    });
    rig.main([&](Asm& a) {
        set_word(a, kSysTick + 4, reload);
        set_word(a, kSysTick + 8, 0);
        a.load32(0, kSysTick);
        a.movs(1, control);
        a.str(1, 0);
        after(a);
    });
}

TEST(cortexm_systick) {
    Rig rig;
    ticking(rig, 99, 7, [](Asm& a) {
        a.ldr(2, 0, 8);  // the count, one cycle on
        a.wfi();         // two more
        a.ldr(3, 0);     // CSR: COUNTFLAG
        a.ldr(4, 0);     // cleared by the read
        a.wfi();
    });
    CHECK(rig.cpu.cycles_to_systick() == UINT64_MAX);
    CHECK(rig.run().reason == StopReason::Sleep);
    CHECK(rig.r(2) == 99);
    CHECK(rig.cpu.cycles_to_systick() == 100 - 1 - 2 - 1);  // the STR, the LDR, the WFI
    rig.cpu.pass(95);
    CHECK(rig.cpu.sleeping() && rig.cpu.cycles_to_systick() == 1);
    rig.cpu.pass(1);
    CHECK(!rig.cpu.sleeping() && rig.cpu.cycles_to_systick() == 100);
    rig.halt();
    CHECK(record(rig) == "t" && rig.r(3) == 0x10007 && rig.r(4) == 7);
    // Many periods at once make one interrupt, and the next is in step.
    const std::uint64_t left = rig.cpu.cycles_to_systick();
    rig.cpu.pass(left + 1000 + 30);
    CHECK(rig.cpu.cycles_to_systick() == 70);
    // HCLK / 8.
    Rig slow;
    ticking(slow, 99, 3, [](Asm& a) {
        a.ldr(2, 0, 8);
        a.wfi();
    });
    slow.cpu.set_reg(2, 1);
    slow.run();
    CHECK(slow.r(2) == 0);  // cleared, and not yet loaded: the first tick is 8 cycles away
    CHECK(slow.cpu.cycles_to_systick() == 800 - 4);
    // Without TICKINT only the flag; with the counter off nothing moves.
    Rig quiet;
    ticking(quiet, 9, 5, [](Asm& a) {
        for (unsigned k = 0; k < 20; k++)
            a.nop();
        a.ldr(2, 0);
        a.movs(1, 0);
        a.str(1, 0);  // off
        a.ldr(3, 0, 8);
        a.nop();
        a.nop();
        a.nop();
        a.ldr(4, 0, 8);
        a.wfi();
    });
    CHECK(quiet.run().reason == StopReason::Sleep);
    CHECK(quiet.r(2) == 0x10005 && record(quiet).empty() && quiet.r(3) == quiet.r(4) && quiet.r(3) < 10);
    CHECK(quiet.cpu.cycles_to_systick() == UINT64_MAX);
    // The reload alone: with 0 the counter stays at 0.
    Rig stopped;
    ticking(stopped, 0, 7, [](Asm& a) {
        a.nop();
        a.ldr(2, 0, 8);
        a.wfi();
    });
    stopped.run();
    CHECK(stopped.r(2) == 0 && stopped.cpu.cycles_to_systick() == UINT64_MAX && record(stopped).empty());
}

TEST(cortexm_wait_for_interrupt) {
    Rig rig;
    rig.handler(16 + 5, [](Asm& a) {
        note(a, 'x');
        a.bx(14);
    });
    rig.main([](Asm& a) {
        set_word(a, kIser, 1u << 5);
        a.wfi();
        a.movs(3, 1);
        a.cpsid();
        a.wfi_w();
        a.movs(3, 2);
        a.forever();
    });
    CHECK(rig.run().reason == StopReason::Sleep && rig.cpu.sleeping() && !rig.cpu.deep_sleep());
    CHECK(rig.run().cycles == 0);
    rig.cpu.set_irq(4, true);  // not enabled
    rig.cpu.wake_event();      // not for WFI
    CHECK(rig.cpu.sleeping());
    rig.cpu.set_irq(5, true);
    rig.cpu.set_irq(5, false);
    CHECK(!rig.cpu.sleeping());
    CHECK(rig.run().reason == StopReason::Sleep && record(rig) == "x" && rig.r(3) == 1);
    // With PRIMASK it wakes, and does not take it.
    rig.cpu.set_irq(5, true);
    CHECK(!rig.cpu.sleeping());
    CHECK(rig.run(20).reason == StopReason::Budget && record(rig) == "x" && rig.r(3) == 2);
}

TEST(cortexm_wait_for_event) {
    Rig rig;
    rig.handler(16 + 5, [](Asm& a) { a.bx(14); });
    rig.main([](Asm& a) {
        set_word(a, kIser, 1u << 5);
        a.wfe();
        a.movs(3, 1);
        a.wfe_w();
        a.movs(3, 2);
        a.wfe();  // after the handler's return: falls through
        a.movs(3, 3);
        a.wfe();
        a.movs(3, 4);
        a.cpsid();
        a.wfe();
        a.movs(3, 5);
        a.forever();
    });
    CHECK(rig.run().reason == StopReason::Sleep && rig.cpu.sleeping());
    rig.cpu.wake_event();
    CHECK(!rig.cpu.sleeping());
    CHECK(rig.run().reason == StopReason::Sleep && rig.r(3) == 1);  // the event was used up
    rig.cpu.set_irq(5, true);
    rig.cpu.set_irq(5, false);
    CHECK(!rig.cpu.sleeping());
    // The entry and the return of the handler leave an event: one WFE falls through.
    CHECK(rig.run().reason == StopReason::Sleep && rig.r(3) == 3);
    rig.cpu.wake_event();
    CHECK(rig.run().reason == StopReason::Sleep && rig.r(3) == 4);
    rig.cpu.set_irq(5, true);
    CHECK(rig.cpu.sleeping());  // PRIMASK: a pending interrupt does not end a WFE
    rig.cpu.wake_event();
    rig.run(20);
    CHECK(rig.r(3) == 5);
    // An event before the WFE is kept.
    Rig early;
    early.main([](Asm& a) {
        a.wfe();
        a.movs(3, 1);
        a.wfi();
    });
    early.cpu.wake_event();
    early.halt();
    CHECK(early.r(3) == 1);
}

TEST(cortexm_deep_sleep) {
    Rig rig;
    ticking(rig, 99, 7, [](Asm& a) {
        set_word(a, kScr, 4);
        a.ldr(5, 0);
        a.wfi();
        a.movs(3, 1);
        a.wfi();
    });
    CHECK(rig.run().reason == StopReason::Sleep);
    CHECK(rig.cpu.sleeping() && rig.cpu.deep_sleep() && rig.r(5) == 4);
    CHECK(rig.cpu.cycles_to_systick() == UINT64_MAX);
    rig.cpu.pass(100000);
    CHECK(rig.cpu.sleeping() && record(rig).empty());
    rig.cpu.set_irq(40, true);
    CHECK(rig.cpu.sleeping());  // not enabled
}

TEST(cortexm_system_control) {
    Rig rig;
    program(rig, [](Asm& a) {
        a.load32(0, 0xE000ED08);
        a.ldr(2, 0);
        a.load32(1, kRam);
        a.str(1, 0);
        a.ldr(3, 0);
        set_word(a, kAircr, 0x05FA0300);
        a.load32(0, kAircr);
        a.ldr(4, 0);
        set_word(a, 0xE000ED1C, 0x80000000);  // SHPR2: SVCall
        set_word(a, 0xE000ED20, 0xF0000000);  // SHPR3: SysTick
        a.load32(0, 0xE000ED20);
        a.ldr(5, 0);
        a.ls_imm12(true, kByte, false, 6, 0, 3);
    });
    CHECK(rig.r(2) == kFlash && rig.r(3) == kRam && rig.r(4) == 0xFA050300);
    CHECK(rig.r(5) == 0xF0000000 && rig.r(6) == 0xF0);
    // The vectors come from where VTOR says.
    Rig moved;
    Asm handler(kMain + 0x100);
    handler.movs(7, 7);
    handler.bx(14);
    moved.load(handler);
    moved.poke(kRam + 0x200 + 4 * 16, handler.base | 1);
    program(moved, [](Asm& a) {
        set_word(a, 0xE000ED08, kRam + 0x200);
        set_word(a, kIser, 1);
        raise(a, 0);
    });
    CHECK(moved.r(7) == 7);
    // The priority of SysTick: held back by a handler that is as urgent.
    for (const std::uint32_t priority : {0x00u, 0x80u}) {
        Rig tick;
        tick.handler(16, [](Asm& a) {
            set_word(a, kSysTick + 4, 199);
            a.load32(0, kSysTick);
            a.movs(1, 7);
            a.str(1, 0);
            for (unsigned k = 0; k < 250; k++)
                a.nop();
            a.push(0, true);
            note(a, 'a');
            a.load32(0, kSysTick);
            a.movs(1, 0);
            a.str(1, 0);
            a.pop(0, true);
        });
        tick.handler(15, [](Asm& a) {
            note(a, 't');
            a.bx(14);
        });
        program(tick, [&](Asm& a) {
            set_word(a, 0xE000ED20, priority << 24);
            set_word(a, kIpr, 0x40);
            set_word(a, kIser, 1);
            raise(a, 0);
        });
        const std::string got = record(tick);
        CHECK(got == (priority ? "at" : "ta"));
    }
    // SYSRESETREQ ends the run for the board to act.
    Rig reset;
    reset.main([](Asm& a) {
        set_word(a, kAircr, 0x05FA0004);
        a.movs(3, 1);
        a.wfi();
    });
    CHECK(!reset.cpu.reset_requested());
    CHECK(reset.run().reason == StopReason::Requested && reset.cpu.reset_requested());
    CHECK(reset.run().cycles == 0 && reset.r(3) == 0);
    reset.cpu.reset();
    CHECK(!reset.cpu.reset_requested() && reset.cpu.pc() == 0);
    reset.cpu.start(kFlash);
    CHECK(reset.r(13) == kStack && reset.cpu.pc() == kMain);
}

TEST(cortexm_unknown_registers) {
    const auto read = [](std::uint32_t address) {
        stops("unknown register", [](Asm& a) { a.ldr(2, 1); }, 0, {{1, address}});
    };
    const auto write = [](std::uint32_t address, std::uint32_t value) {
        stops("unknown register", [](Asm& a) { a.str(2, 1); }, 0, {{1, address}, {2, value}});
    };
    for (const std::uint32_t address : {0xE000ED00u, 0xE000ED04u, 0xE000ED14u, 0xE000ED24u, 0xE000E01Cu, 0xE000E004u,
                                        0xE000E200u, 0xE000E300u, 0xE000EF00u}) {
        read(address);
        write(address, 0);
    }
    write(0xE000E010, 8);
    write(0xE000E014, 0x01000000);
    write(0xE000E104, 1u << 11);  // line 43
    write(0xE000E184, 1u << 11);
    write(0xE000E284, 0x80000000);
    write(0xE000E428, 0x10000000);  // its priority
    write(0xE000ED08, 0x40);
    write(kAircr, 0x00000000);  // no key
    write(kAircr, 0x05FA0001);
    write(kScr, 2);
    write(0xE000ED18 + 4, 0x10);  // a handler that does not exist
    // Halfwords only where priorities are.
    stops("unknown register", [](Asm& a) { a.ldrh(2, 1); }, 0, {{1, kSysTick}});
    stops("unknown register", [](Asm& a) { a.strb(2, 1); }, 0, {{1, kIser}});
}

// ---------------------------------------------------------------- the chip's own program

constexpr std::uint32_t kProgram = 0x08003000;

struct Walk {
    std::size_t instructions = 0, functions = 0;
    std::set<std::uint32_t> unknown;
};

// Follows every path from every entry: branches, calls, and the code addresses that the program
// holds in its literals and tables.
Walk walk(ByteSpan code) {
    using cm3::Op;
    const std::uint32_t end = kProgram + static_cast<std::uint32_t>(code.size());
    const auto half = [&](std::uint32_t at) {
        return static_cast<std::uint16_t>(code[at - kProgram] | code[at - kProgram + 1] << 8);
    };
    const auto word = [&](std::uint32_t at) { return std::uint32_t{half(at)} | std::uint32_t{half(at + 2)} << 16; };
    // The program ends where a long stretch of one value begins; only a few bytes come after.
    std::size_t used = 0;
    std::size_t same = 0;
    for (; used < code.size() && same < 1024; used++)
        same = used && code[used] == code[used - 1] ? same + 1 : 0;
    used -= same;
    const auto in_program = [&](std::uint32_t at) { return at >= kProgram && at < kProgram + used && at + 1 < end; };

    Walk result;
    std::set<std::uint32_t> seen;
    std::set<std::uint32_t> entries;
    std::vector<std::pair<std::uint32_t, unsigned>> todo;  // address, and instructions left of an IT block
    const auto entry = [&](std::uint32_t value) {
        const std::uint32_t at = value & ~1u;
        if (value & 1 && in_program(at) && entries.insert(at).second)
            todo.emplace_back(at, 0);
    };
    for (std::uint32_t at = kProgram + 4; at < kProgram + 4 * (16 + 43); at += 4)
        entry(word(at));
    // The tables of code addresses, virtual functions among them, are somewhere in the image.
    for (std::uint32_t at = kProgram + 4 * (16 + 43); at + 4 <= end; at += 4)
        entry(word(at));
    while (!todo.empty()) {
        auto [at, block] = todo.back();
        todo.pop_back();
        while (in_program(at) && seen.insert(at).second) {
            const std::uint16_t first = half(at);
            const std::uint16_t second = cm3::is_wide(first) && in_program(at + 2) ? half(at + 2) : 0;
            const cm3::Insn i = cm3::decode(first, second);
            if (i.op == Op::Unknown) {
                result.unknown.insert(at);
                break;
            }
            result.instructions++;
            const bool conditional = block > 0;
            block -= block > 0;
            if (i.op == Op::It) {
                const unsigned mask = i.imm & 0xF;
                block = 4 - std::countr_zero(mask | 8);  // the lowest bit that is set says how many
            }
            const std::uint32_t pc = at + 4;
            const std::uint32_t target = pc + i.imm;
            bool ends = false;
            switch (i.op) {
            case Op::B: ends = true; [[fallthrough]];
            case Op::Bcond:
            case Op::Cbz:
            case Op::Cbnz:
                if (in_program(target))
                    todo.emplace_back(target, 0);
                break;
            case Op::Bl: entry(target | 1); break;
            case Op::Bx: ends = true; break;
            case Op::Ldm: ends = (i.imm & 0x8000) != 0; break;
            case Op::Load:
                if (i.rn == 15) {
                    const std::uint32_t from = i.flags & cm3::kAdd ? (pc & ~3u) + i.imm : (pc & ~3u) - i.imm;
                    if (i.type == 4 && from >= kProgram && from + 4 <= end)
                        entry(word(from));
                }
                ends = i.rd == 15;
                break;
            case Op::Mov:
            case Op::Add: ends = i.rd == 15; break;
            default: break;
            }
            if (ends && !conditional)
                break;
            at += i.size;
        }
    }
    result.functions = entries.size();
    return result;
}

TEST(cortexm_walk_images) {
    const std::filesystem::path dir = std::filesystem::path(env_or_skip("VITAEMU_FW_365")) / "PUP_dec";
    for (const unsigned image : {0u, 1u}) {
        const std::filesystem::path file = dir / ("motionC-0" + std::to_string(image) + ".bin");
        if (!std::filesystem::exists(file))
            throw TestSkip(file.string() + " is not there");
        const Bytes whole = read_file(file);
        CHECK(whole.size() > 16);
        Bytes code(whole.begin() + 16, whole.end());
        for (std::uint8_t& byte : code)
            byte = static_cast<std::uint8_t>(~byte);
        const Walk found = walk(code);
        std::printf("image %u: %zu entries, %zu instructions, %zu that do not decode", image, found.functions,
                    found.instructions, found.unknown.size());
        for (const std::uint32_t at : found.unknown)
            std::printf(" %08x", at);
        std::printf("\n");
        CHECK(found.functions == (image ? 813u : 693u) && found.instructions > (image ? 12000u : 10000u));
        // Image 00 has two places after calls that do not return, where there is data.
        const std::set<std::uint32_t> data =
            image ? std::set<std::uint32_t>{} : std::set<std::uint32_t>{0x0800BBE2, 0x0800BC1A};
        CHECK(found.unknown == data);
    }
}

}  // namespace

}  // namespace vitaemu
