// Instructions of shaders, and numbers for them, picked at random: those that there is a quick way for.
#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <random>

#include "gpu_world.h"
#include "hw/gpu/usse.h"

namespace vitaemu {

class RandomShaders {
public:
    explicit RandomShaders(unsigned seed) : random_(seed) {}
    unsigned below(unsigned n) { return static_cast<unsigned>(random_() % n); }

    std::uint32_t number(bool half) {
        constexpr float kOdd[] = {0.0f,   -0.0f,    0.5f,      -0.5f, 1.0f,   65504.0f, -3.0f,    1e20f,
                                  -1e20f, INFINITY, -INFINITY, NAN,   254.5f, -130.5f,  0.00196f, 1e-40f};
        if (below(16) == 0)  // any bits at all: other formats, and what is not a number in other ways
            return below(4) ? random_() : 0x7F80'0000 | random_();
        const auto one = [&] {
            return below(8) ? static_cast<float>(random_() % 4000) / 1000.0f - 1.5f : kOdd[below(16)];
        };
        if (!half)
            return gpu_test::bits(one());
        const std::uint32_t low = to_half(one());
        return low | to_half(one()) << 16;
    }

    // after_first: the one before is the first of a pair. more: another one follows.
    UsseInstruction instruction(bool halves, bool after_first, bool more) {
        const unsigned kind = below(24);
        if (kind < 3)
            return pack(halves);
        if (kind == 3)
            return blend(halves);
        if (kind < 6)
            return bits(halves);
        if (kind < 16)
            return floats(halves, more && !after_first);
        switch (kind) {
        case 16: return test(halves);
        case 17: return mask(halves);
        case 18: return choice(halves);
        case 19: return whole(halves);
        case 20:
        case 21: return fours(halves);
        case 22: return copy(halves);
        default: return below(2) ? shifts(halves) : note(halves);
        }
    }

    // Whether it may be the second of a pair
    static bool computes(const UsseInstruction& i) { return i.operation <= Operation::Exp2 && is_float(i.from); }
    // Some of the instructions only for some of the lanes, both of a pair for the same ones
    void make_choosy(UsseProgram& program) {
        for (std::size_t n = 0; n < program.instructions.size(); n++) {
            UsseInstruction& i = program.instructions[n];
            if (n && program.instructions[n - 1].with_next) {
                i.when = program.instructions[n - 1].when;
                i.unless = program.instructions[n - 1].unless;
            } else if (below(3) == 0) {
                i.when = static_cast<std::int8_t>(below(4));
                i.unless = half_the_time();
            }
        }
    }
    // Lets output register 11 show what the predicates are at the end, and finds out whether it splits.
    static void finish(UsseProgram& program) {
        const auto sets = [](const UsseInstruction& i) { return i.operation == Operation::Test; };
        const auto splits = [](const UsseInstruction& i) { return i.when >= 0 || i.operation == Operation::Kill; };
        for (int p = 0; p < 4 && std::ranges::any_of(program.instructions, sets); p++) {
            UsseInstruction show{};
            show.operation = Operation::Or;
            show.when = static_cast<std::int8_t>(p);
            show.target.bank = show.source[0].bank = Bank::Output;
            show.target.reg = show.source[0].reg = 11;
            show.source[1].bank = Bank::Immediate;
            show.source[1].value = 1u << p;
            program.instructions.push_back(show);
        }
        program.splits |= std::ranges::any_of(program.instructions, splits);
    }

private:
    using Operation = UsseInstruction::Operation;
    using Bank = UsseOperand::Bank;

    template <class T, std::size_t kSize>
    T one_of(const T (&from)[kSize]) {
        return from[below(kSize)];
    }
    bool half_the_time() { return below(2) != 0; }
    // parts: how many there are for a channel to be. The last four of eight are numbers.
    UsseOperand operand(bool halves, unsigned parts) {
        constexpr Bank kBanks[] = {Bank::Temporary, Bank::Primary,  Bank::Output,   Bank::Secondary,
                                   Bank::Internal,  Bank::Constant, Bank::Immediate};
        UsseOperand o{};
        o.bank = one_of(kBanks);
        o.reg = static_cast<std::uint8_t>(o.bank == Bank::Internal ? below(3) : below(8));
        o.value = number(halves);
        for (std::uint8_t& s : o.swizzle)
            s = static_cast<std::uint8_t>(below(half_the_time() ? 4 : parts));
        if (below(3) == 0)
            o.swizzle = {0, 1, 2, 3};
        return o;
    }
    void change_signs(UsseOperand& o) {
        o.negate = below(4) == 0;
        o.absolute = below(4) == 0;
    }
    UsseOperand target(bool internal = true) {
        constexpr Bank kTargets[] = {Bank::Temporary, Bank::Output, Bank::Primary, Bank::Internal};
        UsseOperand o{};
        o.bank = kTargets[below(internal ? 4 : 3)];
        o.reg = static_cast<std::uint8_t>(o.bank == Bank::Internal ? below(3) : below(8));
        return o;
    }
    UsseInstruction any_of(Operation operation, bool halves, unsigned parts = 4) {
        UsseInstruction i{};
        i.operation = operation;
        i.mask = static_cast<std::uint8_t>(1 + below(15));
        i.target = target();
        for (UsseOperand& o : i.source)
            o = operand(halves, parts);
        return i;
    }
    UsseFormat float_format() { return half_the_time() ? UsseFormat::F16 : UsseFormat::F32; }

    UsseInstruction floats(bool halves, bool may_be_first) {
        constexpr Operation kFloats[] = {Operation::Mad,      Operation::Mul,        Operation::Add,
                                         Operation::Fraction, Operation::Min,        Operation::Max,
                                         Operation::Dot,      Operation::Reciprocal, Operation::ReciprocalRoot,
                                         Operation::Log2,     Operation::Exp2,       Operation::Move};
        UsseInstruction i = any_of(one_of(kFloats), halves, 8);
        i.from = float_format();
        i.to = float_format();
        i.single = i.operation >= Operation::Reciprocal;
        i.channels = static_cast<std::uint8_t>(1 + below(4));
        i.with_next = may_be_first && below(3) == 0;
        for (UsseOperand& o : i.source)
            change_signs(o);
        return i;
    }
    UsseInstruction pack(bool halves) {
        constexpr UsseFormat kFormats[] = {UsseFormat::F16, UsseFormat::F32, UsseFormat::U8,  UsseFormat::S8,
                                           UsseFormat::U16, UsseFormat::S16, UsseFormat::C10, UsseFormat::U8};
        UsseInstruction i = any_of(Operation::Pack, halves);
        i.from = half_the_time() ? float_format() : one_of(kFormats);
        i.to = one_of(kFormats);
        i.normalize = half_the_time();
        for (UsseOperand& o : i.source)
            change_signs(o);
        i.source[1].swizzle = i.source[0].swizzle;  // it has one order, for both of its sources
        if (!is_float(i.to))
            i.target = target(i.to != UsseFormat::C10 && below(4) == 0);
        return i;
    }
    UsseInstruction bits(bool halves) {
        constexpr Operation kWords[] = {Operation::And,
                                        Operation::Or,
                                        Operation::Xor,
                                        Operation::ShiftLeft,
                                        Operation::RotateLeft,
                                        Operation::ShiftRight,
                                        Operation::ShiftRightSigned};
        UsseInstruction i = any_of(one_of(kWords), halves);
        i.repeat = static_cast<std::uint8_t>(1 + below(4));
        i.source[1].negate = below(4) == 0;
        return i;
    }
    // Shifts by numbers that are not too large to leave something, of both halves by themselves
    UsseInstruction shifts(bool halves) {
        constexpr Operation kShifts[] = {Operation::ShiftLeft, Operation::RotateLeft, Operation::ShiftRight,
                                         Operation::ShiftRightSigned};
        UsseInstruction i = any_of(one_of(kShifts), halves);
        i.from = i.to = UsseFormat::U16;
        i.repeat = static_cast<std::uint8_t>(1 + below(2));
        i.source[1].bank = Bank::Immediate;
        i.source[1].value = below(20) | below(20) << 16;
        i.source[1].negate = below(8) == 0;
        return i;
    }
    UsseInstruction::Factor factor(unsigned kinds) {
        return {static_cast<UsseInstruction::Factor::Of>(below(kinds)), half_the_time()};
    }
    // The usual blend, of bytes and two sources
    UsseInstruction blend(bool halves) {
        UsseInstruction i = any_of(Operation::Blend, halves);
        i.target = target(false);
        i.colour = {factor(5), factor(5)};
        i.alpha = {factor(5), factor(5)};
        i.colour_meets = static_cast<std::uint8_t>(below(4));
        i.alpha_meets = static_cast<std::uint8_t>(below(4));
        return i;
    }
    // A blend with all there is for one, or a * b + c, of bytes or of 10-bit fixed point
    UsseInstruction fours(bool halves) {
        UsseInstruction i = any_of(half_the_time() ? Operation::Blend : Operation::MadFour, halves);
        i.from = i.to = UsseFormat::U8;
        const bool blends = i.operation == Operation::Blend;
        const bool ten = below(3) == 0;
        i.target = target(!ten);
        i.target.ten = ten;
        for (UsseOperand& o : i.source) {
            o.ten = blends ? below(3) == 0 : ten;
            o.less_colour = below(4) == 0;
            o.less_alpha = below(4) == 0;
        }
        i.colour = {factor(8), factor(8)};
        i.alpha = {factor(8), factor(8)};
        i.colour_meets = static_cast<std::uint8_t>(below(4));
        i.alpha_meets = static_cast<std::uint8_t>(below(5));
        i.source[2].negate = !blends && below(3) == 0;
        i.adds_colour = static_cast<std::uint8_t>(below(4));
        i.adds_first_alpha = below(4) == 0;
        i.held = half_the_time();
        return i;
    }

    // When a test holds
    void tested(UsseInstruction& i) {
        i.zero = static_cast<std::uint8_t>(below(3));
        i.sign = static_cast<std::uint8_t>(below(3));
        i.both = half_the_time();
    }
    // What is tested: often two numbers that are the same
    void compared(UsseInstruction& i, bool halves) {
        using Alu = UsseInstruction::Alu;
        constexpr UsseFormat kFormats[] = {UsseFormat::F16, UsseFormat::F32, UsseFormat::S16, UsseFormat::U16,
                                           UsseFormat::S32, UsseFormat::U32, UsseFormat::U8};
        constexpr Alu kOfFloats[] = {Alu::First, Alu::Sum, Alu::Difference, Alu::Product};
        i.from = one_of(kFormats);
        i.alu = is_float(i.from) ? one_of(kOfFloats) : static_cast<Alu>(below(11));
        if (i.from == UsseFormat::U8)
            i.alu = Alu::Difference;
        for (UsseOperand& o : i.source) {
            o = operand(halves, is_float(i.from) ? 8 : 4);
            if (is_float(i.from))
                change_signs(o);
        }
        if (below(4) == 0)
            i.source[1] = i.source[0];
        if (width_of(i.from) == 32 && !is_float(i.from))
            i.source[0].swizzle = i.source[1].swizzle = {0, 0, 0, 0};
        if (i.alu >= Alu::ShiftLeft && half_the_time()) {
            i.source[1].bank = Bank::Immediate;
            i.source[1].value = below(34);
        }
        tested(i);
    }
    UsseInstruction test(bool halves) {
        UsseInstruction i = any_of(Operation::Test, halves);
        compared(i, halves);
        i.predicate = static_cast<std::uint8_t>(below(4));
        return i;
    }
    UsseInstruction mask(bool halves) {
        UsseInstruction i = any_of(Operation::CompareMask, halves);
        compared(i, halves);
        i.channels = is_float(i.from) || i.from == UsseFormat::U8 ? 4 : 1;
        i.marks = static_cast<UsseInstruction::Marks>(below(3));
        return i;
    }
    // Floats or whole numbers, chosen by a test
    UsseInstruction choice(bool halves) {
        constexpr UsseFormat kWhole[] = {UsseFormat::U8, UsseFormat::S16, UsseFormat::S32};
        const bool of_floats = half_the_time();
        UsseInstruction i = any_of(of_floats ? Operation::Choose : Operation::Select, halves, of_floats ? 8 : 4);
        i.from = i.to = of_floats ? float_format() : one_of(kWhole);
        i.by_byte = half_the_time();
        tested(i);
        for (unsigned n = i.by_byte ? 1 : 0; of_floats && n < 3; n++)
            change_signs(i.source[n]);
        for (std::uint8_t& s : i.source[0].swizzle)
            s &= i.by_byte ? 3 : 7;
        if (i.from == UsseFormat::S16)
            i.mask = static_cast<std::uint8_t>(1 + below(3));
        if (i.from == UsseFormat::S32)
            i.mask = 15;
        return i;
    }
    UsseInstruction whole(bool halves) {
        constexpr Operation kProducts[] = {Operation::Mad32, Operation::Mad16, Operation::MadShort};
        constexpr std::uint32_t kParts[] = {0xFFFF, 0xFF, 0xFF00};
        UsseInstruction i = any_of(one_of(kProducts), halves);
        i.high = half_the_time();
        i.second_high = half_the_time();
        i.is_signed = half_the_time();
        i.source[1].negate = i.operation == Operation::Mad32 && half_the_time();
        i.source[2].negate = i.operation != Operation::Mad16 && half_the_time();
        i.offset = one_of(kParts) | one_of(kParts) << 16;
        return i;
    }
    // Moves of whole numbers
    UsseInstruction copy(bool halves) {
        constexpr UsseFormat kWhole[] = {UsseFormat::U8, UsseFormat::S16, UsseFormat::S32, UsseFormat::C10};
        UsseInstruction i = any_of(Operation::Move, halves);
        i.from = i.to = one_of(kWhole);
        if (i.from != UsseFormat::C10 && half_the_time())
            i.source[0].swizzle = {0, 1, 2, 3};
        i.target = target(i.from != UsseFormat::C10);
        if (i.from == UsseFormat::S16)
            i.mask = static_cast<std::uint8_t>(half_the_time() ? 3 : 1 + below(3));
        if (i.from == UsseFormat::S32)
            i.mask = 15;
        return i;
    }
    // That a pixel is not drawn, or which depth it has
    UsseInstruction note(bool halves) {
        UsseInstruction i = any_of(below(4) ? Operation::Depth : Operation::Kill, halves);
        i.target = {};
        return i;
    }

    std::mt19937 random_;
};

}  // namespace vitaemu
