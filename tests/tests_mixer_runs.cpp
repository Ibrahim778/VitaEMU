// The processor of an audio mixer, translated: it has to do the same as the interpreter, which
// tests_mixer_core.cpp tests.
#include <cstdio>
#include <functional>
#include <random>
#include <string>
#include <utility>
#include <vector>

#include "hw/soc/mixer_core.h"
#include "hw/soc/mixer_translator.h"
#include "mixer_code.h"
#include "test_util.h"

namespace vitaemu {

using namespace mixer_code;

namespace {

struct AtOnce {  // no place has to be reached twice
    unsigned before = std::exchange(MixerTranslator::patience_by_default, 0u);
    AtOnce() = default;
    AtOnce(const AtOnce&) = delete;
    AtOnce& operator=(const AtOnce&) = delete;
    AtOnce(AtOnce&&) = delete;
    AtOnce& operator=(AtOnce&&) = delete;
    ~AtOnce() { MixerTranslator::patience_by_default = before; }
};

std::string unlike(const MixerCore& a, const MixerCore& b) {
    if (a.trouble() != b.trouble())
        return "trouble: '" + a.trouble() + "', not '" + b.trouble() + "'";
    const auto& p = a.quick();
    const auto& q = b.quick();
    if (p.pc != q.pc)
        return "pc " + std::to_string(p.pc) + ", not " + std::to_string(q.pc);
    if (p.wide != q.wide || p.sum != q.sum)
        return "an accumulator";
    if (p.late_to != q.late_to || (p.late_to && p.late != q.late))
        return "what was multiplied last";
    for (unsigned r = 0; r < 0x80; r++) {
        if (a.value(r) != b.value(r)) {
            return "register " + std::to_string(r) + ": " + std::to_string(a.value(r)) + ", not " +
                   std::to_string(b.value(r));
        }
    }
    for (unsigned at = 0; at < MixerCore::kMemory; at++) {
        if (a.x(at) != b.x(at) || a.y(at) != b.y(at))
            return "memory at " + std::to_string(at);
    }
    if (a.waiting(0) != b.waiting(0) || a.waiting(1) != b.waiting(1))
        return "what waits at an input";
    return {};
}

// Programs that begin anew with every command: they take their registers from a table in y memory,
// and go to where the command says.
class Programs {
public:
    explicit Programs(unsigned seed) : random_(seed) {}
    unsigned any(unsigned most) { return static_cast<unsigned>(random_()) % most; }
    unsigned here() const { return static_cast<unsigned>(code_.size()); }
    std::uint16_t half() { return static_cast<std::uint16_t>(random_()); }

    void begin() {
        code_ = branch(kAlways, 0) + branch(kAlways, 0) + branch(kAlways, 0) + branch(kAlways, 0);  // see handlers()
        code_[1] = kBegin;
        add(set(r12, 0) + set(r1a, 0) + set(r16, 0xfff) + set(r1e, 0xfff) +
            set(times, 0x1000));  // all of y memory to x memory
        add(Code{0xed00, static_cast<std::uint16_t>(here() + 2)} + move(at(r12, kUp), at(r1a, kUp)));
        wait_ = here();
        add(branch(kNoCommand, wait_));
        for (unsigned n = 0; n < std::size(kFromTable); n++) {
            add(load(kFromTable[n], kTable + n, true));
            if (kFromTable[n] == r08)
                add(mul(0x12));  // the multiplier's own accumulator
        }
        add(move(target, command) + Code{0xe400});
    }
    void end_body() { add(Code{0xf166, 0x40} + branch(kAlways, wait_)); }
    void add(const Code& c) { code_ = code_ + c; }

    // An instruction that is not of the branches.
    Code plain() {
        for (;;) {
            auto h = static_cast<std::uint16_t>(any_of_a_family(any(20)));
            if (h >> 8 == 0xf1)
                h = static_cast<std::uint16_t>((h & 0xff80) | (any(2) ? enables : flags));
            if (const Code c = whole(h); !c.empty())
                return c;
        }
    }
    // Empty: nobody knows it, or it reads a command.
    Code whole(std::uint16_t h) {
        const std::uint16_t w = half();
        if (!MixerCore::knows(h, w) || (h >= 0xa000 && h < 0xe000 && ((h & 0x7f) == command || (h & 0x7f) == port)) ||
            (h >> 8 == 0xf3 && ((h & 0x7f) == command || (h & 0x7f) == port)))
            return {};
        return h < 0xf000 ? Code{h} : Code{h, w};
    }
    unsigned condition() {
        const unsigned what = any(4) ? any(4) : any(16);
        return what << 3 | any(2) << 7;
    }
    unsigned beside() {
        if (any(2))
            return 0;
        return any(4) ? any(4) : 6;
    }
    // One plain instruction, but for one in `seldom`: a way elsewhere, a condition's or `jump`'s.
    template <typename Jump>
    Code mostly_plain(unsigned seldom, const Jump& jump) {
        if (any(seldom))
            return plain();
        if (any(2))
            return Code{static_cast<std::uint16_t>(0xef00 | condition() | beside())};
        return jump();
    }

    // Some instructions, with everything that a program can do between them.
    void piece(unsigned depth = 0) {
        const unsigned kind = any(24);
        const auto way = [&](unsigned opcode, bool late) {  // over some of them
            const std::size_t from = code_.size();
            add({static_cast<std::uint16_t>(opcode | condition() | beside()), 0});
            if (late)
                add(mostly_plain(12, [&] { return branch(kAlways, here() + 2); }));
            for (unsigned n = any(4); n > 0; n--)
                add(plain());
            code_[from + 1] = static_cast<std::uint16_t>(here());
        };
        if (kind < 14) {
            add(plain());
        } else if (kind < 16) {
            add({static_cast<std::uint16_t>(0xef00 | condition() | beside())});
        } else if (kind < 18) {
            way(0xe000, false);
        } else if (kind < 20) {
            way(0xe100, true);
        } else if (kind < 21) {
            const std::size_t from = code_.size();
            add(set(target, 0) + Code{0xe400} + plain());
            code_[from + 1] = static_cast<std::uint16_t>(here());
        } else if (kind < 23) {
            std::vector<unsigned> to_last;
            std::vector<unsigned> out;  // halfwords that say where; two blocks can have the same end
            if (any(4) == 0)
                add(branch(condition(), here() + 4));  // into the block, without its beginning
            to_last.push_back(here() + 1);
            add(any(4) ? repeat(1 + any(6), 0) : Code{0xed00, 0});
            for (unsigned n = any(5); n > 0; n--) {
                if (depth < 2 && any(3) == 0) {
                    piece(depth + 1);
                } else {
                    add(plain());
                }
                if (any(8) == 0) {
                    to_last.push_back(here() + 1);
                    add(repeat(1 + any(6), 0));
                }
                if (any(8) == 0) {
                    out.push_back(here() + 1);
                    add(branch(condition(), 0));
                }
            }
            const unsigned last = here();
            add(mostly_plain(8, [&] { return branch(condition(), last + 2); }));
            for (const unsigned n : to_last)
                code_[n] = static_cast<std::uint16_t>(last);
            for (const unsigned n : out)
                code_[n] = static_cast<std::uint16_t>(here());
        } else {  // a filter
            const Code sum = mul(0x11, 0, 1 + any(7), any(2) * 8 | (1 + any(7)));
            const unsigned length = 1 + any(3);
            add(repeat(1 + any(60), here() + 1 + length));
            for (unsigned n = 0; n < length; n++)
                add(sum);
        }
        if (any(400) == 0)
            add(any(2) ? Code{0xea00} : Code{0xe500});
    }

    // What the inputs' clocks and the end of a frame set going.
    void handlers() {
        for (unsigned n = 0; n < 3; n++) {
            code_[3 + 2 * n] = static_cast<std::uint16_t>(here());
            for (unsigned k = 0; k < 4; k++) {
                piece();
                add(n < 2 ? move(any(2) ? r02 : r04 + any(4), any(8) ? input0 + n : input1 - n)
                          : move(out, r02 + any(14)));
            }
            add({0xea00});
        }
    }

    std::int32_t word() {
        const unsigned kind = any(8);
        const auto v = static_cast<std::int32_t>(random_()) >> 8;
        if (kind < 3)
            return v;
        if (kind < 5)
            return v >> any(24);
        if (kind == 5)
            return 1 << any(23);
        return kind == 6 ? 0x7fffff : -0x800000;  // products of powers of two are halves, too
    }
    // New words from somewhere on in y memory.
    std::vector<std::uint32_t> memory(unsigned count) {
        std::vector<std::uint32_t> all(count);
        for (std::uint32_t& v : all)
            v = static_cast<std::uint32_t>(word());
        return all;
    }
    std::vector<std::uint32_t> registers() {  // for kTable
        std::vector<std::uint32_t> all = memory(static_cast<unsigned>(std::size(kFromTable)));
        for (unsigned n = 0; n < std::size(kFromTable); n++) {
            const unsigned r = kFromTable[n];
            static constexpr unsigned kRings[] = {0, 1, 2, 3, 5, 7, 0xf, 0x2a, 0x3f, 0x61, 0x7f, 0x1ff, 0xffe, 0xfff};
            std::uint32_t& v = all[n];
            if (r == r16 || r == r17 || r == r1e || r == r1f) {
                v = any(8) ? kRings[any(14)] : any(0x1000);
            } else if (r == r14 || r == r15 || r == r1c || r == r1d) {
                v = any_pointer();
            } else if (r == times) {
                v = any(64) ? 1 + any(5) : 0;
            } else if (r == enables) {
                v = any(8) ? 0x77 : any(0x80);
            } else if (r == mode) {
                v = any(2) ? 0 : 0xf5;
            } else if (r == r0b || r == r0f) {
                v = any_mask();
            }
        }
        return all;
    }
    std::vector<std::uint32_t> program() const { return words(code_); }

    static constexpr unsigned kTable = 0xc00;

private:
    static constexpr unsigned kFromTable[] = {r02, r03, r04, r05, r06, r07, r08,     r09,   r0a,  r0b,
                                              r0c, r0d, r0e, r0f, r12, r13, r14,     r15,   r16,  r17,
                                              r1a, r1b, r1c, r1d, r1e, r1f, enables, times, mode, flags};
    // A halfword for an instruction of one of four ranges, by the family out of 20.
    unsigned any_of_a_family(unsigned family) {
        if (family < 8)
            return any(0x6000);
        if (family < 12)
            return 0x6000 + any(0x4000);
        if (family < 17)
            return 0xa000 + any(0x4000);
        return 0xf000 + any(0xf00);
    }
    std::uint32_t any_pointer() {  // near the start of its ring, near the end of memory, or anywhere
        if (any(4))
            return any(6);
        if (any(2))
            return 0x1000 - any(6);
        return any(0x1000);
    }
    std::uint32_t any_mask() {
        if (any(3) == 0)
            return any(256);
        return any(2) ? 0 : 0xffffff;
    }

    std::mt19937 random_;
    Code code_;
    unsigned wait_ = 0;
};

// Every one of `bodies` some times on both, compared each time. What the interpreter had to do for the translated one.
std::uint64_t both(Programs& make, const std::vector<unsigned>& bodies, unsigned rounds, bool handlers,
                   const std::function<std::string(unsigned)>& name) {
    MixerCore interpreted;
    MixerCore translated;
    interpreted.translated(false);
    const auto start = [&] {
        const auto y = make.memory(MixerCore::kMemory);
        for (MixerCore* core : {&interpreted, &translated}) {
            core->reset();
            if (!core->load(0, make.program()) || !core->load_y(0, y))
                throw TestFailure("the program is too long");
            core->start();
        }
    };
    start();
    if (!MixerTranslator::possible())
        return 0;
    std::uint64_t others = 0;
    for (unsigned n = 0; n < bodies.size(); n++) {
        for (unsigned round = 0; round < rounds; round++) {
            const auto registers = make.registers();
            const auto y = make.memory(64);
            const unsigned there = make.any(MixerCore::kMemory - 64);
            const SoundFrame left{static_cast<std::int16_t>(make.half()), static_cast<std::int16_t>(make.half())};
            const SoundFrame right{static_cast<std::int16_t>(make.half()), 5};
            const bool comes = make.any(4);
            std::array<SoundFrame, 2> heard[2]{};
            const std::uint64_t before = translated.translator()->handed_over();
            for (MixerCore* core : {&interpreted, &translated}) {
                core->load_y(there, y);
                core->load_y(Programs::kTable, registers);
                core->command({bodies[n]});
                if (handlers) {
                    if (comes) {
                        core->give(0, left);
                        core->give(1, right);
                    }
                    core->tick(0);
                    core->tick(1);
                    heard[core == &translated] = core->frame();
                }
            }
            others += translated.translator()->handed_over() - before;
            std::string what = unlike(interpreted, translated);
            if (what.empty() && heard[0] != heard[1])
                what = "what is heard";
            if (!what.empty())
                throw TestFailure(name(n) + ", round " + std::to_string(round) + ": " + what);
            if (!interpreted.trouble().empty())
                start();
        }
    }
    return others;
}

std::string hex(const Code& code) {
    std::string s;
    for (const std::uint16_t h : code) {
        char text[8];
        std::snprintf(text, sizeof text, "%04x ", h);
        s += text;
    }
    return s;
}

// Each instruction there is, on its own. None of these is left to the interpreter.
TEST(mixer_translated_every_instruction) {
    const AtOnce at_once;
    Programs make(1);
    std::vector<unsigned> bodies;
    std::vector<Code> which;
    std::uint64_t all = 0;
    const auto compare = [&] {
        const std::uint64_t others = both(make, bodies, 3, false, [&](unsigned n) { return hex(which[n]); });
        CHECK(!MixerTranslator::possible() || others == 3 * bodies.size());  // that which reads the command
        all += bodies.size();
        bodies.clear();
        which.clear();
        make.begin();
    };
    make.begin();
    for (unsigned h = 0; h < 0xff00; h++) {
        if (h >= 0xe000 && h < 0xf000)
            continue;
        const Code c = make.whole(static_cast<std::uint16_t>(h));
        if (c.empty())
            continue;
        bodies.push_back(make.here());
        which.push_back(c);
        make.add(c);
        make.end_body();
        if (make.here() > MixerCore::kMemory - 16)
            compare();
    }
    compare();
    std::printf("%llu instructions\n", static_cast<unsigned long long>(all));
    CHECK(all > 20'000);
}

TEST(mixer_translated_programs) {
    const AtOnce at_once;
    Programs make(2);
    std::uint64_t others = 0;
    std::uint64_t all = 0;
    for (unsigned program = 0; program < 30; program++) {
        make.begin();
        make.handlers();
        std::vector<unsigned> bodies;
        while (make.here() < MixerCore::kMemory - 400) {
            bodies.push_back(make.here());
            for (unsigned n = 2 + make.any(12); n > 0; n--)
                make.piece();
            make.end_body();
        }
        others += both(make, bodies, 3, true, [&](unsigned n) {
            return "program " + std::to_string(program) + ", at " + std::to_string(bodies[n]);
        });
        all += bodies.size();
    }
    std::printf("%llu programs, three times each; %llu instructions left to the interpreter\n",
                static_cast<unsigned long long>(all), static_cast<unsigned long long>(others));
    CHECK(all > 2000);
}

// One that never waits is ended after as many instructions, wherever that is.
TEST(mixer_translated_never_ends) {
    for (unsigned length = 1; length < 9; length++) {
        Code body;
        for (unsigned n = 0; n < length; n++)
            body = body + alu(n % 2 ? kAdd : kTakeAway, kUnit, n % 3 ? kP : kX);
        const Code code =
            branch(kAlways, kBegin) + Code{0xea00, 0, 0xea00, 0, 0xea00, 0} + body + branch(kAlways, kBegin);
        MixerCore interpreted;
        MixerCore translated;
        interpreted.translated(false);
        interpreted.load(0, words(code));
        translated.load(0, words(code));
        interpreted.start();
        translated.start();
        CHECK(!interpreted.trouble().empty() && unlike(interpreted, translated).empty());
        CHECK(!MixerTranslator::possible() || translated.translator()->ran() > 900'000);
    }
}

// Another program in the same place: nothing of the first one is left.
TEST(mixer_translated_other_program) {
    const AtOnce at_once;
    MixerCore core;
    for (const unsigned value : {5u, 6u}) {
        const Code body = set(r04, value);
        core.load(0, words(branch(kAlways, kBegin) + Code{0xea00, 0, 0xea00, 0, 0xea00, 0} + body +
                           branch(kNoCommand, kBegin + 2)));
        core.start();
        CHECK(core.trouble().empty() && core.value(r04) == static_cast<std::int32_t>(value));
        core.reset();
        CHECK(core.value(r04) == 0);
    }
}

}  // namespace

}  // namespace vitaemu
