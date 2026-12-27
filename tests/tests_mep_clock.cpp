// How long a MeP core takes for its instructions (cpu/mep/mep_clock.h).
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>

#include "core/bus.h"
#include "core/diagnostics.h"
#include "cpu/mep/mep.h"
#include "cpu/mep/mep_clock.h"
#include "machine/cmep_machine.h"
#include "mep_asm.h"
#include "test_util.h"

using namespace vitaemu;
using namespace vitaemu::mepasm;

namespace {
constexpr std::uint32_t kMain = 0x801000, kData = 0x810000, kFar = 0x40000;

// Below 800000 no cache helps.
constexpr unsigned kReach = 7;
constexpr MepClock::Kind kKind = {.cache = 1024, .ways = 2, .miss = 20, .reach = [](std::uint32_t addr) {
                                      return addr >= 0x800000 ? MepClock::kCached : int{kReach};
                                  }};

struct Timed {
    Bus bus;
    Diagnostics diag;
    std::shared_ptr<Ram> ram = std::make_shared<Ram>(0x40000);
    MepClock clock{kKind};
    MepCpu cpu{bus, diag};

    explicit Timed(const Asm& a) {
        bus.map_ram(0x800000, ram, 0, 0x40000, "ram");
        bus.map_ram(kFar, ram, 0, 0x40000, "ram, uncached");
        bus.set_observer(&diag);
        cpu.media_core = true;
        cpu.reset();
        cpu.clock = &clock;
        CHECK(bus.write_block(kMain, a.bytes()));
        cpu.set_pc(kMain);
    }
    // The clocks to where the program sleeps, `turn` at a time. The sleep is one of them.
    std::uint64_t asleep_after(std::uint64_t turn = 100'000) {
        std::uint64_t clocks = 0;
        for (;;) {
            const RunResult r = cpu.run(turn);
            clocks += r.cycles;
            CHECK(r.reason != StopReason::Fault && r.cycles <= turn && clocks < 100'000);
            if (r.reason == StopReason::Sleep)
                return clocks;
        }
    }
};

template <class Body>
Asm program(Body body) {
    Asm a(kMain);
    body(a);
    a.sleep();
    return a;
}
// What `body` takes with its data at hand: a first pass brings them.
template <class Body>
std::uint64_t clocks_of(Body body) {
    Timed t(program(body));
    t.asleep_after();
    t.cpu.reset();
    t.cpu.set_pc(kMain);
    return t.asleep_after() - 1;
}

// A line of two ways: the one that was used least recently goes.
void mep_clock_lines() {
    MepCacheLines lines(1024, 2);  // eight sets
    CHECK(!lines.use(0x1000) && lines.use(0x103F) && !lines.use(0x1040));
    CHECK(!lines.use(0x1200) && lines.use(0x1000));
    CHECK(!lines.use(0x1400) && lines.use(0x1000) && !lines.use(0x1200));  // in 1400's place
    CHECK(!lines.use(0x1400));
    lines.drop(0x1410);
    CHECK(lines.use(0x1200) && !lines.use(0x1400) && lines.use(0x1200));
    lines.drop(0x1800);  // is not there
    CHECK(lines.use(0x1200) && lines.use(0x1400));
}

// Results that come late, what holds everything up, and branches.
void mep_clock_waits() {
    CHECK(clocks_of([](Asm& a) {
              a.nop();
              a.addi(r1, 1);
              a.add3(r2, r1, r1);
          }) == 3);
    // A load's result is there for the instruction after the next.
    const auto load = [](auto then) {
        return clocks_of([&](Asm& a) {
            a.li(r1, kData);
            a.lw(r2, r1);
            then(a);
        });
    };
    const std::uint64_t loaded = load([](Asm&) {});
    CHECK(loaded == 3);
    CHECK(load([](Asm& a) { a.addi(r2, 1); }) == loaded + 2);
    CHECK(load([](Asm& a) { a.addi(r3, 1); }) == loaded + 1);
    CHECK(load([](Asm& a) {
              a.nop();
              a.addi(r2, 1);
          }) == loaded + 2);
    CHECK(load([](Asm& a) { a.movi8(r2, 1); }) == loaded + 1);  // writes it only
    // A product's, one clock later still; and who waited once does not wait again.
    CHECK(clocks_of([](Asm& a) {
              a.mulr(r1, r2);
              a.addi(r1, 1);
              a.addi(r1, 1);
          }) == 5);
    CHECK(clocks_of([](Asm& a) {
              a.mulr(r1, r2);
              a.nop();
              a.addi(r1, 1);
          }) == 4);
    CHECK(clocks_of([](Asm& a) {
              a.mulr(r1, r2);
              a.nop();
              a.nop();
              a.addi(r1, 1);
          }) == 4);
    CHECK(clocks_of([](Asm& a) {
              a.mul(r1, r2);
              a.ldc(r3, c_lo);
          }) == 4);
    CHECK(clocks_of([](Asm& a) {
              a.movi8(r2, 3);
              a.div(r1, r2);
              a.nop();
          }) == 3 + 33);
    // Only a branch that is taken.
    CHECK(clocks_of([](Asm& a) {
              a.movi8(r1, 1);
              a.beqz(r1, "on");
              a.label("on");
          }) == 2);
    CHECK(clocks_of([](Asm& a) {
              a.movi8(r1, 1);
              a.bnez(r1, "on");
              a.nop();
              a.label("on");
          }) == 3);
}

// Lines that have to come, and memory without a cache.
void mep_clock_memory() {
    // A line comes once, for loads and stores.
    const auto body = [](std::initializer_list<std::uint32_t> loads, std::initializer_list<std::uint32_t> stores) {
        return program([&](Asm& a) {
            for (std::uint32_t at : loads) {
                a.li(r1, at);
                a.lw(r2, r1);
            }
            for (std::uint32_t at : stores) {
                a.li(r1, at);
                a.sw(r2, r1);
            }
        });
    };
    const auto takes = [&](std::initializer_list<std::uint32_t> loads, std::initializer_list<std::uint32_t> stores) {
        Timed t(body(loads, stores));
        return t.asleep_after() - 1 - 3 * (loads.size() + stores.size());
    };
    CHECK(takes({kData}, {}) == kKind.miss && takes({}, {kData}) == kKind.miss);
    CHECK(takes({kData, kData + 60}, {kData + 4}) == kKind.miss);
    CHECK(takes({kData, kData + 64}, {}) == 2 * kKind.miss);
    CHECK(takes({kFar + 0x10000, kFar + 0x10000}, {}) == 2 * kReach && takes({}, {kFar + 0x10000}) == kReach);
    // A line that is dropped has to come again; one that is written back is still there; one that was asked for is on
    // its way.
    const auto with = [](std::uint32_t op, bool before) {
        Timed t(program([&](Asm& a) {
            a.li(r1, kData);
            if (!before)
                a.lw(r2, r1);
            a.w(op | r1 << 4);
            a.lw(r2, r1);
        }));
        return t.asleep_after() - 1 - 4 - !before;
    };
    CHECK(with(0x7004 | 5 << 8, false) == kKind.miss);
    CHECK(with(0x7004 | 2 << 8, false) == 2 * kKind.miss && with(0x7004 | 6 << 8, false) == 2 * kKind.miss);
    CHECK(with(0x7005, true) == 0);
}

// However its time is cut into turns, a program takes as long, and none is longer than it was given.
void mep_clock_turns() {
    const auto run = [](std::uint64_t turn) {
        Timed t(program([](Asm& a) {
            a.li(r1, kData);
            a.movi8(r3, 20);
            a.movi8(r5, 7);
            a.label("again");
            a.lw(r2, r1);
            a.add3(r4, r2, r4);
            a.addi(r1, 28);
            a.divu(r4, r5);
            a.addi(r3, -1);
            a.bnez(r3, "again");
        }));
        const std::uint64_t clocks = t.asleep_after(turn);
        CHECK(t.cpu.instructions() == clocks);
        return clocks;
    };
    const std::uint64_t whole = run(100'000);
    CHECK(whole > 20 * (6 + 33));
    for (std::uint64_t turn : {1, 2, 7, 16, 64})
        CHECK(run(turn) == whole);
}

// Every instruction, run with one register after the other changed: what makes a difference is in mep_uses.
void mep_clock_uses() {
    constexpr std::size_t kSize = 0x100'0000;
    constexpr std::uint32_t kAt = 0x80'0000;
    static std::set<std::uint32_t> reached;
    const auto ram = std::make_shared<Ram>(kSize);
    const auto filled = [](std::uint32_t at) { return static_cast<std::uint8_t>(at * 77 ^ at >> 8); };
    for (std::uint32_t at = 0; at < kSize; at++)
        ram->bytes()[at] = filled(at);
    struct Core {
        Bus bus;
        Diagnostics diag;
        MepClock clock{{.cache = 1024, .ways = 2, .reach = [](std::uint32_t addr) {
                            reached.insert(addr & (kSize - 4));
                            return MepClock::kCached;
                        }}};
        MepCpu cpu{bus, diag};
        explicit Core(const std::shared_ptr<Ram>& ram) {
            bus.map_ram(0, ram, 0, kSize, "ram");
            bus.set_observer(&diag);
            cpu.media_core = true;
            cpu.clock = &clock;
        }
    };
    using Registers = std::array<std::uint32_t, 18>;  // with $hi and $lo
    struct After {
        Registers r;
        std::uint32_t pc, lp;
        std::map<std::uint32_t, std::uint32_t> memory;
        bool ok;
    };
    auto core = std::make_unique<Core>(ram);
    const auto run = [&](std::uint32_t op, std::uint32_t ext, const Registers& r) {
        MepCpu& cpu = core->cpu;
        cpu.reset();
        core->clock.owed = 0;
        reached.clear();
        cpu.ctrl[mepreg::cfg] = 8;
        for (unsigned n = 0; n < 16; n++)
            cpu.gpr[n] = r[n];
        cpu.ctrl[mepreg::hi] = r[16];
        cpu.ctrl[mepreg::lo] = r[17];
        for (unsigned n = 0; n < 4; n++)
            ram->bytes()[kAt + n] = static_cast<std::uint8_t>((op | ext << 16) >> 8 * n);
        cpu.set_pc(kAt);
        After a = {};
        a.ok = cpu.run(1).reason != StopReason::Fault;
        for (unsigned n = 0; n < 16; n++)
            a.r[n] = cpu.gpr[n];
        a.r[16] = cpu.ctrl[mepreg::hi];
        a.r[17] = cpu.ctrl[mepreg::lo];
        a.pc = cpu.pc();
        a.lp = cpu.ctrl[mepreg::lp];
        for (std::uint32_t at : reached)
            for (unsigned n = 0; n < 4; n++) {
                a.memory[at] = a.memory[at] << 8 | ram->bytes()[at + n];
                ram->bytes()[at + n] = filled(at + n);
            }
        if (!a.ok)
            core = std::make_unique<Core>(ram);
        return a;
    };
    std::mt19937 random(1);
    std::map<std::string, unsigned> times;
    for (unsigned n = 0; n < 60'000; n++) {
        const std::uint32_t op = random() & 0xFFFF, ext = random() & (n % 3 ? 0xFFFF : 0x7FFF);
        const MepInsn* const insn = mep_decode(static_cast<std::uint16_t>(op), static_cast<std::uint16_t>(ext));
        if (!insn || times[insn->name]++ >= 30)
            continue;
        Registers r;
        for (std::uint32_t& v : r)
            v = 0x20'0000 + random() % (n % 2 ? 0x10'0000 : 8);
        const After before = run(op, ext, r);
        if (!before.ok)
            continue;
        const MepUses uses = mep_uses(op, insn->length == 4 ? ext : 0);
        for (unsigned changed = 0; changed < r.size(); changed++) {
            Registers other = r;
            other[changed] ^= 1u << random() % 20;
            After after = run(op, ext, other);
            if (!after.ok)
                continue;
            if (after.r[changed] == other[changed] && before.r[changed] == r[changed])  // it only stayed as it was
                after.r[changed] = r[changed];
            const bool matters =
                after.r != before.r || after.pc != before.pc || after.lp != before.lp || after.memory != before.memory;
            if (matters && !(uses.reads & (changed < 16 ? 1u << changed : MepUses::kProduct)))
                throw TestFailure(std::string(insn->name) + " reads register " + std::to_string(changed));
        }
        for (unsigned g = 0; g < 16 && uses.delay; g++)
            if (before.r[g] != r[g] && !(uses.late >> g & 1))
                throw TestFailure(std::string(insn->name) + " writes register " + std::to_string(g));
    }
    CHECK(times.size() > 140);
}

// The security processor, once it is asked to: its own memory at both of its places is at hand, everything else is
// far, by its clock.
void cmep_takes_time() {
    MachineOptions options;
    options.dram_bytes = 0x1000;
    const auto clocks = [&](std::uint32_t at, bool timed, unsigned mhz = 0) {
        CmepMachine m(options);
        m.power_on();
        if (timed)
            m.take_time();
        if (mhz)
            m.pervasive().on_cmep_clock(mhz);
        CHECK(m.bus.write_block(kMain, program([&](Asm& a) {
                                           a.li(r1, at);
                                           a.lw(r2, r1);
                                           a.addi(r2, 1);
                                           a.sw(r2, r1);
                                       }).bytes()));
        m.cpu.set_pc(kMain);
        CHECK(m.cpu.run(10'000).reason == StopReason::Sleep);
        return m.cpu.instructions() - 1;
    };
    CHECK(clocks(kData, false) == 5 && clocks(cmepmap::dram, false) == 5);
    CHECK(clocks(kData, true) == 6 && clocks(cmepmap::sram + 0x10000, true) == 6);  // the load's result
    CHECK(clocks(cmepmap::dram, true) == 6 + 2 * 20);                               // 0.36 us at 56 MHz
    CHECK(clocks(cmepmap::dram, true, 166) == 6 + 2 * 59);
}
}  // namespace

void register_mep_clock_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["mep_clock_lines"] = mep_clock_lines;
    tests["mep_clock_waits"] = mep_clock_waits;
    tests["mep_clock_memory"] = mep_clock_memory;
    tests["mep_clock_turns"] = mep_clock_turns;
    tests["mep_clock_uses"] = mep_clock_uses;
    tests["cmep_takes_time"] = cmep_takes_time;
}
