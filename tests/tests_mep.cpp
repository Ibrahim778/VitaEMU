// MeP core tests: hand-assembled programs run on the interpreter. Registered from
// tests.cpp through register_mep_tests.
#include <algorithm>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "core/bus.h"
#include "core/diagnostics.h"
#include "cpu/mep/mep.h"
#include "mep_asm.h"
#include "test_util.h"

using namespace vitaemu;
using namespace vitaemu::mepasm;

namespace {

constexpr std::uint32_t kVec = 0x800000, kMain = 0x801000, kData = 0x810000;

// Offset 0: reads give `value`, a write of n lowers interrupt line n.
// Offset 4: reads give 0x1234. Offset 8: a write sets `value`.
struct TestDevice : Device {
    MepCpu* cpu = nullptr;
    std::uint32_t value = 0;
    const char* name() const override { return "test device"; }
    std::uint32_t read(Addr offset, unsigned) override {
        if (offset == 0)
            return value;
        if (offset == 4)
            return 0x1234;
        throw UnmappedOffset("test device", offset);
    }
    void write(Addr offset, unsigned, std::uint32_t v) override {
        if (offset == 0)
            cpu->set_irq(v, false);
        else if (offset == 8)
            value = v;
        else
            throw UnmappedOffset("test device", offset);
    }
};

struct Rig {
    Bus bus;
    Diagnostics diag;
    std::shared_ptr<Ram> ram = std::make_shared<Ram>(0x20000);
    MepCpu cpu{bus, diag};
    std::shared_ptr<TestDevice> dev = std::make_shared<TestDevice>();

    Rig() {
        bus.map_ram(0x800000, ram, 0, 0x20000, "sram");
        bus.map_ram(0x40000, ram, 0, 0x20000, "sram uncached");
        dev->cpu = &cpu;
        bus.map_device(0xE0000000, 0x100, dev);
        bus.set_observer(&diag);
        cpu.reset();
        cpu.ctrl[mepreg::cfg] = 0x08;  // vectors at 0x800000, one per interrupt channel
        cpu.set_pc(kMain);
    }
    Rig(const Rig&) = delete;

    void load(const Asm& a, std::uint32_t base) { CHECK(bus.write_block(base, a.bytes())); }
    std::uint32_t mem32(std::uint32_t addr) {
        std::uint32_t v = 0;
        CHECK(bus.read(addr, 4, v));
        return v;
    }
    std::uint8_t mem8(std::uint32_t addr) {
        std::uint32_t v = 0;
        CHECK(bus.read(addr, 1, v));
        return static_cast<std::uint8_t>(v);
    }
    // What secure_kernel programs into the interrupt controller, with `enable` as
    // the enable register: channels 0-6 and 9-11 level 7, channel 8 level 15, mask 6.
    void intc_init(std::uint32_t enable) {
        cpu.control_bus_write(3, 0);
        cpu.control_bus_write(4, 0x07777777);
        cpu.control_bus_write(5, 0x777F);
        cpu.control_bus_write(6, 0);
        cpu.control_bus_write(7, 0);
        cpu.control_bus_write(0, 0x600);
        cpu.control_bus_write(2, enable);
    }
};

// Assembles body at kMain followed by an endless loop, runs it, and checks the
// program got there.
template <typename F>
void prog(Rig& rig, F&& body, std::uint64_t budget = 20000) {
    Asm a(kMain);
    body(a);
    a.label("end");
    a.bra("end");
    rig.load(a, kMain);
    rig.cpu.set_pc(kMain);
    const RunResult r = rig.cpu.run(budget);
    CHECK(r.reason == StopReason::Budget && r.cycles == budget);
    CHECK(rig.cpu.pc() == a.address_of("end"));
}

// A vector table at 0x800000: `reti` everywhere except the given (offset, handler).
void vectors(Rig& rig, std::initializer_list<std::pair<std::uint32_t, std::uint32_t>> slots) {
    Asm v(kVec);
    for (std::uint32_t offset = 0; offset < 0xB0; offset += 4) {
        const auto it = std::find_if(slots.begin(), slots.end(), [&](const auto& s) { return s.first == offset; });
        if (it != slots.end()) {
            v.jmp24(it->second);
        } else {
            v.reti();
            v.nop();
        }
    }
    rig.load(v, kVec);
}

// Lowers line n through the test device, using r11 and r8.
void ack(Asm& h, int line) {
    h.movh(r11, 0xE000);
    h.movi8(r8, line);
    h.sw(r8, r11);
}

// ---------------------------------------------------------------- Task 6

void mep_moves_arith() {
    {
        Rig rig;
        prog(rig, [](Asm& a) {
            a.movi8(r1, -5);
            a.movi16(r2, -30000);
            a.movu16(r3, 0xBEEF);
            a.movh(r4, 0x1234);
            a.movu24(r5, 0xABCDEF);
            a.mov(r6, r5);
            a.li(r7, 0xDEADBEEF);
            a.addi(r1, 7);
            a.add3(r8, r3, r4);
            a.add3i(r9, r4, -1);
            a.li(sp, 0x00810000);
            a.add3sp(r10, 0x7C);
            a.mov(r11, r8);
            a.sub(r11, r3);
            a.neg(r12, r1);
        });
        const auto& g = rig.cpu.gpr;
        CHECK(g[1] == 2 && g[2] == 0xFFFF8AD0 && g[3] == 0xBEEF && g[4] == 0x12340000 && g[5] == 0xABCDEF);
        CHECK(g[6] == 0xABCDEF && g[7] == 0xDEADBEEF && g[8] == 0x1234BEEF && g[9] == 0x1233FFFF);
        CHECK(g[10] == 0x0081007C && g[11] == 0x12340000 && g[12] == 0xFFFFFFFE);
        CHECK(rig.cpu.instructions() == 20000);
    }
    {
        Rig rig;
        prog(rig, [](Asm& a) {
            a.li(r1, 0xF0F0A5A5);
            a.li(r2, 0x0FF000FF);
            a.mov(r3, r1);
            a.and_(r3, r2);
            a.mov(r4, r1);
            a.or_(r4, r2);
            a.mov(r5, r1);
            a.xor_(r5, r2);
            a.mov(r6, r1);
            a.nor(r6, r2);
            a.and3(r7, r1, 0xFF00);
            a.or3(r8, r1, 0x0F0F);
            a.xor3(r9, r1, 0xFFFF);
        });
        const auto& g = rig.cpu.gpr;
        CHECK(g[3] == 0x00F000A5 && g[4] == 0xFFF0A5FF && g[5] == 0xFF00A55A && g[6] == 0x000F5A00);
        CHECK(g[7] == 0x0000A500 && g[8] == 0xF0F0AFAF && g[9] == 0xF0F05A5A);
    }
    {
        Rig rig;
        prog(rig, [](Asm& a) {
            a.movi8(r1, -1);
            a.movi8(r2, 1);
            a.slt3(r1, r2);
            a.mov(r3, r0);
            a.sltu3(r1, r2);
            a.mov(r4, r0);
            a.slt3i5(r1, 3);
            a.mov(r5, r0);
            a.sltu3i5(r1, 3);
            a.mov(r6, r0);
            a.slt3i16(r7, r2, -5);
            a.sltu3i16(r8, r2, 0x8000);
            a.li(r9, 0x80000010);
            a.mov(r10, r9);
            a.srai(r10, 4);
            a.mov(r11, r9);
            a.srli(r11, 4);
            a.mov(r12, r9);
            a.slli(r12, 4);
            a.sll3(r9, 1);
        });
        const auto& g = rig.cpu.gpr;
        CHECK(g[3] == 1 && g[4] == 0 && g[5] == 1 && g[6] == 0 && g[7] == 0 && g[8] == 1);
        CHECK(g[10] == 0xF8000001 && g[11] == 0x08000001 && g[12] == 0x00000100 && g[0] == 0x20);
    }
    {
        Rig rig;
        prog(rig, [](Asm& a) {
            a.li(r1, 0x80000010);
            a.movi8(r2, 36);  // only the low five bits count
            a.mov(r3, r1);
            a.sra(r3, r2);
            a.mov(r4, r1);
            a.srl(r4, r2);
            a.mov(r5, r1);
            a.sll(r5, r2);
            a.li(r6, 0x1234F680);
            a.mov(r7, r6);
            a.extb(r7);
            a.mov(r8, r6);
            a.exth(r8);
            a.mov(r9, r6);
            a.extub(r9);
            a.mov(r10, r6);
            a.extuh(r10);
            a.li(r11, 0x7FFFFFFF);
            a.movi8(r12, 1);
            a.advck3(r11, r12);
            a.mov(tp, r0);  // signed overflow
            a.movi8(r11, -1);
            a.advck3(r11, r12);
            a.mov(gp, r0);  // carry, but no signed overflow
        });
        const auto& g = rig.cpu.gpr;
        CHECK(g[3] == 0xF8000001 && g[4] == 0x08000001 && g[5] == 0x100);
        CHECK(g[7] == 0xFFFFFF80 && g[8] == 0xFFFFF680 && g[9] == 0x80 && g[10] == 0xF680);
        CHECK(g[13] == 1 && g[14] == 0);
    }
    {
        Rig rig;
        prog(rig, [](Asm& a) {
            a.li(r1, 0x80000000);
            a.movi8(r2, 1);
            a.sbvck3(r1, r2);
            a.mov(r3, r0);
            a.movi8(r1, 0);
            a.sbvck3(r1, r2);
            a.mov(r4, r0);
            a.movi8(r1, 5);
            a.movi8(r2, 3);
            a.sl1ad3(r1, r2);
            a.mov(r5, r0);
            a.sl2ad3(r1, r2);
            a.mov(r6, r0);
            // fsft: the high word of (rn:rm) shifted left by $sar.
            a.li(r9, 0xAABBCCDD);
            a.movi8(r7, 8);
            a.stc(r7, c_sar);
            a.li(r8, 0x11223344);
            a.fsft(r8, r9);
            a.movi8(r7, 32);
            a.stc(r7, c_sar);
            a.li(r10, 0x11223344);
            a.fsft(r10, r9);
            a.movi8(r7, 0);
            a.stc(r7, c_sar);
            a.li(r11, 0x11223344);
            a.fsft(r11, r9);
            // ssarb, little-endian: $sar = 32 - 8 * ((disp + rm) & 3).
            a.li(r12, 0x00810001);
            a.ssarb(2, r12);
            a.ldc(tp, c_sar);
            a.ssarb(3, r12);
            a.ldc(gp, c_sar);
        });
        const auto& g = rig.cpu.gpr;
        CHECK(g[3] == 1 && g[4] == 0 && g[5] == 13 && g[6] == 23);
        CHECK(g[8] == 0x223344AA && g[10] == 0xAABBCCDD && g[11] == 0x11223344);
        CHECK(g[13] == 8 && g[14] == 32);
    }
}

void mep_load_store() {
    {
        Rig rig;
        prog(rig, [](Asm& a) {
            a.li(r1, kData);
            a.li(r2, 0x818283F4);
            a.sw(r2, r1);
            a.sh16(r2, 8, r1);
            a.sb16(r2, 12, r1);
            a.add3i(r8, r1, 0x20);
            a.sh(r2, r8);
            a.add3i(r9, r1, 0x30);
            a.sb(r2, r9);
            a.lb(r3, r1);
            a.lbu(r4, r1);
            a.lh(r5, r1);
            a.lhu(r6, r1);
            a.lw(r7, r1);
        });
        const auto& g = rig.cpu.gpr;
        CHECK(rig.mem8(kData) == 0xF4 && rig.mem8(kData + 1) == 0x83 && rig.mem8(kData + 2) == 0x82 &&
              rig.mem8(kData + 3) == 0x81);  // little-endian
        CHECK(rig.mem32(kData + 8) == 0x83F4 && rig.mem32(kData + 12) == 0xF4);
        CHECK(rig.mem32(kData + 0x20) == 0x83F4 && rig.mem32(kData + 0x30) == 0xF4);
        CHECK(g[3] == 0xFFFFFFF4 && g[4] == 0xF4 && g[5] == 0xFFFF83F4 && g[6] == 0x83F4 && g[7] == 0x818283F4);
    }
    {
        Rig rig;
        prog(rig, [](Asm& a) {
            a.li(sp, kData + 0x100);
            a.li(tp, kData + 0x200);
            a.li(r2, 0x11223344);
            a.sw_sp(r2, 0x10);
            a.lw_sp(r3, 0x10);
            a.sw_tp(r2, 0x20);
            a.lw_tp(r4, 0x20);
            a.movi16(r5, -32623);  // 0xFFFF8091
            a.sb_tp(r5, 0x31);
            a.sh_tp(r5, 0x40);
            a.lb_tp(r6, 0x31);
            a.lbu_tp(r7, 0x31);
            a.lh_tp(r0, 0x40);
            a.mov(r8, r0);
            a.lhu_tp(r0, 0x40);
            a.mov(r9, r0);
            a.li(r1, kData + 0x1000);
            a.sw16(r2, -4, r1);
            a.lw16(r10, -4, r1);
            a.lb16(r11, -4, r1);
            a.lh16(r12, -2, r1);
            a.sw_abs(r2, kData + 0x300);
            a.lw_abs(gp, kData + 0x300);
        });
        const auto& g = rig.cpu.gpr;
        CHECK(rig.mem32(kData + 0x110) == 0x11223344 && g[3] == 0x11223344);
        CHECK(rig.mem32(kData + 0x220) == 0x11223344 && g[4] == 0x11223344);
        CHECK(rig.mem8(kData + 0x231) == 0x91 && rig.mem32(kData + 0x240) == 0x8091);
        CHECK(g[6] == 0xFFFFFF91 && g[7] == 0x91 && g[8] == 0xFFFF8091 && g[9] == 0x8091);
        CHECK(rig.mem32(kData + 0xFFC) == 0x11223344 && g[10] == 0x11223344 && g[11] == 0x44 && g[12] == 0x1122);
        CHECK(rig.mem32(kData + 0x300) == 0x11223344 && g[14] == 0x11223344);
    }
    {
        Rig rig;
        prog(rig, [](Asm& a) {
            a.li(r1, kData);
            a.li(r2, 0x8091A2B3);
            a.sw(r2, r1);
            a.lbu16(r3, 3, r1);
            a.lhu16(r4, 2, r1);
            a.lb16(r5, 3, r1);
            a.lh16(r6, 2, r1);
        });
        const auto& g = rig.cpu.gpr;
        CHECK(g[3] == 0x80 && g[4] == 0x8091 && g[5] == 0xFFFFFF80 && g[6] == 0xFFFF8091);
    }
    // The low bits of an address do not count: a word that lies across two is put together
    // with ssarb and fsft from the two around it.
    {
        Rig rig;
        prog(rig, [](Asm& a) {
            a.li(r1, kData);
            a.li(r2, 0x44332211);
            a.sw16(r2, 3, r1);
            a.li(r2, 0x88776655);
            a.sw16(r2, 5, r1);
            a.li(r2, 0xCAFE);
            a.sh16(r2, 9, r1);
            a.lw16(r3, 2, r1);
            a.lhu16(r4, 3, r1);
            a.add3i(r5, r1, 3);
            a.lw(r6, r5);
            a.lw16(r7, 4, r5);
            a.w(0x105C);
            a.w(0x276F);  // ssarb 0(r5); fsft r7,r6
        });
        const auto& g = rig.cpu.gpr;
        CHECK(rig.mem32(kData) == 0x44332211 && rig.mem32(kData + 4) == 0x88776655 && rig.mem32(kData + 8) == 0xCAFE);
        CHECK(g[3] == 0x44332211 && g[4] == 0x4433 && g[7] == 0x77665544);
    }
}

void mep_branches() {
    {
        Rig rig;
        int expected = 0;
        prog(rig, [&](Asm& a) {
            int k = 0;
            const auto taken = [&](const std::function<void(const std::string&)>& emit) {
                const std::string l = "t" + std::to_string(k++);
                emit(l);
                a.movi8(r11, 1);  // skipped when the branch is taken
                a.label(l);
                a.addi(r10, 1);
                expected++;
            };
            const auto not_taken = [&](const std::function<void(const std::string&)>& emit) {
                emit("bad");
                a.addi(r10, 1);
                expected++;
            };
            a.movi8(r1, 0);
            a.movi8(r2, 5);
            a.movi8(r3, 5);
            a.movi8(r4, -3);
            a.movi8(r10, 0);
            a.movi8(r11, 0);
            taken([&](auto& l) { a.bra(l); });
            taken([&](auto& l) { a.beqz(r1, l); });
            not_taken([&](auto& l) { a.beqz(r2, l); });
            taken([&](auto& l) { a.bnez(r2, l); });
            not_taken([&](auto& l) { a.bnez(r1, l); });
            taken([&](auto& l) { a.beqi(r2, 5, l); });
            not_taken([&](auto& l) { a.beqi(r2, 4, l); });
            taken([&](auto& l) { a.bnei(r2, 4, l); });
            not_taken([&](auto& l) { a.bnei(r2, 5, l); });
            taken([&](auto& l) { a.blti(r4, 0, l); });
            not_taken([&](auto& l) { a.blti(r2, 5, l); });
            taken([&](auto& l) { a.bgei(r2, 5, l); });
            not_taken([&](auto& l) { a.bgei(r4, 0, l); });
            taken([&](auto& l) { a.beq(r2, r3, l); });
            not_taken([&](auto& l) { a.beq(r1, r2, l); });
            taken([&](auto& l) { a.bne(r1, r2, l); });
            not_taken([&](auto& l) { a.bne(r2, r3, l); });
            a.bra("fin");
            a.label("bad");
            a.movi8(r11, 2);
            a.label("fin");
        });
        CHECK(expected == 17 && rig.cpu.gpr[10] == 17 && rig.cpu.gpr[11] == 0);
    }
    {
        Rig rig;
        std::uint32_t ra1 = 0, ra2 = 0, ra3 = 0;
        prog(rig, [&](Asm& a) {
            a.bra("start");
            a.label("sub1");
            a.ldc(r7, c_lp);
            a.addi(r5, 1);
            a.ret();
            a.label("sub2");
            a.ldc(r8, c_lp);
            a.addi(r5, 1);
            a.ret();
            a.label("sub3");
            a.ldc(r9, c_lp);
            a.addi(r5, 1);
            a.ret();
            a.label("start");
            a.bsr12("sub1");
            ra1 = a.here();
            a.bsr24("sub2");
            ra2 = a.here();
            a.movu24(r6, a.address_of("sub3"));
            a.jsr(r6);
            ra3 = a.here();
            a.movu24(r6, a.here() + 8);
            a.jmp(r6);
            a.movi8(r11, 3);
            a.jmp24(a.here() + 6);
            a.movi8(r11, 4);
            // A backward branch.
            a.movi8(r1, 3);
            a.label("loop");
            a.addi(r12, 1);
            a.addi(r1, -1);
            a.bnez(r1, "loop");
        });
        const auto& g = rig.cpu.gpr;
        CHECK(g[5] == 3 && g[7] == ra1 && g[8] == ra2 && g[9] == ra3 && g[11] == 0 && g[12] == 3);
    }
}

void mep_optional_groups() {
    {
        Rig rig;
        prog(rig, [](Asm& a) {
            a.li(r1, kData);
            a.movi8(r2, 0x41);
            a.sb(r2, r1);
            a.bsetm(r1, 3);  // 0x49
            a.bclrm(r1, 0);  // 0x48
            a.bnotm(r1, 7);  // 0xC8
            a.btstm(r1, 6);
            a.mov(r3, r0);  // 0x40
            a.btstm(r1, 0);
            a.mov(r4, r0);  // 0
            a.add3i(r5, r1, 4);
            a.movi8(r2, 0x77);
            a.sb(r2, r5);
            a.tas(r6, r5);  // r6 = 0x77, memory = 1
        });
        const auto& g = rig.cpu.gpr;
        CHECK(rig.mem8(kData) == 0xC8 && g[3] == 0x40 && g[4] == 0 && g[6] == 0x77 && rig.mem8(kData + 4) == 1);
    }
    {
        Rig rig;
        prog(rig, [](Asm& a) {
            a.movi8(r1, -3);
            a.movi8(r2, 5);
            a.mul(r1, r2);
            a.ldc(r3, c_hi);
            a.ldc(r4, c_lo);  // -15
            a.movi8(r5, -1);
            a.movi8(r6, 2);
            a.mulu(r5, r6);
            a.ldc(r7, c_hi);
            a.ldc(r8, c_lo);  // 0x1_FFFFFFFE
            a.movi8(r9, 7);
            a.mulr(r9, r2);  // 35
            a.movi8(r10, 7);
            a.mulru(r10, r2);
            a.movi8(r11, 0);
            a.stc(r11, c_hi);
            a.movi8(r11, 10);
            a.stc(r11, c_lo);
            a.madd(r1, r2);
            a.ldc(r12, c_lo);  // 10 - 15 = -5
            a.maddr(r11, r2);  // -5 + 50 = 45, also in r11
        });
        const auto& g = rig.cpu.gpr;
        CHECK(g[3] == 0xFFFFFFFF && g[4] == 0xFFFFFFF1 && g[7] == 1 && g[8] == 0xFFFFFFFE);
        CHECK(g[9] == 35 && g[10] == 35 && g[12] == 0xFFFFFFFB && g[11] == 45);
        CHECK(rig.cpu.read_ctrl(mepreg::hi) == 0 && rig.cpu.read_ctrl(mepreg::lo) == 45);
    }
    {
        Rig rig;
        prog(rig, [](Asm& a) {
            a.movi8(r1, -7);
            a.movi8(r2, 2);
            a.div(r1, r2);
            a.ldc(r3, c_lo);
            a.ldc(r4, c_hi);  // -3 remainder -1
            a.li(r5, 0x80000000);
            a.movi8(r6, -1);
            a.div(r5, r6);
            a.ldc(r7, c_lo);
            a.ldc(r8, c_hi);  // the documented special case
            a.divu(r6, r2);
            a.ldc(r9, c_lo);
            a.ldc(r10, c_hi);  // 0x7FFFFFFF remainder 1
        });
        const auto& g = rig.cpu.gpr;
        CHECK(g[3] == 0xFFFFFFFD && g[4] == 0xFFFFFFFF && g[7] == 0x80000000 && g[8] == 0);
        CHECK(g[9] == 0x7FFFFFFF && g[10] == 1);
    }
    {
        Rig rig;
        prog(rig, [](Asm& a) {
            a.movi8(r1, 3);
            a.movi8(r2, 10);
            a.abs(r1, r2);  // 7
            a.li(r3, 0x7FFFFFFF);
            a.li(r4, 0x80000000);
            a.abs(r3, r4);  // wraps: 1
            a.movi8(r5, 3);
            a.movi8(r6, 4);
            a.ave(r5, r6);  // 4
            a.li(r7, 0x7FFFFFFF);
            a.movi8(r8, 1);
            a.ave(r7, r8);  // wraps: 0xC0000000
            a.movi8(r9, -2);
            a.movi8(r10, 1);
            a.mov(r11, r9);
            a.min(r11, r10);  // -2
            a.mov(r12, r9);
            a.max(r12, r10);  // 1
            a.mov(tp, r9);
            a.minu(tp, r10);  // 1
            a.mov(gp, r9);
            a.maxu(gp, r10);  // 0xFFFFFFFE
        });
        const auto& g = rig.cpu.gpr;
        CHECK(g[1] == 7 && g[3] == 1 && g[5] == 4 && g[7] == 0xC0000000);
        CHECK(g[11] == 0xFFFFFFFE && g[12] == 1 && g[13] == 1 && g[14] == 0xFFFFFFFE);
    }
    {
        Rig rig;
        prog(rig, [](Asm& a) {
            a.movi8(r1, 100);
            a.clip(r1, 5);  // 15
            a.movi8(r2, -100);
            a.clip(r2, 5);  // -16
            a.movi8(r3, 100);
            a.clip(r3, 0);  // 0
            a.movi8(r4, 100);
            a.clipu(r4, 4);  // 15
            a.movi8(r5, -5);
            a.clipu(r5, 4);  // 0
            a.movi8(r6, 9);
            a.clip(r6, 5);  // in range
            a.li(r7, 0x7FFFFFFF);
            a.movi8(r8, 1);
            a.sadd(r7, r8);
            a.li(r9, 0x80000000);
            a.ssub(r9, r8);
            a.movi8(r10, -1);
            a.movi8(r11, 2);
            a.saddu(r10, r11);
            a.movi8(r12, 1);
            a.ssubu(r12, r11);
            a.li(tp, 0x00010000);
            a.ldz(tp, tp);
            a.movi8(gp, 0);
            a.ldz(gp, gp);
        });
        const auto& g = rig.cpu.gpr;
        CHECK(g[1] == 15 && g[2] == 0xFFFFFFF0 && g[3] == 0 && g[4] == 15 && g[5] == 0 && g[6] == 9);
        CHECK(g[7] == 0x7FFFFFFF && g[9] == 0x80000000 && g[10] == 0xFFFFFFFF && g[12] == 0);
        CHECK(g[13] == 15 && g[14] == 32);
    }
    {
        // Compare and swap: the old value of rl is compared with memory; equal stores rn.
        Rig rig;
        prog(rig, [](Asm& a) {
            a.li(r1, kData);
            a.movi8(r2, 5);
            a.sw(r2, r1);
            a.movi8(r3, 5);
            a.movi8(r4, 9);
            a.casw3(r3, r4, r1);  // equal: memory = 9, r3 = 5
            a.movi8(r5, 4);
            a.casw3(r5, r4, r1);  // differs: memory stays 9, r5 = 9
            a.add3i(r6, r1, 8);
            a.li(r7, 0x000000F0);
            a.sw(r7, r6);
            a.li(r8, 0xF0);
            a.movi8(r9, 0x11);
            a.casb3(r8, r9, r6);  // byte equal (zero-extended): memory byte = 0x11
            a.add3i(r10, r1, 16);
            a.li(r11, 0x0000BEEF);
            a.sw(r11, r10);
            a.li(r12, 0xBEEF);
            a.cash3(r12, r9, r10);  // memory half = 0x0011
        });
        const auto& g = rig.cpu.gpr;
        CHECK(rig.mem32(kData) == 9 && g[3] == 5 && g[5] == 9);
        CHECK(rig.mem32(kData + 8) == 0x11 && g[8] == 0xF0);
        CHECK(rig.mem32(kData + 16) == 0x0011 && g[12] == 0xBEEF);
    }
}

void mep_ctrl_regs() {
    Rig rig;
    MepCpu& c = rig.cpu;
    const struct {
        unsigned number;
        std::uint32_t mask;
    } cases[] = {
        {mepreg::lp, ~1u},     {mepreg::sar, 0x3F},   {mepreg::rpb, ~1u},    {mepreg::rpe, ~0u},
        {mepreg::rpc, ~0u},    {mepreg::hi, ~0u},     {mepreg::lo, ~0u},     {mepreg::mb0, 0xFFFF},
        {mepreg::me0, 0xFFFF}, {mepreg::mb1, 0xFFFF}, {mepreg::me1, 0xFFFF}, {mepreg::psw, 0x3FF},
        {mepreg::tmp, ~0u},    {mepreg::epc, ~1u},    {mepreg::exc, 0x30F0}, {mepreg::cfg, 0x00C00018},
        {mepreg::npc, ~1u},
    };
    for (const auto& k : cases) {
        c.ctrl[k.number] = 0;
        c.write_ctrl(k.number, 0xFFFFFFFF);
        CHECK(c.read_ctrl(k.number) == k.mask);
        c.write_ctrl(k.number, 0);
        CHECK(c.read_ctrl(k.number) == 0);
    }
    for (unsigned number : {mepreg::id, mepreg::opt, mepreg::rcfg, mepreg::ccfg}) {
        const std::uint32_t before = c.read_ctrl(number);
        c.write_ctrl(number, ~before);
        CHECK(c.read_ctrl(number) == before);
    }
    CHECK(c.read_ctrl(mepreg::ccfg) == 0);  // no cache
    // Bits stc cannot reach keep their value.
    c.ctrl[mepreg::psw] = 0x1800;
    c.write_ctrl(mepreg::psw, 0);
    CHECK(c.ctrl[mepreg::psw] == 0x1800);
    c.ctrl[mepreg::psw] = 0;
    c.ctrl[mepreg::cfg] = 0x08;

    std::uint32_t at = 0;
    prog(rig, [&](Asm& a) {
        a.li(r1, 0x12345678);
        a.stc(r1, c_tmp);
        a.ldc(r2, c_tmp);
        a.stc(r1, c_lp);
        a.ldc(r3, c_lp);
        a.stc(r1, c_hi);
        a.ldc(r4, c_hi);
        a.stc(r1, c_rpc);
        a.ldc(r5, c_rpc);
        at = a.here();
        a.ldc(r6, c_pc);  // the address after this instruction
        a.movi8(r7, 0);
        a.stc(r7, c_pc);  // ignored
        a.addi(r8, 1);
        a.movi8(r7, 0);
        a.stc(r7, c_rpc);
    });
    const auto& g = rig.cpu.gpr;
    CHECK(g[2] == 0x12345678 && g[3] == 0x12345678 && g[4] == 0x12345678 && g[5] == 0x12345678);
    CHECK(g[6] == at + 2 && g[8] == 1);
}

void mep_unknown_stops() {
    Rig rig;
    Asm a(kMain);
    a.movi8(r1, 1);
    a.label("ri");
    a.w(0x0006);  // reserved in the base instruction set
    a.movi8(r2, 2);
    rig.load(a, kMain);
    const RunResult r = rig.cpu.run(1000);
    CHECK(r.reason == StopReason::Fault && r.cycles == 2);
    CHECK(rig.diag.stopped() && rig.diag.report().kind == "unknown instruction");
    CHECK(rig.diag.report().pc == a.address_of("ri"));
    CHECK(rig.diag.report().detail.find("0006") != std::string::npos);
    CHECK(rig.cpu.gpr[1] == 1 && rig.cpu.gpr[2] == 0);
    // The exception was entered before the stop.
    CHECK(rig.cpu.read_ctrl(mepreg::epc) == a.address_of("ri") && (rig.cpu.read_ctrl(mepreg::exc) & 0xF) == 2);
    CHECK(rig.cpu.pc() == 0x800008);
    // A stopped run stays stopped.
    CHECK(rig.cpu.run(10).reason == StopReason::Fault && rig.cpu.run(10).cycles == 0);

    // The same for an unassigned second word of a two-word instruction.
    Rig rig2;
    Asm b(kMain);
    b.ext(r1, r2, 0x00FF);
    rig2.load(b, kMain);
    CHECK(rig2.cpu.run(10).reason == StopReason::Fault);
    CHECK(rig2.diag.report().kind == "unknown instruction" && rig2.diag.report().pc == kMain);
    CHECK(rig2.diag.report().detail.find("f121") != std::string::npos &&
          rig2.diag.report().detail.find("00ff") != std::string::npos);
}

// The core keeps the RAM that its instructions come from at hand: what is written there is run
// all the same, a new mapping does not mislead it, and it goes no further than the RAM does.
void mep_code_at_hand() {
    Rig rig;
    Asm a(kMain);
    a.movi8(r1, 1);
    a.movi8(r1, 2);
    rig.load(a, kMain);
    CHECK(rig.cpu.run(1).cycles == 1 && rig.cpu.gpr[1] == 1);
    Asm b(kMain + 2);
    b.movi8(r1, 3);
    rig.load(b, kMain + 2);
    auto other = std::make_shared<Ram>(0x100);
    rig.bus.map_ram(0x1000, other, 0, 0x100, "first in the list");
    CHECK(rig.cpu.run(1).cycles == 1 && rig.cpu.gpr[1] == 3);

    Asm c(0x10FE);
    c.movi8(r2, 7);
    rig.load(c, 0x10FE);
    rig.cpu.set_pc(0x10FE);
    const RunResult r = rig.cpu.run(2);
    CHECK(rig.cpu.gpr[2] == 7 && r.cycles == 1 && r.reason == StopReason::Fault);
    CHECK(rig.diag.report().kind == "unmapped access" && rig.diag.report().pc == 0x1100);
}

void mep_fetch_fault() {
    {
        Rig rig;
        rig.cpu.set_pc(0x00900000);
        const RunResult r = rig.cpu.run(100);
        CHECK(r.reason == StopReason::Fault && r.cycles == 0);
        CHECK(rig.diag.report().kind == "unmapped access" && rig.diag.report().pc == 0x00900000);
        CHECK(rig.diag.report().detail.find("00900000") != std::string::npos);
    }
    {
        // A load from, and a store to, an address nothing answers.
        for (bool store : {false, true}) {
            Rig rig;
            Asm a(kMain);
            a.li(r1, 0x20000000);
            a.label("x");
            if (store)
                a.sw(r2, r1);
            else
                a.lw(r2, r1);
            a.movi8(r3, 1);
            rig.load(a, kMain);
            CHECK(rig.cpu.run(100).reason == StopReason::Fault);
            CHECK(rig.diag.report().kind == "unmapped access" && rig.diag.report().pc == a.address_of("x"));
            CHECK(rig.diag.report().detail.find("20000000") != std::string::npos);
            CHECK(rig.diag.report().detail.find(store ? "write" : "read") != std::string::npos);
            CHECK(rig.cpu.gpr[3] == 0 && rig.cpu.pc() == a.address_of("x"));
        }
    }
    {
        // A device register the device does not model is the same kind of stop.
        Rig rig;
        Asm a(kMain);
        a.li(r1, 0xE0000040);
        a.lw(r2, r1);
        rig.load(a, kMain);
        CHECK(rig.cpu.run(100).reason == StopReason::Fault);
        CHECK(rig.diag.report().kind == "unmapped access" &&
              rig.diag.report().detail.find("test device") != std::string::npos);
    }
    {
        // The second halfword of an instruction beyond the end of memory.
        Rig rig;
        Asm a(0x81FFFE);
        a.w(0xC001);
        rig.load(a, 0x81FFFE);
        rig.cpu.set_pc(0x81FFFE);
        CHECK(rig.cpu.run(100).reason == StopReason::Fault && rig.diag.report().kind == "unmapped access");
    }
}

void mep_decode_total() {
    const auto table = mep_table();
    CHECK(table.size() == 172);
    std::set<const MepInsn*> reached;
    const auto matches = [&](std::uint32_t raw, bool with_second) {
        std::vector<const MepInsn*> out;
        for (const MepInsn& insn : table) {
            const std::uint32_t mask = with_second ? insn.mask : insn.mask & 0xFFFF;
            const std::uint32_t match = with_second ? insn.match : insn.match & 0xFFFF;
            if ((raw & mask) == match)
                out.push_back(&insn);
        }
        return out;
    };
    std::size_t two_word_firsts = 0;
    for (std::uint32_t first = 0; first < 0x10000; first++) {
        if (mep_needs_second_word(static_cast<std::uint16_t>(first))) {
            two_word_firsts++;
            // Three groups: 1111 nnnn mmmm 0001, and the vector unit's 0101 and 0110.
            CHECK((first & 0xF00F) == 0xF001 || (first & 0xF00F) == 0xF005 || (first & 0xF00F) == 0xF006);
            if (first != 0xF001 && first != 0xF121 && first != 0xF125 && first != 0xF126)
                continue;  // every second word for a few representatives is enough
            for (std::uint32_t second = 0; second < 0x10000; second++) {
                const auto m = matches(first | second << 16, true);
                CHECK(m.size() <= 1);
                const MepInsn* d = mep_decode(static_cast<std::uint16_t>(first), static_cast<std::uint16_t>(second));
                CHECK(d == (m.empty() ? nullptr : m[0]));
                if (d) {
                    CHECK(d->length == 4);
                    reached.insert(d);
                }
            }
        } else {
            const auto m = matches(first, false);
            CHECK(m.size() <= 1);
            const MepInsn* d = mep_decode(static_cast<std::uint16_t>(first), 0);
            CHECK(d == (m.empty() ? nullptr : m[0]));
            CHECK(d == mep_decode(static_cast<std::uint16_t>(first), 0xFFFF));
            if (d) {
                CHECK(d->length == ((d->mask >> 16) || d->length == 4 ? 4 : 2));
                reached.insert(d);
            }
        }
    }
    CHECK(two_word_firsts == 3 * 256);
    CHECK(reached.size() == table.size());
    for (const MepInsn& insn : table)
        CHECK(insn.name && insn.exec && (insn.length == 2 || insn.length == 4) && (insn.match & ~insn.mask) == 0);
}

void mep_stuck_wait() {
    {
        // Polling a device register that never changes.
        Rig rig;
        rig.diag.set_stuck_window(5000);
        Asm a(kMain);
        a.movh(r2, 0xE000);
        a.label("p");
        a.lw(r1, r2);
        a.beqz(r1, "p");
        a.movi8(r3, 1);
        rig.load(a, kMain);
        const RunResult r = rig.cpu.run(1'000'000);
        CHECK(r.reason == StopReason::Fault && r.cycles < 20000);
        CHECK(rig.diag.report().kind == "stuck wait");
        CHECK(rig.diag.report().detail.find("e0000000") != std::string::npos);
        CHECK(rig.diag.report().pc == a.address_of("p"));
    }
    {
        // Waiting on a timer that was never started: the control bus is watched too.
        Rig rig;
        rig.diag.set_stuck_window(5000);
        Asm a(kMain);
        a.label("p");
        a.ldcb(r4, 0x404);
        a.and3(r4, r4, 1);
        a.beqz(r4, "p");
        rig.load(a, kMain);
        CHECK(rig.cpu.run(1'000'000).reason == StopReason::Fault);
        CHECK(rig.diag.report().kind == "stuck wait");
        CHECK(rig.diag.report().detail.find("control bus") != std::string::npos &&
              rig.diag.report().detail.find("0404") != std::string::npos);
    }
    {
        // A wait that ends is not reported.
        Rig rig;
        rig.diag.set_stuck_window(5000);
        prog(rig, [](Asm& a) {
            a.movi8(r1, 0);
            a.movi16(r2, 3000);
            a.movi8(r3, 1);
            a.stcb(r1, 0x403);
            a.stcb(r1, 0x405);
            a.stcb(r2, 0x401);
            a.stcb(r3, 0x400);
            a.stcb(r1, 0x404);
            a.stcb(r3, 0x402);
            a.label("p");
            a.ldcb(r4, 0x404);
            a.and3(r4, r4, 1);
            a.beqz(r4, "p");
            a.stcb(r1, 0x404);
            a.stcb(r1, 0x402);
            a.addi(r5, 1);
        });
        CHECK(rig.cpu.gpr[5] == 1 && !rig.diag.stopped());
    }
    {
        // A timer delay far longer than the window: the timer is running, so the
        // program is waiting for something that will happen.
        Rig rig;
        rig.diag.set_stuck_window(5000);
        prog(
            rig,
            [](Asm& a) {
                a.movi8(r1, 0);
                a.movi16(r2, 20000);
                a.movi8(r3, 1);
                a.stcb(r1, 0x403);
                a.stcb(r1, 0x405);
                a.stcb(r2, 0x401);
                a.stcb(r3, 0x400);
                a.stcb(r1, 0x404);
                a.stcb(r3, 0x402);
                a.label("p");
                a.ldcb(r4, 0x404);
                a.and3(r4, r4, 1);
                a.beqz(r4, "p");
                a.stcb(r1, 0x404);
                a.stcb(r1, 0x402);
                a.addi(r5, 1);
            },
            100000);
        CHECK(rig.cpu.gpr[5] == 1 && !rig.diag.stopped());
    }
    {
        // One read of a device, then a long computation that ends.
        Rig rig;
        rig.diag.set_stuck_window(5000);
        prog(
            rig,
            [](Asm& a) {
                a.movh(r2, 0xE000);
                a.lw(r1, r2);
                a.movi16(r3, 8000);
                a.label("c");
                a.addi(r3, -1);
                a.bnez(r3, "c");
                a.addi(r5, 1);
            },
            40000);
        CHECK(rig.cpu.gpr[5] == 1 && !rig.diag.stopped());
    }
}

void mep_trace_masked() {
    Rig rig;
    std::vector<std::string> lines;
    rig.diag.set_sink([&](const std::string& line) { lines.push_back(line); });
    rig.diag.enable(Channel::Mmio, true);
    rig.diag.mask_range(0xE0000000, 4);
    rig.dev->value = 0xCAFEF00D;
    std::uint32_t first = 0;
    prog(rig, [&](Asm& a) {
        a.movh(r2, 0xE000);
        first = a.here();
        a.lw(r1, r2);
        a.lw16(r3, 4, r2);
        a.stcb(r3, 0x401);
    });
    CHECK(rig.cpu.gpr[1] == 0xCAFEF00D && rig.cpu.gpr[3] == 0x1234);  // the program still gets the value
    CHECK(lines.size() == 3);
    char pc_text[16];
    std::snprintf(pc_text, sizeof pc_text, "%08x", first);
    CHECK(lines[0].find("<masked>") != std::string::npos && lines[0].find(pc_text) != std::string::npos);
    CHECK(lines[1].find("00001234") != std::string::npos);
    CHECK(lines[2].find("control bus") != std::string::npos && lines[2].find("0401") != std::string::npos);
    for (const std::string& line : lines)
        CHECK(line.find("cafef00d") == std::string::npos && line.find("CAFEF00D") == std::string::npos);
    rig.diag.stop("test", 0, "");
    for (const MmioRecord& record : rig.diag.report().recent)
        CHECK(record.value != 0xCAFEF00D);

    // A wild jump into a masked range: what was fetched there is not shown either.
    Rig wild;
    std::vector<std::string> events;
    wild.diag.set_sink([&](const std::string& line) { events.push_back(line); });
    wild.diag.enable(Channel::Event, true);
    wild.diag.mask_range(0xE0000000, 4);
    wild.dev->value = 0x0006;  // a reserved instruction
    wild.cpu.set_pc(0xE0000000);
    CHECK(wild.cpu.run(10).reason == StopReason::Fault);
    CHECK(wild.diag.report().kind == "unknown instruction");
    CHECK(wild.diag.report().detail.find("0006") == std::string::npos &&
          wild.diag.report().detail.find("<masked>") != std::string::npos);
    for (const std::string& line : events)
        CHECK(line.find("0006") == std::string::npos);
}

// ---------------------------------------------------------------- Task 7

void mep_exception_ri() {
    {
        Rig rig;
        rig.cpu.stop_on_reserved_instruction = false;
        vectors(rig, {{0x08, 0x800200}, {0x10, 0x800240}});
        Asm h(0x800200);
        h.ldc(r5, c_epc);
        h.ldc(r6, c_exc);
        h.ldc(r7, c_psw);
        h.mov(r8, r5);
        h.addi(r8, 2);
        h.stc(r8, c_epc);
        h.reti();
        rig.load(h, 0x800200);
        Asm b(0x800240);
        b.ldc(r9, c_epc);
        b.ldc(r10, c_exc);
        b.mov(r8, r9);
        b.addi(r8, 2);
        b.stc(r8, c_epc);
        b.reti();
        rig.load(b, 0x800240);
        rig.cpu.ctrl[mepreg::psw] = meppsw::iec;
        std::uint32_t ri = 0, brk = 0;
        prog(rig, [&](Asm& a) {
            a.movi8(r1, 1);
            ri = a.here();
            a.w(0x0006);
            a.movi8(r2, 2);
            brk = a.here();
            a.brk();
            a.movi8(r3, 3);
        });
        const auto& g = rig.cpu.gpr;
        CHECK(g[5] == ri && (g[6] & 0xF) == 2);  // $epc names the instruction itself
        CHECK(g[7] == meppsw::iep);              // interrupts off in the handler, the old state kept
        CHECK(g[2] == 2 && g[3] == 3);
        CHECK(g[9] == brk && (g[10] & 0xF) == 4);
        CHECK(rig.cpu.read_ctrl(mepreg::psw) == (meppsw::iec | meppsw::iep));
        CHECK(!rig.diag.stopped());
    }
    {
        // jsrv, bsrv, synccp, cache, dret and dbreak belong to options the Cmep model
        // does not have: reserved.
        for (std::uint16_t word : {std::uint16_t{0x180F}, std::uint16_t{0x7021}, std::uint16_t{0x7004},
                                   std::uint16_t{0x7013}, std::uint16_t{0x7033}}) {
            Rig rig;
            Asm a(kMain);
            a.w(word);
            rig.load(a, kMain);
            CHECK(rig.cpu.run(10).reason == StopReason::Fault);
            CHECK(rig.diag.report().kind == "unknown instruction");
        }
    }
}

void mep_exception_zdiv() {
    Rig rig;
    vectors(rig, {{0x0C, 0x800200}});
    Asm h(0x800200);
    h.ldc(r5, c_epc);
    h.ldc(r6, c_exc);
    h.mov(r8, r5);
    h.addi(r8, 2);
    h.stc(r8, c_epc);
    h.addi(r12, 1);
    h.reti();
    rig.load(h, 0x800200);
    std::uint32_t second = 0;
    prog(rig, [&](Asm& a) {
        a.movi8(r1, 10);
        a.movi8(r2, 0);
        a.movi16(r3, 0x1111);
        a.stc(r3, c_hi);
        a.stc(r3, c_lo);
        a.div(r1, r2);
        second = a.here();
        a.divu(r1, r2);
        a.ldc(r7, c_hi);
        a.ldc(r9, c_lo);  // untouched by the failed divisions
        a.movi8(r2, 3);
        a.div(r1, r2);
    });
    const auto& g = rig.cpu.gpr;
    CHECK(g[12] == 2 && g[5] == second && (g[6] & 0xF) == 3);
    CHECK(g[7] == 0x1111 && g[9] == 0x1111);
    CHECK(rig.cpu.read_ctrl(mepreg::lo) == 3 && rig.cpu.read_ctrl(mepreg::hi) == 1);
}

void mep_swi() {
    const auto handler = [](Rig& rig) {
        vectors(rig, {{0x14, 0x800200}});
        Asm h(0x800200);
        h.ldc(r5, c_epc);
        h.ldc(r6, c_exc);
        h.addi(r9, 1);
        h.and3(r7, r6, 0xFF0F);  // the handler clears the request, as secure_kernel's does
        h.stc(r7, c_exc);
        h.reti();
        rig.load(h, 0x800200);
    };
    {
        Rig rig;
        handler(rig);
        rig.cpu.ctrl[mepreg::psw] = meppsw::iec | 0x10;
        std::uint32_t after = 0;
        prog(rig, [&](Asm& a) {
            a.movi8(r1, 1);
            a.swi(0);
            after = a.here();
            a.movi8(r2, 2);
        });
        const auto& g = rig.cpu.gpr;
        CHECK(g[9] == 1 && g[5] == after && (g[6] & 0xFF) == 0x15 && g[2] == 2);
        CHECK((rig.cpu.read_ctrl(mepreg::exc) & 0xF0) == 0);
    }
    {
        // Not enabled in $psw: the request waits, and is taken once it is enabled.
        Rig rig;
        handler(rig);
        rig.cpu.ctrl[mepreg::psw] = meppsw::iec;
        std::uint32_t after = 0;
        prog(rig, [&](Asm& a) {
            a.swi(0);
            a.movi8(r2, 2);
            a.ldc(r10, c_exc);
            a.mov(r11, r9);  // still 0 here
            a.ldc(r3, c_psw);
            a.or3(r3, r3, 0x10);
            a.stc(r3, c_psw);
            after = a.here();
            a.nop();
        });
        const auto& g = rig.cpu.gpr;
        CHECK((g[10] & 0xF0) == 0x10 && g[11] == 0 && g[9] == 1 && g[5] == after && g[2] == 2);
    }
    {
        // swi 2 is $exc bit 6, masked by $psw bit 6.
        Rig rig;
        handler(rig);
        rig.cpu.ctrl[mepreg::psw] = meppsw::iec | 0xF0;
        prog(rig, [](Asm& a) {
            a.swi(2);
            a.nop();
        });
        CHECK(rig.cpu.gpr[9] == 1 && (rig.cpu.gpr[6] & 0xFF) == 0x45);
    }
    {
        // Interrupts off: nothing is taken.
        Rig rig;
        handler(rig);
        rig.cpu.ctrl[mepreg::psw] = 0x10;
        prog(rig, [](Asm& a) {
            a.swi(0);
            a.nop();
        });
        CHECK(rig.cpu.gpr[9] == 0 && (rig.cpu.read_ctrl(mepreg::exc) & 0xF0) == 0x10);
    }
}

void irq8_handler(Rig& rig, std::uint32_t vector_offset = 0x50) {
    vectors(rig, {{vector_offset, 0x800300}});
    Asm h(0x800300);
    h.ldc(r5, c_epc);
    h.ldc(r6, c_psw);
    h.ldc(r7, c_exc);
    ack(h, 8);
    h.addi(r9, 1);
    h.reti();
    rig.load(h, 0x800300);
}

void spin(Rig& rig) {
    Asm a(kMain);
    a.label("m");
    a.addi(r1, 1);
    a.bra("m");
    rig.load(a, kMain);
}

void mep_irq_basic() {
    {
        Rig rig;
        irq8_handler(rig);
        rig.intc_init(0x100);
        rig.cpu.ctrl[mepreg::psw] = meppsw::iec | meppsw::hie;
        spin(rig);
        CHECK(rig.cpu.run(10).reason == StopReason::Budget && rig.cpu.gpr[9] == 0);
        rig.cpu.set_irq(8, true);
        rig.cpu.run(20);
        const auto& g = rig.cpu.gpr;
        CHECK(g[9] == 1);
        CHECK(g[5] == kMain || g[5] == kMain + 2);   // where the program was
        CHECK(g[6] == (meppsw::hie | meppsw::iep));  // interrupts off in the handler
        CHECK((g[7] & 0xF) == 0);
        CHECK(rig.cpu.read_ctrl(mepreg::psw) == (meppsw::hie | meppsw::iep | meppsw::iec));
        const std::uint32_t count = g[1];
        rig.cpu.run(20);
        CHECK(rig.cpu.gpr[1] > count && rig.cpu.gpr[9] == 1);  // taken once; the program goes on
    }
    {
        // Each of these keeps the interrupt pending without taking it.
        for (std::uint32_t psw : {std::uint32_t{meppsw::hie}, std::uint32_t{meppsw::iec},
                                  std::uint32_t{meppsw::iec | meppsw::hie | meppsw::nmi}}) {
            Rig rig;
            irq8_handler(rig);
            rig.intc_init(0x100);
            rig.cpu.ctrl[mepreg::psw] = psw;
            spin(rig);
            rig.cpu.set_irq(8, true);
            rig.cpu.run(30);
            CHECK(rig.cpu.gpr[9] == 0);
            rig.cpu.ctrl[mepreg::psw] = meppsw::iec | meppsw::hie;
            rig.cpu.run(30);
            CHECK(rig.cpu.gpr[9] == 1);
        }
    }
    {
        // Pending while interrupts are off; taken right after `ei`.
        Rig rig;
        irq8_handler(rig);
        rig.intc_init(0x100);
        rig.cpu.ctrl[mepreg::psw] = meppsw::hie;
        rig.cpu.set_irq(8, true);
        std::uint32_t after = 0;
        prog(rig, [&](Asm& a) {
            a.nop();
            a.nop();
            a.nop();
            a.mov(r10, r9);
            a.ei();
            after = a.here();
            a.nop();
        });
        CHECK(rig.cpu.gpr[10] == 0 && rig.cpu.gpr[9] == 1 && rig.cpu.gpr[5] == after);
    }
    {
        // A channel that is not enabled, and one whose level is not above the mask.
        Rig rig;
        irq8_handler(rig);
        rig.intc_init(0x100);
        rig.cpu.ctrl[mepreg::psw] = meppsw::iec | meppsw::hie;
        spin(rig);
        rig.cpu.set_irq(5, true);
        rig.cpu.run(30);
        CHECK(rig.cpu.gpr[9] == 0 && rig.cpu.pc() >= kMain);
        rig.cpu.control_bus_write(2, 0x180);  // channel 7 has level 0
        rig.cpu.set_irq(7, true);
        rig.cpu.run(30);
        CHECK(rig.cpu.gpr[9] == 0 && rig.cpu.pc() >= kMain);
    }
    {
        // $cfg bit 3 clear: every channel uses the one vector at +0x30.
        Rig rig;
        irq8_handler(rig, 0x30);
        rig.cpu.ctrl[mepreg::cfg] = 0;
        rig.intc_init(0x100);
        rig.cpu.ctrl[mepreg::psw] = meppsw::iec | meppsw::hie;
        spin(rig);
        rig.cpu.set_irq(8, true);
        rig.cpu.run(30);
        CHECK(rig.cpu.gpr[9] == 1);
    }
}

void mep_irq_priority() {
    Rig rig;
    vectors(rig, {{0x44, 0x800200}, {0x48, 0x800280}, {0x50, 0x800300}});
    Asm h5(0x800200);  // channel 5, level 7: raises the mask to its own level, as secure_kernel does
    h5.ldc(r2, c_epc);
    h5.ldcb(r7, 0);
    h5.and3(r7, r7, 0xF000);
    h5.srli(r7, 4);
    h5.stcb(r7, 0);
    h5.ei();
    h5.addi(r5, 1);
    h5.movu24(r3, kData);
    h5.label("w");
    h5.lw(r4, r3);
    h5.beqz(r4, "w");
    h5.di();
    h5.movi16(r7, 0x600);
    h5.stcb(r7, 0);
    ack(h5, 5);
    h5.stc(r2, c_epc);
    h5.reti();
    rig.load(h5, 0x800200);
    Asm h6(0x800280);
    h6.addi(r6, 1);
    ack(h6, 6);
    h6.reti();
    rig.load(h6, 0x800280);
    Asm h8(0x800300);
    h8.addi(r9, 1);
    ack(h8, 8);
    h8.reti();
    rig.load(h8, 0x800300);
    rig.intc_init(0x160);
    rig.cpu.ctrl[mepreg::psw] = meppsw::iec | meppsw::hie;
    spin(rig);

    rig.cpu.run(10);
    rig.cpu.set_irq(5, true);
    rig.cpu.run(40);
    CHECK(rig.cpu.gpr[5] == 1 && (rig.cpu.control_bus_read(0) & 0xF00) == 0x700);
    rig.cpu.set_irq(6, true);  // same level: waits
    rig.cpu.run(40);
    CHECK(rig.cpu.gpr[6] == 0);
    rig.cpu.set_irq(8, true);  // level 15: nests
    rig.cpu.run(40);
    CHECK(rig.cpu.gpr[9] == 1 && rig.cpu.gpr[6] == 0);
    CHECK(rig.cpu.pc() >= 0x800200 && rig.cpu.pc() < 0x800280);  // back in the first handler
    CHECK(rig.bus.write(kData, 4, 1));                           // let it finish
    rig.cpu.run(80);
    CHECK(rig.cpu.gpr[5] == 1 && rig.cpu.gpr[6] == 1 && rig.cpu.gpr[9] == 1);
    CHECK(rig.cpu.pc() >= kMain && (rig.cpu.control_bus_read(0) & 0xF00) == 0x600);
    CHECK((rig.cpu.read_ctrl(mepreg::psw) & (meppsw::iec | meppsw::hie)) == (meppsw::iec | meppsw::hie));
    // Two channels of one level at once: the lower number first.
    const std::uint32_t before5 = rig.cpu.gpr[5];
    CHECK(rig.bus.write(kData, 4, 1));
    rig.cpu.set_irq(6, true);
    rig.cpu.set_irq(5, true);
    rig.cpu.run(12);
    CHECK(rig.cpu.gpr[5] == before5 + 1 && rig.cpu.gpr[6] == 1);
    rig.cpu.run(100);
    CHECK(rig.cpu.gpr[6] == 2);
}

void mep_irq_active_number() {
    Rig rig;
    vectors(rig, {{0x44, 0x800200}});
    Asm h(0x800200);
    h.ldcb(r2, 0);
    ack(h, 5);      // the line drops
    h.ldcb(r3, 0);  // the controller still names the channel being served
    h.movi16(r7, 0x600);
    h.stcb(r7, 0);
    h.ldcb(r6, 0);
    h.reti();
    rig.load(h, 0x800200);
    rig.intc_init(0x20);
    rig.cpu.ctrl[mepreg::psw] = meppsw::iec | meppsw::hie;
    spin(rig);
    rig.cpu.run(10);
    CHECK(rig.cpu.control_bus_read(0) == 0x600);
    rig.cpu.set_irq(5, true);
    rig.cpu.run(40);
    const auto& g = rig.cpu.gpr;
    CHECK(g[2] == (0x7000u | 0x600u | 5u << 3));  // level 7, mask 6, channel 5
    CHECK(g[3] == g[2]);
    CHECK(g[6] == 0x600);
}

void mep_repeat_basic() {
    for (int n : {0, 1, 5}) {
        Rig rig;
        std::uint32_t begin = 0, end = 0;
        prog(rig, [&](Asm& a) {
            a.movi8(r1, n);
            a.repeat(r1, "e");
            begin = a.here();
            a.addi(r2, 1);
            a.label("e");
            end = a.here();
            a.addi(r3, 1);  // the instruction at $rpe
            a.addi(r4, 1);  // the last instruction of the block
            a.addi(r5, 1);
        });
        const auto& g = rig.cpu.gpr;
        // The block runs $rpc + 1 times.
        CHECK(g[2] == static_cast<std::uint32_t>(n + 1) && g[3] == g[2] && g[4] == g[2] && g[5] == 1);
        CHECK(rig.cpu.read_ctrl(mepreg::rpc) == 0);
        CHECK(rig.cpu.read_ctrl(mepreg::rpb) == begin && rig.cpu.read_ctrl(mepreg::rpe) == end);
    }
    {
        // The block may start at $rpe (secure_kernel's wipe loop has one instruction before it).
        Rig rig;
        prog(rig, [](Asm& a) {
            a.movi8(r1, 3);
            a.repeat(r1, "e");
            a.label("e");
            a.addi(r3, 1);
            a.addi(r4, 1);
            a.addi(r5, 1);
        });
        CHECK(rig.cpu.gpr[3] == 4 && rig.cpu.gpr[4] == 4 && rig.cpu.gpr[5] == 1);
    }
    {
        // erepeat: endless until a branch in the last slot is taken.
        Rig rig;
        std::uint32_t end = 0;
        prog(rig, [&](Asm& a) {
            a.erepeat("e");
            a.addi(r2, 1);
            a.label("e");
            end = a.here();
            a.add3i(r6, r2, -5);
            a.beqz(r6, "out");
            a.label("out");
            a.addi(r5, 1);
        });
        CHECK(rig.cpu.gpr[2] == 5 && rig.cpu.gpr[5] == 1);
        CHECK(rig.cpu.read_ctrl(mepreg::rpe) == (end | 1) && rig.cpu.read_ctrl(mepreg::rpc) == 1);
    }
}

void mep_repeat_tail_branch() {
    {
        // A taken branch in the last slot leaves the loop.
        Rig rig;
        prog(rig, [](Asm& a) {
            a.movi8(r1, 10);
            a.repeat(r1, "e");
            a.addi(r2, 1);
            a.label("e");
            a.nop();
            a.bra("out");
            a.label("out");
            a.addi(r5, 1);
        });
        CHECK(rig.cpu.gpr[2] == 1 && rig.cpu.gpr[5] == 1 && rig.cpu.read_ctrl(mepreg::rpc) == 9);
    }
    {
        // One that is not taken does not.
        Rig rig;
        prog(rig, [](Asm& a) {
            a.movi8(r1, 3);
            a.repeat(r1, "e");
            a.addi(r2, 1);
            a.label("e");
            a.nop();
            a.beqz(r2, "out");
            a.label("out");
            a.addi(r5, 1);
        });
        CHECK(rig.cpu.gpr[2] == 4 && rig.cpu.gpr[5] == 1);
    }
    {
        // A taken branch at $rpe itself leaves too, without counting.
        Rig rig;
        prog(rig, [](Asm& a) {
            a.movi8(r1, 10);
            a.repeat(r1, "e");
            a.addi(r2, 1);
            a.label("e");
            a.bra("out");
            a.nop();
            a.label("out");
            a.addi(r5, 1);
        });
        CHECK(rig.cpu.gpr[2] == 1 && rig.cpu.gpr[5] == 1 && rig.cpu.read_ctrl(mepreg::rpc) == 10);
    }
}

void mep_repeat_context_switch() {
    int boundary_cases = 0;
    for (std::uint64_t k = 1; k <= 24; k++) {
        Rig rig;
        vectors(rig, {{0x50, 0x800300}});
        Asm h(0x800300);
        // A handler that uses a repeat loop of its own, saving and restoring the
        // interrupted one, the way secure_kernel's context switch does.
        h.ldc(r7, c_epc);
        h.ldc(r10, c_rpb);
        h.ldc(r11, c_rpe);
        h.ldc(r12, c_rpc);
        h.movi8(r9, 0);
        h.stc(r9, c_rpb);
        h.stc(r9, c_rpe);
        h.stc(r9, c_rpc);
        h.movi8(r9, 3);
        h.repeat(r9, "he");
        h.addi(r8, 1);
        h.label("he");
        h.nop();
        h.nop();
        h.stc(r10, c_rpb);
        h.stc(r11, c_rpe);
        h.stc(r12, c_rpc);
        h.movh(r3, 0xE000);
        h.movi8(r4, 8);
        h.sw(r4, r3);
        h.reti();
        rig.load(h, 0x800300);
        rig.intc_init(0x100);
        rig.cpu.ctrl[mepreg::psw] = meppsw::iec | meppsw::hie;

        Asm a(kMain);
        a.movi8(r1, 20);
        a.movi8(r2, 0);
        a.repeat(r1, "e");
        a.addi(r2, 1);
        a.nop();
        a.label("e");
        a.nop();
        a.label("tail");
        a.nop();
        a.addi(r5, 1);
        a.label("end");
        a.bra("end");
        rig.load(a, kMain);

        CHECK(rig.cpu.run(k).reason == StopReason::Budget);
        const bool at_boundary = rig.cpu.pc() == a.address_of("tail");
        boundary_cases += at_boundary;
        rig.cpu.set_irq(8, true);
        CHECK(rig.cpu.run(2000).reason == StopReason::Budget);
        const auto& g = rig.cpu.gpr;
        CHECK(g[8] == 4);                // the handler ran, with its own loop
        CHECK(g[2] == 21 && g[5] == 1);  // and the interrupted loop still ran 21 times
        CHECK(rig.cpu.pc() == a.address_of("end"));
        // Never taken between the instruction at $rpe and the last one of the block.
        CHECK(g[7] != a.address_of("tail"));
        if (at_boundary)
            CHECK(g[7] == rig.cpu.read_ctrl(mepreg::rpb) || g[7] == a.address_of("tail") + 2);
    }
    CHECK(boundary_cases >= 4);
}

void mep_sleep_wake() {
    {
        Rig rig;
        irq8_handler(rig);
        rig.intc_init(0x100);
        rig.cpu.ctrl[mepreg::psw] = meppsw::iec | meppsw::hie;
        Asm a(kMain);
        a.sleep();
        a.label("after");
        a.addi(r1, 1);
        a.label("end");
        a.bra("end");
        rig.load(a, kMain);
        RunResult r = rig.cpu.run(100);
        CHECK(r.reason == StopReason::Sleep && r.cycles == 1 && rig.cpu.sleeping());
        r = rig.cpu.run(100);
        CHECK(r.reason == StopReason::Sleep && r.cycles == 0);
        rig.cpu.set_irq(5, true);  // not enabled in the controller: no wake
        r = rig.cpu.run(100);
        CHECK(r.reason == StopReason::Sleep && r.cycles == 0 && rig.cpu.gpr[1] == 0);
        rig.cpu.set_irq(8, true);
        r = rig.cpu.run(100);
        CHECK(r.reason == StopReason::Budget && !rig.cpu.sleeping());
        CHECK(rig.cpu.gpr[9] == 1 && rig.cpu.gpr[1] == 1 && rig.cpu.gpr[5] == a.address_of("after"));
    }
    {
        // With interrupts off in $psw the request still ends the sleep; the program
        // goes on after it without taking the interrupt.
        Rig rig;
        irq8_handler(rig);
        rig.intc_init(0x100);
        rig.cpu.ctrl[mepreg::psw] = meppsw::hie;
        Asm a(kMain);
        a.sleep();
        a.addi(r1, 1);
        a.label("end");
        a.bra("end");
        rig.load(a, kMain);
        CHECK(rig.cpu.run(100).reason == StopReason::Sleep);
        rig.cpu.set_irq(8, true);
        CHECK(rig.cpu.run(100).reason == StopReason::Budget);
        CHECK(rig.cpu.gpr[9] == 0 && rig.cpu.gpr[1] == 1);
    }
    {
        // halt behaves the same and shows in $psw.
        Rig rig;
        irq8_handler(rig);
        rig.intc_init(0x100);
        rig.cpu.ctrl[mepreg::psw] = meppsw::iec | meppsw::hie;
        Asm a(kMain);
        a.halt();
        a.addi(r1, 1);
        a.label("end");
        a.bra("end");
        rig.load(a, kMain);
        CHECK(rig.cpu.run(100).reason == StopReason::Sleep && rig.cpu.sleeping());
        CHECK(rig.cpu.ctrl[mepreg::psw] & meppsw::halt);
        rig.cpu.set_irq(8, true);
        CHECK(rig.cpu.run(100).reason == StopReason::Budget);
        CHECK(!(rig.cpu.ctrl[mepreg::psw] & meppsw::halt) && rig.cpu.gpr[9] == 1 && rig.cpu.gpr[1] == 1);
    }
}

// A compare value the counter is already at or past ends the wait at the next count
// (the loader's delay routine starts the counter at 1).
void timer_compare_not_above_count() {
    for (std::uint32_t compare : {0u, 1u}) {
        Rig rig;
        spin(rig);
        MepCpu& c = rig.cpu;
        c.control_bus_write(0x405, 0);
        c.control_bus_write(0x401, compare);
        c.control_bus_write(0x400, 1);
        c.control_bus_write(0x404, 0);
        c.control_bus_write(0x402, 1);
        c.run(2);
        CHECK((c.control_bus_read(0x404) & 1) == 1 && (c.control_bus_read(0x402) & 1) == 0);
    }
}

// "Read a device, wait on the timer, read again" is still a wait: most of the loaders'
// waits have that shape.
void stuck_wait_sees_poll_with_delay() {
    const auto loop = [](Asm& a, bool acknowledge) {
        a.movh(r2, 0xE000);
        a.movi8(r1, 0);
        a.movi16(r6, 200);
        a.movi8(r3, 1);
        a.label("again");
        a.lw(r7, r2);  // the poll
        if (acknowledge)
            a.sw16(r3, 8, r2);  // and something done to a device: progress
        a.stcb(r1, 0x403);
        a.stcb(r1, 0x405);
        a.stcb(r6, 0x401);
        a.stcb(r3, 0x400);
        a.stcb(r1, 0x404);
        a.stcb(r3, 0x402);
        a.label("p");
        a.ldcb(r4, 0x404);
        a.and3(r4, r4, 1);
        a.beqz(r4, "p");
        a.stcb(r1, 0x404);
        a.stcb(r1, 0x402);
        a.addi(r5, 1);
        a.bra("again");
    };
    {
        Rig rig;
        rig.diag.set_stuck_window(20000);
        Asm a(kMain);
        loop(a, false);
        rig.load(a, kMain);
        const RunResult r = rig.cpu.run(2'000'000);
        CHECK(r.reason == StopReason::Fault && rig.diag.report().kind == "stuck wait");
        CHECK(rig.diag.report().detail.find("e0000000") != std::string::npos);
        CHECK(rig.cpu.gpr[5] > 10);  // it did go round, delay after delay
    }
    {
        // The same loop writing to a device each time round is doing something.
        Rig rig;
        rig.diag.set_stuck_window(20000);
        Asm a(kMain);
        loop(a, true);
        rig.load(a, kMain);
        CHECK(rig.cpu.run(300'000).reason == StopReason::Budget && !rig.diag.stopped());
    }
}

// A polled register whose value keeps changing is not a stuck wait.
void stuck_wait_ignores_changing_value() {
    Diagnostics d;
    d.set_stuck_window(1000);
    for (std::uint32_t i = 0; i < 400 && !d.stopped(); i++) {
        d.on_access(0x800200, 0xE0050024, 4, false, i);
        d.note_instructions(10);
    }
    CHECK(!d.stopped());
    Diagnostics same;
    same.set_stuck_window(1000);
    for (std::uint32_t i = 0; i < 400 && !same.stopped(); i++) {
        same.on_access(0x800200, 0xE0050024, 4, false, 7);
        same.note_instructions(10);
    }
    CHECK(same.stopped());
}

// One look at a device and then a long timer delay is a delay, not a wait on the device.
void stuck_wait_allows_long_delay() {
    Diagnostics d;
    d.set_stuck_window(1000);
    d.on_access(0x800200, 0xE0050024, 4, false, 7);
    for (std::uint32_t i = 0; i < 2000 && !d.stopped(); i++) {
        d.on_control_bus(0x800210, 0x404, false, 0, true);  // the delay loop reads the status of a counting timer
        d.note_instructions(10);
    }
    CHECK(!d.stopped());
    // Polling the device again and again between delays is still caught.
    Diagnostics poll;
    poll.set_stuck_window(1000);
    for (std::uint32_t i = 0; i < 400 && !poll.stopped(); i++) {
        poll.on_access(0x800200, 0xE0050024, 4, false, 7);
        for (int k = 0; k < 3; k++) {
            poll.on_control_bus(0x800210, 0x404, false, 0, true);
            poll.note_instructions(5);
        }
    }
    CHECK(poll.stopped() && poll.report().kind == "stuck wait");
}

void mep_timer() {
    for (std::uint64_t hz : {std::uint64_t{56'000'000}, std::uint64_t{111'000'000}}) {
        Rig rig;
        rig.cpu.set_clock_hz(hz);
        CHECK(rig.cpu.clock_hz() == hz);
        const std::uint32_t ticks = static_cast<std::uint32_t>(10 * (hz / 1'000'000));  // 10 microseconds
        spin(rig);
        MepCpu& c = rig.cpu;
        c.control_bus_write(0x403, 0);
        c.control_bus_write(0x405, 0);
        c.control_bus_write(0x401, ticks);
        c.control_bus_write(0x400, 1);
        c.control_bus_write(0x404, 0);
        c.control_bus_write(0x402, 1);
        // The counter starts at 1 and counts one per cycle up to the compare value.
        c.run(ticks - 2);
        CHECK((c.control_bus_read(0x404) & 1) == 0);
        c.run(1);
        CHECK((c.control_bus_read(0x404) & 1) == 1);
        CHECK((c.control_bus_read(0x402) & 1) == 0 && c.control_bus_read(0x400) == ticks);
        c.control_bus_write(0x404, 0);
        CHECK(c.control_bus_read(0x404) == 0);
        c.run(5000);
        CHECK(c.control_bus_read(0x404) == 0);  // stopped: it does not fire again
    }
    {
        // The clock divider: 2^n cycles a count.
        Rig rig;
        spin(rig);
        MepCpu& c = rig.cpu;
        c.control_bus_write(0x405, 2);
        c.control_bus_write(0x401, 10);
        c.control_bus_write(0x400, 1);
        c.control_bus_write(0x402, 1);
        c.run(35);
        CHECK((c.control_bus_read(0x404) & 1) == 0);
        c.run(1);
        CHECK((c.control_bus_read(0x404) & 1) == 1);
    }
    {
        // second_loader's delay routine, as it is written.
        Rig rig;
        prog(rig, [](Asm& a) {
            a.movi8(r1, 0);
            a.movi8(r2, 100);
            a.movi8(r3, 1);
            a.stcb(r1, 0x403);
            a.stcb(r1, 0x405);
            a.stcb(r2, 0x401);
            a.stcb(r3, 0x400);
            a.stcb(r1, 0x404);
            a.stcb(r3, 0x402);
            a.label("p");
            a.ldcb(r4, 0x404);
            a.and3(r4, r4, 1);
            a.beqz(r4, "p");
            a.stcb(r1, 0x404);
            a.stcb(r1, 0x402);
            a.addi(r5, 1);
        });
        CHECK(rig.cpu.gpr[5] == 1);
    }
    {
        // What is not modelled stops the run rather than pretending.
        const struct {
            bool write;
            std::uint32_t reg, value;
        } cases[] = {{false, 0x800, 0}, {true, 0x410, 1}, {true, 3, 1}, {true, 0x403, 1}, {false, 1, 0}};
        for (const auto& k : cases) {
            Rig rig;
            Asm a(kMain);
            a.movi8(r1, static_cast<int>(k.value));
            if (k.write)
                a.stcb(r1, static_cast<int>(k.reg));
            else
                a.ldcb(r1, static_cast<int>(k.reg));
            rig.load(a, kMain);
            CHECK(rig.cpu.run(10).reason == StopReason::Fault);
            CHECK(rig.diag.report().kind == "unmapped access");
            CHECK(rig.diag.report().detail.find("control bus") != std::string::npos);
            CHECK(rig.diag.report().detail.find("00000001") == std::string::npos);  // only the register is named
        }
    }
}

void mep_cfg_vector_base() {
    for (std::uint32_t cfg : {std::uint32_t{0x08}, std::uint32_t{0x18}}) {
        Rig rig;
        rig.cpu.ctrl[mepreg::cfg] = cfg;
        Asm a(kMain);
        a.w(0x0006);
        rig.load(a, kMain);
        CHECK(rig.cpu.run(10).reason == StopReason::Fault);
        // Bit 4 clear: the table at 0x800000. Set: the same memory at its other address.
        CHECK(rig.cpu.pc() == ((cfg & 0x10) ? 0x00040008u : 0x00800008u));
    }
    {
        // With bit 4 set a hardware interrupt goes to 0x40030 + 4n.
        Rig rig;
        rig.cpu.ctrl[mepreg::cfg] = 0x18;
        rig.intc_init(0x100);
        rig.cpu.ctrl[mepreg::psw] = meppsw::iec | meppsw::hie;
        Asm v(kVec + 0x50);
        v.label("x");
        v.bra("x");
        rig.load(v, kVec + 0x50);
        spin(rig);
        rig.cpu.set_irq(8, true);
        rig.cpu.run(5);
        CHECK(rig.cpu.pc() == 0x00040050);
    }
}

}  // namespace

void register_mep_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["mep_moves_arith"] = mep_moves_arith;
    tests["mep_load_store"] = mep_load_store;
    tests["mep_branches"] = mep_branches;
    tests["mep_optional_groups"] = mep_optional_groups;
    tests["mep_ctrl_regs"] = mep_ctrl_regs;
    tests["mep_unknown_stops"] = mep_unknown_stops;
    tests["mep_fetch_fault"] = mep_fetch_fault;
    tests["mep_code_at_hand"] = mep_code_at_hand;
    tests["mep_decode_total"] = mep_decode_total;
    tests["mep_stuck_wait"] = mep_stuck_wait;
    tests["mep_trace_masked"] = mep_trace_masked;
    tests["mep_exception_ri"] = mep_exception_ri;
    tests["mep_exception_zdiv"] = mep_exception_zdiv;
    tests["mep_swi"] = mep_swi;
    tests["mep_irq_basic"] = mep_irq_basic;
    tests["mep_irq_priority"] = mep_irq_priority;
    tests["mep_irq_active_number"] = mep_irq_active_number;
    tests["mep_repeat_basic"] = mep_repeat_basic;
    tests["mep_repeat_tail_branch"] = mep_repeat_tail_branch;
    tests["mep_repeat_context_switch"] = mep_repeat_context_switch;
    tests["mep_sleep_wake"] = mep_sleep_wake;
    tests["mep_timer"] = mep_timer;
    tests["timer_compare_not_above_count"] = timer_compare_not_above_count;
    tests["stuck_wait_sees_poll_with_delay"] = stuck_wait_sees_poll_with_delay;
    tests["stuck_wait_ignores_changing_value"] = stuck_wait_ignores_changing_value;
    tests["stuck_wait_allows_long_delay"] = stuck_wait_allows_long_delay;
    tests["mep_cfg_vector_base"] = mep_cfg_vector_base;
}
