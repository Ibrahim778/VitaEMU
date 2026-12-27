// The Allegrex's caches with what is in them (AllegrexCaches): what a program sees of memory through them and around
// them. What a PSP's do is from PPSSPP's hardware pages ("caches"), the tags from what its kernel does with them
// (uofw's sysmem). The programs are ours.
#include <cstring>
#include <functional>
#include <map>
#include <memory>
#include <string>

#include "allegrex_asm.h"
#include "core/bus.h"
#include "core/diagnostics.h"
#include "cpu/allegrex/allegrex.h"
#include "cpu/allegrex/allegrex_clock.h"
#include "hw/psp/kermit.h"
#include "test_util.h"

using namespace vitaemu;
using namespace vitaemu::allegrexasm;

namespace {

constexpr std::uint32_t kMain = 0x88000000, kData = 0x88080000, kAround = 0x20000000;
constexpr std::uint32_t kWay = 0x2000;  // so far apart lines share a set

struct Rig {
    Bus bus;
    Diagnostics diag;
    Allegrex cpu{bus, diag};

    Rig() {
        bus.map_ram(0x08000000, std::make_shared<Ram>(0x200000), 0, 0x200000, "main");
        bus.set_observer(&diag);
        cpu.take_time(std::make_unique<AllegrexClock>(psp_memory_clocks()));
        cpu.reset();
        cpu.cop0[c0::status] = c0status::cu0;
        cpu.gpr[s0] = kData;
        cpu.gpr[s1] = kData + kAround;
    }
    std::uint32_t memory(std::uint32_t vaddr) {
        std::uint32_t value = 0;
        CHECK(bus.read(vaddr & 0x1FFFFFFF, 4, value));
        return value;
    }
    void poke(std::uint32_t vaddr, std::uint32_t value) { CHECK(bus.write(vaddr & 0x1FFFFFFF, 4, value)); }
    void run(const std::function<void(Asm&)>& body, std::uint32_t at = kMain) {
        Asm a(at);
        body(a);
        a.halt();
        a.nop();
        CHECK(bus.write_block(at & 0x1FFFFFFF, a.bytes()));
        cpu.set_pc(at);
        cpu.run(1'000'000);
        if (diag.stopped() || !cpu.sleeping())
            throw TestFailure("the program did not end");
        cpu.set_irq(0, true);  // awake again
        cpu.cop0[c0::status] |= 0x400;
        cpu.run(1);
        cpu.set_irq(0, false);
        cpu.cop0[c0::status] &= ~0x400u;
        code += 0x1000;
    }
    std::uint32_t code = kMain;
    void go(const std::function<void(Asm&)>& body) { run(body, code); }  // where no code has been
};

void allegrex_caches_data() {
    Rig r;
    r.poke(kData, 1);
    r.poke(kData + 4, 2);
    r.go([](Asm& a) {
        a.li(t0, 0x11);
        a.sw(t0, 0, s0);  // through the cache
        a.lw(t1, 0, s0);
        a.lw(t2, 0, s1);  // through it, around it
        a.li(t0, 0x22);
        a.sw(t0, 4, s1);  // around it
        a.lw(t3, 4, s0);
        a.lw(t4, 4, s1);
    });
    CHECK(r.cpu.gpr[t1] == 0x11 && r.cpu.gpr[t2] == 1 && r.cpu.gpr[t3] == 2 && r.cpu.gpr[t4] == 0x22);
    CHECK(r.memory(kData) == 1 && r.memory(kData + 4) == 0x22);
    // Written back, the whole line goes; what memory had of it is lost.
    r.go([](Asm& a) {
        a.cache(0x1A, 60, s0);
        a.lw(t1, 4, s0);
    });
    CHECK(r.memory(kData) == 0x11 && r.memory(kData + 4) == 2 && r.cpu.gpr[t1] == 2);
    // Still there, and no longer changed.
    r.poke(kData, 0x33);
    r.go([](Asm& a) {
        a.cache(0x1B, 0, s0);
        a.lw(t1, 0, s0);
    });
    CHECK(r.memory(kData) == 0x33 && r.cpu.gpr[t1] == 0x33);
    // Dropped with what was changed.
    r.go([](Asm& a) {
        a.li(t0, 0x44);
        a.sb(t0, 1, s0);
        a.lw(t1, 0, s0);
        a.cache(0x19, 0, s0);
        a.lw(t2, 0, s0);
    });
    CHECK(r.cpu.gpr[t1] == 0x4433 && r.cpu.gpr[t2] == 0x33 && r.memory(kData) == 0x33);
    // The user's address and the kernel's are the same line.
    r.cpu.gpr[s2] = kData & 0x1FFFFFFF;
    r.go([](Asm& a) {
        a.li(t0, 0x55);
        a.sw(t0, 0, s2);
        a.lw(t1, 0, s0);
    });
    CHECK(r.cpu.gpr[t1] == 0x55 && r.memory(kData) == 0x33);
    // A reset forgets.
    r.cpu.reset();
    r.cpu.cop0[c0::status] = c0status::cu0;
    r.cpu.gpr[s0] = kData;
    r.go([](Asm& a) { a.lw(t1, 0, s0); });
    CHECK(r.cpu.gpr[t1] == 0x33);
}

void allegrex_caches_lines() {
    Rig r;
    for (unsigned n = 0; n < 4; n++)
        r.poke(kData + n * kWay, 0x100 + n);
    // Two ways: the third line sends away the one that was used longest ago, here the second.
    r.go([](Asm& a) {
        a.li(t0, 0x200);
        a.sw(t0, 0, s0);
        a.li(t0, 0x201);
        a.sw(t0, 0x2000, s0);
        a.lw(t1, 0, s0);
        a.lw(t2, 0x4000, s0);
    });
    CHECK(r.memory(kData) == 0x100 && r.memory(kData + kWay) == 0x201 && r.cpu.gpr[t2] == 0x102);
    // By its place: the oldest, then the other.
    r.go([](Asm& a) { a.cache(0x14, 0, zero); });
    CHECK(r.memory(kData) == 0x200);
    r.poke(kData + 2 * kWay, 0x302);
    r.go([](Asm& a) {
        a.lw(t1, 0x4000, s0);
        a.cache(0x14, 0, zero);
        a.lw(t2, 0x4000, s0);
    });
    CHECK(r.cpu.gpr[t1] == 0x102 && r.cpu.gpr[t2] == 0x302);
    // A line that is held stays, whoever comes; until it is let go. It does not hinder what drops it.
    r.go([](Asm& a) {
        a.cache(0x14, 0, zero);
        a.cache(0x14, 0, zero);
        a.cache(0x1F, 0, s0);
        a.li(t0, 0x400);
        a.sw(t0, 0, s0);
        a.lw(t1, 0x2000, s0);
        a.lw(t1, 0x4000, s0);
        a.lw(t1, 0x6000, s0);
        a.lw(t1, 0x2000, s0);
    });
    CHECK(r.memory(kData) == 0x200);
    r.go([](Asm& a) {
        a.cache(0x16, 0, zero);
        a.lw(t1, 0x4000, s0);
        a.lw(t1, 0x6000, s0);
    });
    CHECK(r.memory(kData) == 0x400);
    r.go([](Asm& a) {
        a.cache(0x1F, 0, s0);
        a.li(t0, 0x500);
        a.sw(t0, 0, s0);
        a.cache(0x19, 0, s0);
        a.lw(t1, 0, s0);
    });
    CHECK(r.cpu.gpr[t1] == 0x400);
    // Claimed without a look at memory: what lay there stays, and all of it is written back.
    r.go([](Asm& a) {
        a.cache(0x14, 0, zero);
        a.cache(0x14, 0, zero);
        a.lw(t1, 0, s0);
        a.cache(0x19, 0, s0);
        a.cache(0x18, 0x2000, s0);
        a.lw(t2, 0x2000, s0);
        a.li(t0, 0x601);
        a.sw(t0, 0x2004, s0);
        a.cache(0x1B, 0x2000, s0);
    });
    CHECK(r.cpu.gpr[t2] == 0x400 && r.memory(kData + kWay) == 0x400 && r.memory(kData + kWay + 4) == 0x601);
}

// What a kernel does with the tags: it writes back what is changed, asks whether an address is there, and drops all.
void allegrex_caches_tags() {
    Rig r;
    for (unsigned n = 0; n < 3; n++)
        r.poke(kData + n * 0x40, 0x100 + n);
    r.go([](Asm& a) {
        a.li(t0, 0x200);
        a.sw(t0, 0, s0);
        a.lw(t1, 0x40, s0);
        a.cache(0x10, 0, s0);
        a.mfc0(t2, c0::taglo);
        a.mfc0(t3, c0::taghi);
        a.cache(0x10, 0x40, s0);
        a.mfc0(t4, c0::taglo);
        a.mfc0(t5, c0::taghi);
    });
    // The address from bit 13 on, bit 19 there, bit 20 changed.
    const std::uint32_t tag = kData >> 13;
    CHECK(tag == (r.cpu.gpr[t2] & 0x7FFFF) || tag == (r.cpu.gpr[t3] & 0x7FFFF));
    CHECK((r.cpu.gpr[t2] == (tag | 3u << 19)) != (r.cpu.gpr[t3] == (tag | 3u << 19)));
    CHECK((r.cpu.gpr[t4] == (tag | 1u << 19)) != (r.cpu.gpr[t5] == (tag | 1u << 19)));
    CHECK(r.memory(kData) == 0x100);
    r.go([](Asm& a) {
        a.addiu(t0, zero, 0);
        a.label("next");
        a.cache(0x10, 0, t0);
        a.mfc0(t1, c0::taglo);
        a.mfc0(t2, c0::taghi);
        for (const int t : {t1, t2}) {
            const std::string over = "over" + std::to_string(t);
            a.srl(t3, t, 20);
            a.andi(t3, t3, 1);
            a.beq(t3, zero, over);
            a.sll(t3, t, 13);
            a.addu(t3, t3, t0);
            a.cache(0x1A, 0, t3);
            a.label(over);
        }
        a.addiu(t0, t0, 0x40);
        a.addiu(t3, zero, 0x2000);
        a.bne(t0, t3, "next");
        a.nop();
    });
    CHECK(r.memory(kData) == 0x200);
    // Everything dropped, changed or not.
    r.go([](Asm& a) {
        a.li(t0, 0x300);
        a.sw(t0, 0x80, s0);
        a.mtc0(zero, c0::taglo);
        a.mtc0(zero, c0::taghi);
        a.addiu(t0, zero, 0);
        a.label("next");
        a.cache(0x11, 0, t0);
        a.cache(0x13, 0, t0);
        a.addiu(t0, t0, 0x40);
        a.addiu(t3, zero, 0x4000);
        a.bne(t0, t3, "next");
        a.nop();
        a.lw(t1, 0x80, s0);
        a.cache(0x10, 0xC0, zero);
        a.mfc0(t2, c0::taglo);
        a.mfc0(t3, c0::taghi);
    });
    CHECK(r.cpu.gpr[t1] == 0x102 && !(r.cpu.gpr[t2] >> 19 & 1) && !(r.cpu.gpr[t3] >> 19 & 1));
}

void allegrex_caches_code() {
    // A function that gives a number, and another over it.
    const auto run = [](std::uint32_t around, const std::function<void(Asm&)>& step) {
        Rig r;
        Asm f(kData), g(kData);
        for (const auto& [a, n] : {std::pair{&f, 1}, {&g, 2}}) {
            a->jr(ra);
            a->addiu(v0, zero, n);
        }
        CHECK(r.bus.write_block(kData & 0x1FFFFFFF, f.bytes()));
        std::uint32_t second = 0;
        std::memcpy(&second, g.bytes().data() + 4, 4);
        r.cpu.gpr[t0] = second;
        r.cpu.gpr[s1] = kData + around;
        r.go([&](Asm& a) {
            a.jalr(ra, s0);
            a.nop();
            a.move(s3, v0);
            a.sw(t0, 4, s1);
            step(a);
            a.jalr(ra, s0);
            a.nop();
        });
        CHECK(r.cpu.gpr[s3] == 1);
        return r.cpu.gpr[v0];
    };
    const auto keep = [](Asm&) {};
    const auto drop = [](Asm& a) { a.cache(0x08, 0, s0); };
    const auto both = [](Asm& a) {
        a.cache(0x1A, 0, s0);
        a.cache(0x08, 0, s0);
    };
    CHECK(run(0, keep) == 1 && run(0, drop) == 1 && run(0, both) == 2);
    CHECK(run(kAround, keep) == 1 && run(kAround, drop) == 2);
    CHECK(run(0, [](Asm& a) { a.cache(0x1A, 0, s0); }) == 1);
    CHECK(run(kAround, [](Asm& a) {
              a.cache(0x04, 0, zero);
              a.cache(0x04, 0, zero);
          }) == 2);
    // Around the caches it is run as memory has it.
    Rig r;
    r.cpu.gpr[s2] = 0x24020007;  // addiu v0, zero, 7
    r.run(
        [](Asm& a) {
            a.li(t0, kMain + kAround + 0x20);
            a.sw(s2, 0, t0);
            a.addiu(v0, zero, 0);
            while (a.here() < kMain + kAround + 0x20)
                a.nop();
            a.nop();
        },
        kMain + kAround);
    CHECK(r.cpu.gpr[v0] == 7);
}

void allegrex_caches_stops() {
    const auto stops = [](const std::function<void(Asm&)>& body) {
        Rig r;
        r.cpu.gpr[s0] = 0x88200000;  // behind the memory
        Asm a(kMain);
        body(a);
        a.halt();
        CHECK(r.bus.write_block(kMain & 0x1FFFFFFF, a.bytes()));
        r.cpu.set_pc(kMain);
        r.cpu.run(10'000);
        return r.diag.stopped();
    };
    CHECK(stops([](Asm& a) { a.lw(t0, 0, s0); }));
    CHECK(stops([](Asm& a) { a.sb(t0, 0, s0); }));
    CHECK(stops([](Asm& a) { a.cache(0x1E, 0, s0); }));
    CHECK(stops([](Asm& a) {
        a.cache(0x18, 0, s0);
        a.cache(0x1A, 0, s0);
    }));  // it was claimed, and cannot go back
    CHECK(stops([](Asm& a) {
        a.jr(s0);
        a.nop();
    }));
    CHECK(stops([](Asm& a) { a.cache(0x1D, 0, zero); }));
    CHECK(!stops([](Asm& a) {
        a.cache(0x18, 0, s0);
        a.cache(0x19, 0, s0);
        a.cache(0x1A, 0, s0);
    }));
}

}  // namespace

void register_allegrex_caches_tests(std::map<std::string, std::function<void()>>& tests) {
#define T(name) tests[#name] = name
    T(allegrex_caches_data);
    T(allegrex_caches_lines);
    T(allegrex_caches_tags);
    T(allegrex_caches_code);
    T(allegrex_caches_stops);
#undef T
}
