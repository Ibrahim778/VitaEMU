#include "hw/gpu/colours.h"

#include <algorithm>
#include <bit>
#include <cmath>

#include "hw/gpu/gpu_memory.h"
#include "hw/gpu/usse.h"

namespace vitaemu {

namespace {
using Way = ColourPacking::Way;

struct Format {
    std::uint32_t code;
    unsigned halves, swizzles;  // 16-bit floats in the registers, or 0: four bytes; and how many orders are known
    Way way;
    std::array<std::uint8_t, 4> bits;  // of red, green, blue and alpha
};
constexpr Format kFormats[] = {
    {0x3000'0000, 0, 2, Way::Fixed, {5, 6, 5, 0}},     {0x4000'0000, 0, 4, Way::Fixed, {5, 5, 5, 1}},
    {0x5000'0000, 0, 4, Way::Fixed, {4, 4, 4, 4}},     {0x6000'0000, 0, 1, Way::Fixed, {3, 3, 2, 8}},
    {0xA080'0000, 0, 2, Way::Fixed, {5, 5, 6, 0}},     {0x0200'0000, 4, 4, Way::Fixed, {8, 8, 8, 8}},
    {0x1200'0000, 4, 2, Way::Fixed, {8, 8, 8, 0}},     {0x3200'0000, 4, 2, Way::Fixed, {5, 6, 5, 0}},
    {0x4200'0000, 4, 4, Way::Fixed, {5, 5, 5, 1}},     {0x5200'0000, 4, 4, Way::Fixed, {4, 4, 4, 4}},
    {0x6200'0000, 4, 1, Way::Fixed, {3, 3, 2, 8}},     {0x6280'0000, 4, 4, Way::Fixed, {10, 10, 10, 2}},
    {0xA280'0000, 4, 2, Way::Signed, {5, 5, 6, 0}},    {0x4300'0000, 4, 4, Way::Floats, {10, 10, 10, 2}},
    {0x2300'0000, 4, 2, Way::Floats, {11, 11, 10, 0}}, {0x3300'0000, 4, 2, Way::Shared, {9, 9, 9, 5}},
};
constexpr std::uint32_t kOneByte = 0x8080'0000, kTwoBytes = 0xB080'0000;

constexpr bool is_number(std::uint32_t half) { return (half & 0x7FFF) <= 0x7C00; }

// The part of 0 to 1 that a 16-bit float is, in steps of 2 to the -bits; what lies between two is the one below.
std::uint32_t part(std::uint32_t half, unsigned bits) {
    const float v = from_half(half) * static_cast<float>(1u << bits);
    const std::uint32_t most = (1u << bits) - 1;
    if (!(v > 0))
        return 0;
    return v >= static_cast<float>(most) ? most : static_cast<std::uint32_t>(v);
}

// The part of -1 to 1 in five bits, of which the uppermost, the sign, is not there.
std::uint32_t signed_part(std::uint32_t half) {
    const float v = from_half(half) * 16;
    return is_number(half)
               ? static_cast<std::uint32_t>(static_cast<std::int32_t>(std::floor(std::clamp(v, -16.0f, 15.0f)))) & 15
               : 0;
}

std::uint32_t srgb(std::uint32_t half) {
    const float given = from_half(half);
    const double v = given > 0 ? std::min(given, 1.0f) : 0.0;
    const double curved = v <= 0.0031308 ? v * 12.92 : 1.055 * std::pow(v, 1 / 2.4) - 0.055;
    // NOLINTNEXTLINE(bugprone-incorrect-roundings): lround gives another number just below a half
    return static_cast<std::uint32_t>(curved * 255.0 + 0.5);
}

// The nine bits of one of three, which lose so many at the low end under an exponent that is shared
std::uint32_t mantissa_of(std::uint32_t half, unsigned lost) {
    if (half == 0x7C00)
        return 0x1FF;
    return lost < 12 ? ((half & 0x3FF) | 0x400) >> lost : 0;
}

// Red, green and blue with the largest exponent, even that of one below 0, which is 0 itself.
// Every one has its leading one, even 0. What is not a number is not there.
std::uint32_t shared(const std::array<std::uint32_t, 4>& raw, const std::array<std::uint8_t, 4>& order) {
    std::uint32_t exponent = 0;
    for (unsigned c = 0; c < 3; c++)
        exponent = is_number(raw[c]) ? std::max(exponent, raw[c] >> 10 & 31) : exponent;
    std::uint32_t out = (exponent ? std::min(exponent + 1, 31u) : 0) << 27;
    for (unsigned c = 0; c < 3; c++) {
        if ((raw[c] & 0x8000) || !is_number(raw[c]))
            continue;
        const unsigned lost = exponent - (raw[c] >> 10 & 31) + 2;
        out |= mantissa_of(raw[c], lost) << (9 * order[c]);
    }
    return out;
}

// A 16-bit float without its last bits and without a sign.
std::uint32_t shorter(std::uint32_t half, unsigned bits) {
    if (half & 0x8000)
        return 0;
    return is_number(half) ? half >> (15 - bits) : (1u << bits) - 1;
}

// Two 16-bit floats together, where too small ones are 0.
float together(std::uint32_t a, std::uint32_t b) {
    const auto large = [](std::uint32_t v) { return from_half(v & 0x7C00 ? v : v & 0x8000); };
    return large(a) + large(b);
}

// Such a sum with more to come. A larger one than there are numbers has the bits of none.
std::uint32_t added(std::uint32_t a, std::uint32_t b) {
    const float sum = together(a, b);
    return std::isfinite(sum) && std::abs(sum) > 65568.0f ? 0x7FFF : to_half(sum);
}

// The last sum, divided by 2 or 4 by its exponent alone, for which there may be one more than numbers have. The
// exponent is taken lower and the bits stay, even where none is left for them; the smallest one moves the bits,
// and the last of those is added again.
std::uint32_t added_and_divided(std::uint32_t a, std::uint32_t b, unsigned by) {
    const float whole = together(a, b);
    if (std::isnan(whole))
        return 0x7E00;
    if (!std::isfinite(whole) || std::abs(whole) >= 65520.0f)
        return to_half(std::ldexp(whole, -static_cast<int>(by)));
    const std::uint32_t sum = to_half(whole);
    const std::uint32_t exponent = sum >> 10 & 31;
    const std::uint32_t sign = sum & 0x8000;
    const std::uint32_t bits = sum & 0x3FF;
    if (exponent == 0)
        return sign;
    return exponent > 1 ? sum - (by << 10) : sign | (((bits | 0x400) >> by) + (bits & 1));
}
}  // namespace

std::uint32_t mean_of_samples(Channels channels, bool one_register, std::span<const std::uint32_t> samples) {
    const unsigned by = samples.size() == 4 ? 2 : 1;
    std::uint32_t out = 0;
    if (channels == Channels::Halves) {
        for (unsigned at = 0; at < 32; at += 16) {
            const auto of = [&](unsigned n) { return samples[n] >> at & 0xFFFF; };
            const std::uint32_t first = one_register ? of(0) : added(0, of(0));
            const auto mean = [&] {
                if (by == 1)
                    return added_and_divided(first, of(1), by);
                if (one_register)
                    return added_and_divided(added(first, of(1)), added(of(2), of(3)), by);
                return added_and_divided(added(added(first, of(1)), of(2)), of(3), by);
            };
            out |= mean() << at;
        }
        return out;
    }
    const unsigned bits = channels == Channels::Bytes || channels == Channels::SignedBytes ? 8 : 16;
    const bool negative = channels == Channels::SignedBytes || channels == Channels::SignedShorts;
    for (unsigned at = 0; at < 32; at += bits) {
        std::int32_t sum = 0;
        for (const std::uint32_t v : samples) {
            const std::uint32_t high = v << (32 - bits - at);
            sum += negative ? static_cast<std::int32_t>(high) >> (32 - bits)
                            : static_cast<std::int32_t>(high >> (32 - bits));
        }
        out |= (static_cast<std::uint32_t>(sum >> by) & ((1u << bits) - 1)) << at;
    }
    return out;
}

std::optional<ColourPacking> ColourPacking::of(std::uint32_t word, Gamma gamma, bool dither) {
    const std::uint32_t code = word & kFormat;
    const unsigned swizzle = (word & kSwizzle) >> 20;
    ColourPacking out;
    out.dither_ = dither;
    if (gamma != Gamma::None && (code == kOneByte || code == kTwoBytes)) {
        // One or two channels, which are 16-bit floats only then. The order knows of the first two alone.
        out.halves_ = 2;
        out.curved_ = gamma == Gamma::Both ? 2 : 1;
        out.bytes_ = code == kOneByte ? 1 : 2;
        out.bits_ = {8, static_cast<std::uint8_t>(code == kOneByte ? 0 : 8), 0, 0};
        out.order_ = code == kTwoBytes && (swizzle & 1) ? std::array<std::uint8_t, 4>{1, 0, 2, 3}
                                                        : std::array<std::uint8_t, 4>{0, 1, 2, 3};
        return out;
    }
    const Format* const format = std::ranges::find(kFormats, code, &Format::code);
    if (format == std::end(kFormats)) {
        if (gamma != Gamma::None)
            throw GpuUnknown("gamma for a picture of format " + std::to_string(word));
        return std::nullopt;
    }
    if (swizzle >= format->swizzles ||
        (gamma != Gamma::None && (!format->halves || format->way != Way::Fixed || format->bits[0] > 8)) ||
        (dither && format->bits[2] == 6)) {
        throw GpuUnknown("a picture of format " + std::to_string(word) + " with gamma " +
                         std::to_string(static_cast<int>(gamma)) + " and dither " + std::to_string(dither));
    }
    out.halves_ = format->halves;
    out.curved_ = gamma == Gamma::None ? 0 : 3;
    out.way_ = format->way;
    out.bits_ = format->bits;
    out.bytes_ = (out.bits_[0] + out.bits_[1] + out.bits_[2] + out.bits_[3]) / 8u;
    static constexpr std::array<std::uint8_t, 4> kOrders[4] = {{0, 1, 2, 3}, {2, 1, 0, 3}, {3, 2, 1, 0}, {3, 0, 1, 2}};
    out.order_ = kOrders[format->bits[0] == 3 ? !dither : swizzle];  // that one has blue first, unless it is dithered
    return out;
}

std::uint32_t ColourPacking::fixed(unsigned channel, std::uint32_t raw, unsigned x, unsigned y) const {
    const unsigned bits = bits_[channel];
    const bool dithered = dither_ && bits_[0] <= 6 && bits >= 2 && bits <= 6;
    const bool curved = channel < curved_;
    if (halves_ && !curved && !dithered)
        return part(raw, bits);
    std::uint32_t v = raw;  // in eight bits
    if (halves_)
        v = curved ? srgb(raw) : part(raw, 8);
    if (!dithered)
        return v >> (8 - bits);
    // Sixteen steps in a square of 4 x 4, which each channel has turned over in its own way
    static constexpr std::uint8_t kSteps[4][4] = {{5, 13, 7, 15}, {9, 1, 11, 3}, {6, 14, 4, 12}, {10, 2, 8, 0}};
    const std::uint32_t step = kSteps[(y ^ (channel >> 1)) & 3][(x ^ (channel & 1)) & 3];
    if (bits >= 4)
        return ((v + (step >> (bits - 4)) + 1) << (2 * bits - 8)) / ((1u << bits) + 1);
    return bits == 3 ? (v + 2 * step + 5) * 2 / 73 : (v + 4 * step + 21) / 85;
}

std::uint32_t ColourPacking::pack(std::uint32_t low, std::uint32_t high, unsigned x, unsigned y) const {
    std::array<std::uint32_t, 4> raw{};
    for (unsigned c = 0; c < 4; c++)
        raw[c] = halves_ ? (c < 2 ? low : high) >> (16 * (c & 1)) & 0xFFFF : low >> (8 * c) & 0xFF;
    if (way_ == Way::Shared)
        return shared(raw, order_);
    const auto packed = [&](unsigned c) {
        if (way_ == Way::Floats && c < 3)
            return shorter(raw[c], bits_[c]);
        if (way_ == Way::Signed && c < 2)
            return signed_part(raw[c]);
        return fixed(c, raw[c], x, y);
    };
    std::uint32_t out = 0;
    unsigned at = 0;
    for (const unsigned c : order_) {
        if (!bits_[c])
            continue;
        out |= packed(c) << at;
        at += bits_[c];
    }
    return out;
}

}  // namespace vitaemu
