// The MeP interpreter goes through several instructions at a time, and the translator through many.
// Programs made at random have to do the same whether they are interpreted an instruction at a time,
// or in long stretches, or translated.
#include <algorithm>
#include <array>
#include <cstdio>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "core/bus.h"
#include "core/diagnostics.h"
#include "cpu/mep/mep.h"
#include "cpu/mep/mep_translator.h"
#include "cpu/mep/mep_vector.h"
#include "mep_asm.h"
#include "test_util.h"

namespace vitaemu {

using namespace mepasm;

namespace {

constexpr std::uint32_t kVectors = 0x800000, kHandlers = 0x800400, kCode = 0x801000, kNumbers = 0x810000,
                        kPort = 0xE0000000;

enum class Kind { Core, Bundles, SwappedLanes };

// Offset 0: reads give `value`, a write of n lowers interrupt line n. 4: reads give 1234. 8: a write
// sets `value`. 12: a write of n raises line n. 16: a write ends the run after n more instructions.
// 20: a read raises line 5. All as the core has them: one that swaps lanes finds the bus's 4 at 0.
struct Port : Device {
    MepCpu* cpu = nullptr;
    Addr swap = 0;
    std::uint64_t before = 0;  // instructions in the runs before this one
    std::uint32_t value = 0;
    std::uint64_t ends = ~0ull;       // where the run has to end at the latest
    std::vector<std::uint64_t> seen;  // of every access: after how many instructions, where and what
    const char* name() const override { return "port"; }
    void note(Addr offset, std::uint32_t v) { seen.insert(seen.end(), {before + cpu->ran(), offset, v}); }
    std::uint32_t read(Addr offset, unsigned /*size*/) override {
        offset ^= swap;
        note(offset, 0);
        if (offset == 20) {
            cpu->set_irq(5, true);
            return 5;
        }
        if (offset == 0)
            return value;
        if (offset == 4)
            return 0x1234;
        throw UnmappedOffset("port", offset);
    }
    void write(Addr offset, unsigned /*size*/, std::uint32_t v) override {
        offset ^= swap;
        note(offset, v);
        switch (offset) {
        case 0: cpu->set_irq(v & 7, false); break;
        case 8: value = v; break;
        case 12: cpu->set_irq(v & 7, true); break;
        case 16:
            ends = std::min(ends, before + cpu->ran() + 1 + v % 8);
            cpu->end_run_after(cpu->ran() + 1 + v % 8);
            break;
        default: throw UnmappedOffset("port", offset);
        }
    }
};

struct Core {
    Kind kind;
    Bus bus;
    Diagnostics diag;
    std::shared_ptr<Ram> ram = std::make_shared<Ram>(0x20000);
    std::shared_ptr<Port> port = std::make_shared<Port>();
    MepCpu cpu{bus, diag};
    std::uint64_t done = 0;

    explicit Core(Kind of) : kind(of) {
        bus.map_ram(kVectors, ram, 0, 0x20000, "memory");
        bus.map_ram(0, ram, 0, 0x20000, "memory again");
        bus.map_device(kPort, 0x100, port);
        bus.set_observer(&diag);
        port->cpu = &cpu;
        port->swap = kind == Kind::SwappedLanes ? 4 : 0;
        cpu.media_core = kind == Kind::Bundles;
        cpu.swapped_lanes = cpu.own_vectors = kind == Kind::SwappedLanes;
        cpu.stop_on_reserved_instruction = false;
        cpu.reset();
        cpu.ctrl[mepreg::cfg] = kind == Kind::SwappedLanes ? 0 : 0x08;
        for (const auto& [reg, v] :
             {std::pair{3u, 0u}, {4u, 0x07777777u}, {5u, 0x777Fu}, {6u, 0u}, {7u, 0u}, {0u, 0x600u}, {2u, 0xFFu}}) {
            if (kind != Kind::SwappedLanes || reg != 3)
                cpu.control_bus_write(reg, v);
        }
        cpu.ctrl[mepreg::psw] =
            meppsw::iec | meppsw::hie | meppsw::swi_enable | (kind == Kind::Bundles ? meppsw::om : 0);
        cpu.set_pc(kCode);
    }
    ~Core() = default;
    Core(const Core&) = delete;
    Core& operator=(const Core&) = delete;
    Core(Core&&) = delete;
    Core& operator=(Core&&) = delete;

    void load(const Asm& a, std::uint32_t base) const {
        const Bytes code = a.bytes();
        for (std::size_t i = 0; i < code.size(); i++)
            ram->bytes()[(base - kVectors + i) ^ (kind == Kind::SwappedLanes ? 6 : 0)] = code[i];
    }
    RunResult run(std::uint64_t count) {
        port->before = done;
        const RunResult r = cpu.run(count);
        done += r.cycles;
        return r;
    }
    RunResult step(std::uint64_t count) {
        RunResult r{0, StopReason::Budget};
        while (r.cycles < count && r.reason == StopReason::Budget) {
            const RunResult one = run(1);
            r.cycles += one.cycles;
            r.reason = one.reason;
        }
        return r;
    }
};

// Handlers that let the program go on: past an instruction that failed, and with the line lowered.
void load_handlers(Core& core) {
    Asm v(kVectors);
    Asm h(kHandlers);
    std::map<std::uint32_t, std::uint32_t> at;
    for (std::uint32_t offset : {0x08u, 0x0Cu, 0x10u}) {
        at[offset] = h.here();
        h.ldc(r9, c_epc);
        h.addi(r9, core.kind == Kind::Bundles ? 8 : 2);
        h.stc(r9, c_epc);
        h.reti();
    }
    at[0x14] = h.here();
    h.movi8(r9, 0);
    h.stc(r9, c_exc);
    h.reti();
    for (std::uint32_t line = 0; line < 8; line++) {
        at[0x30 + 4 * line] = h.here();
        h.movi8(r9, static_cast<int>(line));
        h.sw(r9, r11);
        h.reti();
    }
    for (std::uint32_t offset = 0; offset < 0xB0; offset += 4) {
        if (const auto it = at.find(offset); it != at.end()) {
            v.jmp24(it->second);
        } else {
            v.reti();
            v.nop();
        }
    }
    core.load(v, kVectors);
    core.load(h, kHandlers);
}

class Maker {
public:
    Maker(Kind kind, unsigned seed) : kind_(kind), random_(seed) {}

    Asm program(unsigned length) {
        Asm a(kCode);
        a_ = &a;
        const auto constant = [&](int n, std::uint32_t v) {
            put([&] { a.movh(n, v >> 16); });
            put([&] { a.or3(n, n, v & 0xFFFF); });
        };
        constant(r8, kNumbers);
        constant(r10, kCode);
        constant(r11, kPort);
        constant(r12, kNumbers + 0x400);
        constant(tp, kNumbers + 0x800);
        constant(sp, kNumbers + 0xC00);
        for (int n = r0; n <= r7; n++)
            constant(n, any(0xFFFFFFFF));
        for (place_ = 0; place_ < length; place_++) {
            a.label("i" + std::to_string(place_));
            one(length);
        }
        for (unsigned n = 0; n < 24; n++) {  // where branches past the end go
            a.label("i" + std::to_string(length + n));
            put([&] { a.nop(); });
        }
        put([&] { a.bra("i0"); });
        return a;
    }

private:
    std::uint32_t any(std::uint32_t most) { return static_cast<std::uint32_t>(random_()) % most; }
    int reg() { return static_cast<int>(any(8)); }

    // One instruction, which in a bundle has the vector unit's two slots beside it.
    void put(const std::function<void()>& instruction) {
        const std::uint32_t at = a_->here();
        instruction();
        if (kind_ != Kind::Bundles)
            return;
        const std::uint32_t second = any(2) ? 0 : slot(Ivc2::Slot::P1, 28);
        if (a_->here() - at == 2) {
            const std::uint32_t first = any(2) ? 0 : slot(Ivc2::Slot::P0Short, 20);
            a_->w(first >> 4);
            a_->w((first & 15) << 12 | second >> 16);
        } else {
            a_->w(second >> 16);
        }
        a_->w(second & 0xFFFF);
    }
    std::uint32_t slot(Ivc2::Slot which, unsigned bits) {
        const Ivc2 unit;
        const std::uint32_t registers[16] = {};
        std::uint32_t insn = 0;
        for (unsigned n = 0; n < 200; n++) {
            insn = static_cast<std::uint32_t>(random_()) & ((1u << bits) - 1);
            Ivc2::Writes writes;
            // What writes one of the core's registers may write one that the program relies on.
            if (unit.work_out(which, insn, registers, writes) && writes.gpr < 0)
                return insn;
        }
        return any(20) ? 0 : insn;
    }
    std::string near(unsigned length, int from, int to) {
        const int n =
            static_cast<int>(place_) + from + static_cast<int>(any(static_cast<std::uint32_t>(to - from + 1)));
        return "i" + std::to_string(std::clamp(n, 0, static_cast<int>(length) + 23));
    }

    void one(unsigned length) {
        Asm& a = *a_;
        const int n = reg();
        const int m = reg();
        const int l = reg();
        const int disp = static_cast<int>(any(64)) * 4;
        const std::uint32_t kind = any(100);
        if (kind < 55) {
            put([&] {
                switch (any(28)) {
                case 0: a.mov(n, m); break;
                case 1: a.movi8(n, static_cast<int>(any(256))); break;
                case 2: a.movi16(n, static_cast<int>(any(65536))); break;
                case 3: a.addi(n, static_cast<int>(any(64))); break;
                case 4: a.add3(l, n, m); break;
                case 5: a.add3i(n, m, static_cast<int>(any(65536))); break;
                case 6: a.sub(n, m); break;
                case 7: a.neg(n, m); break;
                case 8: a.xor_(n, m); break;
                case 9: a.nor(n, m); break;
                case 10: a.and3(n, m, any(65536)); break;
                case 11: a.slt3(n, m); break;
                case 12: a.sltu3i5(n, static_cast<int>(any(32))); break;
                case 13: a.sra(n, m); break;
                case 14: a.slli(n, static_cast<int>(any(32))); break;
                case 15: a.sll3(n, static_cast<int>(any(32))); break;
                case 16: a.exth(n); break;
                case 17: a.sl2ad3(n, m); break;
                case 18: a.advck3(n, m); break;
                case 19: a.ssarb(static_cast<int>(any(4)), m); break;
                case 20: a.fsft(n, m); break;
                case 21: a.mul(n, m); break;
                case 22: a.mulru(n, m); break;
                case 23: a.madd(n, m); break;
                case 24: a.maddru(n, m); break;
                case 25: a.ldz(n, m); break;
                case 26: a.sadd(n, m); break;
                default: a.clip(n, static_cast<int>(any(32))); break;
                }
            });
        } else if (kind < 72) {
            put([&] {
                switch (any(14)) {
                case 0: a.sw16(n, disp, r8); break;
                case 1: a.sh16(n, disp + 2, r8); break;
                case 2: a.sb16(n, disp + static_cast<int>(any(4)), r8); break;
                case 3: a.lw16(n, disp, r8); break;
                case 4: a.lh16(n, disp + 2, r8); break;
                case 5: a.lbu16(n, disp + static_cast<int>(any(4)), r8); break;
                case 6: a.sw(n, r12); break;
                case 7: a.lw(n, r12); break;
                case 8: a.sw_tp(n, disp); break;
                case 9: a.lw_sp(n, disp); break;
                case 10: a.bsetm(r12, static_cast<int>(any(8))); break;
                case 11: a.tas(n, r12); break;
                case 12: a.casw3(l, n, r12); break;
                default: a.lw_abs(n, kNumbers + static_cast<std::uint32_t>(disp)); break;
                }
            });
        } else if (kind < 82) {
            const std::string to = any(5) ? near(length, 1, 6) : near(length, -8, 0);
            put([&] {
                switch (kind_ == Kind::Bundles ? 2 + any(5)
                                               : any(7)) {  // the first two reach no further than 16 bundles
                case 0: a.beqz(n, to); break;
                case 1: a.bnez(n, to); break;
                case 2: a.bra(to); break;
                case 3: a.bnei(n, static_cast<int>(any(16)), to); break;
                case 4: a.blti(n, static_cast<int>(any(16)), to); break;
                case 5: a.beq(n, m, to); break;
                default: a.bne(n, m, to); break;
                }
            });
        } else if (kind < 85) {
            const std::string end = near(length, 1, 6);
            put([&] { a.movi8(n, static_cast<int>(1 + any(9))); });
            put([&] {
                if (any(8)) {
                    a.repeat(n, end);
                } else {
                    a.erepeat(end);
                }
            });
        } else if (kind < 88) {
            // Puts another instruction somewhere near: what is there is the first half of one or the second.
            const std::uint32_t where = a.here() - kCode + 2 * any(40);
            put([&] { a.movu16(r7, 0x6000 | any(8) << 8 | any(64) << 2); });
            put([&] { a.sh16(r7, static_cast<int>(where), r10); });
        } else if (kind < 93) {
            const std::uint32_t what = any(7);
            if (what > 3)
                put([&] { a.movi8(n, static_cast<int>(any(8))); });
            put([&] {
                switch (what) {
                case 0: a.lw(n, r11); break;
                case 1: a.lw16(n, 4, r11); break;
                case 2: a.sw16(n, 8, r11); break;
                case 3: a.lw16(n, 20, r11); break;
                case 4: a.sw16(n, 16, r11); break;
                default: a.sw16(n, 12, r11); break;
                }
            });
        } else if (kind < 99) {
            put([&] {
                static constexpr int kRead[] = {c_pc, c_lp, c_sar, c_rpb, c_rpe, c_rpc,
                                                c_hi, c_lo, c_psw, c_epc, c_exc};
                switch (any(9)) {
                case 0: a.ldc(n, kRead[any(static_cast<std::uint32_t>(std::size(kRead)))]); break;
                case 1: a.stc(n, any(2) ? c_sar : c_hi); break;
                case 2: any(3) ? a.ei() : a.di(); break;
                case 3: a.div(n, m); break;
                case 4: a.divu(n, m); break;
                case 5: a.swi(static_cast<int>(any(4))); break;
                case 6: a.ldcb(n, any(2) ? 0x400 : 0x404); break;
                case 7: any(4) ? a.nop() : a.brk(); break;
                default: a.w(0x7063); break;  // reserved
                }
            });
        } else {
            const std::uint32_t end = 5 + any(60);
            for (const auto& [to, v] :
                 {std::pair{0x403u, 0u}, {0x405u, 0u}, {0x401u, end}, {0x400u, 1u}, {0x404u, 0u}, {0x402u, 1u}}) {
                put([&, v = v] { a.movi8(n, static_cast<int>(v)); });
                put([&, to = to] { a.stcb(n, static_cast<int>(to)); });
            }
        }
    }

    Kind kind_;
    std::mt19937 random_;
    Asm* a_ = nullptr;
    unsigned place_ = 0;
};

void same(const Core& a, const Core& b) {
    CHECK(a.done == b.done && a.cpu.instructions() == b.cpu.instructions() && a.cpu.pc() == b.cpu.pc());
    CHECK(std::equal(std::begin(a.cpu.gpr), std::end(a.cpu.gpr), std::begin(b.cpu.gpr)));
    CHECK(std::equal(std::begin(a.cpu.ctrl), std::end(a.cpu.ctrl), std::begin(b.cpu.ctrl)));
    CHECK(std::equal(std::begin(a.cpu.vector.reg), std::end(a.cpu.vector.reg), std::begin(b.cpu.vector.reg)));
    CHECK(
        std::equal(std::begin(a.cpu.vector.control), std::end(a.cpu.vector.control), std::begin(b.cpu.vector.control)));
    CHECK(a.port->seen == b.port->seen);
    CHECK(std::ranges::equal(a.ram->bytes(), b.ram->bytes()));
    CHECK(a.diag.stopped() == b.diag.stopped());
    if (a.diag.stopped()) {
        const StopReport& x = a.diag.report();
        const StopReport& y = b.diag.report();
        CHECK(x.kind == y.kind && x.pc == y.pc && x.detail == y.detail);
        CHECK(std::ranges::equal(x.recent, y.recent, [](const MmioRecord& p, const MmioRecord& q) {
            return p.pc == q.pc && p.addr == q.addr && p.value == q.value;
        }));
    }
}

// For as long as it is there, everything is translated when it is first reached.
struct AtOnce {
    unsigned before = std::exchange(MepTranslator::patience_by_default, 0);
    AtOnce() = default;
    AtOnce(const AtOnce&) = delete;
    AtOnce& operator=(const AtOnce&) = delete;
    AtOnce(AtOnce&&) = delete;
    AtOnce& operator=(AtOnce&&) = delete;
    ~AtOnce() { MepTranslator::patience_by_default = before; }
};

void alike(Kind kind, bool translated = false) {
    const AtOnce at_once;
    std::uint64_t instructions = 0;
    std::uint64_t blocks = 0;
    for (unsigned seed = 0; seed < 150; seed++) {
        Core together(kind);
        Core apart(kind);
        together.cpu.translated(translated);
        apart.cpu.translated(false);
        const Asm program = Maker(kind, seed).program(120);
        for (Core* core : {&together, &apart}) {
            load_handlers(*core);
            core->load(program, kCode);
        }
        std::mt19937 random(seed);
        while (together.done < 4000) {
            const std::uint64_t count = 1 + random() % 200;
            together.port->ends = ~0ull;
            const RunResult a = together.run(count);
            CHECK(together.done <= together.port->ends);
            // One that a device ended is not at the end of its count; one that stopped did so by itself.
            const RunResult b = apart.step(a.reason == StopReason::Budget ? a.cycles : count);
            CHECK(a.cycles == b.cycles && a.reason == b.reason);
            same(together, apart);
            if (a.reason != StopReason::Budget)
                break;
        }
        instructions += together.done;
        blocks += together.cpu.translator() ? together.cpu.translator()->blocks() : 0;
    }
    CHECK(instructions > 500'000);  // of 600,000: few of them stop early
    CHECK((blocks > 1000) == (translated && CodeMemory::possible()));
}

TEST(mep_runs_core) { alike(Kind::Core); }
TEST(mep_runs_bundles) { alike(Kind::Bundles); }
TEST(mep_runs_swapped_lanes) { alike(Kind::SwappedLanes); }
TEST(mep_translated_core) { alike(Kind::Core, true); }
TEST(mep_translated_bundles) { alike(Kind::Bundles, true); }
TEST(mep_translated_swapped_lanes) { alike(Kind::SwappedLanes, true); }

// Every row of the instruction table by itself, with operands at random: once so that it is within
// a translated block, between two others.
TEST(mep_translated_every_instruction) {
    const AtOnce at_once;
    for (Kind kind : {Kind::Core, Kind::SwappedLanes, Kind::Bundles}) {
        std::unique_ptr<Core> cores[2];
        unsigned went_on = 0;
        std::mt19937 random(static_cast<unsigned>(kind));
        const auto any = [&](std::uint32_t most) { return static_cast<std::uint32_t>(random()) % most; };
        for (const MepInsn& insn : mep_table()) {
            cores[0].reset();
            for (unsigned round = 0; round < 60; round++) {
                if (!cores[0]) {
                    for (unsigned n = 0; n < 2; n++) {
                        cores[n] = std::make_unique<Core>(kind);
                        cores[n]->cpu.translated(n == 0);
                    }
                }
                Core& one = *cores[0];
                Core& other = *cores[1];
                const std::uint32_t code = (static_cast<std::uint32_t>(random()) & ~insn.mask) | insn.match;
                const std::uint32_t at = kCode + 0x40 * round;  // each is translated anew
                Asm a(at);
                for (int n = 0; n < 5; n++) {
                    if (n == 2) {
                        a.w(code & 0xFFFF);
                        if (insn.length == 4 || kind == Kind::Bundles)
                            a.w(insn.length == 4 ? code >> 16 : 0);
                    } else {
                        const int r = static_cast<int>(any(16));
                        if (any(2)) {
                            a.addi(r, static_cast<int>(any(4)) * 4);
                        } else {
                            a.mov(r, static_cast<int>(any(16)));
                        }
                        if (kind == Kind::Bundles)
                            a.w(0);
                    }
                    if (kind == Kind::Bundles) {
                        a.w(0);
                        a.w(0);
                    }
                }
                a.sleep();
                if (kind == Kind::Bundles) {
                    a.w(0);
                    a.w(0);
                    a.w(0);
                }
                const std::uint32_t memory = random();
                std::uint32_t gpr[16];
                std::uint32_t ctrl[32];
                std::uint64_t reg[32];
                const auto address_or_number = [&]() -> std::uint32_t {
                    if (any(4))
                        return kNumbers + 0x1000 + any(0x100) * (any(2) ? 4 : 1);
                    if (any(4))
                        return any(64) - 16;
                    if (any(2))
                        return 0x80000000u + any(2);
                    return static_cast<std::uint32_t>(random());
                };
                for (std::uint32_t& r : gpr)
                    r = address_or_number();
                for (std::uint32_t& r : ctrl)
                    r = static_cast<std::uint32_t>(random());
                for (std::uint64_t& r : reg)
                    r = static_cast<std::uint64_t>(random()) << 32 | random();
                const std::uint32_t ring = 0x1000 + any(16) * 8;
                for (Core* core : {&one, &other}) {
                    core->cpu.reset();
                    core->load(a, at);
                    for (std::uint32_t n = 0; n < 0x2000; n++) {
                        core->ram->bytes()[kNumbers - kVectors + n] =
                            static_cast<std::uint8_t>((n * 2654435761u + memory) >> 24);
                    }
                    std::ranges::copy(gpr, core->cpu.gpr);
                    std::ranges::copy(reg, core->cpu.vector.reg);
                    for (unsigned n : {mepreg::lp, mepreg::sar, mepreg::rpb, mepreg::rpc, mepreg::hi, mepreg::lo,
                                       mepreg::tmp, mepreg::epc})
                        core->cpu.write_ctrl(n, ctrl[n]);
                    core->cpu.write_ctrl(mepreg::rpe, any(1) ? 0 : ctrl[mepreg::rpe] & 1);
                    core->cpu.write_ctrl(mepreg::mb0, ring);
                    core->cpu.write_ctrl(mepreg::me0, ring + 0x40);
                    core->cpu.ctrl[mepreg::psw] = kind == Kind::Bundles ? meppsw::om : 0;
                    core->cpu.set_pc(at);
                }
                const std::uint64_t blocks = one.cpu.translator() ? one.cpu.translator()->blocks() : 0;
                const std::uint64_t ran = one.cpu.translator() ? one.cpu.translator()->ran() : 0;
                const std::uint64_t count = any(2) ? 6 : 3 + any(4);
                const RunResult x = one.run(count);
                const RunResult y = other.step(count);
                try {
                    CHECK(x.cycles == y.cycles && x.reason == y.reason);
                    same(one, other);
                    CHECK(!CodeMemory::possible() || (one.cpu.translator()->blocks() > blocks &&
                                                      (count < 6 || one.cpu.translator()->ran() > ran)));
                } catch (const TestFailure& e) {
                    throw TestFailure(std::string(insn.name) + " " + std::to_string(code & 0xFFFF) + " " +
                                      std::to_string(code >> 16) + ", kind " + std::to_string(static_cast<int>(kind)) +
                                      ": " + e.what());
                }
                if (one.diag.stopped()) {
                    cores[0].reset();  // it stays stopped
                } else {
                    went_on++;
                }
            }
        }
        CHECK(went_on > 40 * mep_table().size());
    }
}

// The vector unit: bundles of operations at random in both slots, on numbers where something
// happens at the ends. Every operation there is has to come up, and none of them may be left to the
// interpreter's functions but those named here.
TEST(mep_translated_vector_unit) {
    const AtOnce at_once;
    std::mt19937 random(5);
    const auto any = [&](std::uint32_t most) { return static_cast<std::uint32_t>(random()) % most; };
    const auto number = [&]() -> std::uint64_t {
        static constexpr std::uint16_t ends[] = {0, 1, 0x7F, 0x80, 0xFF, 0x7FFF, 0x8000, 0xFFFF, 0x7F80, 0x8001};
        std::uint64_t v = static_cast<std::uint64_t>(random()) << 32 | random();
        if (any(2)) {
            for (int n = 0; n < 4; n++)
                v = v << 16 | ends[any(10)];
        }
        if (any(8))
            return v;
        if (any(2))
            return 0x80000000'80000000;
        return any(3) * 0x7FFFFFFF'FFFFFFFFull;
    };
    // Which operation: the slot, and what in the 28 bits says so.
    const auto name = [](Ivc2::Slot slot, std::uint32_t insn) {
        const unsigned imm = insn >> 20;
        const unsigned op = insn >> 15 & 31;
        const unsigned p = insn >> 5 & 31;
        const unsigned o = insn & 31;
        const auto rest = [&]() -> unsigned {
            switch (op) {
            case 0x14: return imm;
            case 0x10:
            case 0x11:
            case 0x15:
            case 0x19: return p;
            case 0x1E: return imm << 8 | o;
            case 0x16:
            case 0x17: return insn >> 8 & 3;
            case 0x12:
            case 0x13: return o;
            default: return op >= 0x18 ? o : 0;
            }
        };
        return std::array<unsigned, 3>{static_cast<unsigned>(slot), op, rest()};
    };
    std::map<std::array<unsigned, 3>, std::pair<unsigned, std::uint32_t>> met;  // how often, and one of them
    const Ivc2 unit;
    const std::uint32_t none[16] = {};
    const auto immediate = [&](Ivc2::Slot slot, unsigned op) -> unsigned {
        if (slot == Ivc2::Slot::P0Short)
            return 0;
        switch (op) {
        case 0x14: return any(0x60);
        case 0x1E: return any(4);
        case 0x13: return any(2);
        case 0x08:
        case 0x15:
        case 0x16:
        case 0x17: return any(256);
        default: return op >= 0x1C ? any(256) : 0;
        }
    };
    const auto operation = [&](Ivc2::Slot slot) {
        for (;;) {
            const unsigned op = 1 + any(31);
            const unsigned imm = immediate(slot, op);
            const std::uint32_t insn = imm << 20 | op << 15 |
                                       (op == 0x19 || op == 0x11 ? any(2) * any(32) : any(32)) << 10 | any(32) << 5 |
                                       (op == 0x19 || op == 0x11 || op == 0x10 ? any(2) * any(32) : any(32));
            Ivc2::Writes out;
            if ((insn >> 8 & 0xFEF) == 0xF00 || !unit.work_out(slot, insn, none, out))
                continue;
            auto& [count, one_of_them] = met[name(slot, insn)];
            count++;
            one_of_them = insn;
            return insn;
        }
    };
    Core one(Kind::Bundles);
    Core other(Kind::Bundles);
    one.cpu.translated(true);
    other.cpu.translated(false);
    for (unsigned round = 0; round < 12000; round++) {
        constexpr unsigned kBundles = 6;
        std::vector<std::array<std::uint32_t, 2>> slots;
        const std::uint32_t at = kCode + 8 * (kBundles + 1) * (round % 256);
        Asm a(at);
        for (unsigned n = 0; n < kBundles; n++) {
            const unsigned shape = any(3);  // beside nothing, a core instruction of 16 bits, or one of 32
            const std::uint32_t first = shape == 2 ? 0 : operation(shape ? Ivc2::Slot::P0Short : Ivc2::Slot::P0);
            const std::uint32_t second = operation(Ivc2::Slot::P1);
            std::uint32_t op = 0xF007 | (first >> 20) << 4;
            std::uint32_t ext = 0;
            if (shape == 1) {
                op = any(2) ? (any(16) << 8 | any(16) << 4) : 0x6000 | any(16) << 8 | any(64) << 2;  // mov, add
            } else if (shape == 2) {
                op = any(2) ? 0xC000 | any(16) << 8 | any(16) << 4 : 0xC001 | any(16) << 8;  // add3, mov
                ext = any(0x10000);
            }
            if (shape != 2)
                ext = first >> 4 & 0xFFFF;
            a.w(op);
            a.w(ext);
            a.w((shape == 2 ? 0 : first & 15) << 12 | second >> 16);
            a.w(second & 0xFFFF);
            slots.push_back({first, second});
        }
        a.w(0xB000);
        a.w(0);
        a.w(0);
        a.w(0);  // bra, to itself: here the block ends
        std::uint64_t reg[32];
        std::uint32_t control[32];
        for (std::uint64_t& r : reg)
            r = number();
        for (std::uint32_t& c : control)
            c = static_cast<std::uint32_t>(number());
        control[Ivc2::kCsar0] &= 7;
        control[Ivc2::kCsar1] &= 7;
        control[Ivc2::kCc] &= 0xFF;
        if (any(2))
            control[4] = control[5] = control[6] = control[7] = 0;
        if (round % 256 == 0) {
            one.cpu.translated(false);
            one.cpu.translated(true);
        }  // forget all of them
        for (Core* core : {&one, &other}) {
            core->load(a, at);
            std::ranges::copy(reg, core->cpu.vector.reg);
            std::ranges::copy(control, core->cpu.vector.control);
            core->cpu.ctrl[mepreg::psw] = meppsw::om;
            core->cpu.set_pc(at);
        }
        const std::uint64_t ran = one.cpu.translator() ? one.cpu.translator()->ran() : 0;
        one.run(kBundles + 1);
        other.step(kBundles + 1);
        CHECK(!CodeMemory::possible() || one.cpu.translator()->ran() >= ran + kBundles);  // the very first is not
        for (unsigned n = 0; n < 32; n++) {
            if (one.cpu.vector.reg[n] != other.cpu.vector.reg[n] ||
                one.cpu.vector.control[n] != other.cpu.vector.control[n]) {
                std::string text = "register or control register " + std::to_string(n) + " after";
                char t[40];
                for (const auto& s : slots) {
                    std::snprintf(t, sizeof t, " %07x/%07x", s[0], s[1]);
                    text += t;
                }
                throw TestFailure(text);
            }
        }
        same(one, other);
    }
    for (Ivc2::Slot slot : {Ivc2::Slot::P0Short, Ivc2::Slot::P0, Ivc2::Slot::P1}) {
        CHECK(std::ranges::count_if(met, [&](const auto& m) {
                  return m.first[0] == static_cast<unsigned>(slot) && m.second.first > 3;
              }) > (slot == Ivc2::Slot::P1 ? 200 : 50));
    }
    // The counts of leading bits, the shifts with an amount for each element, and the limits for the
    // whole register are the interpreter's; everything else is translated.
    std::vector<std::uint8_t> room(4096);
    for (const auto& [what, insn] : met) {
        const auto [slot, op, rest] = what;
        x64::Emitter e(room.data(), room.data() + room.size());
        const bool theirs = (op == 0x10 && rest >= 4 && rest < 8) ||
                            (op == 0x14 && rest >= 0x40 && rest < 0x58 && rest & 1) ||
                            (op == 0x15 && (rest == 0x12 || rest == 0x13));
        if (VectorWriter::possible() &&
            VectorWriter(e, 0).work_out(static_cast<Ivc2::Slot>(slot), insn.second) == theirs) {
            throw TestFailure("slot " + std::to_string(slot) + ", operation " + std::to_string(op) + ", " +
                              std::to_string(rest));
        }
    }
}

// A program at the very beginning of memory, entered at every instruction of it.
TEST(mep_runs_from_zero) {
    for (Kind kind : {Kind::Core, Kind::SwappedLanes}) {
        Core core(kind);
        Asm a(kVectors);
        a.addi(r1, 1);
        a.addi(r2, 1);
        a.addi(r3, 1);
        a.label("on");
        a.addi(r4, 1);
        a.bra("on");
        core.load(a, kVectors);
        for (unsigned round = 1; round <= 3; round++) {
            for (std::uint32_t at = 0; at < 8; at += 2) {
                core.cpu.set_pc(at);
                CHECK(core.run(1).cycles == 1 && core.cpu.pc() == at + 2);
                CHECK(core.cpu.gpr[1 + at / 2] == round);
            }
        }
    }
}

}  // namespace

}  // namespace vitaemu
