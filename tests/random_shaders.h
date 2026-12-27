// Instructions of shaders, and numbers for them, picked at random: those that there is a quick way for.
#pragma once

#include <cmath>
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
        using Operation = UsseInstruction::Operation;
        using Bank = UsseOperand::Bank;
        constexpr Operation kFloats[] = {Operation::Mad,      Operation::Mul,        Operation::Add,
                                         Operation::Fraction, Operation::Min,        Operation::Max,
                                         Operation::Dot,      Operation::Reciprocal, Operation::ReciprocalRoot,
                                         Operation::Log2,     Operation::Exp2,       Operation::Move};
        constexpr Operation kWords[] = {Operation::And,
                                        Operation::Or,
                                        Operation::Xor,
                                        Operation::ShiftLeft,
                                        Operation::RotateLeft,
                                        Operation::ShiftRight,
                                        Operation::ShiftRightSigned};
        constexpr UsseFormat kFormats[] = {UsseFormat::F16, UsseFormat::F32, UsseFormat::U8, UsseFormat::F16,
                                           UsseFormat::F32, UsseFormat::U8,  UsseFormat::S8, UsseFormat::U16,
                                           UsseFormat::S16, UsseFormat::C10};
        UsseInstruction i{};
        const unsigned kind = below(16);
        const bool packs = kind < 3;
        const bool blends = kind == 3;
        const bool words = kind == 4 || kind == 5;
        const bool floats = kind > 5;
        const auto operation = [&] {
            if (packs)
                return Operation::Pack;
            if (blends)
                return Operation::Blend;
            return words ? kWords[below(7)] : kFloats[below(12)];
        };
        i.operation = operation();
        i.from = kFormats[below(packs ? 10 : 2)];
        i.to = kFormats[below(packs ? 10 : 2)];
        if (packs && below(2))
            i.from = kFormats[below(2)];
        i.normalize = below(2) != 0;
        i.mask = static_cast<std::uint8_t>(1 + below(15));
        i.single = floats && i.operation >= Operation::Reciprocal;
        i.repeat = static_cast<std::uint8_t>(words ? 1 + below(4) : 1);
        i.channels = static_cast<std::uint8_t>(1 + below(4));
        i.with_next = floats && more && below(3) == 0 && !after_first;
        for (UsseOperand& o : i.source) {
            constexpr Bank kBanks[] = {Bank::Temporary, Bank::Primary,  Bank::Output,   Bank::Secondary,
                                       Bank::Internal,  Bank::Constant, Bank::Immediate};
            o.bank = kBanks[below(7)];
            o.reg = static_cast<std::uint8_t>(o.bank == Bank::Internal ? below(3) : below(8));
            o.value = number(halves);
            o.negate = below(4) == 0;
            o.absolute = below(4) == 0;
            for (std::uint8_t& s : o.swizzle)
                s = static_cast<std::uint8_t>(below(packs || below(2) ? 4 : 8));
            if (below(3) == 0)
                o.swizzle = {0, 1, 2, 3};
        }
        if (packs)  // it has one order, for both of its sources
            i.source[1].swizzle = i.source[0].swizzle;
        constexpr Bank kTargets[] = {Bank::Temporary, Bank::Output, Bank::Primary, Bank::Internal};
        i.target.bank =
            kTargets[below(blends || (packs && i.to != UsseFormat::F16 && i.to != UsseFormat::F32) ? 3 : 4)];
        i.target.reg = static_cast<std::uint8_t>(i.target.bank == Bank::Internal ? below(3) : below(8));
        using Of = UsseInstruction::Factor::Of;
        for (auto* const side : {&i.colour, &i.alpha}) {
            for (auto& f : *side) {
                f.of = static_cast<Of>(below(5));
                f.inverted = below(2) != 0;
            }
        }
        i.colour_meets = static_cast<std::uint8_t>(below(4));
        i.alpha_meets = static_cast<std::uint8_t>(below(4));
        return i;
    }

private:
    std::mt19937 random_;
};

}  // namespace vitaemu
