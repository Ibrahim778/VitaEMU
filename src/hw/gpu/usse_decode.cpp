// The instructions of the shader processor, taken apart.
#include <algorithm>
#include <cstdio>

#include "hw/gpu/usse.h"

namespace vitaemu {

namespace {
using Operation = UsseInstruction::Operation;
using Bank = UsseOperand::Bank;
using Swizzle = std::array<std::uint8_t, 4>;

constexpr std::uint8_t X = 0, Y = 1, Z = 2, W = 3, One = 5;
constexpr Swizzle kFour[16] = {{X, X, X, X}, {Y, Y, Y, Y}, {Z, Z, Z, Z}, {W, W, W, W}, {X, Y, Z, W}, {Y, Z, W, W}, {X, Y, Z, Z}, {X, X, Y, Z},
                               {X, Y, X, Y}, {X, Y, W, Z}, {Z, X, Y, W}, {Z, W, Z, W}, {Y, Z, X, Z}, {X, X, Y, Y}, {X, Z, W, W}, {X, Y, Z, One}};
constexpr Swizzle kThree[16] = {{X, X, X, W}, {Y, Y, Y, W}, {Z, Z, Z, W}, {W, W, W, W}, {X, Y, Z, W}, {Y, Z, W, W}, {X, X, Y, W}, {X, Y, X, W},
                                {Y, Y, X, W}, {Y, Y, Z, W}, {Z, X, Y, W}, {X, Z, Y, W}, {Y, Z, X, W}, {Z, Y, X, W}, {Z, Z, Y, W}, {X, Y, One, W}};
// Of the first multiply-and-add, whose operands choose among eight orders each.
constexpr Swizzle kMad32[3][8] = {{{X, X}, {Y, Y}, {Z, Z}, {W, W}, {X, Y}, {Y, Z}, {X, Y}, {Z, W}},
                                  {{X, X}, {Y, Y}, {Z, Z}, {W, W}, {X, Y}, {X, Y}, {Y, Y}, {W, Y}},
                                  {{X, X}, {Y, Y}, {Z, Z}, {W, W}, {X, Y}, {X, Z}, {X, X}, {X, Y}}};
constexpr Swizzle kMad16[3][8] = {{{X, X, X, X}, {Y, Y, Y, Y}, {Z, Z, Z, Z}, {W, W, W, W}, {X, Y, Z, W}, {Y, Z, X, W}, {X, Y, W, W}, {Z, W, X, Y}},
                                  {{X, X, X, X}, {Y, Y, Y, Y}, {Z, Z, Z, Z}, {W, W, W, W}, {X, Y, Z, W}, {X, Y, Y, Z}, {Y, Y, W, W}, {W, Y, Z, W}},
                                  {{X, X, X, X}, {Y, Y, Y, Y}, {Z, Z, Z, Z}, {W, W, W, W}, {X, Y, Z, W}, {X, Z, W, W}, {X, X, Y, Z}, {X, Y, Z, Z}}};

struct Decoder {
    std::uint32_t high, low, at;
    bool secondary;

    [[noreturn]] void unknown(const char* what = "") const {
        char text[120];
        std::snprintf(text, sizeof text, "shader instruction 0x%08x'%08x at 0x%08x%s%s", static_cast<unsigned>(high), static_cast<unsigned>(low),
                      static_cast<unsigned>(at), *what ? ": " : "", what);
        throw GpuUnknown(text);
    }
    std::uint32_t h(unsigned top, unsigned bottom) const { return high >> bottom & ((2u << (top - bottom)) - 1); }
    std::uint32_t l(unsigned top, unsigned bottom) const { return low >> bottom & ((2u << (top - bottom)) - 1); }
    bool h(unsigned n) const { return high >> n & 1; }
    bool l(unsigned n) const { return low >> n & 1; }
    void only(std::uint32_t known) const {  // the bits of the high word that are understood or do not matter
        if (high & ~known)
            unknown("an option of it");
    }

    // A register; doubled numbers count pairs. The last four temporaries are the internal ones.
    UsseOperand reg(Bank bank, std::uint32_t n, bool doubled) const {
        UsseOperand o;
        if (secondary && (bank == Bank::Primary || bank == Bank::Secondary))
            bank = bank == Bank::Primary ? Bank::Secondary : Bank::Primary;
        const std::uint32_t first = doubled ? 60 : 124;
        if (bank == Bank::Temporary && n >= first) {
            o.bank = Bank::Internal;
            o.reg = static_cast<std::uint8_t>(n - first);
            return o;
        }
        o.bank = bank;
        o.reg = static_cast<std::uint8_t>(doubled && bank != Bank::Constant ? n * 2 : n);
        return o;
    }
    UsseOperand source(bool extended, std::uint32_t bank, std::uint32_t n, bool doubled) const {
        static constexpr Bank kBanks[4] = {Bank::Temporary, Bank::Output, Bank::Primary, Bank::Secondary};
        if (!extended)
            return reg(kBanks[bank], n, doubled);
        if (bank == 1)
            return reg(Bank::Constant, n, doubled);
        if (bank == 2) {
            UsseOperand o;
            o.bank = Bank::Immediate;
            o.value = n;
            return o;
        }
        unknown("an indexed register");
    }
    UsseOperand target(bool extended, std::uint32_t bank, std::uint32_t n, bool doubled) const {
        static constexpr Bank kBanks[3] = {Bank::Temporary, Bank::Output, Bank::Primary};
        if (extended && bank == 0)
            return reg(Bank::Secondary, n, doubled);
        if (extended || bank == 3)
            unknown("its target");
        return reg(kBanks[bank], n, doubled);
    }
    static UsseOperand ordered(UsseOperand o, const Swizzle& swizzle, bool negate = false, bool absolute = false) {
        o.swizzle = swizzle;
        o.negate = negate;
        o.absolute = absolute;
        return o;
    }

    void mad(UsseInstruction& i) const {
        const bool halves = h(26);
        i.operation = Operation::Mad;
        i.from = i.to = halves ? UsseFormat::F16 : UsseFormat::F32;
        only(0x04AF'FBFF);
        if (h(25, 24) || h(halves ? 8 : 9))
            unknown();
        i.mask = static_cast<std::uint8_t>(halves ? (h(7) ? 3 : 0) | (h(9) ? 12 : 0) : h(8, 7));
        i.target = target(h(19), h(1, 0), l(27, 22), true);
        const auto& orders = halves ? kMad16 : kMad32;
        i.source[0] = ordered(reg(h(2) ? Bank::Primary : Bank::Temporary, l(17, 12), true), orders[0][h(21) * 4u + l(19, 18)], false, h(18));
        i.source[1] = ordered(source(h(17), l(31, 30), l(11, 6), true), orders[1][h(12) * 4u + l(21, 20)], h(5), h(6));
        i.source[2] = ordered(source(h(16), l(29, 28), l(5, 0), true), orders[2][h(15) * 4u + h(14, 13)], h(3), h(4));
    }

    void arithmetic(UsseInstruction& i, bool halves) const {
        static constexpr Operation kOperations[8] = {Operation::Mul,    Operation::Add, Operation::Fraction, Operation::SlopeX,
                                                     Operation::SlopeY, Operation::Min, Operation::Max,      Operation::Dot};
        i.operation = kOperations[l(14, 12)];
        i.from = i.to = halves ? UsseFormat::F16 : UsseFormat::F32;
        only(0x18FF'FFFF);
        if (i.operation == Operation::Fraction)
            unknown();
        i.mask = static_cast<std::uint8_t>(h(10, 7));
        i.target = target(h(19), h(1, 0), l(27, 22), true);
        const Swizzle first = {static_cast<std::uint8_t>(l(17, 15)), static_cast<std::uint8_t>(l(20, 18)), static_cast<std::uint8_t>(h(3, 2) << 1 | l(21, 21)),
                               static_cast<std::uint8_t>(h(22, 21) << 1 | h(18, 18))};
        i.source[0] = ordered(source(h(17), l(31, 30), l(11, 6), true), first, h(5), h(6));
        i.source[1] = ordered(source(h(16), l(29, 28), l(5, 0), true), kFour[h(15, 12)], false, h(4));
    }

    void internal_mad(UsseInstruction& i) const {
        i.from = i.to = UsseFormat::F32;
        i.mask = static_cast<std::uint8_t>(h(10, 7));
        i.target = target(h(19), h(1, 0), l(27, 22), true);
        const auto& orders = h(20) ? kFour : kThree;
        if (h(21)) {
            i.operation = Operation::Mad;
            only(0x18BF'CFFB);
            if (l(10))
                unknown();
            i.source[0] = ordered(source(h(17), l(31, 30), l(5, 0), true), orders[l(9, 6)], h(6), h(5));
            i.source[1] = ordered(reg(Bank::Temporary, 60 + l(29, 28), true), orders[l(21, 18)], l(11), h(14));
            i.source[2] = ordered(reg(Bank::Temporary, 60 + l(13, 12), true), orders[l(17, 14)], h(4), h(3));
            return;
        }
        i.operation = Operation::Dot;
        only(0x189E'4FE3);
        i.channels = h(20) ? 4 : 3;
        const Swizzle first = {static_cast<std::uint8_t>(l(8, 6)), static_cast<std::uint8_t>(l(11, 9)), static_cast<std::uint8_t>(l(14, 12)),
                               static_cast<std::uint8_t>(l(17, 15))};
        i.source[0] = ordered(source(h(17), l(31, 30), l(5, 0), true), first, h(6), h(5));
        i.source[1] = ordered(reg(Bank::Temporary, 60 + l(29, 28), true), orders[l(21, 18)], false, h(14));
    }

    void move(UsseInstruction& i) const {
        i.operation = Operation::Move;
        only(0x389F'CF7F);
        if (h(15, 14) || (h(10, 8) != 4 && h(10, 8) != 5))
            unknown();
        const bool halves = h(10, 8) == 4;
        i.from = i.to = halves ? UsseFormat::F16 : UsseFormat::F32;
        const std::uint32_t mask = l(27, 24);
        if (halves && (mask & 10))
            unknown();
        i.mask = static_cast<std::uint8_t>(halves ? (mask & 1 ? 3 : 0) | (mask & 4 ? 12 : 0) : mask);
        i.target = target(h(19), h(1, 0), l(23, 18), true);
        i.source[0] = ordered(source(h(17), l(31, 30), l(11, 6), true), kFour[h(6, 3)]);
    }

    void pack(UsseInstruction& i) const {
        i.operation = Operation::Pack;
        only(0x40FF'0FFF);
        i.from = static_cast<UsseFormat>(h(11, 9));
        i.to = static_cast<UsseFormat>(h(8, 6));
        for (const UsseFormat f : {i.from, i.to})
            if (f == UsseFormat::O8 || f == UsseFormat::C10)
                unknown();
        i.normalize = l(18);
        i.mask = static_cast<std::uint8_t>(h(5, 2));
        i.target = target(h(19), h(1, 0), l(27, 21), false);
        const bool wide = i.from == UsseFormat::F32;
        const Swizzle parts = {static_cast<std::uint8_t>(wide ? l(7, 7) << 1 | l(0, 0) : l(1, 0)), static_cast<std::uint8_t>(l(17, 16)),
                               static_cast<std::uint8_t>(l(15, 14)), static_cast<std::uint8_t>(l(20, 19))};
        // Four 32-bit floats come out of two pairs of registers.
        i.source[0] = ordered(wide ? source(h(17), l(31, 30), l(13, 8), true) : source(h(17), l(31, 30), l(13, 7), false), parts);
        i.source[1] = wide ? ordered(source(h(16), l(29, 28), l(6, 1), true), parts) : i.source[0];
    }

    void bits(UsseInstruction& i) const {
        const unsigned group = high >> 27;
        i.operation = group == 0x0A   ? (h(3) ? Operation::Or : Operation::And)
                      : group == 0x0B ? Operation::Xor
                      : group == 0x0C ? (h(3) ? Operation::RotateLeft : Operation::ShiftLeft)
                                      : (h(3) ? Operation::ShiftRightSigned : Operation::ShiftRight);
        only(0x78FF'FFFB);
        if ((h(15, 12) && !h(21)) || (group == 0x0B && h(3)))
            unknown();
        i.repeat = static_cast<std::uint8_t>(h(15, 12) + 1);
        i.target = target(h(19), h(1, 0), l(27, 21), false);
        i.source[0] = source(h(17), l(31, 30), l(13, 7), false);
        i.source[1] = source(h(16), l(29, 28), l(6, 0), false);
        if (i.source[1].bank == Bank::Immediate) {
            std::uint32_t v = l(6, 0) | l(20, 14) << 7 | h(5, 4) << 14;
            const unsigned by = h(10, 6);
            v = by ? v << by | v >> (32 - by) : v;
            i.source[1].value = h(11) ? ~v : v;
        } else if (h(11, 4) || l(20, 14)) {
            unknown();
        }
    }

    void blend(UsseInstruction& i) const {
        using Of = UsseInstruction::Factor::Of;
        static constexpr Of kSeparate[8] = {Of::Zero, Of::FirstColour, Of::SecondColour, Of::FirstAlpha, Of::SecondAlpha, Of::Saturated, Of::Saturated, Of::Saturated};
        static constexpr Of kShared[8] = {Of::Zero, Of::Saturated, Of::FirstColour, Of::SecondColour, Of::Saturated, Of::Saturated, Of::FirstAlpha, Of::SecondAlpha};
        static constexpr Of kAlpha[4] = {Of::Zero, Of::FirstAlpha, Of::SecondAlpha, Of::Saturated};
        i.operation = Operation::Blend;
        i.from = i.to = UsseFormat::U8;
        i.target = target(h(19), h(1, 0), l(27, 21), false);
        i.source[0] = source(h(17), l(31, 30), l(13, 7), false);
        i.source[1] = source(h(16), l(29, 28), l(6, 0), false);
        if (high >> 27 == 0x10) {
            only(0x81FF'FFFF);
            if (l(20) || l(15, 14))
                unknown();
            i.repeat = static_cast<std::uint8_t>(h(14, 12) + 1);
            i.colour = {{{kSeparate[h(8, 6)], h(24)}, {kSeparate[h(5, 3)], h(15)}}};
            i.alpha = {{{kAlpha[h(21, 20)], h(11)}, {kAlpha[h(10, 9)], h(2)}}};
            i.colour_meets = static_cast<std::uint8_t>(l(19, 18));
            i.alpha_meets = static_cast<std::uint8_t>(l(17, 16));
        } else {
            only(0x91BF'FFFB);
            i.mask = static_cast<std::uint8_t>(h(14, 12) | h(11) << 3);
            i.colour = {{{kShared[h(8, 6)], h(24)}, {kShared[h(5, 3)], h(15)}}};
            for (unsigned n = 0; n < 2; n++) {
                Of of = i.colour[n].of;
                of = of == Of::FirstColour ? Of::FirstAlpha : of == Of::SecondColour ? Of::SecondAlpha : of;
                i.alpha[n] = {of, i.colour[n].inverted};
            }
            i.colour_meets = static_cast<std::uint8_t>(h(21, 20));
            i.alpha_meets = static_cast<std::uint8_t>(h(10, 9));
        }
        for (const auto& factors : {i.colour, i.alpha})
            for (const UsseInstruction::Factor& f : factors)
                if (f.of == Of::Saturated)
                    unknown("a saturated factor");
    }

    void texture(UsseInstruction& i) const {
        i.operation = Operation::Texture;
        only(0xE0D7'CC87);
        if (h(11, 10) != 1 || h(15, 14) == 1 || l(6, 0))
            unknown();
        i.to = h(15, 14) == 0 ? UsseFormat::U8 : h(15, 14) == 2 ? UsseFormat::F16 : UsseFormat::F32;
        i.target = reg(h(7) ? Bank::Primary : Bank::Temporary, l(27, 21), false);
        i.source[0] = source(h(18), h(2) ? 2 : 0, l(20, 14), true);
        i.source[1] = source(h(17), l(31, 30), l(13, 7), true);
        if (i.source[1].bank != Bank::Secondary)
            unknown("a texture that is not the same for all pixels");
    }
};

// A 32-bit constant has two parts that are known.
void check_constants(const Decoder& d, const UsseInstruction& i) {
    const bool raw = i.operation >= Operation::And && i.operation <= Operation::ShiftRightSigned;
    const unsigned used = i.operation == Operation::Dot ? (1u << i.channels) - 1 : i.mask;
    for (const UsseOperand& s : i.source)
        for (unsigned c = 0; c < 4; c++)
            if (s.bank == Bank::Constant && i.from == UsseFormat::F32 && !raw && (used >> c & 1) && (s.swizzle[c] == 2 || s.swizzle[c] == 3))
                d.unknown("the third or fourth part of a constant");
}
}  // namespace

std::uint32_t usse_address(const CodeBases& bases, std::uint32_t program) { return bases[program & 15] + ((program >> 4) << 3 & 0x7F'FFFF); }

UsseProgram read_usse(GpuView& memory, const CodeBases& bases, std::uint32_t program, bool secondary) {
    UsseProgram out;
    std::uint32_t at = usse_address(bases, program), next_phase = 0;
    constexpr unsigned kLongest = 4096;
    for (unsigned n = 0; n < kLongest; n++, at += 8) {
        const auto words = memory.words<2>(at);
        const Decoder d{words[1], words[0], at, secondary};
        bool end = false;
        UsseInstruction i{};
        // What says how a program runs beside others, and what waits for a texture: here
        // every program has the processor for itself and nothing takes any time.
        switch (d.high) {
        case 0xFA44'0000:
            next_phase = bases[program & 15] + d.low * 8;
            continue;
        case 0xFA44'0700:
            next_phase = 0;
            continue;
        case 0xF800'0140:
        case 0xF800'0940:
            continue;
        case 0xF804'0140:
            end = true;
            break;
        case 0xFB27'5000:  // the vertex, or the state, is complete
        case 0xFB27'4000:
            if (d.low != 0xA020'0000)
                d.unknown();
            end = true;
            break;
        default:
            if (d.high >> 4 == 0xF92'0000 || (d.high == 0x4883'0282 && d.low == 0xA00C'0000) || (d.high == 0xE983'3084 && d.low == 0xA000'0000))
                continue;  // a wait; a test and a load that keep nothing
            switch (d.high >> 27) {
            case 0x00:
                d.mad(i);
                break;
            case 0x01:
            case 0x02:
                d.arithmetic(i, d.high >> 27 == 2);
                break;
            case 0x03:
                d.internal_mad(i);
                end = d.h(18);
                break;
            case 0x07:
                d.move(i);
                end = d.h(18);
                break;
            case 0x08:
                d.pack(i);
                end = d.h(18);
                break;
            case 0x0A:
            case 0x0B:
            case 0x0C:
            case 0x0D:
                d.bits(i);
                end = d.h(18);
                break;
            case 0x10:
            case 0x12:
                d.blend(i);
                end = d.h(18);
                break;
            case 0x1C:
                d.texture(i);
                out.textures++;
                break;
            default:
                d.unknown();
            }
            check_constants(d, i);
            if (!secondary && i.target.bank == Bank::Secondary)
                d.unknown("it changes what all pixels share");
            for (const UsseOperand* o : {&i.target, &i.source[0], &i.source[1], &i.source[2]})
                if (o->bank == Bank::Temporary)
                    out.temporaries = std::max(out.temporaries, o->reg + 3u + i.repeat);
            out.instructions.push_back(i);
        }
        if (!end)
            continue;
        if (!next_phase)
            return out;
        at = next_phase - 8;
        next_phase = 0;
    }
    throw GpuUnknown("a shader without an end");
}

}  // namespace vitaemu
