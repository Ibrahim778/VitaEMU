#include "cpu/mep/ivc2.h"

#include <algorithm>
#include <bit>
#include <cstdint>
#include <limits>
#include <type_traits>

namespace vitaemu {
namespace {

using u8 = std::uint8_t;
using s8 = std::int8_t;
using u16 = std::uint16_t;
using s16 = std::int16_t;
using u32 = std::uint32_t;
using s32 = std::int32_t;
using u64 = std::uint64_t;
using s64 = std::int64_t;

template <class T>
constexpr int kLanes = 8 / static_cast<int>(sizeof(T));
template <class T>
constexpr int kBits = 8 * static_cast<int>(sizeof(T));

template <class T>
constexpr T lane(u64 v, int i) {
    return static_cast<T>(v >> (i * kBits<T>));
}
template <class T>
constexpr u64 place(s64 v, int i) {
    return static_cast<u64>(static_cast<std::make_unsigned_t<T>>(v)) << (i * kBits<T>);
}
// Each element of the result from the elements at the same place in q and p.
template <class T, class F>
u64 each(u64 q, u64 p, F f) {
    u64 r = 0;
    for (int i = 0; i < kLanes<T>; i++)
        r |= place<T>(static_cast<s64>(f(static_cast<s64>(lane<T>(q, i)), static_cast<s64>(lane<T>(p, i)))), i);
    return r;
}
// Elements twice as wide, from the upper or the lower half of q and p.
template <class From, class To, class F>
u64 widen(u64 q, u64 p, bool upper, F f) {
    const int first = upper ? kLanes<To> : 0;
    u64 r = 0;
    for (int i = 0; i < kLanes<To>; i++) {
        r |= place<To>(
            static_cast<s64>(f(static_cast<s64>(lane<From>(q, first + i)), static_cast<s64>(lane<From>(p, first + i)))),
            i);
    }
    return r;
}
template <class T>
constexpr s64 clamp_to(s64 v) {
    return std::clamp(v, s64{std::numeric_limits<T>::min()}, s64{std::numeric_limits<T>::max()});
}
// q's elements narrowed into the upper half, p's into the lower.
template <class From, class To>
u64 pack(u64 q, u64 p) {
    u64 r = 0;
    for (int i = 0; i < kLanes<From>; i++)
        r |= place<To>(clamp_to<To>(lane<From>(p, i)), i) | place<To>(clamp_to<To>(lane<From>(q, i)), i + kLanes<From>);
    return r;
}
// Elements of q and p in turn, p's first, from the upper or the lower half.
template <class T>
u64 interleave(u64 q, u64 p, bool upper) {
    const int first = upper ? kLanes<T> / 2 : 0;
    u64 r = 0;
    for (int i = 0; i < kLanes<T> / 2; i++)
        r |= place<T>(lane<T>(p, first + i), 2 * i) | place<T>(lane<T>(q, first + i), 2 * i + 1);
    return r;
}
template <class T>
u64 broadcast(u64 q) {
    return each<T>(q, 0, [q](s64, s64) { return static_cast<s64>(lane<T>(q, 0)); });
}
// Sums of neighbours in q, in elements of type To, zero above them.
template <class From, class To>
u64 pair_sums(u64 q) {
    u64 r = 0;
    for (int i = 0; i < kLanes<From> / 2; i++)
        r |= place<To>(static_cast<s64>(lane<From>(q, 2 * i)) + lane<From>(q, 2 * i + 1), i);
    return r;
}
// The even elements of q, widened.
template <class From, class To>
u64 widen_every(u64 q) {
    u64 r = 0;
    for (int i = 0; i < kLanes<To>; i++)
        r |= place<To>(lane<From>(q, i * static_cast<int>(sizeof(To) / sizeof(From))), i);
    return r;
}
template <class T>
int leading_same(T v) {  // zero bits above the highest set bit
    return std::countl_zero(static_cast<std::make_unsigned_t<T>>(v));
}
template <class T>
int redundant_signs(T v) {
    return leading_same<T>(v < 0 ? static_cast<T>(~v) : v) - 1;
}

// q followed below by p, moved up by whole bytes; the upper 64 bits of that.
constexpr u64 funnel(u64 q, u64 p, unsigned bytes) {
    bytes &= 7;
    return bytes ? q << (8 * bytes) | p >> (64 - 8 * bytes) : q;
}

// The comparison numbers shared by cpcmp, cpacmp and cpocmp: which elements hold, as
// one bit for every byte. -1: no such comparison.
template <class T, class F>
int holds(u64 q, u64 p, F f) {
    int bits = 0;
    const int width = static_cast<int>(sizeof(T));
    const int ones = (1 << width) - 1;
    for (int i = 0; i < kLanes<T>; i++) {
        if (f(lane<T>(q, i), lane<T>(p, i)))
            bits |= ones << (i * width);
    }
    return bits;
}
template <class F>
int compare_signed(unsigned type, u64 q, u64 p, F f) {
    switch (type) {
    case 1: return holds<s8>(q, p, f);
    case 3: return holds<s16>(q, p, f);
    case 5: return holds<s32>(q, p, f);
    default: return -1;
    }
}
template <class F>
int compare_ordered(unsigned type, u64 q, u64 p, F f) {
    switch (type) {
    case 0: return holds<u8>(q, p, f);
    case 4: return holds<u32>(q, p, f);
    default: return compare_signed(type, q, p, f);
    }
}
int compare(unsigned which, u64 q, u64 p) {
    const unsigned type = which & 7;
    switch (which >> 3) {
    case 0: return compare_signed(type, q, p, [](auto a, auto b) { return a == b; });
    case 1: return compare_signed(type, q, p, [](auto a, auto b) { return a != b; });
    case 2: return compare_ordered(type, q, p, [](auto a, auto b) { return a > b; });
    default: return compare_ordered(type, q, p, [](auto a, auto b) { return a >= b; });
    }
}

// Gathers what one operation does.
struct Work {
    const Ivc2& unit;
    Ivc2::Writes& out;
    unsigned o = 0;
    bool first = false;  // the first slot: accumulator set 0 and its flags
    u32 overflow = 0;    // accumulators that overflowed
    u32 saturation = 0;  // elements of the result that were limited, a bit for each byte

    u32 acc(int i) const { return unit.control[(first ? Ivc2::kAcc0 : Ivc2::kAcc1) + static_cast<unsigned>(i)]; }
    s64 acc64(int i) const { return static_cast<s64>(static_cast<u64>(acc(i + 1)) << 32 | acc(i)); }
    void result(u64 v) {
        out.reg = static_cast<int>(o);
        out.value = v;
    }
    void set_acc(int i, s64 v) {
        out.set_control((first ? Ivc2::kAcc0 : Ivc2::kAcc1) + static_cast<unsigned>(i), static_cast<u32>(v));
    }
    void add_acc(int i, s64 v) {
        const s64 sum = static_cast<s64>(static_cast<s32>(acc(i))) + v;
        if (sum != static_cast<s32>(sum))
            overflow |= 1u << i;
        set_acc(i, sum);
    }
    void set_acc64(int i, u64 v) {
        set_acc(i, static_cast<s64>(v & 0xFFFFFFFF));
        set_acc(i + 1, static_cast<s64>(v >> 32));
    }
    void put(int i, s64 v, bool accumulate) {
        if (accumulate) {
            add_acc(i, v);
        } else {
            set_acc(i, v);
        }
    }

    // One value for every element into the accumulators: type 0 and 1 eight bytes
    // (unsigned, signed), 2 and 3 four halfwords into the upper or the lower four.
    template <class F>
    void into_acc(unsigned type, u64 q, u64 p, bool accumulate, F f) {
        if (type < 2) {
            for (int i = 0; i < 8; i++) {
                put(i, type ? f(s64{lane<s8>(q, i)}, s64{lane<s8>(p, i)}) : f(s64{lane<u8>(q, i)}, s64{lane<u8>(p, i)}),
                    accumulate);
            }
            return;
        }
        for (int i = 0; i < 4; i++)
            put(type == 2 ? i + 4 : i, f(s64{lane<s16>(q, i)}, s64{lane<s16>(p, i)}), accumulate);
    }

    template <class T>
    u64 clamped(u64 q, u64 p, s64 (*f)(s64, s64)) {
        u64 r = 0;
        for (int i = 0; i < kLanes<T>; i++) {
            const s64 v = f(lane<T>(q, i), lane<T>(p, i));
            const s64 c = clamp_to<T>(v);
            if (c != v)
                saturation |= ((1u << sizeof(T)) - 1) << (i * static_cast<int>(sizeof(T)));
            r |= place<T>(c, i);
        }
        return r;
    }
    template <class T>
    u64 shifted_clamped(u64 q, unsigned amount) {
        u64 r = 0;
        for (int i = 0; i < kLanes<T>; i++) {
            const s64 v = static_cast<s64>(lane<T>(q, i)) << amount;
            const s64 c = clamp_to<T>(v);
            if (c != v)
                saturation |= ((1u << sizeof(T)) - 1) << (i * static_cast<int>(sizeof(T)));
            r |= place<T>(c, i);
        }
        return r;
    }

    void finish() {
        // These flags stay set until the program clears them.
        if (saturation) {
            const unsigned n = first ? Ivc2::kCofr0 : Ivc2::kCofr1;
            out.set_control(n, unit.control[n] | saturation);
        }
        if (overflow) {
            const unsigned n = first ? Ivc2::kCofa0 : Ivc2::kCofa1;
            out.set_control(n, unit.control[n] | overflow);
        }
    }
};

template <class T>
u64 shift_by(unsigned kind, u64 q, u64 amounts, bool own) {  // kind: 0 right, 1 right signed, 2 left
    u64 r = 0;
    for (int i = 0; i < kLanes<T>; i++) {
        const unsigned n = static_cast<unsigned>(own ? lane<T>(amounts, i) : static_cast<T>(amounts)) & (kBits<T> - 1);
        const T v = lane<T>(q, i);
        const u64 bits = static_cast<std::make_unsigned_t<T>>(v);
        const auto moved = [&] {
            if (kind == 0)
                return bits >> n;
            if (kind == 1)
                return static_cast<u64>(static_cast<s64>(static_cast<std::make_signed_t<T>>(v)) >> n);
            return bits << n;
        };
        r |= place<T>(static_cast<s64>(moved()), i);
    }
    return r;
}
// type: 0 byte, 1 halfword, 2 word, 3 the whole register
u64 shift(unsigned kind, unsigned type, u64 q, u64 amounts, bool own) {
    switch (type) {
    case 0: return shift_by<s8>(kind, q, amounts, own);
    case 1: return shift_by<s16>(kind, q, amounts, own);
    case 2: return shift_by<s32>(kind, q, amounts, own);
    default: return shift_by<s64>(kind, q, amounts, false);
    }
}

// op 0x10: one operand, which operation in the p field.
bool one_operand(unsigned which, u64 q, u64& r) {
    const auto magnitude = [](s64 a, s64) { return a < 0 ? -a : a; };
    switch (which) {
    case 0x00: r = q; return true;
    case 0x01: r = each<s8>(q, 0, magnitude); return true;
    case 0x02: r = each<s16>(q, 0, magnitude); return true;
    case 0x03: r = each<s32>(q, 0, magnitude); return true;
    case 0x04: r = each<s16>(q, 0, [](s64 a, s64) { return s64{leading_same(static_cast<s16>(a))}; }); return true;
    case 0x05: r = each<s32>(q, 0, [](s64 a, s64) { return s64{leading_same(static_cast<s32>(a))}; }); return true;
    case 0x06: r = each<s16>(q, 0, [](s64 a, s64) { return s64{redundant_signs(static_cast<s16>(a))}; }); return true;
    case 0x07: r = each<s32>(q, 0, [](s64 a, s64) { return s64{redundant_signs(static_cast<s32>(a))}; }); return true;
    case 0x08: r = pair_sums<u8, s16>(q); return true;
    case 0x09: r = pair_sums<s8, s16>(q); return true;
    case 0x0A: r = pair_sums<s16, s16>(q); return true;
    case 0x0B: r = pair_sums<s32, s32>(q); return true;
    case 0x0D: r = broadcast<u8>(q); return true;
    case 0x0E: r = broadcast<u16>(q); return true;
    case 0x0F: r = broadcast<u32>(q); return true;
    default: break;
    }
    const auto same = [](s64 a, s64) { return a; };
    switch (which) {
    case 0x10: r = widen<u8, s16>(q, 0, true, same); return true;
    case 0x11: r = widen<s8, s16>(q, 0, true, same); return true;
    case 0x12: r = widen<u16, s32>(q, 0, true, same); return true;
    case 0x13: r = widen<s16, s32>(q, 0, true, same); return true;
    case 0x14: r = widen<u8, s16>(q, 0, false, same); return true;
    case 0x15: r = widen<s8, s16>(q, 0, false, same); return true;
    case 0x16: r = widen<u16, s32>(q, 0, false, same); return true;
    case 0x17: r = widen<s16, s32>(q, 0, false, same); return true;
    case 0x18: r = widen_every<u8, s16>(q); return true;
    case 0x19: r = widen_every<s8, s16>(q); return true;
    case 0x1A: r = q & 0xFFFFFFFF; return true;
    case 0x1B: r = static_cast<u64>(static_cast<s64>(static_cast<s32>(q))); return true;
    case 0x1C: r = widen_every<u8, s32>(q); return true;
    case 0x1D: r = widen_every<s8, s32>(q); return true;
    case 0x1E: r = widen_every<u16, s32>(q); return true;
    case 0x1F: r = widen_every<s16, s32>(q); return true;
    default: return false;  // 0x0C, a count of matches, is not used by anything seen
    }
}

// op 0x14: three operands, which operation in the immediate field.
bool three_operands(Work& w, unsigned which, u64 q, u64 p) {
    const auto add = [](s64 a, s64 b) { return a + b; };
    const auto sub = [](s64 a, s64 b) { return a - b; };
    const auto average = [](s64 a, s64 b) { return (a + b + 1) >> 1; };
    const auto half = [](s64 a, s64 b) { return (a + b) >> 1; };
    const auto distance = [](s64 a, s64 b) { return a > b ? a - b : b - a; };
    const auto larger = [](s64 a, s64 b) { return a > b ? a : b; };
    const auto smaller = [](s64 a, s64 b) { return a < b ? a : b; };
    u64 r = 0;
    switch (which) {
    case 0x03: r = q + p; break;
    case 0x04: r = each<s8>(q, p, sub); break;
    case 0x05: r = each<s16>(q, p, sub); break;
    case 0x06: r = each<s32>(q, p, sub); break;
    case 0x07: r = q - p; break;
    case 0x0A: r = w.clamped<s16>(q, p, add); break;
    case 0x0B: r = w.clamped<s32>(q, p, add); break;
    case 0x0E: r = w.clamped<s16>(q, p, sub); break;
    case 0x0F: r = w.clamped<s32>(q, p, sub); break;
    case 0x10: r = widen<u8, s16>(q, p, true, add); break;
    case 0x11: r = widen<s8, s16>(q, p, true, add); break;
    case 0x12: r = widen<u8, s16>(q, p, false, add); break;
    case 0x13: r = widen<s8, s16>(q, p, false, add); break;
    case 0x14: r = widen<u8, s16>(q, p, true, sub); break;
    case 0x15: r = widen<s8, s16>(q, p, true, sub); break;
    case 0x16: r = widen<u8, s16>(q, p, false, sub); break;
    case 0x17: r = widen<s8, s16>(q, p, false, sub); break;
    case 0x18: r = each<u8>(q, p, average); break;
    case 0x19: r = each<s8>(q, p, average); break;
    case 0x1A: r = each<s16>(q, p, average); break;
    case 0x1B: r = each<s32>(q, p, average); break;
    case 0x1C: r = each<u8>(q, p, half); break;
    case 0x1D: r = each<s8>(q, p, half); break;
    case 0x1E: r = each<s16>(q, p, half); break;
    case 0x1F: r = each<s32>(q, p, half); break;
    case 0x20: r = each<u8>(q, p, distance); break;
    case 0x21: r = each<s8>(q, p, distance); break;
    case 0x22: r = each<s16>(q, p, distance); break;
    case 0x24: r = q & p; break;
    case 0x25: r = q | p; break;
    case 0x26: r = ~(q | p); break;
    case 0x27: r = q ^ p; break;
    case 0x28:
    case 0x29:
    case 0x2A:
    case 0x2B: {
        // Not in the published description. Venezia's programs load control registers 8 to
        // 11 with constants whose digits are byte numbers before they use these four, and
        // every use fits a free choice of eight bytes out of the sixteen of p (0 to 7) and
        // q (8 to 15), digit by digit from the lowest (docs/STANDINS.md, 119).
        const u32 pick = w.unit.control[Ivc2::kShuffle0 + (which & 3)];
        for (int i = 0; i < 8; i++) {
            const unsigned n = pick >> (4 * i) & 15;
            r |= u64{lane<u8>(n < 8 ? p : q, static_cast<int>(n & 7))} << (8 * i);
        }
        break;
    }
    case 0x2C: r = pack<s16, u8>(q, p); break;
    case 0x2D: r = pack<s16, s8>(q, p); break;
    case 0x2F: r = pack<s32, s16>(q, p); break;
    case 0x30: r = each<u8>(q, p, larger); break;
    case 0x31: r = each<s8>(q, p, larger); break;
    case 0x33: r = each<s16>(q, p, larger); break;
    case 0x34: r = each<u32>(q, p, larger); break;
    case 0x35: r = each<s32>(q, p, larger); break;
    case 0x38: r = each<u8>(q, p, smaller); break;
    case 0x39: r = each<s8>(q, p, smaller); break;
    case 0x3B: r = each<s16>(q, p, smaller); break;
    case 0x3C: r = each<u32>(q, p, smaller); break;
    case 0x3D: r = each<s32>(q, p, smaller); break;
    case 0x5A: r = w.shifted_clamped<s16>(q, static_cast<unsigned>(p) & 15); break;
    case 0x5C: r = w.shifted_clamped<s32>(q, static_cast<unsigned>(p) & 31); break;
    default: {
        // 0x40, 0x48, 0x50: right, right signed, left; then the element, and whether every
        // element has an amount of its own.
        const unsigned kind = (which >> 3) - 8;
        const unsigned type = which >> 1 & 3;
        const bool own = which & 1;
        if (which < 0x40 || which > 0x56 || (type == 3 && own))
            return false;
        r = shift(kind, type, q, p, own);
        break;
    }
    }
    w.result(r);
    return true;
}

// op 0x15: a register and an immediate, which operation in the p field.
bool with_immediate(Work& w, unsigned which, u64 q, unsigned imm) {
    const unsigned type = which & 3;
    const unsigned amount = imm & ((8u << type) - 1);
    if (which < 0x0C) {
        w.result(shift(which >> 2, type, q, amount, false));
        return true;
    }
    switch (which) {
    case 0x0D: w.result(w.shifted_clamped<s16>(q, amount)); return true;
    case 0x0E: w.result(w.shifted_clamped<s32>(q, amount)); return true;
    case 0x10:
    case 0x11:
    case 0x12:
    case 0x13: {
        // Clips to an unsigned (0x10, 0x12) or a signed number of so many bits; 0 bits: 0.
        const unsigned bits = imm & (which < 0x12 ? 31 : 63);
        const bool with_sign = which & 1;
        const s64 top = bits ? static_cast<s64>((u64{1} << (with_sign ? bits - 1 : bits)) - 1) : 0;
        const s64 bottom = with_sign && bits ? -top - 1 : 0;
        const auto clip = [top, bottom](s64 a, s64) { return std::clamp(a, bottom, top); };
        w.result(which < 0x12 ? each<s32>(q, 0, clip) : static_cast<u64>(clip(static_cast<s64>(q), 0)));
        return true;
    }
    default: return false;
    }
}

// op 0x18: sums, differences and distances into the accumulators.
bool into_accumulators(Work& w, u64 q, u64 p) {
    const unsigned which = w.o;
    if (which < 0x18) {
        const bool accumulate = which & 4;
        switch (which >> 3) {
        case 0: w.into_acc(which & 3, q, p, accumulate, [](s64 a, s64 b) { return a + b; }); break;
        case 1: w.into_acc(which & 3, q, p, accumulate, [](s64 a, s64 b) { return a - b; }); break;
        default: w.into_acc(which & 3, q, p, accumulate, [](s64 a, s64 b) { return a > b ? a - b : b - a; }); break;
        }
        return true;
    }
    switch (which) {
    case 0x1B:
        for (int i = 0; i < 4; i++) {
            w.set_acc(i + 4, lane<s16>(q, i));
            w.set_acc(i, lane<s16>(p, i));
        }
        return true;
    case 0x1C:
    case 0x1D: {
        const int base = which == 0x1C ? 4 : 0;
        w.set_acc64(base + 2, q);
        w.set_acc64(base, p);
        return true;
    }
    default: return false;
    }
}

// op 0x19: out of the accumulators, between the two sets, and shifts of a set.
bool from_accumulators(Work& w, unsigned q_number, unsigned p, u64 q) {
    const auto words = [&](int low, int high) { w.result(u64{w.acc(high)} << 32 | w.acc(low)); };
    if (p >= 0x18) {
        if (p == 0x1B || p == 0x1F || (p < 0x1B ? w.o : q_number) != 0)
            return false;
        const unsigned amount = p < 0x1B ? static_cast<unsigned>(q) & 31 : w.o;
        const auto shifted = [&](u32 v) -> s64 {
            switch (p & 3) {
            case 0: return v >> amount;
            case 1: return static_cast<s64>(static_cast<s32>(v)) >> amount;
            default: return v << amount;
            }
        };
        for (int i = 0; i < 8; i++)
            w.set_acc(i, shifted(w.acc(i)));
        return true;
    }
    if (q_number != 0 || (p >= 0x10 && w.o != 0))
        return false;
    u64 r = 0;
    switch (p) {
    case 0x01:
        for (int i = 0; i < 8; i++)
            r |= place<s8>(w.acc(i), i);
        break;
    case 0x02:
    case 0x03:
        for (int i = 0; i < 4; i++)
            r |= place<s16>(w.acc(p == 2 ? i + 4 : i), i);
        break;
    case 0x04: words(6, 7); return true;
    case 0x05: words(4, 5); return true;
    case 0x06: words(2, 3); return true;
    case 0x07: words(0, 1); return true;
    case 0x08:
    case 0x09:
        for (int i = 0; i < 8; i++) {
            const s64 v = static_cast<s32>(w.acc(i));
            r |= place<s8>(p == 8 ? clamp_to<u8>(v) : clamp_to<s8>(v), i);
        }
        break;
    case 0x0A:
    case 0x0B:
        for (int i = 0; i < 4; i++)
            r |= place<s16>(clamp_to<s16>(static_cast<s32>(w.acc(p == 0x0A ? i + 4 : i))), i);
        break;
    case 0x0C:
    case 0x0D: {
        const int base = p == 0x0C ? 4 : 0;
        r = place<s32>(clamp_to<s32>(w.acc64(base)), 0) | place<s32>(clamp_to<s32>(w.acc64(base + 2)), 1);
        break;
    }
    case 0x0E: words(5, 7); return true;
    case 0x0F: words(1, 3); return true;
    case 0x10:
    case 0x11:
    case 0x12: {
        if (p == 0x12 && w.first)
            return false;
        const unsigned mine = w.first ? Ivc2::kAcc0 : Ivc2::kAcc1;
        const unsigned other = w.first ? Ivc2::kAcc1 : Ivc2::kAcc0;
        for (unsigned i = 0; i < 8; i++) {  // the sum of the sets, a copy of the other set, an exchange
            const u32 here = w.unit.control[mine + i];
            const u32 there = w.unit.control[other + i];
            w.out.set_control(mine + i, p == 0x10 ? here + there : there);
            if (p == 0x12)
                w.out.set_control(other + i, here);
        }
        return true;
    }
    default: return false;
    }
    w.result(r);
    return true;
}

// op 0x1E: products into accumulator set 1, which kind in the immediate field: 0 plain,
// 2 and 3 doubled and limited (fractions), 1 limited but not doubled. Halfwords of kind 1
// are described in a way that contradicts itself, nothing seen uses them, and they count
// as reserved.
bool products(Work& w, unsigned kind, u64 q, u64 p) {
    const unsigned which = w.o;
    const unsigned type = which & 3;
    const auto product = [](s64 a, s64 b) { return a * b; };
    const auto square = [](s64 a, s64 b) { return (a - b) * (a - b); };
    if (which < 0x0C || !(which & 4)) {  // eight bytes or four halfwords
        if (kind == 2 && (which == 0x0A || which == 0x0B)) {
            w.into_acc(type, q, p, false, [](s64 a, s64 b) { return clamp_to<s32>(2 * a * b); });
            return true;
        }
        if (kind == 3 && (which & 0x16) == 0x12) {
            for (int i = 0; i < 4; i++) {
                const int at = type == 2 ? i + 4 : i;
                const s64 v = clamp_to<s32>(2 * s64{lane<s16>(q, i)} * lane<s16>(p, i));
                const s64 before = static_cast<s32>(w.acc(at));
                const s64 after = which & 8 ? before - v : before + v;
                if (clamp_to<s32>(after) != after)
                    w.overflow |= 1u << at;
                w.set_acc(at, clamp_to<s32>(after));
            }
            return true;
        }
        if (kind != 0)
            return false;
        switch (which) {
        case 0x00:
        case 0x01: w.into_acc(type, q, p, false, square); return true;
        case 0x04:
        case 0x05: w.into_acc(type, q, p, true, square); return true;
        case 0x08:
        case 0x09:
        case 0x0A:
        case 0x0B: w.into_acc(type, q, p, false, product); return true;
        case 0x10:
        case 0x11:
        case 0x12:
        case 0x13: w.into_acc(type, q, p, true, product); return true;
        case 0x1A:
        case 0x1B: w.into_acc(type, q, p, true, [](s64 a, s64 b) { return -(a * b); }); return true;
        default: return false;
        }
    }
    // Two products of words, 64 bits each, in the upper or the lower four accumulators:
    // 0x0C.. set, 0x14.. add, 0x1C.. subtract.
    const unsigned what = which >> 3;
    const bool with_sign = which & 2;
    if (kind != 0 && !(with_sign && kind <= 3 && (kind == 2) == (what == 1)))
        return false;
    for (int i = 0; i < 2; i++) {
        const int at = (which & 1 ? 0 : 4) + 2 * i;
        const u32 a = lane<u32>(q, i);
        const u32 b = lane<u32>(p, i);
        u64 v = with_sign ? static_cast<u64>(s64{static_cast<s32>(a)} * static_cast<s32>(b)) : u64{a} * b;
        bool limited = false;
        if (kind >= 2) {
            limited = a == 0x80000000 && b == 0x80000000;
            v = limited ? 0x7FFFFFFF'FFFFFFFF : v << 1;
        }
        if (what != 1) {
            const u64 before = static_cast<u64>(w.acc64(at));
            const u64 after = what == 2 ? before + v : before - v;
            const u64 crossed = what == 2 ? (before ^ after) & (v ^ after) : (before ^ v) & (before ^ after);
            v = after;
            if (with_sign && crossed >> 63) {
                limited = true;
                if (kind != 0)
                    v = before >> 63 ? 0x80000000'00000000 : 0x7FFFFFFF'FFFFFFFF;
            }
        }
        if (limited)
            w.overflow |= 3u << at;
        w.set_acc64(at, v);
    }
    return true;
}

}  // namespace

bool Ivc2::work_out(Slot slot, std::uint32_t insn, const std::uint32_t* gpr, Writes& out) const {
    if (insn == 0)
        return true;
    const unsigned imm = insn >> 20;
    const unsigned op = insn >> 15 & 31;
    const unsigned qn = insn >> 10 & 31;
    const unsigned pn = insn >> 5 & 31;
    const unsigned o = insn & 31;
    const s64 simm = s64{static_cast<s8>(imm)};
    const bool first = slot == Slot::P0 || slot == Slot::P0Short;

    // Moves between the core's registers and these. In a bundle they are in the long first
    // slot only: nnnn mmmm 1111 000h 0000 then N, and which of the four.
    if ((insn >> 8 & 0xFEF) == 0xF00 && slot == Slot::P0) {
        const unsigned low = insn >> 24;
        const unsigned m = insn >> 20 & 15;
        const bool upper = insn & 0x1000;
        const bool out_of = insn & 0x10;
        if (insn & 0xF)
            return false;
        if (insn & 0x20) {
            const unsigned n = (insn >> 6 & 3) << 4 | low;
            const bool known = n < 32 && n != 2 && n != 3 && !(n >= 12 && n < 15);
            if (upper || !known)
                return false;
            if (out_of) {
                out.gpr = static_cast<int>(m);
                out.gpr_value = control[n];
            } else {
                u32 kept = 0xFFFFFFFF;
                if (n == kCsar0 || n == kCsar1) {
                    kept = 7;
                } else if (n == kCc) {
                    kept = 0xFF;
                }
                out.set_control(n, gpr[m] & kept);
            }
            return true;
        }
        if (insn & 0x40)
            return false;
        const unsigned n = (insn >> 7 & 1) << 4 | low;
        if (out_of) {
            out.gpr = static_cast<int>(m);
            out.gpr_value = static_cast<u32>(upper ? reg[n] >> 32 : reg[n]);
        } else {
            out.reg = static_cast<int>(n);
            out.value = upper ? u64{gpr[m]} << 32 | (reg[n] & 0xFFFFFFFF) : (reg[n] & ~u64{0xFFFFFFFF}) | gpr[m];
        }
        return true;
    }

    // Which slot has which operations.
    const bool long_only =
        op == 0x08 || op == 0x13 || op == 0x14 || op == 0x15 || op == 0x17 || (op == 0x16 && pn >> 3);
    if (slot == Slot::P0Short && (long_only || imm))
        return false;
    if (slot == Slot::P0 && !long_only)
        return false;

    const u64 q = reg[qn];
    const u64 p = reg[pn];
    Work w{*this, out, o, first};
    const auto add = [](s64 a, s64 b) { return a + b; };
    bool known = true;
    switch (op) {
    case 0x01:
        known = !imm;
        w.result(each<s8>(q, p, add));
        break;
    case 0x02:
        known = !imm;
        w.result(each<s16>(q, p, add));
        break;
    case 0x03:
        known = !imm;
        w.result(each<s32>(q, p, add));
        break;
    case 0x04: {
        known = !imm;
        u64 r = 0;
        for (int i = 0; i < 8; i++)
            r |= u64{lane<u8>(control[kCc] >> i & 1 ? q : p, i)} << (8 * i);
        w.result(r);
        break;
    }
    case 0x05:
        known = !imm;
        w.result(interleave<u8>(q, p, true));
        break;
    case 0x06:
        known = !imm;
        w.result(interleave<u16>(q, p, true));
        break;
    case 0x07:
        known = !imm;
        w.result(interleave<u32>(q, p, true));
        break;
    case 0x08: w.result(funnel(q, p, imm)); break;
    case 0x09:
        known = !imm;
        w.result(interleave<u8>(q, p, false));
        break;
    case 0x0A:
        known = !imm;
        w.result(interleave<u16>(q, p, false));
        break;
    case 0x0B:
        known = !imm;
        w.result(interleave<u32>(q, p, false));
        break;
    case 0x0C:
        known = !imm;
        w.result(funnel(q, p, control[kCsar0]));
        break;
    case 0x0D:
        known = !imm;
        w.result(funnel(q, p, control[kCsar1]));
        break;
    case 0x10: {
        u64 r = 0;
        if (pn == 0x0C) {
            // Counts the flags into the bytes of q itself (docs/STANDINS.md, 121).
            for (int i = 0; i < 8; i++)
                r |= u64{static_cast<u8>(lane<u8>(q, i) + (control[kCc] >> i & 1))} << (8 * i);
            known = !imm && !o;
            w.result(r);
            out.reg = static_cast<int>(qn);
            break;
        }
        known = !imm && one_operand(pn, q, r);
        w.result(r);
        break;
    }
    case 0x11: {
        // The description has only 0, 1 and 15 here. Venezia's MP3 decoder sets the shuffles'
        // registers this way too.
        const unsigned n = pn & 15;
        const bool shuffle = n >= kShuffle0 && n < kShuffle0 + 4;
        known = !imm && (n == kCsar0 || n == kCc || n == kCsar1 || shuffle) && (pn & 16 ? o : qn) == 0;
        if (pn & 16) {
            u32 kept = n == kCc ? 0xFF : 7;
            if (shuffle)
                kept = 0xFFFFFFFF;
            out.set_control(n, static_cast<u32>(q) & kept);
        } else {
            w.result(control[n]);
        }
        break;
    }
    case 0x12: {
        // Number 0 is not "equal": a byte's bit is set when neither operand is zero there.
        const int bits = o ? compare(o, q, p) : holds<u8>(q, p, [](auto a, auto b) { return a && b; });
        known = !imm && bits >= 0;
        out.set_control(kCc, static_cast<u32>(bits));
        break;
    }
    case 0x13: {
        const int bits = o ? compare(o, q, p) : -1;
        known = imm < 2 && bits >= 0;
        out.set_control(kCc, imm ? control[kCc] | static_cast<u32>(bits) : control[kCc] & static_cast<u32>(bits));
        break;
    }
    case 0x14: known = three_operands(w, imm, q, p); break;
    case 0x15: known = with_immediate(w, pn, q, imm); break;
    case 0x16:
    case 0x17: {
        const unsigned how = insn >> 8 & 3;
        const u32 value = (imm << 8 & 0xFF00) | (insn & 0xFF);
        const u64 with_sign = static_cast<u64>(static_cast<s64>(static_cast<s16>(value)));
        w.o = qn;
        if (op == 0x16) {
            known = how < 2 && (how || !imm);
            w.result(how ? broadcast<u16>(value) : broadcast<u8>(value));
        } else {
            const auto whole = [&]() -> u64 {
                switch (how) {
                case 0: return broadcast<u32>(value);
                case 1: return broadcast<u32>(with_sign);
                case 2: return value;
                default: return with_sign;
                }
            };
            w.result(whole());
        }
        break;
    }
    case 0x18: known = !imm && into_accumulators(w, q, p); break;
    case 0x19: known = !imm && from_accumulators(w, qn, pn, q); break;
    case 0x1C:
    case 0x1D:
        known = !first;
        w.into_acc(o >> 3, funnel(q, p, o & 7), 0, op == 0x1D, [simm](s64 a, s64) { return a * simm; });
        break;
    case 0x1E: known = !first && products(w, imm, q, p); break;
    case 0x1F:
        if (o < 0x10) {
            const u64 v = funnel(q, p, control[o & 8 ? kCsar1 : kCsar0]);
            const s64 by = first ? 1 : simm;
            w.into_acc(o & 3, v, 0, o & 4, [by](s64 a, s64) { return a * by; });
        } else {
            known = !first && o < 0x18;
            w.into_acc(o & 3, q, p, o & 4, [simm](s64 a, s64 b) { return (a + b) * simm; });
        }
        break;
    default: known = false; break;
    }
    if (!known)
        return false;
    w.finish();
    return true;
}

void Ivc2::commit(const Writes& writes, std::uint32_t* gpr) {
    if (writes.reg >= 0)
        reg[writes.reg] = writes.value;
    if (writes.gpr >= 0)
        gpr[writes.gpr] = writes.gpr_value;
    for (unsigned i = 0; i < writes.controls; i++)
        control[writes.control[i].number] = writes.control[i].value;
}

bool Ivc2::from_core_form(std::uint32_t first, std::uint32_t second, Slot& slot, std::uint32_t& insn) {
    // 1111 xxxooooo 0111 fffffqqqqqppppp e
    const unsigned top = first >> 4 & 0xFF;
    const unsigned x = top >> 5;
    const unsigned o = top & 31;
    const unsigned f = second >> 11;
    const unsigned q = second >> 6 & 31;
    const unsigned p = second >> 1 & 31;
    const bool e = second & 1;
    const auto make = [&](unsigned imm, unsigned op, unsigned qq, unsigned pp, unsigned oo) {
        insn = imm << 20 | op << 15 | qq << 10 | pp << 5 | oo;
        return true;
    };
    if ((second & 0xFEF0) == 0xF000) {
        // Moves to and from the core's registers, 1111 nnnn mmmm 0111 1111 000h 0000 kkkk:
        // the same fields in the first slot, in other places.
        slot = Slot::P0;
        insn = top << 20 | (0xF00 | (second >> 8 & 1) << 4) << 8 | (second & 15) << 4;
        return true;
    }
    slot = Slot::P1;
    if (e) {
        switch (f) {
        case 0x00:
            if (top < 0x18)
                return make(0, 0x18, q, p, top);
            return (top == 0x20 || top == 0x22 || top == 0x23) && make(0, 0x18, q, p, top == 0x20 ? 0x1B : top - 6);
        case 0x01: return x < 4 && make(x, 0x1E, q, p, o);
        case 0x02: return p == 0 && top < 3 && make(0, 0x19, q, 0x18 + top, 0);
        case 0x03: return !q && !p && top >> 6 < 3 && make(0, 0x19, 0, 0x1C + (top >> 6), o);
        case 0x04:
            if (x || q || p == 1 || (p >= 8 && p < 16) || p >= 24)
                return false;
            if (p == 0)
                return make(0, 0x19, 0, 1, o);
            return make(0, 0x19, 0, p < 8 ? p : p - 8, o);
        default: return false;
        }
    }
    switch (f) {
    case 0x00: return x < 3 ? make(0, 1 + x, q, p, o) : make(x, 0x14, q, p, o);
    case 0x01:
        if (x < 4)
            return make(0x24 + x, 0x14, q, p, o);
        return x != 5 && make(0, x == 4 ? 4 : 0x0C + (x & 1), q, p, o);
    case 0x02: return (x & 3) != 3 && make(0, 5 + x, q, p, o);
    case 0x03: return x != 6 && make(0x28 + x, 0x14, q, p, o);
    case 0x04:
    case 0x05:
    case 0x06: return x < 7 && make(0x40 + (f - 4) * 8 + x, 0x14, q, p, o);
    case 0x07: return (x == 2 || x == 4) && make(0x58 + x, 0x14, q, p, o);
    case 0x08: return (x & 2) && make(8 + x, 0x14, q, p, o);
    case 0x09:
    case 0x0A: return make(0x10 + (f - 9) * 8 + x, 0x14, q, p, o);
    case 0x0B: return x < 3 && make(0x20 + x, 0x14, q, p, o);
    case 0x0C:
    case 0x0D: return x < 6 && x != 2 && make(0x30 + (f - 12) * 8 + x, 0x14, q, p, o);
    case 0x10: return !x && make(0, 0x11, q, p, o);
    case 0x11: return !x && make(0, 0x10, q, p, o);
    case 0x12: return x < 3 && make(x == 2, x ? 0x13 : 0x12, q, p, o);
    case 0x14:
    case 0x15:
    case 0x16:
    case 0x17: {
        const unsigned type = top >> 6;
        if (f == 0x17 && (type == 0 || type == 3))
            return false;
        return make(top & 0x3F, 0x15, p, (f - 0x14) * 4 + type, q);
    }
    case 0x18: return make(top & 0x3F, 0x15, p, 0x10 + (top >> 6), q);
    case 0x19: {
        // An 8-bit immediate: bytes, then (from 2) halfwords, words and the whole
        // register, without a sign and with one.
        const unsigned value = p & 1 ? static_cast<unsigned>(static_cast<u16>(static_cast<s8>(top))) : top;
        if (p == 0) {
            insn = 0x16u << 15 | q << 10 | top;
        } else if (p >= 2 && p < 8) {
            insn =
                value >> 8 << 20 | (p < 4 ? 0x16u : 0x17u) << 15 | q << 10 | (p < 4 ? 1 : p - 4) << 8 | (value & 0xFF);
        } else {
            return false;
        }
        return true;
    }
    case 0x1D: return make(x, 0x08, q, p, o);
    default: return false;
    }
}

}  // namespace vitaemu
