// The processor of an audio mixer: docs/hardware/audio.md. The programs are this file's own.
#include <cstdlib>
#include <string>
#include <vector>

#include "hw/soc/mixer_core.h"
#include "mixer_code.h"
#include "test_util.h"

using namespace vitaemu;
using namespace mixer_code;

namespace {

// `body` from kBegin on, and then it waits for commands for good. No interrupt does anything.
MixerCore ran(const Code& body) {
    const Code nothing{0xea00, 0};
    const Code code = branch(kAlways, kBegin) + nothing + nothing + nothing + body;
    MixerCore core;
    core.load(0, words(code + branch(kNoCommand, static_cast<unsigned>(code.size()))));
    core.start();
    return core;
}

void mixer_core_moves() {
    MixerCore core = ran(set(r04, 0x1234) + move(r05, r04) + set24(r02, 0x812345) + move(r06, r02) + store(0x100, r02) +
                         store(0x100, r04, true) + load(r07, 0x100) + load(r03, 0x100, true) + move(r00, r04) +
                         move(r01, r04) + Code{0xf8ab, 0xc123} + Code{0xfe10, 0x0100});
    CHECK(core.trouble().empty());
    CHECK(core.value(r04) == 0x1234 && core.value(r05) == 0x1234);
    CHECK(core.value(r06) == 0x812345 - 0x1000000 &&
          core.value(r07) == core.value(r06));  // words are signed, of 24 bits
    CHECK(core.x(0x100) == core.value(r06) && core.y(0x100) == 0x1234);
    CHECK(core.value(r00) == 0 && core.value(r01) == 1);  // these two stay what they are
    CHECK(core.value(r12) == 0xabc && core.value(r1a) == 0x123);
    CHECK(core.value(r02) == core.x(0x100) && core.value(r03) == 0x1234);  // one of each memory at once
}

void mixer_core_pointers() {
    // Three words up, one down; then in a ring of three, and with steps of their own.
    MixerCore core =
        ran(set(r16, 0xfff) + set(r1e, 0xfff) + set(r12, 0x10) + move(at(r12, kUp), r01) + move(at(r12, kUp), r01) +
            move(at(r12, kDown), r01) + move(at(r12), r01) + move(r04, r12) + set(r16, 2) + set(r12, 0x22) +
            move(at(r12, kUp), r01) + move(r05, r12) + move(at(r12, kDown), r01) + move(r06, r12) + set(r1c, 5) +
            set(r1d, 0x30) + set(r1f, 0xfff) + set(r1b, 0x40) + move(at(r1b, kBy), r01) +
            move(at(r1b, kBySecond), r01) + move(at(r1b, kBack), r01) + move(r07, r1b));
    CHECK(core.trouble().empty());
    CHECK(core.x(0x10) == 1 && core.x(0x11) == 1 && core.x(0x12) == 1 && core.x(0x13) == 0 && core.value(r04) == 0x11);
    CHECK(core.x(0x22) == 1 && core.value(r05) == 0x20 && core.x(0x20) == 1 && core.value(r06) == 0x22);
    CHECK(core.y(0x40) == 1 && core.y(0x45) == 1 && core.y(0x75) == 1 && core.value(r07) == 0x70);
    // A ring that is a power of two, over whose end more than one step goes.
    MixerCore ring = ran(set(r17, 0x7f) + set(r14, 0x30) + set(r13, 0x170) + move(at(r13, kBy), r01) +
                         move(at(r13, kBack), r01) + move(r04, r13));
    CHECK(ring.x(0x170) == 1 && ring.x(0x120) == 1 && ring.value(r04) == 0x170);
}

void mixer_core_multiplies() {
    // Fractions: a half of three quarters. The result is there for the next but one.
    const Code factors = set24(r02, kOne) + set24(r03, 0x600000);
    MixerCore core = ran(factors + mul(2) + move(r04, r08) + move(r05, r08) + mul(1) + move(r06, r0c) + move(r07, r0c));
    CHECK(core.trouble().empty());
    CHECK(core.value(r04) == 0 && core.value(r05) == 0x300000 && core.value(r06) == 0 && core.value(r07) == 0x300000);
    // The low half of a product, and what rounding makes of it.
    const Code small = set24(r02, 3) + set24(r03, kOne);
    core = ran(small + mul(2) + Code{0} + move(r04, r08) + move(r05, r09));
    CHECK(core.value(r04) == 1 && core.value(r05) == 0x400000);
    core = ran(small + mul(0x10) + mul(0x0c) + Code{0} + move(r04, r08) + set(mode, 0xf5) + set24(r02, 0) + mul(0x04) +
               Code{0} + move(r05, r08));
    CHECK(core.value(r04) == 1 && core.value(r05) == 2);
    // Sums of products, and gains with one at a half and at a sixteenth.
    core = ran(set24(r02, 100) + set24(r03, kOne) + mul(0x10) + mul(0x11) + mul(0x04) + Code{0} + move(r04, r08) +
               mul(0x06) + Code{0} + move(r05, r08) + mul(0x07) + Code{0} + move(r06, r08) + set24(r03, 0x80000) +
               mul(0x08) + Code{0} + move(r07, r08));
    CHECK(core.value(r04) == 150 && core.value(r05) == 300 && core.value(r06) == 100 && core.value(r07) == 100);
    // Shifts of the accumulator, and products of what is in one.
    core =
        ran(set24(r08, 0x100) + mul(0x0d) + Code{0} + move(r04, r08) + mul(0x0e) + Code{0} + move(r05, r08) +
            mul(0x0f) + Code{0} + move(r06, r08) + set24(r03, kOne) + mul(0x14) + mul(0x0c) + Code{0} + move(r07, r08));
    CHECK(core.value(r04) == 0x80 && core.value(r05) == 0x800 && core.value(r06) == 0x80000 &&
          core.value(r07) == 0x40000);
    core = ran(set24(r08, 10) + set24(r02, 20) + set24(r03, kOne) + mul(0x12) + mul(0x0c) + Code{0} + move(r04, r08) +
               move(r0c, r02) + mul(0x15) + mul(0x0c) + Code{0} + move(r05, r08));
    CHECK(core.value(r04) == 20 && core.value(r05) == 10);
}

void mixer_core_loads_beside() {
    const Code data = set(r16, 0xfff) + set(r17, 0xfff) + set(r1e, 0xfff) + set(r1f, 0xfff) + set(r04, 7) +
                      store(0x10, r04) + set(r04, 8) + store(0x11, r04) + set(r04, 9) + store(0x20, r04, true) +
                      set(r12, 0x10) + set(r13, 0x11) + set(r1a, 0x20) + set(r1b, 0x20);
    // The factors are those from before the instruction; the new ones are for the next.
    MixerCore core = ran(data + set24(r02, 0) + mul(0x10, 0, kUp, kStay) + move(r04, r02) + move(r05, r03) +
                         move(r06, r12) + mul(0, 2, kDown, 8 | kUp) + move(r07, r02));
    CHECK(core.trouble().empty());
    CHECK(core.value(r04) == 7 && core.value(r05) == 9 && core.value(r06) == 0x11 && core.value(r07) == 8 &&
          core.value(r13) == 0x10 && core.value(r1b) == 0x21);
    // The other sides: the accumulators, r05 and r06, and stores.
    core = ran(data + set24(r08, 40) + set24(r02, 41) + move(r0c, r02) + set(r05, 42) + set(r06, 43) + mul(0, 1, 0, 8) +
               move(r04, r02) + move(r07, r03) + mul(0, 1, kStay) + mul(0, 3, kStay) + mul(0, 5) + move(r14, r02) +
               mul(0, 7) + move(r15, r02) + mul(0, 4) + Code{0} + move(r1c, r08));
    CHECK(core.trouble().empty());
    CHECK(core.value(r04) == 40 && core.value(r07) == 42 && core.x(0x10) == 40 && core.x(0x11) == 40);
    CHECK(core.value(r14) == 41 && core.value(r15) == 43 && core.value(r1c) == 43);
    // Beside the ALU: both loads, or a store of what the accumulator was.
    core = ran(data + set24(r08, 5) + alu(kAdd, kUnit, kP, 2 << 2 | 2) + move(r04, r02) + move(r05, r03) +
               alu(kAdd, kUnit, kP, 0x20 | 1 << 2) + move(r06, r08));
    CHECK(core.value(r04) == 7 && core.value(r05) == 9 && core.x(0x11) == 6 && core.value(r06) == 7 &&
          core.value(r1a) == 0x21);
}

void mixer_core_arithmetic() {
    const Code two = set24(r02, 1000) + set24(r03, -300);
    MixerCore core =
        ran(two + alu(kAdd, kX, kY) + move(r04, r08) + alu(kTakeAway, kX, kY) + move(r05, r08) + alu(kAdd, kUnit, kX) +
            move(r06, r08) + alu(kAddOther, kX, kX) + move(r07, r0c) + alu(kAbsolute, kY, kZero) + move(r14, r08));
    CHECK(core.trouble().empty());
    CHECK(core.value(r04) == 700 && core.value(r05) == -1300 && core.value(r06) == 1001 && core.value(r07) == 2000 &&
          core.value(r14) == 300);
    core = ran(set24(r02, 0xF0F) + set24(r03, 0x0FF) + alu(kAnd, kX, kY) + move(r04, r08) + alu(kOr, kX, kY) +
               move(r05, r08));
    CHECK(core.value(r04) == 0x00F && core.value(r05) == 0xFFF);
    // What an accumulator holds is more than a word: it is cut off where it is read, and that can be asked.
    core = ran(set24(r02, 0x7fffff) + alu(kAdd, kX, kX) + move(r04, r08) + branch(kIfLimited, kBegin + 8) +
               set(r05, 1) + Code{0} + move(r06, r0b) + move(r07, r0a) + set24(r02, -0x800000) + alu(kAdd, kX, kX) +
               move(r14, r08) + move(r04, r04));
    CHECK(core.value(r04) == 0x7fffff && core.value(r05) == 0 && core.value(r06) == 0 && core.value(r07) == -2);
    // The parts of an accumulator, each on its own, in the order in which a program puts them back.
    core = ran(set(r04, 5) + set(r05, 6) + set(r06, 7) + move(r09, r06) + move(r0a, r05) + move(r0b, r04) +
               move(r14, r0b) + move(r15, r0a) + move(r1c, r09) + move(r1d, r08));
    CHECK(core.value(r14) == 5 && core.value(r15) == 6 && core.value(r1c) == 7 &&
          core.value(r1d) == 0xfff);  // a pointer's step has 12 bits
}

void mixer_core_branches() {
    // Compared, and then the ways that are taken and not taken.
    const auto way = [](int a, int b, unsigned when) {
        const MixerCore core = ran(set24(r02, a) + set24(r03, b) + alu(kCompare, kX, kY) + branch(when, kBegin + 9) +
                                   set(r04, 1) + set(r05, 1));
        CHECK(core.trouble().empty() && core.value(r05) == 1);
        return core.value(r04) == 0;
    };
    CHECK(way(5, 5, kIfZero) && !way(5, 6, kIfZero) && way(5, 6, kIfNot) && !way(5, 5, kIfNot));
    CHECK(way(6, 5, kIfNegative) && !way(5, 6, kIfNegative) && way(1, 1, kAlways));
    // One instruction still follows, taken or not.
    MixerCore core = ran(branch_late(kAlways, kBegin + 6) + set(r04, 1) + set(r05, 1) +
                         branch_late(kIfNegative, kBegin) + set(r06, 1) + set(r07, 1));
    CHECK(core.trouble().empty() && core.value(r04) == 1 && core.value(r05) == 0 && core.value(r06) == 1 &&
          core.value(r07) == 1);
    // To an address of its own making.
    core = ran(set(target, kBegin + 5) + Code{0xe400} + set(r04, 1) + set(r05, 1));
    CHECK(core.value(r04) == 0 && core.value(r05) == 1);
    // What a branch does besides, taken or not: r02 from memory, or from the accumulator.
    core = ran(set24(r08, 77) + branch(kIfZero | 6, kBegin) + move(r04, r02) + set(r16, 0xfff) + set(r12, 0x31) +
               store(0x31, r04) + branch(kIfZero | 3, kBegin) + move(r05, r02));
    CHECK(core.value(r04) == 77 && core.value(r05) == 77 && core.value(r12) == 0x30);
    // And those that are only a condition: r03 from the accumulator, or from memory.
    core = ran(set24(r08, 78) + set(r1e, 0xfff) + set(r1a, 0x40) + store(0x40, r01, true) + Code{0xef08 | 6} +
               move(r04, r03) + Code{0xef88 | 6} + Code{0xef08 | 2} + move(r05, r03));
    CHECK(core.trouble().empty() && core.value(r04) == 78 && core.value(r05) == 1 && core.value(r1a) == 0x41);
}

void mixer_core_repeats() {
    const Code start = set(r16, 0xfff) + set(r1e, 0xfff) + set(r12, 0x10) + set(r1a, 0x10);
    MixerCore core =
        ran(start + repeat(4, kBegin + 11) + move(at(r12, kUp), r01) + move(at(r1a, kUp), r01) + move(r04, r12));
    CHECK(core.trouble().empty() && core.value(r04) == 0x14 && core.x(0x13) == 1 && core.x(0x14) == 0 &&
          core.y(0x13) == 1 && core.y(0x14) == 0);
    core = ran(start + set(times, 3) + repeat(0x100, kBegin + 13) + move(at(r12, kUp), r01) +
               move(at(r1a, kUp), r01));  // as often as the register says
    CHECK(core.trouble().empty() && core.x(0x12) == 1 && core.x(0x13) == 0 && core.y(0x13) == 0);
    // A filter: eight products, the values a step of two apart, over the end of their ring.
    Code filter = start + set(r16, 0x0f) + set(r14, 2) + set(r1c, 1) + set(r12, 0x20) + set(r1a, 0);
    std::int64_t sum = 0;
    for (int n = 0; n < 16; n++)
        filter = filter + set(r04, 1000 + 7 * n) + store(0x20 + n, r04);
    for (int n = 0; n < 8; n++) {
        filter = filter + set24(r02, (n % 2 ? -1 : 1) * 0x100000 * (n + 1) / 2) + move(r04, r02) + store(n, r04, true);
        sum += std::int64_t{1000 + 7 * ((4 + 2 * n) % 16)} * ((n % 2 ? -1 : 1) * 0x100000 * (n + 1) / 2) * 2;
    }
    // The first pair is loaded by the one before the loop, whose own product is of zeros.
    filter =
        filter + set(times, 4) + set24(r02, 0) + set24(r03, 0) + set(r12, 0x24) + set(r1a, 0) + mul(0x10, 0, kBy, kBy);
    const unsigned here = kBegin + static_cast<unsigned>(filter.size());
    core = ran(filter + repeat(0x100, here + 3) + mul(0x11, 0, kBy, kBy) + mul(0x11, 0, kBy, kBy) + mul(0x0c) +
               Code{0} + move(r05, r08) + move(r06, r12));
    CHECK(core.trouble().empty() && core.value(r05) == static_cast<std::int32_t>(sum >> 24) && core.value(r06) == 0x26);
}

// An input is read twice, left and right; and what came in last goes out, each input to an output.
void mixer_core_frames() {
    const auto keeps = [](unsigned from, unsigned to) {
        return move(r04, from) + move(r05, from) + store(to, r04) + store(to + 1, r05) + Code{0xea00, 0};
    };
    const Code first = keeps(input0, 0x10), second = keeps(input1, 0x12);
    const Code gives = load(r02, 0x10) + move(out, r02) + load(r02, 0x11) + move(out, r02) + load(r02, 0x12) +
                       move(out, r02) + load(r02, 0x13) + move(out, r02) + Code{0xea00};
    const unsigned a = kBegin, b = a + static_cast<unsigned>(first.size()),
                   c = b + static_cast<unsigned>(second.size()), d = c + static_cast<unsigned>(gives.size());
    // Its loop counts how often it goes round.
    const Code loop = set(enables, 0x77) + load(r02, 0x20) + alu(kAdd, kUnit, kX) + store(0x20, r08) +
                      branch(kNoCommand, d + 2) + move(r06, command) + move(r07, port) + Code{0xf166, 0x40} +
                      branch(kAlways, d + 2);
    MixerCore core;
    core.load(0, words(branch(kAlways, d) + branch(kAlways, a) + branch(kAlways, b) + branch(kAlways, c) + first +
                       second + gives + loop));
    core.start();
    CHECK(core.trouble().empty() && core.x(0x20) == 1);
    core.give(0, {100, -200});
    core.give(0, {5, 6});
    core.give(1, {-32768, 32767});
    CHECK(core.x(0x10) == 0 && core.waiting(0) == 2);
    core.tick(0);
    core.tick(1);
    CHECK(core.x(0x10) == 100 * 256 && core.x(0x13) == 32767 * 256 &&
          core.waiting(0) == 1);  // 16 bits are the upper ones of a word
    const auto frames = core.frame();
    CHECK((frames[0] == SoundFrame{100, -200}) && (frames[1] == SoundFrame{-32768, 32767}) && core.x(0x20) == 2);
    core.tick(1);  // nothing has come
    CHECK((core.frame()[1] == SoundFrame{}) && core.trouble().empty() && core.x(0x20) == 3);
    core.command({0x123456, 0x654321});
    CHECK(core.trouble().empty() && core.value(r06) == 0x123456 && core.value(r07) == 0x654321 && core.x(0x20) == 5);
}

void mixer_core_unknown() {
    const auto trouble = [](const Code& code) { return ran(code).trouble(); };
    CHECK(trouble(Code{0xe500}).find("0xe500") != std::string::npos &&
          trouble(Code{0xe500}).find("0x8") != std::string::npos);
    CHECK(!trouble(Code{0xe200, 8}).empty() && !trouble(mul(3)).empty() && !trouble(mul(0, 4, kStay)).empty() &&
          !trouble(alu(0x1d, kX, kY)).empty());
    CHECK(!trouble(move(0x50, r01)).empty() && !trouble(move(r04, 0x50)).empty());
    CHECK(!trouble(move(r04, port)).empty());          // there is no command
    CHECK(!trouble(branch(kAlways, kBegin)).empty());  // it never waits for a command
    // One that is in trouble does nothing any more, and gives silence.
    MixerCore core = ran(Code{0xe500} + set(r04, 1));
    CHECK((core.frame()[0] == SoundFrame{}) && core.value(r04) == 0);
    core.reset();
    CHECK(core.trouble().empty());
}

}  // namespace

void register_mixer_core_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["mixer_core_moves"] = mixer_core_moves;
    tests["mixer_core_pointers"] = mixer_core_pointers;
    tests["mixer_core_multiplies"] = mixer_core_multiplies;
    tests["mixer_core_loads_beside"] = mixer_core_loads_beside;
    tests["mixer_core_arithmetic"] = mixer_core_arithmetic;
    tests["mixer_core_branches"] = mixer_core_branches;
    tests["mixer_core_repeats"] = mixer_core_repeats;
    tests["mixer_core_frames"] = mixer_core_frames;
    tests["mixer_core_unknown"] = mixer_core_unknown;
}
