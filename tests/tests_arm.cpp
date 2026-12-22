// ARM core tests: hand-assembled instruction words run on ArmCore. Registered from
// tests.cpp through register_arm_tests.
#include <cstdint>
#include <initializer_list>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "core/bus.h"
#include "core/diagnostics.h"
#include "cpu/arm/arm_core.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

// The few ARM-state encodings the programs below use (condition: always).
constexpr std::uint32_t movw(unsigned rd, std::uint32_t imm16) {
    return 0xE3000000u | ((imm16 >> 12) << 16) | (rd << 12) | (imm16 & 0xFFF);
}
constexpr std::uint32_t movt(unsigned rd, std::uint32_t imm16) {
    return 0xE3400000u | ((imm16 >> 12) << 16) | (rd << 12) | (imm16 & 0xFFF);
}
constexpr std::uint32_t add_imm(unsigned rd, unsigned rn, std::uint32_t imm8) {
    return 0xE2800000u | (rn << 16) | (rd << 12) | imm8;
}
constexpr std::uint32_t ldr(unsigned rt, unsigned rn, std::uint32_t imm12) {
    return 0xE5900000u | (rn << 16) | (rt << 12) | imm12;
}
constexpr std::uint32_t str(unsigned rt, unsigned rn, std::uint32_t imm12) {
    return 0xE5800000u | (rn << 16) | (rt << 12) | imm12;
}
constexpr std::uint32_t ldrb(unsigned rt, unsigned rn, std::uint32_t imm12) {
    return 0xE5D00000u | (rn << 16) | (rt << 12) | imm12;
}
constexpr std::uint32_t b(std::uint32_t at, std::uint32_t to) { return 0xEA000000u | (((to - at - 8) >> 2) & 0xFFFFFF); }
constexpr std::uint32_t bx(unsigned rm) { return 0xE12FFF10u | rm; }
constexpr std::uint32_t kWfi = 0xE320F003u;
// Two 16-bit Thumb instructions as the word that holds them, first one at the lower address.
constexpr std::uint32_t thumb(std::uint32_t first, std::uint32_t second) { return first | (second << 16); }

constexpr std::uint32_t kRamSize = 0x10000, kDevice = 0xE0000000;

struct Access {
    std::uint32_t pc = 0;
    Addr addr = 0;
    unsigned size = 0;
    bool write = false;
    std::uint32_t value = 0;
    bool operator==(const Access&) const = default;
};

// Offset 0x10 takes writes, offset 0x21 reads as 0x5A. A write to 0x30 is a bug in the
// device (it throws something that is not UnmappedOffset); a write to 0x34 stops the run
// the way a device does when the guest asks for something it cannot do. Nothing else
// is modelled.
struct TestDevice : Device {
    Diagnostics* diag = nullptr;
    std::vector<Access> calls;  // pc unused
    const char* name() const override { return "test device"; }
    std::uint32_t read(Addr offset, unsigned size) override {
        if (offset != 0x21)
            throw UnmappedOffset("test device", offset);
        calls.push_back({0, offset, size, false, 0x5A});
        return 0x5A;
    }
    void write(Addr offset, unsigned size, std::uint32_t value) override {
        if (offset == 0x30)
            throw std::runtime_error("test device bug");
        if (offset == 0x34) {
            diag->stop("guest failure", "test device: asked to stop");
            return;
        }
        if (offset != 0x10)
            throw UnmappedOffset("test device", offset);
        calls.push_back({0, offset, size, true, value});
    }
};

struct Recorder : BusObserver {
    Diagnostics& diag;
    std::vector<Access> seen;
    explicit Recorder(Diagnostics& d) : diag(d) {}
    void on_access(std::uint32_t pc, Addr addr, unsigned size, bool write, std::uint32_t value) override {
        seen.push_back({pc, addr, size, write, value});
        diag.on_access(pc, addr, size, write, value);
    }
};

// RAM at 0 (where a core starts), the test device at 0xE0000000, nothing else.
struct Rig {
    Bus bus;
    Diagnostics diag;
    Recorder recorder{diag};
    std::shared_ptr<Ram> ram = std::make_shared<Ram>(kRamSize);
    std::shared_ptr<TestDevice> dev = std::make_shared<TestDevice>();
    ArmCore core;

    explicit Rig(unsigned index = 0) : core(index, bus, diag) {
        bus.map_ram(0, ram, 0, kRamSize, "ram");
        dev->diag = &diag;
        bus.map_device(kDevice, 0x100, dev);
        bus.set_observer(&recorder);
        core.map_ram(0, ram->bytes().data(), kRamSize);
    }
    Rig(const Rig&) = delete;

    void load(std::uint32_t at, std::initializer_list<std::uint32_t> words) {
        for (std::uint32_t word : words) {
            CHECK(bus.write(at, 4, word));
            at += 4;
        }
    }
    std::uint32_t mem32(std::uint32_t addr) {
        std::uint32_t v = 0;
        CHECK(bus.read(addr, 4, v));
        return v;
    }
    bool said(const char* text) const { return diag.report().detail.find(text) != std::string::npos; }
};

void arm_runs_counted() {
    Rig rig;
    rig.load(0, {
                    add_imm(0, 0, 1),  // 0: add r0, r0, #1
                    b(4, 0),           // 4: b 0
                });
    CHECK(rig.core.index() == 0 && rig.core.pc() == 0 && rig.core.instructions() == 0);

    RunResult r = rig.core.run(0);
    CHECK(r.cycles == 0 && r.reason == StopReason::Budget && rig.core.reg(0) == 0);

    r = rig.core.run(1000);
    CHECK(r.cycles == 1000 && r.reason == StopReason::Budget);
    CHECK(rig.core.reg(0) == 500 && rig.core.pc() == 0);

    r = rig.core.run(1);
    CHECK(r.cycles == 1 && r.reason == StopReason::Budget);
    CHECK(rig.core.reg(0) == 501 && rig.core.pc() == 4 && rig.core.reg(15) == 4);
    CHECK(rig.core.instructions() == 1001);
    CHECK(!rig.diag.stopped());

    // Registers can be set from outside, the program counter among them.
    rig.core.set_reg(0, 7);
    rig.core.set_reg(15, 0);
    r = rig.core.run(1);
    CHECK(r.cycles == 1 && rig.core.reg(0) == 8 && rig.core.pc() == 4);

    // Reset: back at the vector in supervisor mode, ARM state, interrupts masked. The
    // count is since construction, and the core still sees its RAM.
    rig.core.reset();
    CHECK(rig.core.pc() == 0);
    CHECK((rig.core.cpsr() & 0x1F) == 0x13 && (rig.core.cpsr() & 0x20) == 0 && (rig.core.cpsr() & 0xC0) == 0xC0);
    CHECK(rig.core.instructions() == 1002);
    r = rig.core.run(3);
    CHECK(r.cycles == 3 && r.reason == StopReason::Budget && rig.core.pc() == 4);
    CHECK(rig.core.instructions() == 1005);

    // wfi ends the run early: the core is asleep, and stays so with no interrupt.
    const std::initializer_list<std::uint32_t> napper = {
        add_imm(0, 0, 1),  // 0: add r0, r0, #1
        kWfi,              // 4: wfi
        add_imm(0, 0, 1),  // 8: add r0, r0, #1   (only once woken)
        b(0xC, 0xC),       // C: b .
    };
    Rig idle;
    idle.load(0, napper);
    r = idle.core.run(100);
    CHECK(r.cycles == 2 && r.reason == StopReason::Sleep && idle.core.reg(0) == 1);
    r = idle.core.run(100);
    CHECK(r.cycles == 0 && r.reason == StopReason::Sleep && idle.core.reg(0) == 1 && idle.core.pc() == 8);
    CHECK(idle.core.instructions() == 2);
    // A line wakes it, masked or not (it is masked here: the program goes on).
    idle.core.set_irq(0, true);
    r = idle.core.run(1);
    CHECK(r.cycles == 1 && r.reason == StopReason::Budget && idle.core.reg(0) == 2 && idle.core.pc() == 0xC);
    idle.core.set_irq(0, false);
    CHECK(throws<std::logic_error>([&] { idle.core.set_irq(2, true); }));
    CHECK(!idle.diag.stopped());

    // The same when the wfi is the last instruction the run was allowed, and when the
    // program is stepped one instruction at a time.
    Rig exact;
    exact.load(0, napper);
    r = exact.core.run(2);
    CHECK(r.cycles == 2 && r.reason == StopReason::Sleep);
    r = exact.core.run(5);
    CHECK(r.cycles == 0 && r.reason == StopReason::Sleep && exact.core.reg(0) == 1);
    Rig stepped;
    stepped.load(0, napper);
    r = stepped.core.run(1);
    CHECK(r.cycles == 1 && r.reason == StopReason::Budget);
    r = stepped.core.run(1);
    CHECK(r.cycles == 1 && r.reason == StopReason::Sleep);
    r = stepped.core.run(1);
    CHECK(r.cycles == 0 && r.reason == StopReason::Sleep && stepped.core.reg(0) == 1 && stepped.core.instructions() == 2);
}

// Thumb state: a run does not end inside an IT block, so it can go a little past its
// count; the count it reports is still what ran.
void arm_thumb_it_block_counts() {
    const std::initializer_list<std::uint32_t> program = {
        thumb(0x2000,   // 100: movs r0, #0
              0x2800),  // 102: cmp r0, #0
        thumb(0xBF04,   // 104: itt eq
              0x3101),  // 106: addeq r1, #1
        thumb(0x3101,   // 108: addeq r1, #1
              0x3201),  // 10A: adds r2, #1
        thumb(0xE7F9,   // 10C: b 0x102
              0xBF00),  // 10E: nop   (never reached)
    };
    Rig rig;
    rig.load(0x100, program);
    rig.core.set_reg(15, 0x101);  // bit 0: Thumb
    RunResult r = rig.core.run(2);
    CHECK(r.cycles == 2 && r.reason == StopReason::Budget);
    CHECK(rig.core.pc() == 0x104 && (rig.core.cpsr() & 0x20) && rig.core.reg(1) == 0);
    r = rig.core.run(1);  // the it and both instructions of its block
    CHECK(r.cycles == 3 && r.reason == StopReason::Budget);
    CHECK(rig.core.pc() == 0x10A && rig.core.reg(1) == 2 && rig.core.instructions() == 5);
    r = rig.core.run(2);
    CHECK(r.cycles == 2 && r.reason == StopReason::Budget);
    CHECK(rig.core.pc() == 0x102 && rig.core.reg(2) == 1 && (rig.core.cpsr() & 0x20));

    // Stepped, the program does what it does in one run of the same length.
    for (int i = 0; i < 40; i++)
        CHECK(rig.core.run(1).reason == StopReason::Budget);
    Rig whole;
    whole.load(0x100, program);
    whole.core.set_reg(15, 0x101);
    r = whole.core.run(rig.core.instructions());
    CHECK(r.cycles == rig.core.instructions() && r.reason == StopReason::Budget);
    CHECK(whole.core.pc() == rig.core.pc() && whole.core.reg(1) == rig.core.reg(1) &&
          whole.core.reg(2) == rig.core.reg(2) && whole.core.reg(2) > 5);
}

// A Thumb block that ends inside an IT block (a conditional return) and goes on in ARM
// state: the ARM code that follows is counted and stopped as exactly as any other.
void arm_it_block_return_to_arm() {
    Rig rig;
    rig.load(0x100, {
                        thumb(0x4280,    // 100: cmp r0, r0
                              0xBF08),   // 102: it eq
                        thumb(0x4708,    // 104: bxeq r1
                              0xBF00),   // 106: nop   (never reached)
                    });
    rig.load(0x200, {
                        add_imm(0, 0, 1),   // 200: add r0, r0, #1
                        b(0x204, 0x200),    // 204: b 0x200
                    });
    rig.core.set_reg(1, 0x200);   // an ARM-state address
    rig.core.set_reg(15, 0x101);  // bit 0: Thumb
    RunResult r = rig.core.run(4);
    CHECK(r.cycles == 4 && r.reason == StopReason::Budget);
    CHECK(rig.core.pc() == 0x204 && rig.core.reg(0) == 1 && (rig.core.cpsr() & 0x20) == 0);
    for (std::uint32_t step = 0; step < 10; step++) {
        r = rig.core.run(1);
        CHECK(r.cycles == 1 && r.reason == StopReason::Budget);
        CHECK(rig.core.pc() == (step % 2 ? 0x204u : 0x200u) && rig.core.reg(0) == 1 + (step + 1) / 2);
    }
    CHECK(rig.core.instructions() == 14 && !rig.diag.stopped());

    // A branch to itself is the same instruction each time, and each one counts.
    Rig spin;
    spin.load(0x100, {
                         thumb(0x4280,    // 100: cmp r0, r0
                               0xBF08),   // 102: it eq
                         thumb(0x4708,    // 104: bxeq r1
                               0xBF00),   // 106: nop   (never reached)
                     });
    spin.load(0x200, {b(0x200, 0x200)});  // 200: b .
    spin.core.set_reg(1, 0x200);
    spin.core.set_reg(15, 0x101);
    r = spin.core.run(5);
    CHECK(r.cycles == 5 && r.reason == StopReason::Budget && spin.core.pc() == 0x200);
    r = spin.core.run(3);
    CHECK(r.cycles == 3 && r.reason == StopReason::Budget && spin.core.instructions() == 8);
}

void arm_shares_ram() {
    Rig rig;
    rig.load(0, {
                    movw(1, 0x8000),  // 00: movw r1, #0x8000
                    movw(0, 0x5678),  // 04: movw r0, #0x5678
                    movt(0, 0x1234),  // 08: movt r0, #0x1234
                    str(0, 1, 0),     // 0C: str r0, [r1]
                    ldr(2, 1, 4),     // 10: ldr r2, [r1, #4]
                    b(0x14, 0x14),    // 14: b .
                });
    RunResult r = rig.core.run(4);
    CHECK(r.cycles == 4 && r.reason == StopReason::Budget);
    // What the core stored is in the Ram the bus maps.
    const Bytes& bytes = rig.ram->bytes();
    CHECK(bytes[0x8000] == 0x78 && bytes[0x8001] == 0x56 && bytes[0x8002] == 0x34 && bytes[0x8003] == 0x12);
    CHECK(rig.mem32(0x8000) == 0x12345678);
    // What the host writes through the bus is what the core then loads.
    CHECK(rig.bus.write(0x8004, 4, 0xCAFEF00D));
    r = rig.core.run(1);
    CHECK(r.cycles == 1 && rig.core.reg(2) == 0xCAFEF00D);
    CHECK(rig.recorder.seen.empty());  // RAM is not a device: nothing was observed
    CHECK(!rig.diag.stopped());
}

void arm_bus_device_access() {
    Rig rig;
    rig.load(0, {
                    movw(2, 0x0000),    // 00: movw r2, #0
                    movt(2, 0xE000),    // 04: movt r2, #0xE000
                    movw(0, 0xBEEF),    // 08: movw r0, #0xBEEF
                    movt(0, 0xDEAD),    // 0C: movt r0, #0xDEAD
                    str(0, 2, 0x10),    // 10: str r0, [r2, #0x10]
                    ldrb(3, 2, 0x21),   // 14: ldrb r3, [r2, #0x21]
                    b(0x18, 0x18),      // 18: b .
                });
    const RunResult r = rig.core.run(8);
    CHECK(r.cycles == 8 && r.reason == StopReason::Budget);
    CHECK(!rig.diag.stopped());
    CHECK(rig.core.reg(3) == 0x5A);
    // The device saw one 4-byte write and one 1-byte read, at its own offsets.
    CHECK(rig.dev->calls.size() == 2);
    CHECK((rig.dev->calls[0] == Access{0, 0x10, 4, true, 0xDEADBEEF}));
    CHECK((rig.dev->calls[1] == Access{0, 0x21, 1, false, 0x5A}));
    // The observer saw each with the address of the instruction that made it.
    CHECK(rig.recorder.seen.size() == 2);
    CHECK((rig.recorder.seen[0] == Access{0x10, kDevice + 0x10, 4, true, 0xDEADBEEF}));
    CHECK((rig.recorder.seen[1] == Access{0x14, kDevice + 0x21, 1, false, 0x5A}));

    {
        // A device that stops the run itself: the core stays on that instruction.
        Rig stop;
        stop.load(0, {
                         movw(2, 0x0000),    // 00: movw r2, #0
                         movt(2, 0xE000),    // 04: movt r2, #0xE000
                         str(0, 2, 0x34),    // 08: str r0, [r2, #0x34]
                         add_imm(5, 5, 1),   // 0C: add r5, r5, #1   (must not run)
                         b(0x10, 0x10),      // 10: b .
                     });
        const RunResult s = stop.core.run(100);
        CHECK(s.reason == StopReason::Fault && s.cycles == 2);
        CHECK(stop.diag.report().kind == "guest failure" && stop.diag.report().pc == 8);
        CHECK(stop.core.reg(5) == 0 && stop.core.pc() == 8 && stop.core.instructions() == 2);
    }
    {
        // An exception out of a device comes out of run(), not through the translator.
        Rig bug;
        bug.load(0, {
                        movw(2, 0x0000),    // 00: movw r2, #0
                        movt(2, 0xE000),    // 04: movt r2, #0xE000
                        str(0, 2, 0x30),    // 08: str r0, [r2, #0x30]
                        add_imm(5, 5, 1),   // 0C: add r5, r5, #1   (must not run)
                        b(0x10, 0x10),      // 10: b .
                    });
        CHECK(throws<std::runtime_error>([&] { bug.core.run(100); }));
        CHECK(bug.core.reg(5) == 0 && bug.core.pc() == 8 && bug.core.instructions() == 2);
    }
}

void arm_unmapped_stops() {
    {
        // A load from an address nothing maps.
        Rig rig;
        rig.load(0, {
                        movw(1, 0x0000),    // 00: movw r1, #0
                        movt(1, 0x4000),    // 04: movt r1, #0x4000
                        ldr(0, 1, 4),       // 08: ldr r0, [r1, #4]
                        add_imm(5, 5, 1),   // 0C: add r5, r5, #1   (must not run)
                        b(0x10, 0x10),      // 10: b .
                    });
        RunResult r = rig.core.run(100);
        CHECK(r.reason == StopReason::Fault && r.cycles == 2);  // the instruction that failed is not counted
        CHECK(rig.diag.stopped());
        CHECK(rig.diag.report().kind == "bus fault" && rig.diag.report().pc == 8);
        CHECK(rig.said("40000004") && rig.said("core 0") && rig.said("read") && rig.said("unmapped"));
        CHECK(rig.core.reg(5) == 0 && rig.core.pc() == 8 && rig.core.instructions() == 2);
        // A stopped machine does not run on.
        r = rig.core.run(100);
        CHECK(r.reason == StopReason::Fault && r.cycles == 0 && rig.core.instructions() == 2);
    }
    {
        // A store to an address nothing maps.
        Rig rig;
        rig.load(0, {
                        movw(1, 0x0000),    // 00: movw r1, #0
                        movt(1, 0x4000),    // 04: movt r1, #0x4000
                        str(0, 1, 0),       // 08: str r0, [r1]
                        add_imm(5, 5, 1),   // 0C: add r5, r5, #1   (must not run)
                    });
        const RunResult r = rig.core.run(100);
        CHECK(r.reason == StopReason::Fault && r.cycles == 2);
        CHECK(rig.diag.report().kind == "bus fault" && rig.diag.report().pc == 8);
        CHECK(rig.said("40000000") && rig.said("core 0") && rig.said("write"));
        CHECK(rig.core.reg(5) == 0 && rig.core.pc() == 8);
    }
    {
        // A device offset the device does not model, on another core number.
        Rig rig(3);
        rig.load(0, {
                        movw(2, 0x0000),    // 00: movw r2, #0
                        movt(2, 0xE000),    // 04: movt r2, #0xE000
                        ldr(0, 2, 0x40),    // 08: ldr r0, [r2, #0x40]
                        add_imm(5, 5, 1),   // 0C: add r5, r5, #1   (must not run)
                    });
        const RunResult r = rig.core.run(100);
        CHECK(r.reason == StopReason::Fault && r.cycles == 2);
        CHECK(rig.diag.stopped());
        CHECK(rig.diag.report().kind == "bus fault" && rig.diag.report().pc == 8);
        CHECK(rig.said("e0000040") && rig.said("core 3") && rig.said("test device"));
        CHECK(rig.core.reg(5) == 0 && rig.core.pc() == 8);
        CHECK(rig.dev->calls.empty() && rig.recorder.seen.empty());
    }
    {
        // A load that fails inside a Thumb IT block, where the translator cannot stop at
        // once: the run still ends there, and nothing after the block runs.
        Rig rig;
        rig.load(0x100, {
                            thumb(0x2800,    // 100: cmp r0, #0
                                  0xBF04),   // 102: itt eq
                            thumb(0x6823,    // 104: ldreq r3, [r4]
                                  0x3101),   // 106: addeq r1, #1
                            thumb(0x3201,    // 108: adds r2, #1   (must not run)
                                  0xE7FE),   // 10A: b .
                        });
        rig.core.set_reg(4, 0x40000000);
        rig.core.set_reg(15, 0x101);  // bit 0: Thumb
        RunResult r = rig.core.run(100);
        CHECK(r.reason == StopReason::Fault && r.cycles == 2);
        CHECK(rig.diag.report().kind == "bus fault" && rig.diag.report().pc == 0x104);
        CHECK(rig.said("40000000") && rig.said("core 0") && rig.said("read"));
        CHECK(rig.core.reg(2) == 0 && rig.core.pc() == 0x104 && rig.core.instructions() == 2);
        r = rig.core.run(100);
        CHECK(r.reason == StopReason::Fault && r.cycles == 0 && rig.core.reg(2) == 0);
    }
    {
        // Execution reaching memory nothing maps.
        Rig rig;
        rig.load(0, {
                        movw(1, 0x0000),    // 00: movw r1, #0
                        movt(1, 0x4000),    // 04: movt r1, #0x4000
                        bx(1),              // 08: bx r1
                    });
        const RunResult r = rig.core.run(100);
        CHECK(r.reason == StopReason::Fault && r.cycles == 3);
        CHECK(rig.diag.stopped());
        CHECK(rig.diag.report().kind == "bus fault" && rig.diag.report().pc == 0x40000000);
        CHECK(rig.said("40000000") && rig.said("core 0") && rig.said("fetch"));
        CHECK(rig.core.pc() == 0x40000000);
    }
    {
        // Execution reaching a device is the same stop: devices hold no code.
        Rig rig;
        rig.core.set_reg(15, kDevice + 0x20);
        const RunResult r = rig.core.run(100);
        CHECK(r.reason == StopReason::Fault && r.cycles == 0);
        CHECK(rig.diag.report().kind == "bus fault" && rig.diag.report().pc == kDevice + 0x20);
        CHECK(rig.said("e0000020") && rig.said("fetch") && rig.said("test device"));
        CHECK(rig.dev->calls.empty());
    }
    {
        // RAM must be given to the core in whole pages, before it first runs.
        Rig rig;
        static std::uint8_t page[0x2000];
        CHECK(throws<std::logic_error>([&] { rig.core.map_ram(0x20000800, page, 0x1000); }));
        CHECK(throws<std::logic_error>([&] { rig.core.map_ram(0x20000000, page, 0x800); }));
        CHECK(throws<std::logic_error>([&] { rig.core.map_ram(0x0000F000, page, 0x2000); }));  // overlaps
        rig.load(0, {b(0, 0)});  // 00: b .
        CHECK(rig.core.run(1).cycles == 1);
        CHECK(throws<std::logic_error>([&] { rig.core.map_ram(0x20000000, page, 0x1000); }));
    }
}

}  // namespace

void register_arm_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["arm_runs_counted"] = arm_runs_counted;
    tests["arm_thumb_it_block_counts"] = arm_thumb_it_block_counts;
    tests["arm_it_block_return_to_arm"] = arm_it_block_return_to_arm;
    tests["arm_shares_ram"] = arm_shares_ram;
    tests["arm_bus_device_access"] = arm_bus_device_access;
    tests["arm_unmapped_stops"] = arm_unmapped_stops;
}
