#include "cpu/allegrex/vfpu_exact.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace vitaemu::vfpu_exact {

namespace {

constexpr std::uint32_t kSign = 0x80000000, kInfinity = 0x7F800000, kOne = 0x3F800000, kHidden = 0x800000;
constexpr double kLeast = 0x1p-126 - 0x1p-151;  // what is below this does not round up to the least normal number

unsigned exponent(std::uint32_t x) { return x >> 23 & 0xFF; }
std::uint32_t significand(std::uint32_t x) { return (x & 0x7FFFFF) | kHidden; }
std::uint32_t magnitude(std::uint32_t x) { return x & ~kSign; }
bool is_nan(std::uint32_t x) { return magnitude(x) > kInfinity; }
// A denormal is nothing.
float operand(std::uint32_t x) { return std::bit_cast<float>(exponent(x) ? x : x & kSign); }

template <typename F>
std::uint32_t rounded_once(std::uint32_t a, std::uint32_t b, const F& f) {
    const std::uint32_t sign = (a ^ b) & kSign;
    if (is_nan(a) || is_nan(b))
        return sign | kNan;
    const float x = operand(a);
    const float y = operand(b);
    const float z = f(x, y);
    if (std::isnan(z))
        return sign | kNan;
    if (std::fabs(z) <= 0x1p-126f && std::fabs(f(static_cast<double>(x), static_cast<double>(y))) < kLeast)
        return sign;
    return std::bit_cast<std::uint32_t>(z);
}

// A piece of a function: 128 of them make its range. With x the 16 bits below the piece's number the function is
// start + slope x / 2^17 + bend q / 2^9, q being the square of how far x is from the piece's middle, in 1/256.
struct Piece {
    std::int32_t start, slope, bend;
};
#include "cpu/allegrex/vfpu_tables.inc"

std::int32_t square(std::uint32_t x) {
    const std::int32_t from_middle = static_cast<std::int32_t>(x >> 6) - 512;
    return (from_middle * from_middle + 255) >> 8;
}
std::int32_t table_at(const Piece (&table)[128], std::uint32_t place) {
    const Piece& p = table[place >> 16 & 127];
    const std::uint32_t x = place & 0xFFFF;
    return p.start + static_cast<std::int32_t>(static_cast<std::int64_t>(p.slope) * x >> 17) +
           (p.bend * square(x) >> 9);
}

// A number with `point` bits after the point, cut to a single.
std::uint32_t single(std::uint64_t v, int point, bool negative) {
    const std::uint32_t sign = negative ? kSign : 0;
    if (!v)
        return sign;
    const int top = std::bit_width(v) - 1;
    const auto bits = static_cast<std::uint32_t>(top > 23 ? v >> (top - 23) : v << (23 - top));
    return sign | static_cast<std::uint32_t>(top - point + 127) << 23 | (bits & 0x7FFFFF);
}
// |x| in 1/2^23, cut. Below 256.
std::uint32_t fixed(std::uint32_t x) {
    const unsigned e = exponent(x);
    if (e < 104)
        return 0;
    return e < 127 ? significand(x) >> (127 - e) : significand(x) << (e - 127);
}
// How many of the bounds, which rise, are not above the number of a piece.
template <std::size_t N>
int bounds_passed(const std::uint32_t (&bounds)[N], std::uint32_t piece) {
    return static_cast<int>(std::ranges::upper_bound(bounds, piece) - std::begin(bounds));
}

// The sine of a / 2^23 quarter turns, a up to 2^23, in 1/2^28. The table goes down from a quarter turn, and each
// piece has as many bits as its largest value needs.
std::uint32_t sine_of(std::uint32_t a) {
    if (a == 0)
        return 0;
    if (a == kHidden)
        return 1u << 28;
    const std::uint32_t place = kHidden - a;
    static constexpr std::uint32_t kFewer[] = {86, 108, 118, 123, 126, 127};  // pieces from which a bit fewer
    const int less = bounds_passed(kFewer, place >> 16);
    const std::uint32_t v = static_cast<std::uint32_t>(table_at(k_sin, place)) & ~3u;
    return less < 5 ? v << (4 - less) : v >> (less - 4);
}
struct Angle {
    bool odd;             // whether two quarter turns are to be added
    std::uint32_t place;  // the rest, in 1/2^23 of a quarter turn
};
// Without the sign. A shifter of 32 places turns the angle: it comes round again for larger exponents.
Angle angle(std::uint32_t x) {
    const unsigned e = exponent(x);
    std::uint32_t v = 0;
    if (e < 127) {
        v = fixed(x);
    } else if (const unsigned by = e - 127; by < 32 || (by & 31) != 0) {
        v = significand(x) << (by & 31);
    }
    return {(v >> 24 & 1) != 0, v & 0xFFFFFF};
}

}  // namespace

std::uint32_t times(std::uint32_t a, std::uint32_t b) {
    return rounded_once(a, b, [](auto x, auto y) { return x * y; });
}
std::uint32_t over(std::uint32_t a, std::uint32_t b) {
    return rounded_once(a, b, [](auto x, auto y) { return x / y; });
}
std::uint32_t plus(std::uint32_t a, std::uint32_t b) {
    if (is_nan(a) || is_nan(b))
        return kNan;
    const float z = operand(a) + operand(b);
    const auto bits = std::bit_cast<std::uint32_t>(z);
    if (std::isnan(z))
        return kNan;
    return exponent(bits) ? bits : bits & kSign;
}

// Products keep two bits more than a single has, the lowest set if anything was cut off. They are moved to the largest
// one's exponent and cut again, added, and lose the two bits; only then the sum is rounded, to the nearest.
std::uint32_t dot(const Four& a, const Four& b) {
    struct Term {
        std::uint32_t bits = 0;
        int exponent = 0;
    } terms[4];
    int largest = 0;
    std::uint32_t endless = 0;  // the infinity that is among them
    for (int i = 0; i < 4; i++) {
        const unsigned ea = exponent(a[i]);
        const unsigned eb = exponent(b[i]);
        const std::uint32_t sign = (a[i] ^ b[i]) & kSign;
        if (ea == 255 || eb == 255) {
            if (is_nan(a[i]) || is_nan(b[i]) || !ea || !eb || (endless && endless != (sign | kInfinity)))
                return kNan;
            endless = sign | kInfinity;
        } else if (ea && eb) {
            const std::uint64_t product = std::uint64_t{significand(a[i])} * significand(b[i]);
            terms[i] = {static_cast<std::uint32_t>(product >> 21) | ((product & 0x1FFFFF) != 0),
                        static_cast<int>(ea + eb)};
            largest = std::max(largest, terms[i].exponent);
        }
    }
    if (endless)
        return endless;
    std::int32_t sum = 0;
    for (int i = 0; i < 4; i++) {
        const auto part = static_cast<std::int32_t>(terms[i].bits >> std::min(largest - terms[i].exponent, 31));
        sum += (a[i] ^ b[i]) & kSign ? -part : part;
    }
    const std::uint32_t sign = sum < 0 ? kSign : 0;
    std::uint32_t m = static_cast<std::uint32_t>(std::abs(sum)) >> 2;
    if (!m)
        return sign;
    int more = std::bit_width(m) - 24;
    if (more > 0) {
        const std::uint32_t rest = m & ((1u << more) - 1);
        const std::uint32_t half = 1u << (more - 1);
        m >>= more;
        m += rest > half || (rest == half && (m & 1));
        if (m == 1u << 24) {
            m >>= 1;
            more++;
        }
    } else {
        m <<= -more;
    }
    const int e = largest - 127 + more;
    if (e >= 255)
        return sign | kInfinity;
    if (e <= 0)
        return sign;
    return sign | static_cast<std::uint32_t>(e) << 23 | (m & 0x7FFFFF);
}

// The three have a place in their table that is the number itself, and an exponent beside it. The lowest two bits of
// a result are always 0.
std::uint32_t reciprocal(std::uint32_t x) {
    const std::uint32_t a = magnitude(x);
    const std::uint32_t sign = x & kSign;
    if (a < kHidden)
        return sign | kInfinity;
    if (a > 0x7E800000)
        return sign | (is_nan(x) ? kNan : 0);
    return (static_cast<std::uint32_t>(table_at(k_rcp, x)) + 0x7E000000 - (x & 0xFF800000)) & ~3u;
}
std::uint32_t root(std::uint32_t x) {
    if (magnitude(x) < kHidden)
        return 0;
    if (x >= kInfinity)
        return x == kInfinity ? x : kNan;
    const std::uint32_t half = (x + kHidden) >> 1;
    return (static_cast<std::uint32_t>(table_at(k_sqrt, half)) + 0x1F000000 + (half & 0x7F800000)) & ~3u;
}
std::uint32_t reciprocal_root(std::uint32_t x) {
    if (magnitude(x) < kHidden)
        return (x & kSign) | kInfinity;
    if (x >= kInfinity)
        return x == kInfinity ? 0 : (x & kSign) | kNan;
    const std::uint32_t half = (x + kHidden) >> 1;
    return (static_cast<std::uint32_t>(table_at(k_rsqrt, half)) + 0x5E800000 - (half & 0x7F800000)) & ~3u;
}

std::uint32_t power(std::uint32_t x) {
    const std::uint32_t a = magnitude(x);
    const bool negative = (x & kSign) != 0;
    if (a < kHidden)
        return kOne;
    if (is_nan(x))
        return kNan;
    if (a >= (negative ? 0x42FC0000u : 0x43000000u))  // 126 and 128
        return negative ? 0 : kInfinity;
    const std::uint32_t v = negative ? ~fixed(x) : fixed(x);
    const std::uint32_t rest = v & 0x7FFFFF;
    const std::uint32_t more =
        rest ? ((0x3F000000 + static_cast<std::uint32_t>(table_at(k_exp2, rest))) & ~3u) - kOne : 0;
    return kOne + (v & 0xFF800000) + more;
}

// The exponent and the table's value, in 1/2^41. The larger the exponent, the fewer bits the pieces have.
std::uint32_t logarithm(std::uint32_t x) {
    if (magnitude(x) < kHidden)
        return kSign | kInfinity;
    if (x >= kInfinity)
        return x == kInfinity ? x : kNan;
    const int whole = static_cast<int>(exponent(x)) - 127;
    int fewer = 7;
    if (whole >= 0)
        fewer = whole < 2 ? 0 : std::bit_width(static_cast<unsigned>(whole)) - 1;
    const Piece& p = k_log2[x >> 16 & 127];
    const std::int32_t low = (1 << fewer) - 1;
    const std::int32_t bend = p.bend < 0 ? -(-p.bend & ~low) : p.bend & ~low;
    const std::int32_t first = (p.start + 2 * (p.bend - bend)) & ~low;
    const std::int32_t bent = (bend * square(x & 0xFFFF) >> 9) & ~low;
    const std::int32_t slope = p.slope & ~(4 * low + 3);
    const std::int64_t v =
        (static_cast<std::int64_t>(first) + bent) * (1 << 17) + static_cast<std::int64_t>(slope) * (x & 0xFFFF);
    const std::int64_t cut = ~((std::int64_t{1} << (19 + fewer)) - 1);
    const std::int64_t sum = whole * (std::int64_t{1} << 41) + (whole < 0 ? -(-v & cut) : v & cut);
    return single(static_cast<std::uint64_t>(std::abs(sum)), 41, whole < 0);
}

std::uint32_t sine(std::uint32_t x) {
    if (exponent(x) == 255)
        return (x & kSign) | kNan;
    const auto [odd, place] = angle(x);
    return single(sine_of(place > kHidden ? 2 * kHidden - place : place), 28, odd != ((x & kSign) != 0));
}
std::uint32_t cosine(std::uint32_t x) {
    if (exponent(x) == 255)
        return kNan;
    const auto [odd, place] = angle(x);
    const bool past = place >= kHidden;
    return single(sine_of(past ? place - kHidden : kHidden - place), 28, odd != past);
}

// In 1/2^30. The last pieces' bends do not fit their bits and are of the wrong sign there, on a PSP too.
std::uint32_t arcsine(std::uint32_t x) {
    if (magnitude(x) > kOne)
        return (x & kSign) | kNan;
    const std::uint32_t place = fixed(x);
    const std::uint32_t piece = place >> 16;
    std::uint32_t v = place ? 1u << 30 : 0;
    if (place && place != kHidden) {
        v = static_cast<std::uint32_t>(table_at(k_asin, place)) & (piece ? ~3u : ~1u);
        static constexpr std::uint32_t kLarger[] = {2, 4, 7, 13, 25, 49, 91};  // pieces from which one more
        const int e = bounds_passed(kLarger, piece);
        v = e ? v << (e - 1) : v >> 1;
    }
    return single(v, 30, (x & kSign) != 0);
}

// ---- random numbers: the sum of a congruential generator, one of shifts and one that adds what it had before

void start(Random& state) {
    for (int i = 0; i < 8; i++)
        state[i] = kOne | (i < 4 ? 1u << i : 0);
}
void seed(Random& state, std::uint32_t value) {
    for (int i = 0; i < 8; i++)
        state[i] = kOne | (value >> (i < 4 ? 0 : 16) & 0xFFFF) | (value >> (4 * i) & 15) << 16;
}
std::uint32_t draw(Random& state) {
    std::uint32_t word[4];
    std::uint32_t carried = 0;
    for (int i = 0; i < 4; i++)
        word[i] = (state[i] & 0xFFFF) | state[i + 4] << 16;
    for (int i = 0; i < 8; i++)
        carried |= (state[i] >> 16 & 15) << (4 * i);
    auto& [a, b, c, d] = word;
    a = 69069 * a + 1;
    b ^= b << 13;
    b ^= b >> 17;
    b ^= b << 5;
    const std::uint32_t next = 2 * d + c + carried;
    carried = static_cast<std::uint32_t>((std::uint64_t{c} + (d >> 1) + carried) >> 32);
    c = d;
    d = next;
    for (int i = 0; i < 8; i++)
        state[i] = kOne | (word[i & 3] >> (i < 4 ? 0 : 16) & 0xFFFF) | (carried >> (4 * i) & 15) << 16;
    return a + b + d;
}

}  // namespace vitaemu::vfpu_exact
