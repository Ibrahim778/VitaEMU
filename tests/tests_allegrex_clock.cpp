// The Allegrex's times (AllegrexClock) against what others have measured on a PSP: sequences of instructions and
// the clocks that each of them takes there when it is repeated (PPSSPP's hardware pages, "pipeline", "caches" and
// "memory"; the vector unit's also from pspdev's vfpu-docs). The programs are ours.
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "allegrex_asm.h"
#include "core/bus.h"
#include "core/diagnostics.h"
#include "cpu/allegrex/allegrex.h"
#include "cpu/allegrex/allegrex_clock.h"
#include "cpu/allegrex/allegrex_translator.h"
#include "hw/psp/kermit.h"
#include "test_util.h"

namespace vitaemu {

using namespace allegrexasm;

namespace {

constexpr std::uint32_t kMain = 0x88000000, kData = 0x88080000, kUncached = 0xA8080000, kVideo = 0x84000000;

struct Rig {
    Bus bus;
    Diagnostics diag;
    Allegrex cpu{bus, diag};

    Rig() {
        bus.map_ram(0x08000000, std::make_shared<Ram>(0x200000), 0, 0x200000, "main");
        bus.map_ram(0x04000000, std::make_shared<Ram>(0x100000), 0, 0x100000, "video");
        bus.set_observer(&diag);
        cpu.take_time(std::make_unique<AllegrexClock>(psp_memory_clocks()));
        cpu.reset();
        cpu.cop0[c0::status] = c0status::cu0 | c0status::cu1 | c0status::cu2;
        cpu.gpr[s0] = kData;
        cpu.gpr[s1] = kUncached;
        cpu.gpr[s2] = kVideo;
        cpu.gpr[a0] = 0x7FFFFFF0;
        cpu.gpr[a1] = 7;
        cpu.gpr[a2] = 100;
        for (std::uint32_t& f : cpu.fpr)
            f = 0x3F800000;
        for (std::uint32_t& v : cpu.vfpu.v)
            v = 0x3F800000;
    }
    void load(const Asm& a) {
        CHECK(bus.write_block(kMain & 0x1FFFFFFF, a.bytes()));
        cpu.set_pc(kMain);
    }
    // The time at which the program is at `pc`.
    std::uint64_t reach(std::uint32_t pc) {
        while (cpu.pc() != pc) {
            cpu.run(1);
            CHECK(!diag.stopped() && cpu.cycles() < 10'000'000);
        }
        return cpu.cycles();
    }
};

// The clocks of `body` among many like it. It is run once before, so that its code and data are in the caches.
double clocks(const std::function<void(Asm&, const std::string&)>& body) {
    constexpr int kTimes = 48;
    Rig rig;
    Asm a(kMain);
    a.ori(s7, zero, 2);
    a.label("again");
    std::uint32_t from = 0;
    std::uint32_t to = 0;
    for (int n = 0; n < kTimes + 8; n++) {
        if (n == 4)
            from = a.here();
        if (n == 4 + kTimes)
            to = a.here();
        body(a, "l" + std::to_string(n));
    }
    a.addiu(s7, s7, -1);
    a.bne(s7, zero, "again");
    a.nop();
    a.halt();
    rig.load(a);
    CHECK(a.bytes().size() < 0x3000);
    rig.reach(to);
    const std::uint64_t began = rig.reach(from);
    return static_cast<double>(rig.reach(to) - began) / kTimes;
}

void near(const char* what, double have, double want, double slack) {
    if (std::abs(have - want) > slack) {
        throw TestFailure(std::string(what) + " takes " + std::to_string(have) + " clocks, not " +
                          std::to_string(want));
    }
}

struct Case {
    const char* what;
    double measured;
    std::function<void(Asm&, const std::string&)> body;
    double slack = 0.6;
};

TEST(allegrex_clock_integer) {
    const Case cases[] = {
        {"addu, addu", 2,
         [](Asm& a, const std::string& /*l*/) {
             a.addu(t0, t0, t1);
             a.addu(t0, t0, t1);
         }},
        {"lw, addu", 4,
         [](Asm& a, const std::string& /*l*/) {
             a.lw(t0, 0, s0);
             a.addu(t1, t0, t0);
         }},
        {"mult, mflo, mult", 4,
         [](Asm& a, const std::string& /*l*/) {
             a.mult(t0, t1);
             a.mflo(t0);
         }},
        {"madd", 3.6, [](Asm& a, const std::string& /*l*/) { a.madd(t0, t1); }},
        {"madd and three others", 4,
         [](Asm& a, const std::string& /*l*/) {
             a.madd(t0, t1);
             a.nop();
             a.nop();
             a.nop();
         }},
        {"mtlo, mflo", 2.9,
         [](Asm& a, const std::string& /*l*/) {
             a.mtlo(t0);
             a.mflo(t1);
         }},
        {"div, mflo", 35,
         [](Asm& a, const std::string& /*l*/) {
             a.div(a0, a1);
             a.mflo(t1);
         }},
        {"div of a small number, mflo", 19,
         [](Asm& a, const std::string& /*l*/) {
             a.div(a2, a1);
             a.mflo(t1);
         }},
        {"div, div, mflo", 36,
         [](Asm& a, const std::string& /*l*/) {
             a.div(a0, a1);
             a.div(a0, a1);
             a.mflo(t1);
         }},
        {"div, mult, mflo", 5,
         [](Asm& a, const std::string& /*l*/) {
             a.div(a0, a1);
             a.mult(t0, t1);
             a.mflo(t2);
         }},
        {"a branch not taken", 2,
         [](Asm& a, const std::string& l) {
             a.bne(zero, zero, l);
             a.nop();
             a.label(l);
         }},
        {"a likely branch not taken", 2,
         [](Asm& a, const std::string& l) {
             a.bnel(zero, zero, l);
             a.nop();
             a.label(l);
         }},
        {"a branch taken", 4,
         [](Asm& a, const std::string& l) {
             a.b(l);
             a.nop();
             a.nop();
             a.label(l);
         }},
        {"a likely branch taken", 4,
         [](Asm& a, const std::string& l) {
             a.beql(zero, zero, l);
             a.nop();
             a.nop();
             a.label(l);
         }},
        {"j", 3,
         [](Asm& a, const std::string& l) {
             a.j(l);
             a.nop();
             a.nop();
             a.label(l);
         }},
        {"jal, nop, jr, nop: 6, and 4 of a branch over it", 10,
         [](Asm& a, const std::string& l) {
             a.jal(l);
             a.nop();
             a.b(l + "o");
             a.nop();
             a.label(l);
             a.jr(ra);
             a.nop();
             a.label(l + "o");
         }},
        {"sw", 2.9, [](Asm& a, const std::string& /*l*/) { a.sw(t0, 0, s0); }},
        {"sw, lw", 4,
         [](Asm& a, const std::string& /*l*/) {
             a.sw(t0, 0, s0);
             a.lw(t1, 64, s0);
         }},
        {"swl, swr", 5.75,
         [](Asm& a, const std::string& /*l*/) {
             a.swl(t0, 3, s0);
             a.swr(t0, 0, s0);
         }},
        {"ll, sc", 3.75,
         [](Asm& a, const std::string& /*l*/) {
             a.ll(t0, 0, s0);
             a.sc(t0, 0, s0);
         }},
        {"lwl, lwr, addu", 5,
         [](Asm& a, const std::string& /*l*/) {
             a.lwl(t0, 3, s0);
             a.lwr(t0, 0, s0);
             a.addu(t1, t0, t0);
         }},
        {"64 bytes copied", 62,
         [](Asm& a, const std::string& /*l*/) {
             for (int reg = 0; reg < 16; reg++)
                 a.lw(t0 + reg % 8, 4 * reg, s0);
             for (int reg = 0; reg < 16; reg++)
                 a.sw(t0 + reg % 8, 64 + 4 * reg, s0);
         },
         2.1},
    };
    for (const Case& c : cases)
        near(c.what, clocks(c.body), c.measured, c.slack);
}

TEST(allegrex_clock_fpu) {
    const Case cases[] = {
        {"six of add.s", 6,
         [](Asm& a, const std::string& /*l*/) {
             for (int reg = 10; reg < 16; reg++)
                 a.add_s(reg, 5, 6);
         }},
        {"add.s, add.s", 10,
         [](Asm& a, const std::string& /*l*/) {
             a.add_s(4, 4, 6);
             a.add_s(4, 4, 6);
         }},
        {"trunc.w.s to one register", 4.5, [](Asm& a, const std::string& /*l*/) { a.trunc_w_s(0, 9); }},
        {"div.s, div.s", 62,
         [](Asm& a, const std::string& /*l*/) {
             a.div_s(4, 4, 5);
             a.div_s(4, 4, 5);
         }},
        {"c.lt.s, bc1f", 3,
         [](Asm& a, const std::string& l) {
             a.c_s(12, 4, 5);
             a.bc1t(l);
             a.nop();
             a.label(l);
         }},
        {"mfc1, addu, mtc1", 6.75,
         [](Asm& a, const std::string& /*l*/) {
             a.mfc1(t0, 4);
             a.addu(t0, t0, zero);
             a.mtc1(t0, 4);
         }},
        {"add.s, mfc1, mtc1", 12.5,
         [](Asm& a, const std::string& /*l*/) {
             a.add_s(4, 5, 6);
             a.mfc1(t0, 4);
             a.mtc1(t0, 5);
         }},
        {"lwc1, add.s, swc1", 12.8,
         [](Asm& a, const std::string& /*l*/) {
             a.lwc1(4, 0, s0);
             a.add_s(5, 4, 6);
             a.swc1(5, 0, s0);
         },
         0.9},
        {"add.s, swc1, lw, mtc1", 15.5,
         [](Asm& a, const std::string& /*l*/) {
             a.add_s(4, 5, 6);
             a.swc1(4, 0, s0);
             a.lw(t0, 0, s0);
             a.mtc1(t0, 5);
         }},
        {"add.s, c.lt.s, bc1t", 8,
         [](Asm& a, const std::string& l) {
             a.add_s(4, 4, 6);
             a.c_s(12, 4, 5);
             a.bc1t(l);
             a.nop();
             a.label(l);
         }},
    };
    for (const Case& c : cases)
        near(c.what, clocks(c.body), c.measured, c.slack);
}

int S(int m, int c, int r) { return Asm::S(m, c, r); }
int C(int m, int c) { return Asm::C(m, c); }
int M(int m) { return Asm::M(m); }

TEST(allegrex_clock_vectors) {
    constexpr std::uint32_t vadd = 0x60000000;
    constexpr std::uint32_t vdiv = 0x63800000;
    constexpr std::uint32_t vcmp = 0x6C000000;
    constexpr std::uint32_t vmov = 0xD0000000;
    constexpr std::uint32_t vsin = 0xD0120000;
    constexpr std::uint32_t vmmul = 0xF0000000;
    constexpr std::uint32_t vtfm4 = 0xF1800000;
    constexpr std::uint32_t vcrsp = 0xF2800000;
    constexpr std::uint32_t vmmov = 0xF3800000;
    constexpr std::uint32_t vmscl = 0xF2000000;
    constexpr std::uint32_t vcmovt = 0xD2A00000;
    constexpr std::uint32_t vdot = 0x64800000;
    constexpr std::uint32_t vrot = 0xF3A00000;
    const Case cases[] = {
        {"vadd.q", 1, [](Asm& a, const std::string& /*l*/) { a.v3(vadd, 4, C(1, 0), C(2, 0), C(2, 1)); }},
        {"vadd.s and one that waits for it", 5,
         [](Asm& a, const std::string& /*l*/) {
             a.v3(vadd, 1, S(1, 0, 0), S(2, 0, 0), S(2, 1, 0));
             a.v3(vadd, 1, S(1, 1, 0), S(1, 0, 0), S(2, 0, 0));
         }},
        {"vmov.q, vadd.q, vmov.q", 8,
         [](Asm& a, const std::string& /*l*/) {
             a.v2(vmov, 4, C(1, 0), C(2, 0));
             a.nop();
             a.v3(vadd, 4, C(2, 0), C(1, 0), C(1, 0));
             a.nop();
         }},
        {"vdot.q", 14,
         [](Asm& a, const std::string& /*l*/) {
             a.v3(vdot, 4, S(1, 0, 0), C(1, 0), C(2, 0));
             a.nop();
             a.v3(vdot, 4, S(1, 0, 0), C(1, 0), C(2, 0));
             a.nop();
         }},
        {"vsin.s", 1, [](Asm& a, const std::string& /*l*/) { a.v2(vsin, 1, S(1, 0, 0), S(2, 0, 0)); }},
        {"vdiv.s", 13, [](Asm& a, const std::string& /*l*/) { a.v3(vdiv, 1, S(1, 0, 0), S(2, 0, 0), S(2, 1, 0)); },
         1.1},
        {"vrot.q", 1.9, [](Asm& a, const std::string& /*l*/) { a.v2(vrot, 4, C(1, 0), S(2, 0, 0)); }},
        {"vcrsp.t", 3, [](Asm& a, const std::string& /*l*/) { a.v3(vcrsp, 3, C(1, 0), C(2, 0), C(2, 1)); }},
        {"vtfm4.q", 4, [](Asm& a, const std::string& /*l*/) { a.v3(vtfm4, 4, C(1, 0), M(2), C(3, 0)); }},
        {"vmmov.q", 4, [](Asm& a, const std::string& /*l*/) { a.v2(vmmov, 4, M(1), M(2)); }},
        {"vmscl.q", 4, [](Asm& a, const std::string& /*l*/) { a.v3(vmscl, 4, M(1), M(2), S(3, 0, 0)); }},
        {"vmmul.q", 15, [](Asm& a, const std::string& /*l*/) { a.v3(vmmul, 4, M(1), M(2), M(3)); }, 1.1},
        {"mfv, addu, mtv", 11.75,
         [](Asm& a, const std::string& /*l*/) {
             a.mfv(t0, S(1, 0, 0));
             a.addu(t0, t0, zero);
             a.mtv(t0, S(1, 0, 0));
         }},
        {"vadd.s, mfv, mtv", 15.75,
         [](Asm& a, const std::string& /*l*/) {
             a.v3(vadd, 1, S(1, 0, 0), S(2, 0, 0), S(2, 0, 0));
             a.mfv(t0, S(1, 0, 0));
             a.mtv(t0, S(2, 0, 0));
         }},
        {"lv.q, vadd.q, sv.q", 14.75,
         [](Asm& a, const std::string& /*l*/) {
             a.lv_q(C(1, 0), 0, s0);
             a.v3(vadd, 4, C(2, 0), C(1, 0), C(1, 0));
             a.sv_q(C(2, 0), 0, s0);
         }},
        {"vadd.s, vcmp, bvt", 15,
         [](Asm& a, const std::string& l) {
             a.v3(vadd, 1, S(1, 0, 0), S(2, 0, 0), S(2, 0, 0));
             a.v3(vcmp, 1, 0, S(1, 0, 0), S(2, 0, 0));
             a.bvt(0, l);
             a.nop();
             a.label(l);
         }},
        {"vcmp, bvt", 10,
         [](Asm& a, const std::string& l) {
             a.v3(vcmp, 1, 0, S(1, 0, 0), S(2, 0, 0));
             a.bvt(0, l);
             a.nop();
             a.label(l);
         }},
        {"vcmp, vcmovt", 5.4,
         [](Asm& a, const std::string& /*l*/) {
             a.v3(vcmp, 1, 1, S(3, 0, 0), S(3, 0, 0));
             a.v2(vcmovt, 1, S(1, 0, 0), S(2, 0, 0));
         }},
        {"sv.q", 6.75, [](Asm& a, const std::string& /*l*/) { a.sv_q(C(1, 0), 0, s0); }},
        {"svl.q, svr.q", 13.75,
         [](Asm& a, const std::string& /*l*/) {
             a.svl_q(C(1, 0), 12, s0);
             a.svr_q(C(1, 0), 0, s0);
         }},
        {"64 bytes copied", 30,
         [](Asm& a, const std::string& /*l*/) {
             for (int n = 0; n < 4; n++)
                 a.lv_q(C(1, n), 16 * n, s0);
             for (int n = 0; n < 4; n++)
                 a.sv_q(C(1, n), 64 + 16 * n, s0);
         }},
    };
    for (const Case& c : cases)
        near(c.what, clocks(c.body), c.measured, c.slack);
}

// A loop over memory: `body` with the address in t0, which goes on by `step`; clocks for each turn beside the loop's
// own.
double over_memory(std::uint32_t from, int step, int turns, const std::function<void(Asm&)>& body,
                   const std::function<void(Asm&)>& before = {}) {
    Rig rig;
    Asm a(kMain);
    if (before)
        before(a);
    a.li(t0, from);
    a.li(t1, static_cast<std::uint32_t>(turns));
    a.li(t2, static_cast<std::uint32_t>(step));
    a.label("start");
    a.label("next");
    body(a);
    a.addiu(t1, t1, -1);
    a.bne(t1, zero, "next");
    a.addu(t0, t0, t2);
    a.label("end");
    a.halt();
    rig.load(a);
    const std::uint64_t began = rig.reach(a.address_of("start"));
    return static_cast<double>(rig.reach(a.address_of("end")) - began) / turns - 5;  // addiu, a branch of 3, addu
}

TEST(allegrex_clock_memory) {
    const auto load = [](Asm& a) { a.lw(t3, 0, t0); };
    const auto store = [](Asm& a) { a.sw(t3, 0, t0); };
    near("a load of a line that is there", over_memory(kData, 0, 2000, load), 1, 0.1);
    near("lines one after the other", over_memory(kData, 64, 2000, load), 1 + 56, 1.5);
    near("lines far from each other", over_memory(kData, 1088, 400, load), 1 + 70, 1.5);
    near("lines of the video RAM", over_memory(kVideo, 64, 2000, load), 1 + 40, 1.5);
    // All of the cache is changed first, and then every line that comes sends one away.
    const auto fill = [](Asm& a) {
        a.li(t0, kData + 0x40000);
        a.li(t1, 256);
        a.label("fill");
        a.sw(zero, 0, t0);
        a.addiu(t1, t1, -1);
        a.bne(t1, zero, "fill");
        a.addiu(t0, t0, 64);
    };
    near("lines that send a changed one away", over_memory(kData, 64, 256, load, fill), 1 + 56 + 48, 2);
    near("a load around the cache", over_memory(kUncached, 4, 2000, load), 41, 1);
    near("the same from the video RAM", over_memory(kVideo + 0x20000000, 4, 2000, load), 34, 1);
    near("stores around the cache",
         over_memory(kUncached, 4, 2000,
                     [](Asm& a) {
                         for (int n = 0; n < 8; n++)
                             a.sw(t3, 0, t0);
                     }),
         8 * 6.4 - 5, 4);
    near("a store to a line that is there", over_memory(kData, 0, 2000, store), 1, 0.1);
    // Two ways: three lines of one set are too many, two are not.
    const auto lines_of_a_set = [](int count) {
        return [count](Asm& a) {
            for (int n = 0; n < count; n++)
                a.lw(t3, 0x2000 * n, t0);
        };
    };
    near("two lines of a set", over_memory(kData, 0, 500, lines_of_a_set(2)), 2, 0.5);
    CHECK(over_memory(kData, 0, 500, lines_of_a_set(3)) > 3 * 55);
}

// Straight code that is never in the cache: 4.5 clocks for each instruction. Around the cache: 40.
TEST(allegrex_clock_code) {
    Rig rig;
    Asm a(kMain);
    for (int n = 0; n < 8000; n++)
        a.nop();
    a.halt();
    rig.load(a);
    const std::uint64_t began = rig.reach(kMain + 640);
    near("code that is not in the cache", static_cast<double>(rig.reach(kMain + 640 + 4 * 6400) - began) / 6400, 4.5,
         0.15);
    rig.cpu.set_pc(kMain + 0x20000000);
    const std::uint64_t again = rig.reach(kMain + 0x20000000 + 640);
    near("code around the cache", static_cast<double>(rig.reach(kMain + 0x20000000 + 1280) - again) / 160, 40, 1);
}

// Three whole programs that were timed on a PSP. What the compiler made of them there is not published, so these are
// loops of ours that do the same, and only come close. Their data has just been written, as a program that times
// itself has to do first: the lines that its loop sends away are changed ones.
TEST(allegrex_clock_programs) {
    Rig crc;
    Asm a(kMain);
    a.li(t0, kData);
    a.li(t1, kData + 4096);
    a.li(t2, 0xEDB88320);
    a.addiu(v0, zero, -1);
    a.label("byte");
    a.lbu(t3, 0, t0);
    a.addiu(t4, zero, 8);
    a.xor_(v0, v0, t3);
    a.label("bit");
    a.andi(t5, v0, 1);
    a.subu(t5, zero, t5);
    a.and_(t5, t5, t2);
    a.srl(v0, v0, 1);
    a.addiu(t4, t4, -1);
    a.bne(t4, zero, "bit");
    a.xor_(v0, v0, t5);
    a.addiu(t0, t0, 1);
    a.bne(t0, t1, "byte");
    a.nop();
    a.label("end");
    a.halt();
    crc.load(a);
    near("CRC-32 of 4 KiB", static_cast<double>(crc.reach(a.address_of("end"))), 315'370, 0.05 * 315'370);

    Rig dot;
    Asm c(kMain);
    c.li(t0, kData);
    c.li(t1, kData + 32768);
    c.label("fill");
    c.addiu(t0, t0, 4);
    c.bne(t0, t1, "fill");
    c.sw(zero, -4, t0);
    c.li(t0, kData);
    c.li(t1, kData + 16384);
    c.li(t2, kData + 16384);
    c.mtc1(zero, 0);
    c.label("next");
    c.lwc1(1, 0, t0);
    c.lwc1(2, 0, t2);
    c.addiu(t0, t0, 4);
    c.mul_s(1, 1, 2);
    c.addiu(t2, t2, 4);
    c.bne(t0, t1, "next");
    c.add_s(0, 0, 1);
    c.label("end");
    c.halt();
    dot.load(c);
    const std::uint64_t filled = dot.reach(c.address_of("next"));
    near("a product of vectors of 4096", static_cast<double>(dot.reach(c.address_of("end")) - filled), 94'864,
         0.05 * 94'864);

    // A list of 4096, each in another row of the memory than the one before.
    Rig list;
    constexpr std::uint32_t kNodes = 4096;
    constexpr std::uint32_t kNode = 128;
    for (std::uint32_t n = 0, at = 0; n < kNodes; n++) {
        const std::uint32_t next = (at + 1237) % kNodes;
        CHECK(list.bus.write((kData & 0x1FFFFFFF) + at * kNode, 4, n + 1 == kNodes ? 0 : kData + next * kNode));
        at = next;
    }
    Asm b(kMain);
    b.li(t0, kData);
    b.move(v0, zero);
    b.label("next");
    b.lw(t0, 0, t0);
    b.bne(t0, zero, "next");
    b.addiu(v0, v0, 1);
    b.label("end");
    b.halt();
    list.load(b);
    near("a list of 4096", static_cast<double>(list.reach(b.address_of("end"))), 328'806, 0.05 * 328'806);
    CHECK(list.cpu.gpr[v0] == kNodes);
}

// However the time is cut into runs, the program is at the same place at the same time.
TEST(allegrex_clock_turns) {
    const auto run = [](std::uint64_t turn) {
        Rig rig;
        Asm a(kMain);
        a.li(t0, kData);
        a.addiu(t1, zero, 300);
        a.label("next");
        a.lw(t2, 0, t0);
        a.div(t2, a1);
        a.mflo(t3);
        a.sw(t3, 0x2000, t0);
        a.sw(t3, 0, s1);
        a.mtc1(t3, 3);
        a.div_s(4, 3, 5);
        a.lv_q(Asm::C(1, 0), 0, s0);
        a.v3(0xF0000000, 4, Asm::M(2), Asm::M(1), Asm::M(1));
        a.sv_q(Asm::C(2, 0), 16, s0);
        a.addiu(t1, t1, -1);
        a.bne(t1, zero, "next");
        a.addiu(t0, t0, 52);
        a.mfc0(v0, c0::count);
        a.halt();
        rig.load(a);
        std::uint64_t spent = 0;
        for (;;) {
            const RunResult r = rig.cpu.run(turn);
            CHECK(r.cycles <= turn && !rig.diag.stopped());
            spent += r.cycles;
            if (r.reason == StopReason::Sleep)
                break;
        }
        CHECK(spent == rig.cpu.cycles());
        return std::vector<std::uint64_t>{rig.cpu.gpr[v0], rig.cpu.instructions(), rig.cpu.cycles()};
    };
    const auto whole = run(10'000'000);
    CHECK(whole[2] > 2 * whole[1]);
    for (const std::uint64_t turn : {1, 3, 17, 64, 1000})
        CHECK(run(turn) == whole);
}

// The program does the same, and what the core is told goes for the translated program too: it is not translated.
TEST(allegrex_clock_same_results) {
    const auto run = [](bool timed) {
        Rig rig;
        if (!timed)
            rig.cpu.take_time(nullptr);
        Asm a(kMain);
        a.li(t0, kData);
        a.addiu(t1, zero, 500);
        a.move(v0, zero);
        a.label("next");
        a.sw(t1, 0, t0);
        a.lw(t2, 0, t0);
        a.madd(t2, t1);
        a.mflo(t3);
        a.addu(v0, v0, t3);
        a.addiu(t1, t1, -1);
        a.bne(t1, zero, "next");
        a.addiu(t0, t0, 4);
        a.halt();
        rig.load(a);
        CHECK(rig.cpu.run(1'000'000).reason == StopReason::Sleep);
        CHECK((!timed && AllegrexTranslator::possible()) == !!rig.cpu.translator());
        return std::pair{rig.cpu.gpr[v0], rig.cpu.instructions()};
    };
    CHECK(run(true) == run(false));
}

}  // namespace

}  // namespace vitaemu
