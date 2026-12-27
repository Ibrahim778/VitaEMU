// The motion chip's processor, translated: it has to do the same as the interpreter, which
// tests_cortexm.cpp compares with the manual. Registered from tests.cpp.
#include <algorithm>
#include <cstdio>
#include <functional>
#include <map>
#include <memory>
#include <random>
#include <set>
#include <string>
#include <utility>
#include <vector>

#include "cortexm_rig.h"
#include "cpu/cortexm/cortex_m3_decode.h"
#include "cpu/cortexm/cortex_m3_translator.h"

using namespace vitaemu;
using namespace cm3asm;
using namespace cm3rig;
using cm3::Op;

namespace {

constexpr std::uint32_t kCode = 0x08002000, kLast = 0x0800FFF0, kSpin = 0xE7FE;  // B to itself

struct AtOnce {  // no place has to be reached twice
    unsigned before = std::exchange(CortexM3Translator::patience_by_default, 0u);
    ~AtOnce() { CortexM3Translator::patience_by_default = before; }
};

struct Pair {
    Rig one, other;  // translated, and interpreted
    Pair() {
        one.cpu.translated(true);
        other.cpu.translated(false);
    }
    Rig* begin_[2] = {&one, &other};
    Rig** begin() { return begin_; }
    Rig** end() { return begin_ + 2; }

    std::string unlike() const {
        const CortexM3 &x = one.cpu, &y = other.cpu;
        if (one.diag.stopped() != other.diag.stopped())
            return "only one of them stopped: " + (one.diag.stopped() ? one : other).diag.report().detail;
        if (one.diag.stopped() &&
            (one.diag.report().kind != other.diag.report().kind || one.diag.report().pc != other.diag.report().pc ||
             one.diag.report().detail != other.diag.report().detail))
            return "they stopped at different things";
        for (unsigned n = 0; n < 16; n++)
            if (x.reg(n) != y.reg(n))
                return "r" + std::to_string(n) + " " + std::to_string(x.reg(n)) + ", not " + std::to_string(y.reg(n));
        if (x.xpsr() != y.xpsr())
            return "xPSR " + std::to_string(x.xpsr()) + ", not " + std::to_string(y.xpsr());
        if (x.instructions() != y.instructions())
            return std::to_string(x.instructions()) + " instructions, not " + std::to_string(y.instructions());
        if (x.sleeping() != y.sleeping() || x.cycles_to_systick() != y.cycles_to_systick() ||
            x.reset_requested() != y.reset_requested())
            return "sleep, SysTick or a reset";
        if (one.ram != other.ram)
            return "RAM at " + std::to_string(std::mismatch(one.ram.begin(), one.ram.end(), other.ram.begin()).first -
                                              one.ram.begin());
        if (one.dev->log != other.dev->log || one.dev->words != other.dev->words ||
            one.programmed->seen != other.programmed->seen)
            return "accesses to devices";
        return {};
    }
    std::string run(std::uint64_t cycles) {
        const RunResult x = one.cpu.run(cycles), y = other.cpu.run(cycles);
        return x.cycles != y.cycles || x.reason != y.reason
                   ? std::to_string(x.cycles) + " cycles, not " + std::to_string(y.cycles)
                   : unlike();
    }
    std::uint64_t ran() const { return one.cpu.translator() ? one.cpu.translator()->ran() : 0; }
};

struct Coded {
    std::uint16_t first = 0, second = 0;
    cm3::Insn insn;
};
using Kind = std::pair<Op, unsigned>;  // and how many bytes

class Programs {
public:
    explicit Programs(unsigned seed) : random_(seed) {
        // All the short ones that there are, and long ones enough of every kind.
        for (std::uint32_t first = 0; first < 0x10000; first++) {
            const auto a = static_cast<std::uint16_t>(first);
            if (!cm3::is_wide(a)) {
                take(a, 0);
                continue;
            }
            // The upper bits of the second half say what it is, as often as not.
            static constexpr std::uint16_t kSet[] = {0, 0, 0xF000, 0xF0F0, 0xF080, 0x0800, 0x8000, 0xD000},
                                           kClear[] = {0, 0x8000, 0x0F00, 0x00F0, 0x00C0, 0, 0x00F0, 0};
            for (unsigned n = 0; n < 8; n++)
                take(a, static_cast<std::uint16_t>((any(0x10000) & ~kClear[n]) | kSet[n]));
        }
        for (const auto& [kind, all] : kinds_)
            names_.push_back(kind);
    }
    std::uint32_t any(std::uint32_t most) { return static_cast<std::uint32_t>(random_()) % most; }
    const std::map<Kind, std::vector<Coded>>& kinds() const { return kinds_; }

    std::uint32_t value() {
        switch (any(8)) {
        case 0: return any(64);
        case 1: return 0u - any(4);
        case 2: return 0x80000000u - any(2);
        case 3: return static_cast<std::uint32_t>(random_());
        case 4: return any(4) ? (kCode + any(0x80)) | 1 : 0xFFFFFFF1u + 4 * any(4);  // to go to
        case 5: return any(3) ? kFlash + any(0x10000) : kDevice + 4 * any(80);
        case 6: return any(4) ? kRam + 4 * any(0x1400) : (any(2) ? kRam + 0x5000 : kFlash + 0x10000) - any(12);
        default: return kRam + 4 * any(0x1400) + (any(6) == 0 ? any(4) : 0);
        }
    }

    // Instructions at random, with IT blocks that are allowed more often than not.
    std::vector<std::uint16_t> code(unsigned count) {
        std::vector<std::uint16_t> out;
        unsigned in_it = 0;
        while (count || in_it) {
            count -= count != 0;
            const std::vector<Coded>& all = kinds_.at(names_[any(static_cast<std::uint32_t>(names_.size()))]);
            const Coded& c = all[any(static_cast<std::uint32_t>(all.size()))];
            const Op op = c.insn.op;
            if ((op == Op::Bkpt || op == Op::Cps || op == Op::Wfi || op == Op::Wfe) && any(6))
                continue;
            const bool goes = op == Op::B || op == Op::Bl || op == Op::Bx || op == Op::Blx ||
                              (op == Op::Load && c.insn.rd == 15) || (op == Op::Ldm && c.insn.imm >> 15);
            if (in_it && any(40) && (c.insn.flags & cm3::kNotInIt || (goes && in_it > 1)))
                continue;
            if ((op == Op::B || op == Op::Bl || op == Op::Bcond) && any(8)) {  // one that stays near
                const unsigned to = any(24);
                out.push_back(
                    static_cast<std::uint16_t>(op == Op::Bcond && !in_it ? 0xD000 | any(14) << 8 | to : 0xE000 | to));
            } else {
                out.push_back(c.first);
                if (c.insn.size == 4)
                    out.push_back(c.second);
            }
            in_it = op == Op::It && !in_it ? 4 - static_cast<unsigned>(std::countr_zero(c.insn.imm & 15))
                    : in_it                ? in_it - 1
                                           : 0;
        }
        return out;
    }

    // The same for both: a program in a flash of jumps to themselves, exceptions that return, registers.
    void start(Pair& p, const std::vector<std::uint16_t>& code, bool interrupts, std::uint32_t where = kCode) {
        std::uint32_t regs[15], x = value(), y = value();
        for (std::uint32_t& r : regs)
            r = value();
        regs[13] = any(12) ? kRam + 0x400 + 4 * any(0xF00) : value();
        const std::uint32_t reload = 20 + any(300), enable = any(0x10000);
        std::vector<std::uint8_t> bytes;
        for (std::uint16_t c : code) {
            bytes.push_back(static_cast<std::uint8_t>(c));
            bytes.push_back(static_cast<std::uint8_t>(c >> 8));
        }
        for (Rig* r : p) {
            std::copy(before_.begin(), before_.end(), r->flash.begin());
            put(r->flash, where - kFlash, bytes);
            Asm a(kMain);
            const auto set = [&a](std::uint32_t address, std::uint32_t v) {
                a.movw(0, address & 0xFFFF);
                a.movt(0, address >> 16);
                a.movw(1, v & 0xFFFF);
                a.movt(1, v >> 16);
                a.str(1, 0);
            };
            if (interrupts) {
                set(0xE000E014, reload);
                set(0xE000E018, 0);
                set(0xE000E010, 7);
                set(0xE000E100, enable);
            }
            a.movw(0, x & 0xFFFF);
            a.movt(0, x >> 16);
            a.movw(1, y & 0xFFFF);
            a.movt(1, y >> 16);
            x & 1 ? a.adds(0, 0, 1) : a.subs(0, 0, 1);
            const auto count = static_cast<unsigned>(a.code.size());
            put(r->flash, kMain - kFlash, a.bytes());
            r->cpu.flash_changed(kFlash, static_cast<std::uint32_t>(r->flash.size()));
            r->dev->log.clear();
            r->cpu.start(kFlash);
            const std::uint64_t from = r->cpu.instructions();
            while (r->cpu.instructions() - from < count)
                r->cpu.run(1);
            for (unsigned n = 0; n < 15; n++)
                r->cpu.set_reg(n, regs[n]);
            r->cpu.set_reg(15, where);
        }
    }
    void fill(Pair& p) {
        for (std::size_t at = 0; at < p.one.ram.size(); at += 4)
            Rig::put32(p.one.ram, at, value());
        p.other.ram = p.one.ram;
    }

private:
    void take(std::uint16_t first, std::uint16_t second) {
        const cm3::Insn i = cm3::decode(first, second);
        if (i.op != Op::Unknown)
            kinds_[{i.op, i.size}].push_back({first, second, i});
    }
    static Bytes background() {
        Bytes flash(0x10000);
        for (std::size_t n = 0; n < flash.size(); n += 2) {
            flash[n] = kSpin & 0xFF;
            flash[n + 1] = kSpin >> 8;
        }
        Rig::put32(flash, 0, kStack);
        for (unsigned n = 1; n < 64; n++)
            Rig::put32(flash, 4 * n, (n == 1 ? kMain : kHandlers) | 1);
        Asm a(kHandlers);
        a.adds8(0, 1);
        a.bx(14);
        put(flash, kHandlers - kFlash, a.bytes());
        return flash;
    }

    std::mt19937 random_;
    std::map<Kind, std::vector<Coded>> kinds_;
    std::vector<Kind> names_;
    const Bytes before_ = background();
};

std::string text_of(const std::vector<std::uint16_t>& code) {
    std::string out;
    char t[8];
    for (std::uint16_t c : code) {
        std::snprintf(t, sizeof t, "%04x ", c);
        out += t;
    }
    return out;
}

// Programs at random, in turns of random length, compared after every turn.
void cortexm_translated_programs() {
    const AtOnce at_once;
    Programs make(1);
    std::unique_ptr<Pair> p;
    std::uint64_t instructions = 0, translated = 0;
    unsigned whole = 0;
    for (unsigned round = 0; round < 8000; round++) {
        if (!p || p->one.diag.stopped() || round % 64 == 0) {
            p = std::make_unique<Pair>();
            make.fill(*p);
        }
        std::vector<std::uint16_t> code =
            make.code(make.any(8) ? 3 + make.any(24) : 40 + make.any(30));  // or more than fit into a block
        if (make.any(2) && code.size() < 100)                               // a loop
            code.push_back(
                static_cast<std::uint16_t>(0xE000 | ((0u - static_cast<unsigned>(code.size()) - 2) & 0x7FF)));
        const bool interrupts = make.any(2);
        make.start(*p, code, interrupts);
        const std::uint64_t before = p->ran(), from = p->one.cpu.instructions();
        std::string difference = p->unlike();
        for (unsigned turn = 0; turn < 12 && difference.empty() && !p->one.diag.stopped(); turn++) {
            if (interrupts && make.any(4) == 0) {
                const unsigned line = make.any(16);
                for (Rig* r : *p) {
                    r->cpu.set_irq(line, true);
                    r->cpu.set_irq(line, false);
                }
            }
            difference = p->run(make.any(4) ? 1 + make.any(400) : 1 + make.any(70));
        }
        if (!difference.empty())
            throw TestFailure("round " + std::to_string(round) + ", " + text_of(code) + ": " + difference);
        instructions += p->one.cpu.instructions() - from;
        translated += p->ran() - before;
        whole += !p->one.diag.stopped();
    }
    std::printf("%llu instructions, %llu of them translated; %u programs did not stop\n",
                static_cast<unsigned long long>(instructions), static_cast<unsigned long long>(translated), whole);
    CHECK(whole > 2000);
    CHECK(!CortexM3Translator::possible() || translated > instructions / 2);
}

// Every short instruction that there is and long ones of every kind, some of them in an IT block.
// All kinds have to run in translated code but those that are the interpreter's.
void cortexm_translated_every_instruction() {
    const AtOnce at_once;
    Programs make(2);
    std::unique_ptr<Pair> p;
    std::set<Op> left;
    unsigned count = 0;
    for (const auto& [kind, all] : make.kinds()) {
        unsigned natively = 0;
        const std::size_t step = std::max<std::size_t>(1, all.size() / 600);
        for (std::size_t n = make.any(static_cast<std::uint32_t>(step)); n < all.size();
             n += 1 + make.any(static_cast<std::uint32_t>(2 * step - 1))) {
            if (!p || p->one.diag.stopped()) {
                p = std::make_unique<Pair>();
                make.fill(*p);
            }
            const Coded& c = all[n];
            std::vector<std::uint16_t> code;
            if (!(c.insn.flags & cm3::kNotInIt) && make.any(3) == 0)
                code.push_back(static_cast<std::uint16_t>(0xBF08 | make.any(14) << 4));
            code.push_back(c.first);
            if (c.insn.size == 4)
                code.push_back(c.second);
            const std::uint32_t where = make.any(4) ? kCode : kLast;  // or where the flash ends
            make.start(*p, code, false, where);
            const std::uint64_t before = p->ran(), from = p->one.cpu.instructions();
            const std::string difference = p->run(80);
            if (!difference.empty())
                throw TestFailure(text_of(code) + ": " + difference);
            // The interpreter does the last few of a turn: all that it may have done is the jumps at the end.
            const CortexM3Translator* const t = p->one.cpu.translator();
            natively += t && !p->one.diag.stopped() && t->translated(where) &&
                        p->ran() - before > (p->one.cpu.instructions() - from) / 2;
            count++;
        }
        if (!natively)
            left.insert(kind.first);
    }
    std::printf("%u instructions of %zu kinds\n", count, make.kinds().size());
    CHECK(make.kinds().size() > 60);
    CHECK((!CortexM3Translator::possible() || left == std::set<Op>{Op::Cps, Op::Bkpt, Op::Wfi, Op::Wfe}));
}

// An IT block where a block of translated code is full: it must not be cut.
void cortexm_translated_whole_it_blocks() {
    const AtOnce at_once;
    for (unsigned before = 25; before < 35; before++)
        for (unsigned zero = 0; zero < 2; zero++) {
            Pair p;
            for (Rig* r : p)
                r->main([&](Asm& a) {
                    for (unsigned n = 0; n < before; n++)
                        a.adds8(0, 1);
                    a.cmp(1, zero);
                    a.h(0xBF07);  // ITTEE EQ
                    a.adds8(2, 1);
                    a.adds8(3, 2);
                    a.adds8(4, 3);
                    a.adds8(5, 4);
                    a.adds8(6, 5);
                    a.h(kSpin);
                });
            for (unsigned turn = 0; turn < 3; turn++)
                CHECK(p.run(100).empty());
            CHECK(p.one.r(2) == 1 - zero && p.one.r(3) == 2 * (1 - zero) && p.one.r(4) == 3 * zero &&
                  p.one.r(5) == 4 * zero && p.one.r(6) == 5);
        }
}

// The flash changes under translated code, as when the chip gets a new program.
void cortexm_translated_flash_changes() {
    const AtOnce at_once;
    Pair p;
    for (Rig* r : p)
        r->main([](Asm& a) {
            a.adds8(0, 1);
            for (unsigned n = 0; n < 6; n++)
                a.h(0xBF00);
            a.h(0xE000 | ((0u - 9) & 0x7FF));
        });
    for (unsigned turn = 0; turn < 60; turn++) {
        CHECK(p.run(331).empty());
        for (Rig* r : p) {
            r->flash[kMain - kFlash + 1] ^= 0x08;  // SUBS, and ADDS again
            r->cpu.flash_changed(kMain, 2);
            r->cpu.flash_changed(0x0800F000, 0x100);  // nobody was there
        }
    }
    CHECK(p.one.r(0) == p.other.r(0) && !p.one.diag.stopped());
    CHECK(!CortexM3Translator::possible() || (p.ran() > 1000 && p.one.cpu.translator()->flushes() == 60));
}

}  // namespace

void register_cortexm_run_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["cortexm_translated_programs"] = cortexm_translated_programs;
    tests["cortexm_translated_every_instruction"] = cortexm_translated_every_instruction;
    tests["cortexm_translated_whole_it_blocks"] = cortexm_translated_whole_it_blocks;
    tests["cortexm_translated_flash_changes"] = cortexm_translated_flash_changes;
}
