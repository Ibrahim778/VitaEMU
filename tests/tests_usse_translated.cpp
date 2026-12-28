// Shaders as machine code of the PC: whatever a program does, it does the same as when it is interpreted.
#include <algorithm>
#include <memory>
#include <string>
#include <utility>

#include "hw/gpu/lanes.h"
#include "hw/gpu/usse.h"
#include "hw/gpu/usse_translator.h"
#include "random_shaders.h"
#include "test_util.h"

namespace vitaemu {

namespace {
using Operation = UsseInstruction::Operation;
using Bank = UsseOperand::Bank;
constexpr unsigned kUsed = 20;  // registers of each kind, as many as the programs reach

// Two machines with the same numbers in them: one translates a program at once, the other never does.
struct Both {
    std::unique_ptr<UsseMachine> translated = std::make_unique<UsseMachine>(), plain = std::make_unique<UsseMachine>();
    UsseMachine::Uniforms uniforms{};
    unsigned pieces = 0, code = 0, whole = 0;

    void fill(RandomShaders& shaders, bool halves) {
        for (unsigned reg = 0; reg < kUsed; reg++) {
            uniforms[reg] = shaders.number(halves);
            for (unsigned n = 0; n < UsseMachine::kLanes; n++) {
                translated->temporary[reg][n] = plain->temporary[reg][n] = shaders.number(halves);
                translated->primary[reg][n] = plain->primary[reg][n] = shaders.number(halves);
                translated->output[reg][n] = plain->output[reg][n] = shaders.number(halves);
            }
        }
    }
    void run(UsseProgram& program, unsigned lanes, const std::string& what) {
        const unsigned before = std::exchange(UsseRuns::patience_by_default, 0u);
        UsseMachine::prepare(program);
        UsseRuns::patience_by_default = before;
        translated->run(program, uniforms, {}, lanes);
        const UsseTranslation* const made = program.runs->again(program);
        UsseMachine::translated_by_default = false;
        plain->run(program, uniforms, {}, lanes);
        UsseMachine::translated_by_default = true;
        if (made) {
            pieces += static_cast<unsigned>(made->pieces.size());
            whole += made->whole;
            for (const auto& piece : made->pieces)
                code += piece.code[0] != nullptr;
        }
        const auto same = [&](const auto& a, const auto& b, const char* name) {
            for (unsigned reg = 0; reg < kUsed; reg++) {
                for (unsigned n = 0; n < lanes; n++) {
                    if (a[reg][n] != b[reg][n]) {
                        throw TestFailure(what + ": " + name + std::to_string(reg) + " of lane " + std::to_string(n) +
                                          " is " + std::to_string(a[reg][n]) + ", not " + std::to_string(b[reg][n]));
                    }
                }
            }
        };
        same(translated->output, plain->output, "output ");
        same(translated->primary, plain->primary, "primary ");
        if (program.branches)  // else nobody asks for them once it is done
            same(translated->temporary, plain->temporary, "temporary ");
        for (unsigned n = 0; n < lanes; n++) {
            CHECK(translated->killed(n) == plain->killed(n));
            float depths[2] = {};
            CHECK(translated->replaced(n, depths[0]) == plain->replaced(n, depths[1]) &&
                  gpu_test::bits(depths[0]) == gpu_test::bits(depths[1]));
        }
    }
};

void add_some(UsseProgram& program, RandomShaders& shaders, bool halves, unsigned count, int when = -1,
              bool unless = false) {
    for (unsigned k = 0; k < count; k++) {
        UsseInstruction i = shaders.instruction(halves, k && program.instructions.back().with_next, k + 1 < count);
        if (k && program.instructions.back().with_next && !RandomShaders::computes(i))
            program.instructions.back().with_next = false;  // only what computes is one of a pair
        i.when = static_cast<std::int8_t>(when);
        i.unless = unless;
        program.instructions.push_back(i);
    }
}

UsseInstruction copy_of(Bank to, unsigned target, Bank from, unsigned source, unsigned count = 1) {
    UsseInstruction i{};
    i.operation = Operation::Or;
    i.repeat = static_cast<std::uint8_t>(count);
    i.target.bank = to;
    i.target.reg = static_cast<std::uint8_t>(target);
    i.source[0].bank = from;
    i.source[0].reg = static_cast<std::uint8_t>(source);
    i.source[1].bank = Bank::Immediate;
    return i;
}

UsseInstruction test_of(unsigned predicate, unsigned primary) {  // whether a primary register is below 0
    UsseInstruction i{};
    i.operation = Operation::Test;
    i.source[0].bank = Bank::Primary;
    i.source[0].reg = static_cast<std::uint8_t>(primary);
    i.sign = 1;
    i.both = true;
    i.predicate = static_cast<std::uint8_t>(predicate);
    return i;
}

// One instruction after the other, up to as many as need more registers than the PC has.
TEST(gpu_usse_translated) {
    if (!UsseTranslator::possible())
        throw TestSkip("nothing is translated on this PC");
    RandomShaders shaders(21);
    Both both;
    for (unsigned round = 0; round < 3000; round++) {
        const bool halves = shaders.below(2) != 0;
        both.fill(shaders, halves);
        UsseProgram program;
        program.temporaries = kUsed;
        if (shaders.below(8) == 0) {  // registers that change places, more than fit in the PC's
            constexpr Bank kBanks[] = {Bank::Primary, Bank::Output, Bank::Temporary};
            for (unsigned k = 0; k < 60; k++) {
                program.instructions.push_back(copy_of(kBanks[shaders.below(3)], shaders.below(9),
                                                       kBanks[shaders.below(3)], shaders.below(9),
                                                       1 + shaders.below(4)));
            }
        } else {
            add_some(program, shaders, halves, 1 + shaders.below(shaders.below(8) ? 6 : 40));
            if (shaders.below(3) == 0)
                shaders.make_choosy(program);
            RandomShaders::finish(program);
        }
        both.run(program, shaders.below(3) ? 16 * (1 + shaders.below(4)) : 1 + shaders.below(64),
                 "program " + std::to_string(round));
    }
    CHECK(both.code > 2000 && both.whole > 500 && both.pieces > both.code);

    // All registers change places with those half way round, by way of others: more of what is still
    // to be written somewhere is written over than the PC has registers for.
    constexpr Bank kBanks[] = {Bank::Primary, Bank::Output};
    constexpr unsigned kAll = 2 * kUsed;
    UsseProgram program;
    program.temporaries = kUsed + kAll;
    for (unsigned w = 0; w < kAll; w++)
        program.instructions.push_back(copy_of(Bank::Temporary, kUsed + w, kBanks[w / kUsed], w % kUsed));
    for (unsigned w = 0; w < kAll; w++) {
        program.instructions.push_back(
            copy_of(kBanks[w / kUsed], w % kUsed, Bank::Temporary, kUsed + (w + kAll / 2) % kAll));
    }
    both.fill(shaders, false);
    unsigned before = both.code;
    both.run(program, 64, "all change places");
    CHECK(both.code == before + 1);
    // More than can be kept until the end: it goes in several pieces.
    for (unsigned w = 0; w < kAll; w++) {
        for (const unsigned to : {kUsed + w, kUsed + kAll + w}) {
            UsseInstruction turned = copy_of(Bank::Primary, to, kBanks[w / kUsed], w % kUsed);
            turned.operation = Operation::Xor;
            turned.source[1].value = to;
            program.instructions.push_back(turned);
        }
    }
    for (unsigned w = 0; w < kAll; w++)
        program.instructions.push_back(copy_of(kBanks[w / kUsed], w % kUsed, Bank::Primary, kUsed + kAll + w));
    for (const bool branches : {false, true}) {
        if (branches) {  // to what comes next
            UsseInstruction on{};
            on.operation = Operation::Branch;
            on.offset = static_cast<std::uint32_t>(program.instructions.size() + 1);
            program.instructions.push_back(on);
            program.splits = true;
        }
        before = both.code;
        both.run(program, 64, "more than fits");
        CHECK(both.code > before + 1);
    }
}

// Some lanes only, branches there and back, and pixels that are not drawn.
TEST(gpu_usse_translated_apart) {
    if (!UsseTranslator::possible())
        throw TestSkip("nothing is translated on this PC");
    RandomShaders shaders(22);
    Both both;
    for (unsigned round = 0; round < 1500; round++) {
        const bool halves = shaders.below(2) != 0;
        both.fill(shaders, halves);
        if (shaders.below(3) == 0) {  // often all lanes go the same way
            for (unsigned reg = 0; reg < 4; reg++) {
                for (unsigned n = 0; n < UsseMachine::kLanes; n++)
                    both.translated->primary[reg][n] = both.plain->primary[reg][n] = both.plain->primary[reg][0];
            }
        }
        UsseProgram program;
        program.temporaries = kUsed + 1;
        program.splits = true;
        const auto here = [&] { return static_cast<std::uint32_t>(program.instructions.size()); };
        const auto branch = [&](int when, bool unless) {
            UsseInstruction i{};
            i.operation = Operation::Branch;
            i.when = static_cast<std::int8_t>(when);
            i.unless = unless;
            program.instructions.push_back(i);
            return here() - 1;
        };
        for (unsigned part = 0, parts = 1 + shaders.below(4); part < parts; part++) {
            const unsigned p = shaders.below(4);
            const bool unless = shaders.below(2) != 0;
            const auto some = [&](int when = -1) {
                add_some(program, shaders, halves, 1 + shaders.below(4), when, when >= 0 && unless);
            };
            some();
            program.instructions.push_back(test_of(p, shaders.below(4)));
            switch (shaders.below(5)) {
            case 0:  // only for some
                some(static_cast<int>(p));
                break;
            case 1: {  // one way or the other
                const std::uint32_t away = branch(static_cast<int>(p), unless);
                some();
                const std::uint32_t over = branch(-1, false);
                program.instructions[away].offset = here();
                some();
                program.instructions[over].offset = here();
                break;
            }
            case 2: {  // in the middle of what comes after it, or a kill
                const std::uint32_t away = branch(static_cast<int>(p), unless);
                some();
                program.instructions[away].offset = here();
                UsseInstruction kill{};
                kill.operation = Operation::Kill;
                kill.when = static_cast<std::int8_t>(shaders.below(3) ? static_cast<int>(p) : -1);
                kill.unless = unless;
                if (shaders.below(4) == 0)
                    program.instructions.push_back(kill);
                some();
                break;
            }
            case 3: {  // around and around: temporary kUsed counts down from how often, which differs from lane to lane
                UsseInstruction count{};
                count.operation = Operation::Add;
                count.mask = 1;
                count.target.reg = kUsed;
                count.source[0].reg = kUsed;
                count.source[1].bank = Bank::Constant;
                count.source[1].value = 0xBF80'0000;
                UsseInstruction start = count;
                start.operation = Operation::And;
                start.repeat = 1;
                start.source[0].bank = Bank::Primary;
                start.source[1].bank = Bank::Immediate;
                start.source[1].value = 0x40C0'0000;
                program.instructions.push_back(start);
                const std::uint32_t again = here();
                some();
                program.instructions.push_back(count);
                UsseInstruction more = test_of(p, 0);
                more.source[0].bank = Bank::Temporary;
                more.source[0].reg = kUsed;
                more.sign = 2;
                program.instructions.push_back(more);
                program.instructions[branch(static_cast<int>(p), false)].offset = again;
                break;
            }
            default: break;
            }
        }
        RandomShaders::finish(program);
        both.run(program, shaders.below(3) ? 16 * (1 + shaders.below(4)) : 1 + shaders.below(64),
                 "program " + std::to_string(round));
    }
    CHECK(both.code > 5000 && both.pieces > both.code);
}

// With what is the same for all lanes worked out before: the outputs are where the program says.
TEST(gpu_usse_translated_settled) {
    if (!UsseTranslator::possible())
        throw TestSkip("nothing is translated on this PC");
    RandomShaders shaders(23);
    Both both;
    unsigned done = 0;
    unsigned constant = 0;
    unsigned elsewhere = 0;
    for (unsigned round = 0; round < 3000; round++) {
        const bool halves = shaders.below(2) != 0;
        both.fill(shaders, halves);
        UsseProgram program;
        program.temporaries = kUsed;
        add_some(program, shaders, halves, 1 + shaders.below(6));
        if (shaders.below(2))  // the output is then said to be where it is copied from
            program.instructions.push_back(copy_of(Bank::Output, shaders.below(2), Bank::Temporary, shaders.below(8)));
        UsseMachine::prepare(program);
        if (!program.direct)
            continue;
        const unsigned before = std::exchange(UsseRuns::patience_by_default, 0u);
        UsseProgram settled = program;
        both.translated->settle(settled, both.uniforms);
        UsseRuns::patience_by_default = before;
        CHECK(settled.runs != program.runs);
        const UsseMachine::Uniforms uniforms = both.uniforms;
        both.fill(shaders, halves);  // the registers it did some of it in are what they were
        both.uniforms = uniforms;
        const unsigned lanes = 16 * (1 + shaders.below(4));
        both.translated->run(settled, both.uniforms, {}, lanes);
        UsseMachine::translated_by_default = false;
        both.plain->run(program, both.uniforms, {}, lanes);
        UsseMachine::translated_by_default = true;
        for (unsigned o = 0; o < 2; o++) {
            for (unsigned n = 0; n < lanes; n++) {
                CHECK((settled.results[o].same ? settled.results[o].value : both.translated->result(settled, o)[n]) ==
                      both.plain->output[o][n]);
            }
        }
        done += settled.runs->again(settled) != nullptr;
        constant += settled.steps.empty();
        elsewhere += both.translated->result(settled, 0) != both.translated->output[0].data();
    }
    CHECK(done > 1000 && constant > 20 && elsewhere > 100);
}

// A program is translated once it has run often enough, and only then.
TEST(gpu_usse_translated_when) {
    if (!UsseTranslator::possible())
        throw TestSkip("nothing is translated on this PC");
    RandomShaders shaders(24);
    Both both;
    both.fill(shaders, false);
    UsseProgram program;
    program.temporaries = kUsed;
    UsseInstruction i{};
    i.operation = Operation::Mul;
    i.target.bank = Bank::Output;
    i.source[0].bank = i.source[1].bank = Bank::Primary;
    program.instructions = {i};
    UsseMachine::prepare(program);
    const std::uint64_t before = UsseTranslator::made().programs;
    for (unsigned n = 0; n < UsseRuns::patience_by_default; n++)
        both.translated->run(program, both.uniforms, {}, 16);
    CHECK(UsseTranslator::made().programs == before);
    for (unsigned n = 0; n < 3; n++)
        both.translated->run(program, both.uniforms, {}, 16);
    CHECK(UsseTranslator::made().programs == before + 1 && UsseTranslator::made().bytes > 0);
    // Nothing in it that could be: it stays as it is.
    program.instructions[0].operation = Operation::SlopeX;
    UsseMachine::prepare(program);
    for (unsigned n = 0; n < 2 * UsseRuns::patience_by_default; n++)
        both.translated->run(program, both.uniforms, {}, 16);
    CHECK(UsseTranslator::made().programs == before + 1);
}
}  // namespace

}  // namespace vitaemu
