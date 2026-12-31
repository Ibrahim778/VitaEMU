// The instructions of the shader processor, taken apart.
#include <algorithm>
#include <format>
#include <unordered_map>
#include <utility>

#include "hw/gpu/usse.h"

namespace vitaemu {

namespace {
using Operation = UsseInstruction::Operation;
using Bank = UsseOperand::Bank;
using Swizzle = std::array<std::uint8_t, 4>;

// Where a channel comes from: one of the four, or a number
enum Channel : std::uint8_t { X = 0, Y = 1, Z = 2, W = 3, Zero = 4, One = 5, Two = 6, Half = 7, None = 255 };
constexpr Swizzle kFour[16] = {{X, X, X, X}, {Y, Y, Y, Y}, {Z, Z, Z, Z}, {W, W, W, W},  {X, Y, Z, W}, {Y, Z, W, W},
                               {X, Y, Z, Z}, {X, X, Y, Z}, {X, Y, X, Y}, {X, Y, W, Z},  {Z, X, Y, W}, {Z, W, Z, W},
                               {Y, Z, X, Z}, {X, X, Y, Y}, {X, Z, W, W}, {X, Y, Z, One}};
constexpr Swizzle kThree[16] = {{X, X, X, W}, {Y, Y, Y, W}, {Z, Z, Z, W}, {W, W, W, W},  {X, Y, Z, W}, {Y, Z, W, W},
                                {X, X, Y, W}, {X, Y, X, W}, {Y, Y, X, W}, {Y, Y, Z, W},  {Z, X, Y, W}, {X, Z, Y, W},
                                {Y, Z, X, W}, {Z, Y, X, W}, {Z, Z, Y, W}, {X, Y, One, W}};
// The second set of orders.
constexpr Swizzle kFourMore[16] = {{Y, Z, X, W}, {Z, W, X, Y}, {X, Z, W, Y}, {Y, Y, W, W}, {W, Y, Z, W}, {W, Z, W, Z},
                                   {X, Y, Z, X}, {Z, Z, W, W}, {X, W, Z, X}, {Y, Y, Y, X}, {Y, Y, Y, Z}, {X, Z, Y, W},
                                   {X, X, X, Y}, {Z, Y, X, W}, {Y, Y, Z, Z}, {Z, Z, Z, Y}};
constexpr Swizzle kThreeMore[16] = {{X, Y, Y, W},
                                    {Y, X, Y, W},
                                    {X, X, Z, W},
                                    {Y, X, X, W},
                                    {X, Y, Zero, W},
                                    {X, One, Zero, W},
                                    {Zero, Zero, Zero, W},
                                    {One, One, One, W},
                                    {Half, Half, Half, W},
                                    {Two, Two, Two, W},
                                    {X, Zero, Zero, W},
                                    {None},
                                    {None},
                                    {None},
                                    {None},
                                    {None}};
// Of pairs of operations: the last four are fixed values, and the second set has room for what they displaced.
constexpr Swizzle kFixed[4] = {
    {Zero, Zero, Zero, Zero}, {Half, Half, Half, Half}, {One, One, One, One}, {Two, Two, Two, Two}};
constexpr Swizzle kPairFourMore[5] = {{Z, W, Z, W}, {Y, Z, X, Z}, {X, X, Y, Y}, {X, Z, W, W}, {X, Y, Z, One}};
constexpr Swizzle kPairThreeMore[5] = {{X, Z, Y, W}, {Y, Z, X, W}, {Z, Y, X, W}, {Z, Z, Y, W}, {X, Y, One, W}};
// Of the first multiply-and-add, whose operands choose among eight orders each. They are the same for floats of 16 and
// of 32 bits: of the latter a register that is no internal one has the first two channels alone.
constexpr Swizzle kMad[3][8] = {
    {{X, X, X, X}, {Y, Y, Y, Y}, {Z, Z, Z, Z}, {W, W, W, W}, {X, Y, Z, W}, {Y, Z, X, W}, {X, Y, W, W}, {Z, W, X, Y}},
    {{X, X, X, X}, {Y, Y, Y, Y}, {Z, Z, Z, Z}, {W, W, W, W}, {X, Y, Z, W}, {X, Y, Y, Z}, {Y, Y, W, W}, {W, Y, Z, W}},
    {{X, X, X, X}, {Y, Y, Y, Y}, {Z, Z, Z, Z}, {W, W, W, W}, {X, Y, Z, W}, {X, Z, W, W}, {X, X, Y, Z}, {X, Y, Z, Z}}};

// Constants that are no numbers but tell where a program runs, for which sample of its pixels, and
// from which side a triangle is seen
constexpr std::uint32_t kSideNumber = 64 + 16, kPipeNumber = 64 + 17, kSampleNumber = 64 + 20, kCoreNumber = 64 + 45;
constexpr std::uint32_t kAcrossNumber = 64 + 23, kDownNumber = 64 + 24, kTileNumber = 64 + 43;
constexpr std::uint8_t kBothIndexes = 3;  // as the index of a target

// Whether the numbers from 64 on of a register of four bytes mean 10-bit fixed point: they do unless
// a program says otherwise, and after FD10 with 100 it is not known.
enum class Tens : std::uint8_t { On, Off, Unknown };

struct Decoder {
    std::uint32_t high = 0, low = 0, at = 0;
    bool secondary = false;
    Tens tens = Tens::On;

    [[noreturn]] void unknown(const char* what = "") const {
        throw GpuUnknown(
            std::format("shader instruction 0x{:08x}'{:08x} at 0x{:08x}{}{}", high, low, at, *what ? ": " : "", what));
    }
    std::uint32_t h(unsigned top, unsigned bottom) const { return high >> bottom & ((2u << (top - bottom)) - 1); }
    std::uint32_t l(unsigned top, unsigned bottom) const { return low >> bottom & ((2u << (top - bottom)) - 1); }
    bool h(unsigned n) const { return high >> n & 1; }
    bool l(unsigned n) const { return low >> n & 1; }
    void only(std::uint32_t known) const {  // the bits of the high word that are understood or do not matter
        if (high & ~known)
            unknown("an option of it");
    }

    // Predicates, in the three ways in which they are written.
    void when(UsseInstruction& i, std::uint32_t how, unsigned positive) const {
        if (!how)
            return;
        i.unless = how > positive;
        i.when = static_cast<std::int8_t>(i.unless ? how - positive - 1 : how - 1);
        if (how == 7)
            unknown("a predicate");
    }

    // A register; doubled numbers count pairs. The last four temporaries are the internal ones.
    // long_number: of seven bits although it counts pairs.
    UsseOperand reg(Bank bank, std::uint32_t n, bool doubled, bool long_number = false) const {
        UsseOperand o;
        if (secondary && (bank == Bank::Primary || bank == Bank::Secondary))
            bank = bank == Bank::Primary ? Bank::Secondary : Bank::Primary;
        const std::uint32_t first = doubled && !long_number ? 60 : 124;
        if (bank == Bank::Constant && !doubled &&
            (n == kPipeNumber || n == kSampleNumber || n == kCoreNumber || n == kSideNumber)) {
            o.bank = Bank::Secondary;
            const auto behind = [&] {  // the uniforms
                switch (n) {
                case kPipeNumber: return UsseMachine::kPipe;
                case kSampleNumber: return UsseMachine::kSample;
                case kSideNumber: return UsseMachine::kBack;
                default: return UsseMachine::kCore;
                }
            };
            o.reg = static_cast<std::uint8_t>(behind());
            return o;
        }
        if (bank == Bank::Constant && !doubled && (n == kAcrossNumber || n == kDownNumber || n == kTileNumber)) {
            o.reg = static_cast<std::uint8_t>(n == kTileNumber ? kUsseTile : kUssePlace + (n == kDownNumber));
            return o;
        }
        if (bank == Bank::Temporary && n >= first) {
            o.bank = Bank::Internal;
            o.reg = static_cast<std::uint8_t>(n - first);
            return o;
        }
        o.bank = bank;
        if (n >= 64 && (bank == Bank::Constant || doubled))
            unknown("a register that is not there");
        o.reg = static_cast<std::uint8_t>(doubled && bank != Bank::Constant ? n * 2 : n);
        return o;
    }
    UsseOperand first_source(bool extended, bool bank, std::uint32_t n, bool doubled, bool long_number = false) const {
        static constexpr Bank kFirst[2][2] = {{Bank::Temporary, Bank::Primary}, {Bank::Output, Bank::Secondary}};
        return reg(kFirst[extended][bank], n, doubled, long_number);
    }
    static constexpr Bank kBanks[4] = {Bank::Temporary, Bank::Output, Bank::Primary, Bank::Secondary};
    // One whose number is counted from an index register: two bits of the bank, and the others of the place
    UsseOperand indexed(std::uint32_t n, unsigned index, unsigned places, bool doubled) const {
        UsseOperand o = reg(kBanks[n >> places & 3], n & ((1u << places) - 1), doubled, true);
        o.index = static_cast<std::uint8_t>(index);
        o.twos = doubled;
        return o;
    }
    // short_number: of six bits although it counts single registers
    UsseOperand source(bool extended, std::uint32_t bank, std::uint32_t n, bool doubled, bool long_number = false,
                       bool short_number = false) const {
        if (!extended)
            return reg(kBanks[bank], n, doubled, long_number);
        if (bank == 1)
            return reg(Bank::Constant, n, doubled);
        if (bank == 2) {
            UsseOperand o;
            o.bank = Bank::Immediate;
            o.value = n;
            return o;
        }
        return indexed(n, bank ? 2 : 1, (doubled && !long_number) || short_number ? 4 : 5, doubled);
    }
    // A register number of six bits that counts single registers: the last four are the internal ones.
    static UsseOperand six(UsseOperand o) {
        if (o.bank == Bank::Temporary && o.reg >= 60) {
            o.bank = Bank::Internal;
            o.reg = static_cast<std::uint8_t>(o.reg - 60);
        }
        return o;
    }

    // A register of four bytes. The numbers from 64 on are of 10-bit fixed point instead, each in
    // that register, less 64, and the next. A program with bytes in more than 64 registers switches
    // that off.
    UsseOperand four(UsseOperand o) const {
        if (o.index)  // it leaves no room for those numbers
            return o;
        if (tens == Tens::Off && o.bank != Bank::Internal)
            return o;
        if (o.bank == Bank::Internal)
            unknown("10-bit fixed point in an internal register");
        if (o.bank != Bank::Constant && o.bank != Bank::Immediate && o.reg >= 64 && o.reg < kUsseRegisters) {
            if (tens == Tens::Unknown)
                unknown("four bytes in a register from 64 on, after FD10 with 100");
            o.reg = static_cast<std::uint8_t>(o.reg - 64);
            o.ten = true;
        }
        return o;
    }

    UsseOperand target(bool extended, std::uint32_t bank, std::uint32_t n, bool doubled, bool long_number = false,
                       bool short_number = false) const {
        if (extended && bank == 0)
            return reg(Bank::Secondary, n, doubled, long_number);
        if (extended)
            unknown("its target");
        if (bank == 3)
            return indexed(n, 1, (doubled && !long_number) || short_number ? 4 : 5, doubled);
        return reg(kBanks[bank], n, doubled, long_number);
    }
    // Of whole numbers, in a number of seven bits: it can be an index register as well
    UsseOperand whole_target() const {
        if (!h(19) || h(1, 0) != 2)
            return target(h(19), h(1, 0), l(27, 21), false, true);
        const std::uint32_t which = l(27, 21);  // a bit for each of the two
        if (!which || which > 3)
            unknown("its target");
        UsseOperand o;
        o.reg = static_cast<std::uint8_t>(kUsseIndexes + (which == 2));
        o.index = which == 3 ? kBothIndexes : std::uint8_t{0};
        return o;
    }
    UsseOperand ordered(UsseOperand o, const Swizzle& swizzle, bool negate = false, bool absolute = false) const {
        if (swizzle[0] == None)
            unknown("an order of channels");
        o.swizzle = swizzle;
        o.negate = negate;
        o.absolute = absolute;
        return o;
    }

    void mad(UsseInstruction& i) const {
        const bool halves = h(26);
        i.operation = Operation::Mad;
        i.from = i.to = halves ? UsseFormat::F16 : UsseFormat::F32;
        only(0x07FF'FFFF);  // bits 20 and 22 do not change what the disassembler shows: hints for the scheduler
        when(i, h(25, 24), 2);
        i.target = target(h(19), h(1, 0), l(27, 22), true);
        i.mask = static_cast<std::uint8_t>(h(10, 7));
        if (i.target.bank != Bank::Internal) {
            // Of 16-bit floats one bit stands for the two that share a register; all four bits are also written
            if (halves ? (h(8) || h(10)) && i.mask != 15 : h(9) || h(10))
                unknown("channels that the target does not have");
            i.mask = static_cast<std::uint8_t>(halves ? (h(7) ? 3 : 0) | (h(9) ? 12 : 0) : h(8, 7));
        }
        i.source[0] = ordered(reg(h(2) ? Bank::Primary : Bank::Temporary, l(17, 12), true),
                              kMad[0][h(21) * 4u + l(19, 18)], false, h(18));
        i.source[1] = ordered(source(h(17), l(31, 30), l(11, 6), true), kMad[1][h(12) * 4u + l(21, 20)], h(5), h(6));
        i.source[2] = ordered(source(h(16), l(29, 28), l(5, 0), true), kMad[2][h(15) * 4u + h(14, 13)], h(3), h(4));
    }

    void arithmetic(UsseInstruction& i, bool halves) const {
        static constexpr Operation kOperations[8] = {Operation::Mul,    Operation::Add,    Operation::Fraction,
                                                     Operation::SlopeX, Operation::SlopeY, Operation::Min,
                                                     Operation::Max,    Operation::Dot};
        i.operation = kOperations[l(14, 12)];
        i.from = i.to = halves ? UsseFormat::F16 : UsseFormat::F32;
        only(0x1FFF'FFFF);
        when(i, h(26, 24), 3);
        i.mask = static_cast<std::uint8_t>(h(10, 7));
        i.target = target(h(19), h(1, 0), l(27, 22), true);
        const Swizzle first = {static_cast<std::uint8_t>(l(17, 15)), static_cast<std::uint8_t>(l(20, 18)),
                               static_cast<std::uint8_t>(h(3, 2) << 1 | l(21, 21)),
                               static_cast<std::uint8_t>(h(22, 21) << 1 | h(18, 18))};
        i.source[0] = ordered(source(h(17), l(31, 30), l(11, 6), true), first, h(5), h(6));
        i.source[1] = ordered(source(h(16), l(29, 28), l(5, 0), true), kFour[h(15, 12)], false, h(4));
    }

    // Gives how often a dot product repeats: it gives one channel after the other, and which of its
    // operands goes on to the next is in two bits.
    unsigned internal_mad(UsseInstruction& i) const {
        const unsigned repeat = h(13, 12) + 1;
        when(i, h(26, 24), 3);
        if (repeat > 1 && (h(16, 15) == 3 || h(21)))
            unknown("how it repeats");
        if (repeat == 1 && h(16, 15) != 3)
            unknown("a repeat mode");
        i.from = i.to = UsseFormat::F32;
        i.mask = static_cast<std::uint8_t>(h(10, 7));
        i.target = target(h(19), h(1, 0), l(27, 22), true);
        const auto& orders = h(20) ? kFour : kThree;
        if (h(21)) {
            i.operation = Operation::Mad;
            const auto& more = h(20) ? kFourMore : kThreeMore;
            i.source[0] =
                ordered(source(h(17), l(31, 30), l(5, 0), true), (l(10) ? more : orders)[l(9, 6)], h(6), h(5));
            i.source[1] =
                ordered(reg(Bank::Temporary, 60 + l(29, 28), true), (h(2) ? more : orders)[l(21, 18)], l(11), h(14));
            i.source[2] =
                ordered(reg(Bank::Temporary, 60 + l(13, 12), true), (h(22) ? more : orders)[l(17, 14)], h(4), h(3));
            return 1;
        }
        i.operation = Operation::Dot;
        // Of a vertex: the distance to a plane that shapes are cut at, and to which. It is written like any
        // other, and the plane follows from where: docs/hardware/gpu.md (Clip planes).
        const bool distance = h(22);
        only(distance ? 0x1FDF'FFFF : 0x1F9F'FFE3);
        if (distance && (repeat > 1 || !h(20) || h(1, 0) != 1 || h(19)))
            unknown("the distance to a plane");
        i.channels = h(20) ? 4 : 3;
        const Swizzle first = {static_cast<std::uint8_t>(l(8, 6)), static_cast<std::uint8_t>(l(11, 9)),
                               static_cast<std::uint8_t>(l(14, 12)), static_cast<std::uint8_t>(l(17, 15))};
        i.source[0] = ordered(source(h(17), l(31, 30), l(5, 0), true), first, h(6), h(5));
        i.source[1] = ordered(reg(Bank::Temporary, 60 + l(29, 28), true), orders[l(21, 18)], false, h(14));
        return repeat;
    }

    // Two operations at once. One writes any register, the other an internal one, and of their
    // operands only one is any register.
    void pair(UsseInstruction& a, UsseInstruction& b) const {
        struct Kind {
            Operation operation;
            unsigned sources;
            bool single;
        };
        const auto kind = [&](std::uint32_t n) -> Kind {
            switch (n) {
            case 0: return {Operation::Mad, 3, false};
            case 1: return {Operation::Dot, 2, true};
            case 2: return {Operation::Dot, 1, true};  // with itself
            case 3: return {Operation::Mul, 2, false};
            case 4: return {Operation::Add, 2, false};
            case 5: return {Operation::Move, 1, false};
            case 6: return {Operation::ReciprocalRoot, 1, true};
            case 7: return {Operation::Reciprocal, 1, true};
            case 8: return {Operation::Mad, 3, true};
            case 9: return {Operation::Add, 2, true};
            case 10: return {Operation::Mul, 2, true};
            case 11: return {Operation::Fraction, 2, true};
            case 12: return {Operation::Exp2, 1, true};
            case 13: return {Operation::Log2, 1, true};
            default: unknown("one of the two");
            }
        };
        const bool four = h(27);
        const bool halves = h(21);
        const bool first_writes = h(10);
        const Kind first = kind((!four && h(22) ? 8 : 0) | h(14, 12));
        const Kind second = kind((h(11) ? 8 : 0) | l(20, 18));
        if (!((h(11) ? 8 : 0) | l(20, 18)))
            unknown("the second of the two");
        only(0x2FFF'FFFF);
        when(a, h(25, 24), 2);
        when(b, h(25, 24), 2);

        const std::uint32_t others = l(9, 7) | (four && h(22) ? 8 : 0);
        const auto set = [&](UsseInstruction& i, const Kind& k, bool writes) {
            i.operation = k.operation;
            i.single = k.single && k.operation != Operation::Dot;
            i.from = i.to = halves ? UsseFormat::F16 : UsseFormat::F32;
            i.channels = four ? 4 : 3;
            if (!writes) {
                i.target = reg(Bank::Temporary, 60 + l(29, 28), true);
                i.mask = static_cast<std::uint8_t>(others);
                return;
            }
            i.target = target(false, h(1, 0), l(27, 21), !k.single, true);
            if (i.target.index && k.single)
                unknown("its target");
            const auto written = [&] {
                if (i.target.bank == Bank::Internal)
                    return four ? 15 : 7;
                if (k.single)
                    return halves ? 3 : 1;
                return halves ? 15 : 3;
            };
            i.mask = static_cast<std::uint8_t>(written());
        };
        set(a, first, first_writes);
        set(b, second, !first_writes);
        a.with_next = true;

        // Which operands go where, by how many each has: U any register, 0 to 2 the internal ones.
        static constexpr const char* kFirst[3][4] = {
            {"U", "0", "1", "2"}, {"U1", "0U", "01", ""}, {"U12", "0U2", "01U", "012"}};
        static constexpr const char* kSecond[3][3][4] = {
            {{"0", "U", "U", "U"}, {"01", "U1", "0U", "1U"}, {"012", "U12", "0U2", "0U1"}},
            {{"0", "1", "U", ""}, {"02", "12", "2U", ""}, {"", "", "", ""}},
            {{"0", "1", "2", "U"}, {"", "", "", ""}, {"", "", "", ""}}};
        const auto order = [&](std::uint32_t n, bool more = false) -> const Swizzle& {
            if (!more)
                return n >= 12 ? kFixed[n - 12] : (four ? kFour : kThree)[n];
            if (four)
                return n >= 11 ? kPairFourMore[n - 11] : kFourMore[n];
            if (n >= 11)
                unknown("an order of channels");
            return n >= 6 ? kPairThreeMore[n - 6] : kThreeMore[n];
        };
        const auto give = [&](UsseInstruction& i, const Kind& k, const char* places) {
            if (!*places)
                unknown("where its operands are");
            for (unsigned n = 0; n < k.sources; n++) {
                UsseOperand& o = i.source[n];
                switch (places[n]) {
                case 'U':
                    o = ordered(source(false, l(31, 30), l(6, 0), !k.single || k.operation == Operation::Dot, true),
                                order(h(19, 16), first.sources < 2 && l(15)), h(15), first.sources < 2 && l(14));
                    break;
                case '0': o = ordered(reg(Bank::Temporary, 60 + l(11, 10), true), order(h(9, 6))); break;
                case '1': o = ordered(reg(Bank::Temporary, 60 + l(13, 12), true), order(h(5, 2), h(20)), h(26)); break;
                default: o = reg(Bank::Temporary, 60 + (first.sources >= 2 ? l(15, 14) : 2), true); break;
                }
            }
            if (k.operation == Operation::Dot && k.sources == 1)
                i.source[1] = i.source[0];
        };
        give(a, first, kFirst[first.sources - 1][l(17, 16)]);
        give(b, second, kSecond[first.sources - 1][second.sources - 1][l(17, 16)]);
    }

    void complex(UsseInstruction& i) const {
        static constexpr Operation kOperations[4] = {Operation::Reciprocal, Operation::ReciprocalRoot, Operation::Log2,
                                                     Operation::Exp2};
        only(0x37FF'FFFB);
        when(i, h(26, 24), 4);
        if (h(15, 14) || h(22, 21) > 1 || h(8, 7) > 1)
            unknown();
        i.operation = kOperations[h(10, 9)];
        i.single = true;
        i.from = h(8, 7) ? UsseFormat::F16 : UsseFormat::F32;
        i.to = h(22, 21) ? UsseFormat::F16 : UsseFormat::F32;
        i.mask = static_cast<std::uint8_t>(l(3, 0));
        i.target = target(h(19), h(1, 0), l(27, 21), true, true);
        const auto channel = static_cast<std::uint8_t>(h(4, 3));
        i.source[0] =
            ordered(source(h(17), l(31, 30), l(13, 7), true, true), {channel, channel, channel, channel}, h(5), h(6));
    }

    // A move, or the second or the third by a test of the first: cmov tests each channel by
    // itself, cmov8 by the bytes of one register.
    void move(UsseInstruction& i) const {
        const std::uint32_t kind = h(15, 14);
        const std::uint32_t type = h(10, 8);
        static constexpr UsseFormat kTypes[8] = {UsseFormat::U8,  UsseFormat::S16, UsseFormat::S32, UsseFormat::C10,
                                                 UsseFormat::F16, UsseFormat::F32, UsseFormat::C10, UsseFormat::C10};
        i.from = i.to = kTypes[type];
        const bool floats = type == 4 || type == 5;
        const bool ten = type == 3;
        const bool pairs = floats || ten;
        only(0x3FFF'FFFF);
        when(i, h(26, 24), 4);
        if (kind > 2 || type > 5 || (ten && kind) || (!kind && (h(22, 21) || h(7))) || (kind && h(21)))
            unknown();
        if (!kind) {
            i.operation = Operation::Move;
        } else {
            i.operation = floats ? Operation::Choose : Operation::Select;
        }
        i.by_byte = kind == 2;
        const std::uint32_t mask = l(27, 24);
        const auto whole_or_float = [&](UsseOperand o) {
            if (!pairs && type && o.index)
                unknown("whole numbers by an index register");
            return pairs || o.index ? o : six(o);
        };
        i.target = whole_or_float(target(h(19), h(1, 0), l(23, 18), pairs, false, !pairs));
        i.mask = static_cast<std::uint8_t>(mask);
        if (type == 4 && i.target.bank != Bank::Internal) {
            if (mask & 10)
                unknown();
            i.mask = static_cast<std::uint8_t>((mask & 1 ? 3 : 0) | (mask & 4 ? 12 : 0));
        }
        const Swizzle& order = kFour[h(6, 3)];
        if ((!pairs && h(6, 3) != 4) || (ten && h(6, 3) == 15))
            unknown("an order of whole numbers");
        if ((type == 1 && mask > 3) || (type == 2 && mask != 15))
            unknown("a mask of whole numbers");
        i.source[0] = ordered(whole_or_float(source(h(17), l(31, 30), l(11, 6), pairs, false, !pairs)), order);
        if (ten && (i.target.bank == Bank::Internal || i.source[0].bank == Bank::Internal ||
                    i.source[0].bank == Bank::Constant || i.source[0].bank == Bank::Immediate))
            unknown("10-bit fixed point from there");
        if (!kind)
            return;
        i.source[1] = i.source[0];
        i.source[0] = whole_or_float(first_source(false, h(2), l(17, 12), floats));
        i.source[2] = ordered(whole_or_float(source(h(16), l(29, 28), l(5, 0), floats, false, !floats)), order);
        // is zero, is not, is below, is not above
        i.zero = h(22) == h(7) ? 1 : 2;
        i.sign = h(22) ? 1 : 0;
        i.both = !(h(22) && h(7));
        if (!h(22))
            i.zero = h(7) ? 2 : 1;
    }

    // Whether it is x << a number and asks for nothing but the sign, set (1) or not set (2).
    bool bit_at_sign(const UsseInstruction& i, bool kept) const {
        return !kept && !h(9, 8) && (h(11, 10) == 1 || h(11, 10) == 2) && i.both && l(19, 18) == 3 && l(17, 14) == 3 &&
               l(29, 28) == 2 && h(16) && l(6, 0) < 32;
    }

    // What a test computes, and of what: the field that the tests of predicates and of masks share.
    void tested(UsseInstruction& i, bool kept = false) const {
        using Alu = UsseInstruction::Alu;
        const std::uint32_t unit = l(19, 18);
        const std::uint32_t operation = l(17, 14);
        i.both = h(7);
        i.zero = static_cast<std::uint8_t>(h(9, 8));
        i.sign = static_cast<std::uint8_t>(h(11, 10));
        if (bit_at_sign(i, kept)) {  // the bit that a shift by a number brings to the sign: x & bit is 0, or is not
            i.zero = i.sign == 2 ? 1 : 2;
            i.sign = 0;
            i.from = UsseFormat::U32;
            i.alu = Alu::And;
            return;
        }
        if (!i.zero || i.zero == 3 || i.sign == 3 || (!i.sign && !i.both))
            unknown("a test");
        const bool bits = unit == 3 && (operation <= 5 || operation == 7);
        if (kept && !bits &&
            (unit || (operation != 2 && operation != 9 && operation != 10 && operation != 13 && operation != 14)))
            unknown("what it keeps");
        if (kept && bits) {
            i.from = UsseFormat::U32;
        } else if (kept) {
            i.from = h(15) ? UsseFormat::F32 : UsseFormat::F16;
        } else if (unit == 0 && (operation == 2 || operation == 13 || operation == 14)) {
            i.from = h(15) ? UsseFormat::F32 : UsseFormat::F16;
            if (operation == 2) {
                i.alu = Alu::Sum;
            } else {
                i.alu = operation == 13 ? Alu::Product : Alu::Difference;
            }
        } else if (unit == 1 && operation >= 6) {
            static constexpr UsseFormat kTypes[10] = {
                UsseFormat::S16, UsseFormat::S16, UsseFormat::S16, UsseFormat::U16, UsseFormat::U16,
                UsseFormat::U16, UsseFormat::S32, UsseFormat::U32, UsseFormat::S32, UsseFormat::U32};
            static constexpr Alu kAlu[10] = {Alu::Sum,        Alu::Difference, Alu::Product, Alu::Sum,
                                             Alu::Difference, Alu::Product,    Alu::Sum,     Alu::Sum,
                                             Alu::Difference, Alu::Difference};
            i.from = kTypes[operation - 6];
            i.alu = kAlu[operation - 6];
        } else if (unit == 2 && operation == 8) {  // of bytes: the one a compiler compares booleans with
            i.from = UsseFormat::U8;
            i.alu = Alu::Difference;
        } else if (bits) {
            static constexpr Alu kAlu[8] = {Alu::And,        Alu::Or,         Alu::Xor,   Alu::ShiftLeft,
                                            Alu::ShiftRight, Alu::RotateLeft, Alu::First, Alu::ShiftRightSigned};
            i.from = UsseFormat::U32;
            i.alu = kAlu[operation];
        } else {
            unknown("what it tests");
        }
    }

    // Whether what it has worked out is kept as well: then value does that, and is only what it tests.
    bool test(UsseInstruction& i, UsseInstruction& value) const {
        i.operation = Operation::Test;
        only(0x4FFF'FFFF);
        when(i, h(26, 24), 4);
        if (h(13, 12) || h(6))  // it repeats
            unknown("an option of it");
        const bool kept = l(20);
        const unsigned what = l(17, 14);  // 14: a difference
        switch (what) {
        case 2:
        case 14: value.operation = Operation::Add; break;
        case 9: value.operation = Operation::Min; break;
        case 10: value.operation = Operation::Max; break;
        default: value.operation = Operation::Mul;
        }
        if (l(19, 18) == 3) {
            static constexpr Operation kBits[8] = {
                Operation::And,        Operation::Or,         Operation::Xor, Operation::ShiftLeft,
                Operation::ShiftRight, Operation::RotateLeft, Operation::And, Operation::ShiftRightSigned};
            value.operation = kBits[what & 7];
        }
        tested(i, kept);
        i.predicate = static_cast<std::uint8_t>(h(3, 2));
        const auto c = static_cast<std::uint8_t>(h(5, 4));
        const bool floats = i.from == UsseFormat::F32 || i.from == UsseFormat::F16;
        const bool fours = i.from == UsseFormat::U8 && h(18);  // some of them, by their numbers, of 10-bit fixed point
        if (!floats && !fours && h(18))
            unknown("an option of it");
        if ((i.from == UsseFormat::S32 || i.from == UsseFormat::U32) && c)
            unknown("a channel of a whole number");
        const std::uint8_t second = floats && h(14) ? std::uint8_t{0} : c;
        i.mask = 1;
        i.source[0] = ordered(source(h(17), l(31, 30), l(13, 7), floats, true), {c, c, c, c}, floats && h(18));
        i.source[1] = ordered(source(h(16), l(29, 28), l(6, 0), floats, true), {second, second, second, second});
        if (bit_at_sign(i, kept))
            i.source[1].value = 0x8000'0000u >> l(6, 0);
        if (fours) {
            for (unsigned k = 0; k < 2; k++)
                i.source[k] = four(i.source[k]);
        }
        if (!kept)
            return false;
        value.when = i.when;
        value.unless = i.unless;
        value.from = value.to = floats ? i.from : UsseFormat::S32;  // as whole registers are moved
        value.mask =
            1;  // of 16-bit floats the lower: whether the other half changes is not known, and no compiler relies on it
        value.source = i.source;
        value.source[1].negate = floats && what == 14;
        value.target = target(h(19), h(1, 0), l(27, 21), floats, true);
        i.source[0] = ordered({}, {X, X, X, X});
        i.source[0].reg = static_cast<std::uint8_t>(kUsseKept);
        return true;
    }

    // The same tests for four channels, or one whole number, written as ones and noughts.
    void compare_mask(UsseInstruction& i) const {
        i.operation = Operation::CompareMask;
        only(0x7FFF'FFFF);
        when(i, h(26, 24), 4);
        if (h(6) || h(3, 2) || !l(20) || h(5, 4) == 3)
            unknown("an option of it");
        tested(i);
        const bool floats = i.from == UsseFormat::F32 || i.from == UsseFormat::F16;
        const bool whole32 = i.from == UsseFormat::S32 || i.from == UsseFormat::U32;
        if ((!floats && !whole32) || (whole32 && (h(14) || h(18))))
            unknown("a mask of that");
        i.marks = static_cast<UsseInstruction::Marks>(h(5, 4));
        i.channels = floats ? 4 : 1;
        i.target = target(h(19), h(1, 0), l(27, 21), floats, true);
        i.source[0] = ordered(source(h(17), l(31, 30), l(13, 7), floats, true), {0, 1, 2, 3}, floats && h(18));
        i.source[1] = source(h(16), l(29, 28), l(6, 0), floats, true);
        if (bit_at_sign(i, false))
            i.source[1].value = 0x8000'0000u >> l(6, 0);
        // Of the second operand two registers are read: a third and a fourth 32-bit number are 0.
        const bool short_of = i.from == UsseFormat::F32 && i.source[1].bank != Bank::Internal;
        if (h(14)) {
            i.source[1].swizzle = {0, 0, 0, 0};
        } else {
            i.source[1].swizzle = short_of ? Swizzle{0, 1, 4, 4} : Swizzle{0, 1, 2, 3};
        }
    }

    // a * b + c of 16 bits, twice. Bit 11 says that they have a sign, which nothing that is left shows.
    void mad_short(UsseInstruction& i) const {
        i.operation = Operation::MadShort;
        i.from = i.to = UsseFormat::S16;
        when(i, h(26, 25), 2);
        if (h(24) || h(20) || h(15) || h(10) || h(9, 8) > 1 || h(7, 6) > 1 || h(5, 3))
            unknown();
        i.target = whole_target();
        i.source[0] = first_source(false, h(2), l(20, 14), false);
        i.source[1] = source(h(17), l(31, 30), l(13, 7), false);
        i.source[2] = source(h(16), l(29, 28), l(6, 0), false);
        i.source[2].negate = h(21);
        i.offset = (h(6) ? 0xFFu : 0xFFFFu) | (h(8) ? 0xFFu : 0xFFFFu) << 16;  // what counts of b and c
    }

    // Words of memory: one after the other (fetch), or one, at the sum of three operands. A number
    // counts words; a register counts bytes.
    // a * b + c of 32 bits in two steps, by a half of a each; the two together give the low 32
    // bits of the product with the sum, which are the same with and without a sign.
    void mad_wide(UsseInstruction& i) const {
        i.operation = Operation::Mad32;
        i.from = i.to = UsseFormat::U32;
        only(0xFFDF'F387);  // bit 22 is such a hint, 18 the end
        when(i, h(26, 24), 4);
        i.high = h(20);
        i.target = whole_target();
        i.source[0] = first_source(h(15), h(2), l(20, 14), false, true);
        i.source[1] = source(h(17), l(31, 30), l(13, 7), false, true);
        i.source[2] = source(h(16), l(29, 28), l(6, 0), false, true);
        i.source[1].negate = h(8);
        i.source[2].negate = h(7);
    }

    // a * b + c, of one half of a and one of b.
    void mad_halves(UsseInstruction& i) const {
        i.operation = Operation::Mad16;
        i.from = i.to = UsseFormat::U32;
        only(0xFFEF'7887);  // bit 22 is such a hint, 18 the end
        when(i, h(26, 25), 2);
        i.high = h(24);
        i.second_high = h(21);
        i.is_signed = h(11);
        i.target = whole_target();
        i.source[0] = first_source(false, h(2), l(20, 14), false, true);
        i.source[1] = source(h(17), l(31, 30), l(13, 7), false, true);
        i.source[2] = source(h(16), l(29, 28), l(6, 0), false, true);
    }

    void load(UsseInstruction& i) const {
        i.operation = Operation::Load;
        only(0xEFFF'FFFF);
        when(i, h(26, 24), 4);
        const bool one = h(21);
        // Bit 10: of the memory that is each instance's own, one word at a time.
        i.local = h(10);
        if (h(11) || h(9, 8) || h(6, 3) || h(1) || h(19) || (one && h(15, 12)) || (i.local && !one))
            unknown("a kind of load");
        i.channels = static_cast<std::uint8_t>(h(15, 12) + 1);
        i.target = reg(h(7) ? Bank::Primary : Bank::Temporary, l(27, 21), false);
        i.source[0] = first_source(h(18), h(2), l(20, 14), false);
        // A fetch steps to the next word before it reads: the tables of the programs give the start
        // of a buffer less one word.
        i.offset = one ? 0 : 4;
        // The third operand is no part of the address, whatever it names: programs that use their own streams leave
        // it at register 0, with anything in it. Sony's compiler has a 0 there.
        i.source[1] = source(h(17), l(31, 30), l(13, 7), false);
        i.source[2] = source(true, 2, 0, false);
        if (i.source[1].bank == Bank::Immediate)
            i.offset += std::exchange(i.source[1].value, 0u) * 4;
        if (i.target.bank == Bank::Internal || i.source[0].bank == Bank::Internal || i.source[1].bank == Bank::Internal)
            unknown("where it loads from");
        // The upper half of an offset in a register is no part of it: programs have 1 there where several words follow
        // each other, which is taken for the step from one to the next.
        i.by_half = !one && i.source[1].bank != Bank::Immediate;
        if (i.local)
            local_offset(i);
    }

    // A local address is a base and, in one register, the offset (low half) and the size of
    // each instance's part (high half). As a number: the word in four bits, and pairs of words.
    static std::uint32_t local_number(std::uint32_t v) { return v >> 4 << 19 | (v & 15) << 2; }
    void local_offset(UsseInstruction& i) const {
        if (i.source[1].bank == Bank::Immediate) {
            i.source[1].value = local_number(l(13, 7));
            i.offset = 0;
        }
    }

    // A word, a half or a byte, at the sum of two operands. As for loads a number counts how many
    // of them, and a register bytes.
    void store(UsseInstruction& i) const {
        i.operation = Operation::Store;
        i.local = h(10);
        only(i.local ? 0xF8E7'F404 : 0xFFE7'F034);
        when(i, h(26, 24), 4);
        if (!h(21) || h(5, 4) == 3)
            unknown("a kind of store");
        i.source[0] = first_source(h(18), h(2), l(20, 14), false);
        i.source[1] = source(h(17), l(31, 30), l(13, 7), false);
        i.source[2] = source(h(16), l(29, 28), l(6, 0), false);
        if (l(27, 21) || i.source[2].bank == Bank::Immediate)
            unknown("a kind of store");
        if (i.source[1].bank == Bank::Immediate && h(15, 12))
            unknown("how it repeats");
        i.channels = static_cast<std::uint8_t>(4 >> h(5, 4));
        if (i.source[1].bank == Bank::Immediate)
            i.source[1].value = i.local ? local_number(i.source[1].value) : i.source[1].value * i.channels;
        for (const UsseOperand& o : i.source) {
            if (o.bank == Bank::Internal || o.bank == Bank::Constant)
                unknown("what it stores, or where");
        }
    }

    void pack(UsseInstruction& i) const {
        i.operation = Operation::Pack;
        only(0x47FF'FFFF);
        when(i, h(26, 24), 4);
        i.from = static_cast<UsseFormat>(h(11, 9));
        i.to = static_cast<UsseFormat>(h(8, 6));
        if (i.from == UsseFormat::O8 || i.to == UsseFormat::O8)
            unknown();
        i.normalize = l(18);
        // 10-bit fixed point is a number of its own, not whole: only to and from floats, or moved. The
        // compiler sets the bit of normalizing where it becomes a float, never where it is written.
        const UsseFormat other = i.from == UsseFormat::C10 ? i.to : i.from;
        const bool fixed = i.from == UsseFormat::C10 || i.to == UsseFormat::C10;
        const bool moved = i.from == i.to;
        if (fixed && ((other != UsseFormat::F16 && other != UsseFormat::F32 && !moved) ||
                      i.normalize != (i.from == UsseFormat::C10 && !moved)))
            unknown("a conversion of 10-bit fixed point");
        i.mask = static_cast<std::uint8_t>(h(5, 2));
        // By an index register what is wider than two halves counts in pairs, though its own number does not
        const auto counts_pairs = [](UsseFormat f) {
            return f == UsseFormat::F16 || f == UsseFormat::F32 || f == UsseFormat::C10;
        };
        i.target = counts_pairs(i.to) ? target(h(19), h(1, 0), l(27, 21), false) : whole_target();
        i.target.twos = counts_pairs(i.to);
        const bool wide = i.from == UsseFormat::F32;
        // From float to float, and where a number is normalized, each channel has its own; else one for each channel
        // that is written, in their order.
        const auto is_float = [](UsseFormat f) { return f == UsseFormat::F16 || f == UsseFormat::F32; };
        const bool own = i.normalize || (is_float(i.from) && is_float(i.to));
        const Swizzle named = {static_cast<std::uint8_t>(wide ? l(7, 7) << 1 | l(0, 0) : l(1, 0)),
                               static_cast<std::uint8_t>(l(17, 16)), static_cast<std::uint8_t>(l(15, 14)),
                               static_cast<std::uint8_t>(l(20, 19))};
        Swizzle parts{};
        for (unsigned c = 0, n = 0; c < 4; c++) {
            if (i.mask >> c & 1)
                parts[c] = named[own ? c : n++];
        }
        // Four 32-bit floats come out of two pairs of registers, or all out of one internal register.
        i.source[0] =
            ordered(wide ? source(h(17), l(31, 30), l(13, 8), true) : source(h(17), l(31, 30), l(13, 7), false), parts);
        i.source[0].twos = counts_pairs(i.from);
        i.source[1] = wide ? ordered(source(h(16), l(29, 28), l(6, 1), true), parts) : i.source[0];
        if (i.two_sources() && i.source[1].bank == Bank::Internal) {
            for (unsigned c = 0; c < 4; c++) {
                if ((i.mask >> c & 1) && parts[c] > 1)
                    unknown("half of a pack from an internal register");
            }
        }
        if (i.from == UsseFormat::C10 && (i.source[0].bank == Bank::Internal || i.source[0].bank == Bank::Constant ||
                                          i.source[0].bank == Bank::Immediate))
            unknown("10-bit fixed point from there");
        if (i.to == UsseFormat::C10 && i.target.bank == Bank::Internal)
            unknown("10-bit fixed point in an internal register");
    }

    void bits(UsseInstruction& i) const {
        const unsigned group = high >> 27;
        switch (group) {
        case 0x0A: i.operation = h(3) ? Operation::Or : Operation::And; break;
        case 0x0B: i.operation = Operation::Xor; break;
        case 0x0C: i.operation = h(3) ? Operation::RotateLeft : Operation::ShiftLeft; break;
        default: i.operation = h(3) ? Operation::ShiftRightSigned : Operation::ShiftRight;
        }
        only(0x7FFF'FFFF);
        when(i, h(26, 24), 4);
        if (group == 0x0B && h(3))
            unknown();
        const bool halves = h(2);
        if (halves && group > 0x0B)  // the others do the same for both halves as for the whole
            i.from = i.to = UsseFormat::U16;
        i.repeat = static_cast<std::uint8_t>(h(15, 12) + 1);
        i.target = whole_target();
        i.source[0] = source(h(17), l(31, 30), l(13, 7), false);
        i.source[1] = source(h(16), l(29, 28), l(6, 0), false);
        if (i.source[1].bank == Bank::Immediate) {
            std::uint32_t v = l(6, 0) | l(20, 14) << 7 | h(5, 4) << 14;
            const unsigned by = h(10, 6);
            if (halves && by)
                unknown("a turned number of 16 bits");
            if (by) {
                v = v << by | v >> (32 - by);
            } else if (halves) {
                v = v << 16 | v;
            }
            i.source[1].value = h(11) ? ~v : v;
        } else if (h(10, 4) || l(20, 14)) {
            unknown();
        } else {
            i.source[1].negate = h(11);
        }
    }

    void blend(UsseInstruction& i) const {
        using Of = UsseInstruction::Factor::Of;
        i.operation = Operation::Blend;
        i.from = i.to = UsseFormat::U8;
        when(i, h(26, 25), 2);
        i.target = four(target(h(19), h(1, 0), l(27, 21), false));
        i.source[0] = four(source(h(17), l(31, 30), l(13, 7), false));
        i.source[1] = four(source(h(16), l(29, 28), l(6, 0), false));
        // The numbers of the factors, by those that there are in each form of it
        const auto among = [&](std::initializer_list<Of> all, std::uint32_t number,
                               bool inverted) -> UsseInstruction::Factor {
            const Of of = number < all.size() ? all.begin()[number] : Of::Zero;
            if (number && of == Of::Zero)
                unknown("a factor");
            return {of, inverted};
        };
        const auto of_alpha = [&](const UsseInstruction::Factor& f) -> UsseInstruction::Factor {
            if (f.of == Of::Saturated && (i.mask & 8))
                unknown("a saturated factor of the alpha");
            const auto in_alpha = [](Of colour) {
                switch (colour) {
                case Of::FirstColour: return Of::FirstAlpha;
                case Of::SecondColour: return Of::SecondAlpha;
                case Of::ThirdColour: return Of::ThirdAlpha;
                default: return colour;
                }
            };
            const Of of = in_alpha(f.of);
            return {of == Of::Saturated ? Of::Zero : of, f.inverted};
        };
        // Where colour and alpha share a factor and it is the saturated one, an alpha's is 1
        const auto shared = [&](const UsseInstruction::Factor& f) -> UsseInstruction::Factor {
            return f.of == Of::Saturated ? UsseInstruction::Factor{Of::Zero, !f.inverted} : of_alpha(f);
        };
        const unsigned group = high >> 27;
        if (group == 0x10) {
            const auto colour = {Of::Zero,       Of::FirstColour, Of::SecondColour,
                                 Of::FirstAlpha, Of::SecondAlpha, Of::Saturated};
            const auto alpha = {Of::Zero, Of::FirstAlpha, Of::SecondAlpha};
            i.repeat = static_cast<std::uint8_t>(h(14, 12) + 1);
            i.colour = {{among(colour, h(8, 6), h(24)), among(colour, h(5, 3), h(15))}};
            i.alpha = {{among(alpha, h(21, 20), h(11)), among(alpha, h(10, 9), h(2))}};
            i.colour_meets = static_cast<std::uint8_t>(l(19, 18));
            i.alpha_meets = static_cast<std::uint8_t>(l(17, 16));
            i.source[0].less_colour = l(20);
            if (l(14) && i.alpha_meets == 1) {
                i.alpha_meets = 4;
            } else if (l(14)) {
                unknown("an option of it");
            }
            if (l(15) || (l(20) && (i.colour[0].of == Of::FirstColour || i.colour[1].of == Of::FirstColour)))
                unknown("an option of it");
            if (i.repeat > 1 && (i.target.ten || i.source[0].ten || i.source[1].ten))
                unknown("a repeat of 10-bit fixed point");
        } else if (group == 0x11) {  // of three: what is first here is the second there
            const auto colour = {Of::Zero,        Of::Saturated,  Of::FirstColour,  Of::FirstAlpha,
                                 Of::ThirdColour, Of::ThirdAlpha, Of::SecondColour, Of::SecondAlpha};
            const auto alpha = {Of::Zero, Of::ThirdAlpha, Of::FirstAlpha, Of::SecondAlpha};
            if (h(21) || h(11, 10))
                unknown("an option of it");
            i.source[2] = four(first_source(false, h(2), l(20, 14), false));
            i.colour = {{among(colour, h(8, 6), h(24)), among(colour, h(5, 3), h(15))}};
            i.alpha = {{among(alpha, h(13, 12), h(14)), of_alpha(i.colour[1])}};
            i.colour_meets = h(20);
            i.alpha_meets = h(9);
        } else {
            const auto colour = {Of::Zero, Of::Saturated, Of::FirstColour,  Of::FirstAlpha,
                                 Of::Zero, Of::Zero,      Of::SecondColour, Of::SecondAlpha};
            if (h(2))
                unknown("an option of it");
            i.mask = static_cast<std::uint8_t>(h(14, 12) | h(11) << 3);
            i.colour = {{among(colour, h(8, 6), h(24)), among(colour, h(5, 3), h(15))}};
            i.alpha = {{shared(i.colour[0]), shared(i.colour[1])}};
            i.colour_meets = static_cast<std::uint8_t>(h(21, 20));
            i.alpha_meets = static_cast<std::uint8_t>(h(10, 9));
        }
    }

    // a * b + c of four bytes each, whole numbers.
    void mad_four(UsseInstruction& i) const {
        i.operation = Operation::MadFour;
        i.from = i.to = UsseFormat::U8;
        when(i, h(26, 25), 2);
        i.target = four(target(h(19), h(1, 0), l(27, 21), false));
        i.source[0] = four(source(h(17), l(31, 30), l(13, 7), false));
        i.source[1] = four(source(h(16), l(29, 28), l(6, 0), false));
        i.source[2] = four(first_source(false, h(2), l(20, 14), false));
        const bool ten = i.target.ten;
        for (const UsseOperand& o : i.source) {
            if (o.ten != ten)
                unknown("bytes and 10-bit fixed point together");
        }
        i.held = h(11);
        i.source[2].negate = h(3);
        i.source[0].less_colour = h(24);
        i.source[0].less_alpha = h(7);
        i.source[1].less_colour = h(15);
        i.source[1].less_alpha = h(8);
        i.source[2].less_colour = h(10);
        i.source[2].less_alpha = h(6);
        constexpr Swizzle kAlphas = {W, W, W, W};
        if (h(5))
            i.source[0].swizzle = kAlphas;
        if (h(4))
            i.source[1].swizzle = kAlphas;
        i.adds_colour = static_cast<std::uint8_t>(h(21, 20));
        i.adds_first_alpha = h(9);
        // What is taken from 1 when a channel goes elsewhere is not known.
        const auto less = [](const UsseOperand& o) { return o.less_colour || o.less_alpha; };
        if ((h(5) && less(i.source[0])) || (h(4) && less(i.source[1])) ||
            ((h(21, 20) || h(9)) && (less(i.source[0]) || less(i.source[2]))))
            unknown("an option of it");
    }

    // Coordinates of one, two or three values, and of a level: none, a bias, the level
    // itself, or how the coordinates move across and down.
    void texture(UsseInstruction& i) const {
        using Detail = UsseInstruction::Detail;
        i.operation = Operation::Texture;
        only(0xE7D7'CFFF | 0x0009'0000);
        when(i, h(26, 24), 4);
        if (h(11, 10) == 3 || h(15, 14) == 1 || h(4, 3) > 1)
            unknown();
        i.dimension = static_cast<std::uint8_t>(h(11, 10) + 1);
        i.partial = h(19);
        i.from = h(3) ? UsseFormat::F16 : UsseFormat::F32;
        static constexpr UsseFormat kGiven[4] = {UsseFormat::U8, UsseFormat::F32, UsseFormat::F16, UsseFormat::F32};
        i.to = kGiven[h(15, 14)];  // U8: as stored
        i.target = reg(h(7) ? Bank::Primary : Bank::Temporary, l(27, 21), false);
        i.source[0] = first_source(h(18), h(2), l(20, 14), true, true);
        i.source[1] = source(h(17), l(31, 30), l(13, 7), true, true);
        i.detail = static_cast<Detail>(h(9, 8));
        i.four_pixels = h(6, 5) == 3;
        if (i.four_pixels ? i.dimension != 2 || i.to != UsseFormat::F32 : h(6, 5) != 0)
            unknown("what it gives of a texture");
        if (i.detail != Detail::Neighbours) {
            i.source[2] = source(h(16), l(29, 28), l(6, 0), true, true);
        } else if (l(6, 0)) {
            unknown();
        }
        if (i.source[1].bank != Bank::Secondary || i.source[1].index)
            unknown("a texture that is not the same for all pixels");
    }
};

// By how much the registers of an instruction move each time that it repeats.
struct Steps {
    std::array<std::int8_t, 4> each{1, 1, 1, 1};  // of the target and of the three sources
    std::array<bool, 4> listed{};                 // two bits for each time instead
    bool plain() const { return listed == std::array<bool, 4>{} && each == std::array<std::int8_t, 4>{1, 1, 1, 1}; }

    int after(unsigned which, unsigned times) const {
        return listed[which] ? static_cast<std::uint8_t>(each[which]) >> (2 * times) & 3
                             : each[which] * static_cast<int>(times);
    }
};

int last_register(Bank bank) {
    switch (bank) {
    case Bank::Internal: return 3;
    case Bank::Constant: return 63;
    default: return 127;
    }
}

// by counts the operand's own registers: pairs of floats, or single whole numbers and constants.
void move_on(const Decoder& d, UsseOperand& o, int by, unsigned each = 2) {
    if (o.bank == Bank::Immediate)
        return;
    // The internal registers are whole ones of four channels, and move one by one.
    const bool single = o.bank == Bank::Constant || o.bank == Bank::Internal;
    const int reg = o.reg + by * static_cast<int>(single ? 1 : each);
    const int last = last_register(o.bank);
    if (reg < 0 || reg > last)
        d.unknown("a repeat that leaves its registers");
    o.reg = static_cast<std::uint8_t>(reg);
}

// What FB10 adds to the numbers of registers, until the next one: of the target and of the three operands' places.
struct Further {
    std::uint32_t target = 0, a = 0, b = 0, c = 0;
    bool operator==(const Further&) const = default;
};

// An instruction whose registers are further on than their numbers. Which ones it counts for is known from
// compiled programs, where a value is written under one number and read under another.
void go_further(const Decoder& d, UsseInstruction& i, const Further& by, unsigned repeat, bool several) {
    const std::uint32_t kind = d.high >> 27;
    const auto on = [&](UsseOperand& o, std::uint32_t more, unsigned each = 1) {
        if (!more || o.bank == Bank::Immediate || o.bank == Bank::Constant)
            return;
        if (o.index)
            d.unknown("registers that are further on than their numbers");
        move_on(d, o, static_cast<int>(more), each);
    };
    const bool words = i.from == UsseFormat::S32 || i.from == UsseFormat::U32 || i.from == UsseFormat::F32;
    if (i.operation == Operation::CompareMask && !by.target && !by.a && (!by.c || (words && repeat == 1))) {
        on(i.source[1], by.c);  // the first is the one that it names, whatever b is
        return;
    }
    if ((repeat > 1 && i.operation != Operation::Select) || i.repeat > 1 || several)
        d.unknown("registers that are further on than their numbers");
    if (i.operation == Operation::Select || i.operation == Operation::Mad32) {
        if (i.operation != Operation::Select && by.target)
            d.unknown("a target that is further on than its number");
        on(i.source[0], by.a);
        on(i.source[1], by.b);
        on(i.source[2], by.c);
        on(i.target, by.target);
    } else if (kind == 1 && i.to == UsseFormat::F32 && !by.a && !by.b && !by.c) {
        on(i.target, by.target, 2);  // floats count in pairs, also where there is one
    } else if (by.target) {
        d.unknown("a target that is further on than its number");
    } else if (i.operation == Operation::Move && i.from == UsseFormat::F32) {
        on(i.source[0], by.b, 2);
    } else if ((kind >= 0x0A && kind <= 0x0D) || (words && i.operation == Operation::Test)) {
        on(i.source[0], by.b);  // they have no a
        on(i.source[1], by.c);
    } else {
        d.unknown("registers that are further on than their numbers");
    }
}

// A 32-bit constant has two parts that are known.
void check_constants(const Decoder& d, const UsseInstruction& i) {
    // A pack of four floats takes its channels from the two parts of two registers.
    if (i.operation == Operation::Pack && i.from == UsseFormat::F32)
        return;
    const bool raw = i.operation >= Operation::And && i.operation <= Operation::ShiftRightSigned;
    const auto parts_used = [&]() -> unsigned {
        if (i.operation == Operation::Dot || i.operation == Operation::CompareMask)
            return (1u << i.channels) - 1;
        return i.single ? 1u : i.mask;
    };
    const unsigned used = parts_used();
    for (const UsseOperand& s : i.source) {
        for (unsigned c = 0; c < 4; c++) {
            if (s.bank == Bank::Constant && i.from == UsseFormat::F32 && !raw && (used >> c & 1) &&
                (s.swizzle[c] == 2 || s.swizzle[c] == 3))
                d.unknown("the third or fourth part of a constant");
        }
    }
}
// What works on whole registers, one by one, whatever its format says
bool of_registers(const UsseInstruction& i) {
    return (i.operation >= Operation::And && i.operation <= Operation::ShiftRightSigned) ||
           i.operation == Operation::Load || i.operation == Operation::Store;
}

// Puts an instruction, or both of a pair, into the program. One that names a register by an index
// register works on temporaries of its own, which others fill before it and take back after it.
void add(const Decoder& d, UsseProgram& out, std::array<UsseInstruction, 2> all, unsigned count) {
    std::vector<UsseInstruction> before;
    std::vector<UsseInstruction> after;
    for (unsigned k = 0; k < count; k++) {
        UsseInstruction& i = all[k];
        check_constants(d, i);
        if (!d.secondary && i.target.bank == Bank::Secondary && i.operation != Operation::Test)
            d.unknown("it changes what all pixels share");
        const std::array<UsseOperand*, 4> operands{&i.target, i.source.data(), &i.source[1], &i.source[2]};
        if (i.operation == Operation::Pack && i.from != UsseFormat::F32)
            i.source[1] = {};  // the same as the first
        const bool by_index = std::ranges::any_of(operands, [](const UsseOperand* o) { return o->index; });
        for (unsigned n = 0; n < operands.size(); n++) {
            UsseOperand& o = *operands[n];
            if (by_index && o.ten)
                d.unknown("10-bit fixed point beside a register that an index register names");
            if (!o.index && o.bank == Bank::Temporary && o.reg < kUsseRegisters)
                out.temporaries = std::max(out.temporaries, o.reg + 3u + i.repeat);
            if (!o.index)
                continue;
            UsseInstruction helper{};
            helper.when = i.when;
            helper.unless = i.unless;
            UsseOperand own;
            own.reg = static_cast<std::uint8_t>(kUsseGathered + 4 * (operands.size() * k + n));
            if (!n && o.index == kBothIndexes) {  // the first has it, the second gets it from there
                own.reg = o.reg;
                helper.operation = Operation::Or;
                helper.source[0] = own;
                helper.source[1].bank = Bank::Immediate;
                helper.target.reg = static_cast<std::uint8_t>(o.reg + 1);
                after.push_back(helper);
            } else {
                helper.operation = Operation::Gather;
                if (of_registers(i)) {
                    helper.channels = 1;
                } else {
                    helper.channels = i.from == UsseFormat::F32 || i.to == UsseFormat::F32 ? 4 : 2;
                }
                helper.source[0] = o;
                helper.source[0].negate = helper.source[0].absolute = false;
                helper.target = own;
                before.push_back(helper);
                if (!n) {
                    helper.operation = Operation::Scatter;
                    std::swap(helper.source[0], helper.target);
                    after.push_back(helper);
                }
            }
            o.bank = Bank::Temporary;
            o.reg = own.reg;
            o.index = 0;
        }
    }
    out.added += static_cast<unsigned>(before.size() + after.size());
    out.instructions.insert(out.instructions.end(), before.begin(), before.end());
    out.instructions.insert(out.instructions.end(), all.begin(), all.begin() + count);
    out.instructions.insert(out.instructions.end(), after.begin(), after.end());
}
}  // namespace

std::uint32_t usse_address(const CodeBases& bases, std::uint32_t program) {
    return bases[program & 15] + ((program >> 4) << 3 & 0x7F'FFFF);
}

UsseProgram read_usse(GpuView& memory, const CodeBases& bases, std::uint32_t program, bool secondary,
                      std::vector<UsseCode>* code) {
    UsseProgram out;
    std::uint32_t at = usse_address(bases, program);
    std::uint32_t next_phase = 0;
    constexpr unsigned kLongest = 4096;
    Steps steps;
    Further further;
    // Branches name an address, and more code follows an end that a branch goes past.
    std::unordered_map<std::uint32_t, std::uint32_t> number_of;
    std::vector<std::size_t> leave;  // the ends in the middle of this phase
    std::uint32_t furthest = 0;
    Tens tens = Tens::On;
    bool falls = true;                                // the last instruction goes on into this one
    std::unordered_map<std::uint32_t, Tens> tens_at;  // for those read, and where branches go to
    const auto finish = [&] {
        for (UsseInstruction& i : out.instructions) {
            out.splits |= i.when >= 0 || i.operation == Operation::Branch || i.operation == Operation::Kill;
            if (i.operation != Operation::Branch || i.with_next)
                continue;
            const auto found = number_of.find(i.offset);
            if (found == number_of.end())
                throw GpuUnknown("a shader that branches out of itself");
            i.offset = found->second;
        }
        out.primaries = 0;
        for (UsseInstruction& i : out.instructions) {
            if (i.operation == Operation::Branch)
                i.with_next = false;
            // The most that one instruction reads or writes from a register on, and more
            constexpr unsigned kReach = 16;
            for (const UsseOperand* o : {&i.target, i.source.data(), &i.source[1], &i.source[2]}) {
                if (o->index) {  // any of the bank
                    if (o->bank == Bank::Primary) {
                        out.primaries = kUsseRegisters;
                    } else if (o->bank == Bank::Temporary) {
                        out.temporaries = kUsseRegisters;
                    }
                } else if (o->bank == Bank::Primary) {
                    out.primaries = std::min(std::max(out.primaries, o->reg + i.repeat + kReach), kUsseRegisters);
                } else if (o->bank == Bank::Secondary && o->reg >= kUsseRegisters) {
                    if (o == &i.target || i.repeat > 1)
                        throw GpuUnknown("a shader that does more than read where it runs");
                    if (o->reg == UsseMachine::kSample) {
                        out.asks_sample = true;
                    } else if (o->reg == UsseMachine::kBack) {
                        out.asks_side = true;
                    } else {
                        out.asks_where = true;
                    }
                } else if (o->bank == Bank::Temporary && o->reg >= kUssePlace) {
                    if (o == &i.target || i.repeat > 1)
                        throw GpuUnknown("a shader that does more than read where a pixel is");
                    (o->reg == kUsseTile ? out.asks_tile : out.asks_place) = true;
                }
            }
            out.reaches |= i.operation == Operation::Gather || i.operation == Operation::Scatter ||
                           (i.operation == Operation::Load && !i.local);
            out.writes |= i.operation == Operation::Store && !i.local;
        }
        UsseMachine::prepare(out);
    };
    for (unsigned n = 0; n < kLongest; n++, at += 8) {
        number_of.emplace(at, static_cast<std::uint32_t>(out.instructions.size()));
        const auto words = asking(kAsksCode, [&] { return memory.words<2>(at); });
        if (code) {
            if (code->empty() || code->back().at + code->back().words.size() * 4 != at)
                code->push_back({at, {}});
            code->back().words.insert(code->back().words.end(), words.begin(), words.end());
        }
        if (const auto [there, first] = tens_at.try_emplace(at, tens); !first) {
            if (falls && there->second != tens)
                there->second = Tens::Unknown;
            tens = there->second;
        }
        falls = true;
        const Decoder d{words[1], words[0], at, secondary, tens};
        bool end = false;
        UsseInstruction i{};
        // What says how a program runs beside others, and what waits for a texture: here
        // every program has the processor for itself and nothing takes any time.
        constexpr std::uint32_t kNoCode = 0x0008'0000;  // in the head of a phase: it has no instructions of its own
        switch (d.high & ~(d.high >> 20 == 0xFA4 ? kNoCode : 0)) {
        case 0xFA44'0000:
        case 0xFA44'0100:  // the first of two, of which the first may kill
        case 0xFA44'2100:
        case 0xFA44'0800:  // the first is the shader itself, what blends comes for each sample
        case 0xFA44'2800:
        case 0xFA44'2000:  // for one pixel after the other: those that branch
            next_phase = bases[program & 15] + d.low * 8;
            if (d.high & kNoCode)
                at = next_phase - 8;
            continue;
        case 0xFA44'0700:  // the last
        case 0xFA44'2700:
            next_phase = 0;
            if (!(d.high & kNoCode))
                continue;
            finish();
            return out;
        case 0xF800'0140:
        case 0xF800'0940:
        case 0xF880'0140:
        case 0xF880'0940: continue;
        case 0xF804'0140: end = true; break;
        case 0xFB27'5000:  // the vertex, or the state, is complete
        case 0xFB27'4000:
            if (d.low != 0xA020'0000)
                d.unknown();
            end = true;
            break;
        default:
            if ((d.high & ~0x80Fu) == 0xF920'0000 || (d.high == 0x4883'0282 && d.low == 0xA00C'0000) ||
                (d.high == 0xE983'3084 && d.low == 0xA000'0000))
                continue;  // a wait; a test and a load that keep nothing
            if ((d.high & ~0x0004'0000u) == 0xFD10'0000 && !(d.low & ~0x100u)) {
                tens = d.low ? Tens::Unknown : Tens::Off;
                continue;
            }
            // The steps of repeats. The disassembler shows the same for both kinds.
            if (d.high >> 4 == 0xFA1'0000 || (d.high & ~0xFu) == 0xFA14'0000) {
                for (unsigned k = 0; k < 4; k++) {
                    steps.each[k] = static_cast<std::int8_t>(d.low >> (24 - 8 * k));
                    steps.listed[k] = d.high >> (3 - k) & 1;
                }
                continue;
            }
            if (d.high >> 16 == 0xFB10 || d.high >> 16 == 0xFB14) {
                further = {d.h(15, 4), d.h(3, 0) << 8 | d.low >> 24, d.l(23, 12), d.l(11, 0)};
                continue;
            }
            if ((d.high & ~0x600u) == 0xF930'0006 && d.low >> 16 == 0xF000) {  // kill
                const std::uint32_t how = d.h(10, 9);                          // none, !p0, !p1, p0
                i.operation = Operation::Kill;
                static constexpr std::int8_t kWhen[4] = {-1, 0, 1, 0};
                i.when = kWhen[how];
                i.unless = how == 1 || how == 2;
                out.instructions.push_back(i);
                continue;
            }
            // depthf. The two last operands are the registers with the state of the depth and the stencil, which
            // come behind the program's own values. The renderer has that state from the draw itself. With a
            // predicate it is also what discards: a pixel that does not come to it has no depth, and is not drawn.
            if ((d.high & ~0x0008'0604u) == 0xFB30'0000 && (d.low & ~0x001F'FFFFu) == 0xF000'0000 &&
                d.l(13, 7) == d.l(6, 0) && !(d.low & 1)) {
                const std::uint32_t how = d.h(10, 9);  // none, p0, p1
                if (how == 3)
                    d.unknown();
                i.operation = Operation::Depth;
                i.when = static_cast<std::int8_t>(static_cast<int>(how) - 1);
                i.from = UsseFormat::F32;
                i.source[0] = d.first_source(d.h(19), d.h(2), d.l(20, 14), false, true);
                add(d, out, {i}, 1);
                if (how) {
                    UsseInstruction rest{};
                    rest.operation = Operation::Kill;
                    rest.when = i.when;
                    rest.unless = true;
                    out.instructions.push_back(rest);
                }
                continue;
            }
            if ((d.high & 0xFF30'000C) ==
                0xFC20'0000) {  // bit 23 does not show in the disassembly  // 32 bits of a number into a register
                d.when(i, d.h(11, 9), 4);
                i.operation = Operation::Move;
                i.single = true;
                i.mask = 1;
                i.target = d.target(d.h(19), d.h(1, 0), d.l(27, 21), false);
                i.source[0].bank = Bank::Immediate;
                i.source[0].value = d.l(20, 0) | d.h(8, 4) << 21 | d.h(17, 12) << 26;
                if (i.target.index)
                    d.unknown("its target");
                add(d, out, {i}, 1);
                continue;
            }
            if ((d.high & 0xF87F'FFFF) == 0xF800'0040 && !(d.low >> 20)) {
                d.when(i, d.h(26, 24), 4);
                i.operation = Operation::Branch;
                i.offset = at + static_cast<std::uint32_t>(static_cast<std::int32_t>(d.low << 12) >> 12) * 8;
                furthest = std::max(furthest, i.offset);
                if (const auto [there, first] = tens_at.try_emplace(i.offset, tens); !first && there->second != tens) {
                    if (i.offset <= at)
                        d.unknown("back to where the meaning of registers was another");
                    there->second = Tens::Unknown;
                }
                falls = d.h(26, 24);
                out.instructions.push_back(i);
                continue;
            }
            UsseInstruction second{};
            unsigned repeat = 1;
            bool kept = false;
            switch (d.high >> 27) {
            case 0x00: d.mad(i); break;
            case 0x01:
            case 0x02: d.arithmetic(i, d.high >> 27 == 2); break;
            case 0x03:
                repeat = d.internal_mad(i);
                end = d.h(18);
                break;
            case 0x04:
            case 0x05: d.pair(i, second); break;
            case 0x06:
                d.complex(i);
                repeat = d.h(13, 12) + 1;
                end = d.h(18);
                break;
            case 0x07:
                d.move(i);
                repeat = d.h(13, 12) + 1;
                end = d.h(18);  // of a choice too: it is no part of the bank of what is tested
                break;
            case 0x08:
                d.pack(i);
                repeat = d.h(15, 12) + 1;
                end = d.h(18);
                break;
            case 0x0A:
            case 0x0B:
            case 0x0C:
            case 0x0D:
                d.bits(i);
                end = d.h(18);
                break;
            case 0x09: kept = d.test(i, second); break;
            case 0x0F:
                d.compare_mask(i);
                repeat = d.h(13, 12) + 1;
                if (repeat > 1 && i.from != UsseFormat::S32 && i.from != UsseFormat::U32)
                    d.unknown("a repeat of a mask of floats");
                break;
            case 0x13:
                d.mad_four(i);
                repeat = d.h(14, 12) + 1;
                end = d.h(18);
                break;
            case 0x14:
                d.mad_short(i);
                repeat = d.h(14, 12) + 1;
                end = d.h(18);
                break;
            case 0x15:
                d.mad_halves(i);
                repeat = d.h(14, 12) + 1;
                end = d.h(18);
                break;
            case 0x1A:
                d.mad_wide(i);
                repeat = d.h(14, 12) + 1;
                end = d.h(18);
                break;
            case 0x1D: d.load(i); break;
            case 0x1E:
                d.store(i);
                repeat = d.h(15, 12) + 1;
                break;
            case 0x10:
            case 0x11:
            case 0x12:
                d.blend(i);
                end = d.h(18);
                break;
            case 0x1C:
                d.texture(i);
                if (out.textures > 255)
                    d.unknown("too many textures");
                i.texture = static_cast<std::uint8_t>(out.textures++);
                break;
            default: d.unknown();
            }
            if (repeat > 1 && (i.from == UsseFormat::C10 || i.to == UsseFormat::C10 || i.target.ten))
                d.unknown("a repeat of 10-bit fixed point");
            // Bits and blends repeat in the machine, one register after the other, where that is all.
            const bool by_index = i.target.index || i.source[0].index || i.source[1].index || i.source[2].index;
            if (i.repeat > 1 && (!steps.plain() || by_index)) {
                repeat = i.repeat;
                i.repeat = 1;
            }
            for (unsigned k = 0; k < 4 && repeat == 1 && i.repeat == 1; k++) {
                if (steps.after(k, 0))
                    d.unknown("a list of steps for what does not repeat");
            }
            if (repeat > 1 && i.target.bank == Bank::Temporary && i.target.reg >= kUsseIndexes)
                d.unknown("a repeat into an index register");
            if (further != Further{})
                go_further(d, i, further, repeat, kept || i.with_next);
            if (i.with_next) {
                add(d, out, {i, second}, 2);
                continue;
            }
            if (kept) {  // worked out into a register of its own, copied, and tested there
                UsseInstruction copy = second;
                copy.operation = Operation::Move;
                copy.source = {i.source[0], {}, {}};
                second.target = i.source[0];
                add(d, out, {second}, 1);
                add(d, out, {copy}, 1);
                out.added += 2;
            }
            for (unsigned time = 0; time < repeat; time++) {
                UsseInstruction one = i;
                if (time && one.operation == Operation::Dot) {
                    if (d.h(16, 15) != 1)  // the next row
                        move_on(d, one.source[0], static_cast<int>(4 * time), 1);
                    if (d.h(16, 15))
                        move_on(d, one.source[1], static_cast<int>(time));
                    one.mask = static_cast<std::uint8_t>((one.mask << time | one.mask >> (4 - time)) & 15);
                } else if (repeat > 1 && one.operation != Operation::Dot) {
                    // Registers of floats are numbered in pairs, of whole numbers one by one.
                    const unsigned each =
                        !of_registers(one) && (one.from == UsseFormat::F32 || one.from == UsseFormat::F16) ? 2 : 1;
                    const bool stores = one.operation == Operation::Store;
                    const bool two = one.operation == Operation::CompareMask || one.operation == Operation::Pack ||
                                     of_registers(one);
                    if (!stores)
                        move_on(d, one.target, steps.after(0, time), one.operation == Operation::Pack ? 1 : each);
                    if (one.operation == Operation::Move || one.single) {
                        move_on(d, one.source[0], steps.after(2, time), each);
                    } else if (one.operation == Operation::Pack && one.from != UsseFormat::F32) {
                        move_on(d, one.source[0], steps.after(2, time), each);
                        one.source[1] = one.source[0];
                    } else if (two && !stores) {
                        move_on(d, one.source[0], steps.after(2, time), each);
                        move_on(d, one.source[1], steps.after(3, time), each);
                    } else if (one.operation == Operation::Blend) {  // the third is named in the first place
                        move_on(d, one.source[0], steps.after(2, time), 1);
                        move_on(d, one.source[1], steps.after(3, time), 1);
                        move_on(d, one.source[2], steps.after(1, time), 1);
                    } else {  // the steps of four bytes begin with what is added
                        for (unsigned k = 0; k < 3; k++) {
                            move_on(d, one.source[one.operation == Operation::MadFour ? (k + 2) % 3 : k],
                                    steps.after(k + 1, time), each);
                        }
                    }
                }
                add(d, out, {one}, 1);
            }
        }
        if (!end)
            continue;
        if (furthest > at) {
            UsseInstruction away{};
            away.operation = Operation::Branch;
            away.with_next = true;  // its place is filled in when the phase is complete
            leave.push_back(out.instructions.size());
            out.instructions.push_back(away);
            continue;
        }
        for (const std::size_t place : leave)
            out.instructions[place].offset = static_cast<std::uint32_t>(out.instructions.size());
        leave.clear();
        furthest = 0;
        if (!next_phase) {
            finish();
            return out;
        }
        at = next_phase - 8;
        next_phase = 0;
        tens = Tens::On;
    }
    throw GpuUnknown("a shader without an end");
}

}  // namespace vitaemu
