#include "core/ram_gate.h"
#include "hw/gpu/texture.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <utility>

#include "hw/gpu/usse.h"

#if defined(_M_X64) || defined(__x86_64__)
#include <immintrin.h>
#include <intrin.h>
#define VITAEMU_AVX2 1
#endif

namespace vitaemu {

// The bits of x and y are taken in turns, y first, for as long as both have some.
std::size_t swizzled(unsigned x, unsigned y, unsigned width, unsigned height) {
    const unsigned shared = static_cast<unsigned>(std::countr_zero(std::min(width, height)));
    std::size_t at = 0;
    for (unsigned n = 0; n < shared; n++)
        at |= static_cast<std::size_t>((y >> n & 1) | (x >> n & 1) << 1) << (2 * n);
    return at | static_cast<std::size_t>((width > height ? x : y) >> shared) << (2 * shared);
}

namespace {
std::string hex(std::uint32_t v) {
    char text[16];
    std::snprintf(text, sizeof text, "0x%x", static_cast<unsigned>(v));
    return text;
}

enum class Layout { Swizzled = 0, Linear = 3, Tiled = 4, Strided = 6 };
enum Format : std::uint32_t {
    kU8 = 0x00, kS8, kU4444, kU8332, kU1555, kU565, kS5S5U6, kU8U8, kS8S8, kU16, kS16, kF16, kU8888, kS8888, kU2101010,
    kU16U16, kS16S16, kF16F16, kF32, kF32M, kX8S8S8U8, kX8U24, kU32 = 0x17, kS32, kSe5M999, kF11F11F10, kF16x4, kU16x4,
    kS16x4, kF32F32, kU32U32,
    kPvrt2 = 0x80, kPvrt4, kPvrtII2, kPvrtII4, kBc1 = 0x85, kBc2, kBc3, kUbc4, kSbc4, kUbc5, kSbc5,
    kYuv420P2 = 0x90, kYuv420, kYuv422, kP4 = 0x94, kP8, kU888 = 0x98, kS888, kF101010,
};

struct Info {
    unsigned bits;      // of a pixel, or of a block
    unsigned channels;  // how many the swizzle puts in their places
    bool gamma;         // can be turned from sRGB
    unsigned wide = 1, high = 1;  // the pixels of a block
};

Info info_of(std::uint32_t format) {
    switch (format) {
    case kU8: return {8, 1, true};
    case kS8: return {8, 1, false};
    case kU4444: case kU8332: case kU1555: return {16, 4, true};
    case kU565: return {16, 3, true};
    case kS5S5U6: return {16, 3, false};
    case kU8U8: return {16, 2, true};
    case kS8S8: return {16, 2, false};
    case kU16: case kS16: case kF16: return {16, 1, false};
    case kU8888: return {32, 4, true};
    case kS8888: case kU2101010: case kF101010: return {32, 4, false};
    case kU16U16: case kS16S16: case kF16F16: case kX8U24: return {32, 2, false};
    case kF32: case kF32M: case kU32: case kS32: return {32, 1, false};
    case kX8S8S8U8: case kSe5M999: case kF11F11F10: return {32, 3, false};
    case kF16x4: case kU16x4: case kS16x4: return {64, 4, false};
    case kF32F32: case kU32U32: return {64, 2, false};
    case kPvrt2: case kPvrtII2: return {64, 4, true, 8, 4};
    case kPvrt4: case kPvrtII4: return {64, 4, true, 4, 4};
    case kBc1: return {64, 4, true, 4, 4};
    case kBc2: case kBc3: return {128, 4, true, 4, 4};
    case kUbc4: return {64, 1, true, 4, 4};
    case kSbc4: return {64, 1, false, 4, 4};
    case kUbc5: return {128, 2, true, 4, 4};
    case kSbc5: return {128, 2, false, 4, 4};
    case kYuv420P2: case kYuv420: return {12, 3, false};  // with its share of the other planes
    case kYuv422: return {16, 3, false};
    case kP4: return {4, 4, true};
    case kP8: return {8, 4, true};
    case kU888: return {24, 3, true};
    case kS888: return {24, 3, false};
    default:
        throw GpuUnknown("a texture of format " + hex(format));
    }
}

bool planar(std::uint32_t format) { return format == kYuv420 || format == kYuv420P2; }
bool yuv(std::uint32_t format) { return planar(format) || format == kYuv422; }
bool pvrt(std::uint32_t format) { return format >= kPvrt2 && format <= kPvrtII4; }
bool blocky(std::uint32_t format) { return pvrt(format) || (format >= kBc1 && format <= kSbc5); }
bool words_of_32(std::uint32_t format) {
    return format == kF32 || format == kF32M || format == kX8U24 || format == kU32 || format == kS32 || format == kF32F32 || format == kU32U32;
}

struct Shape {
    Layout layout;
    std::uint32_t format, swizzle, at, palette;
    unsigned width, height, stride;  // stride in pixels, or in blocks
    unsigned pot_width, pot_height;  // what the places in memory are counted in: powers of 2 that hold the picture
    unsigned bits, channels, wide, high;
    unsigned gamma;       // which channels are turned from sRGB: 0 none, 1 red or red, green and blue, 3 red and green
    bool normalize;       // whole numbers are read as 0 to 1 (or -1 to 1), else as they are
    bool cube, bordered;
    bool tight;           // made with a count of no copies at all: nothing is padded out to powers of 2
    std::size_t size;     // of the pixels of one level of one face
    std::size_t step;     // from one level to the next
    unsigned levels;      // the picture itself and its smaller copies
};

unsigned blocks_of(unsigned pixels, unsigned each) { return (pixels + each - 1) / each; }

// The pixel, or the block, that lies x blocks across and y down.
std::size_t place(const Shape& s, unsigned x, unsigned y) {
    switch (s.layout) {
    case Layout::Swizzled:
        return swizzled(x, y, std::max(s.pot_width / s.wide, 1u), std::max(s.pot_height / s.high, 1u));
    case Layout::Tiled:
        return (std::size_t{x / 32} + std::size_t{y / 32} * ((s.width + 31) / 32)) * 1024 + (y % 32) * 32 + x % 32;
    default:
        return std::size_t{y} * s.stride + x;
    }
}

std::uint32_t rgba(unsigned r, unsigned g, unsigned b, unsigned a) { return r | g << 8 | b << 16 | a << 24; }
unsigned wider(unsigned value, unsigned bits) {  // to 8 bits
    return bits == 1   ? value * 255
           : bits == 2 ? value * 85
           : bits == 3 ? value << 5 | value << 2 | value >> 1
           : bits == 4 ? value * 17
           : bits == 5 ? value << 3 | value >> 2
                       : value << 2 | value >> 4;
}

// Four channels, the lowest first, as the swizzle orders them.
std::uint32_t four(std::uint32_t swizzle, const unsigned (&c)[4]) {
    switch (swizzle) {
    case 0:
        return rgba(c[0], c[1], c[2], c[3]);
    case 1:
        return rgba(c[2], c[1], c[0], c[3]);
    case 2:
        return rgba(c[3], c[2], c[1], c[0]);
    case 3:
        return rgba(c[1], c[2], c[3], c[0]);
    case 4:
        return rgba(c[0], c[1], c[2], 255);
    case 5:
        return rgba(c[2], c[1], c[0], 255);
    case 6:
        return rgba(c[3], c[2], c[1], 255);
    default:
        return rgba(c[1], c[2], c[3], 255);
    }
}

std::uint32_t colour(std::uint32_t format, std::uint32_t swizzle, std::uint32_t raw) {
    switch (format) {
    case kU8888:
        return four(swizzle, {raw & 255, raw >> 8 & 255, raw >> 16 & 255, raw >> 24});
    case kU4444:
        return four(swizzle, {wider(raw & 15, 4), wider(raw >> 4 & 15, 4), wider(raw >> 8 & 15, 4), wider(raw >> 12 & 15, 4)});
    case kU1555:
        if (swizzle == 2 || swizzle == 3 || swizzle > 5)  // the single bit is the lowest one
            return four(swizzle, {wider(raw & 1, 1), wider(raw >> 1 & 31, 5), wider(raw >> 6 & 31, 5), wider(raw >> 11 & 31, 5)});
        return four(swizzle, {wider(raw & 31, 5), wider(raw >> 5 & 31, 5), wider(raw >> 10 & 31, 5), wider(raw >> 15 & 1, 1)});
    case kU565:
        return four(swizzle == 0 ? 4 : 5, {wider(raw & 31, 5), wider(raw >> 5 & 63, 6), wider(raw >> 11 & 31, 5), 255});
    case kU888:
        return four(swizzle == 0 ? 4 : 5, {raw & 255, raw >> 8 & 255, raw >> 16 & 255, 255});
    case kU8332:  // alpha, red, green, blue from the top: its only order
        return four(1, {wider(raw & 3, 2), wider(raw >> 2 & 7, 3), wider(raw >> 5 & 7, 3), raw >> 8 & 255});
    case kU8: {
        const unsigned v = raw & 255;
        switch (swizzle) {
        case 0:
        case 1:
            return rgba(v, 0, 0, 0);
        case 2:
            return rgba(v, 255, 255, 255);
        case 3:
            return rgba(v, v, v, v);
        case 4:
            return rgba(v, v, v, 0);
        case 5:
            return rgba(v, v, v, 255);
        case 6:
            return rgba(0, 0, 0, v);
        default:
            return rgba(255, 255, 255, v);
        }
    }
    case kBc1:
    case kBc2:
    case kBc3:
    case kPvrt2:
    case kPvrt4:
    case kPvrtII2:
    case kPvrtII4:  // taken apart already; only the alpha can be left out
        return swizzle == 4 ? raw | 0xFF00'0000 : raw;
    case kUbc4:
        return colour(kU8, swizzle, raw);
    case kUbc5:
        return colour(kU8U8, swizzle, raw);
    default: {  // kU8U8
        const unsigned r = raw & 255, g = raw >> 8 & 255;
        switch (swizzle) {
        case 0:
        case 1:
            return rgba(r, g, 0, 0);
        case 2:
            return rgba(r, r, r, g);
        case 3:
            return rgba(g, g, g, r);
        case 4:
            return rgba(r, g, r, g);
        case 5:
            return rgba(g, r, 0, 0);
        default:
            throw GpuUnknown("the order " + std::to_string(swizzle) + " of a texture's two channels");
        }
    }
    }
}

std::uint32_t little(const std::uint8_t* b, unsigned bytes) {
    std::uint32_t v = 0;
    for (unsigned n = 0; n < bytes; n++)
        v |= static_cast<std::uint32_t>(b[n]) << (8 * n);
    return v;
}

// The values as the swizzle places them in red, green, blue and alpha. one: a value of 1.
std::array<float, 4> arranged(unsigned channels, std::uint32_t swizzle, const float (&c)[4], float one) {
    const float x = c[0], y = c[1];
    switch (channels) {
    case 1:
        switch (swizzle) {
        case 0:
        case 1:
            return {x, 0, 0, 0};
        case 2:
            return {x, one, one, one};
        case 3:
            return {x, x, x, x};
        case 4:
            return {x, x, x, 0};
        case 5:
            return {x, x, x, one};
        case 6:
            return {0, 0, 0, x};
        default:
            return {one, one, one, x};
        }
    case 2:
        switch (swizzle) {
        case 0:
        case 1:
            return {x, y, 0, 0};
        case 2:
            return {x, x, x, y};
        case 3:
            return {y, y, y, x};
        case 4:
            return {x, y, x, y};
        default:
            return {y, x, 0, 0};
        }
    case 3:
        return swizzle == 0 ? std::array<float, 4>{c[0], c[1], c[2], one} : std::array<float, 4>{c[2], c[1], c[0], one};
    default: {
        static constexpr std::uint8_t kOrder[4][4] = {{0, 1, 2, 3}, {2, 1, 0, 3}, {3, 2, 1, 0}, {1, 2, 3, 0}};
        const std::uint8_t* const o = kOrder[swizzle & 3];
        return {c[o[0]], c[o[1]], c[o[2]], swizzle > 3 ? one : c[o[3]]};
    }
    }
}

float from_srgb(float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }

// Whole numbers of so many bits, as 0 to 1 or -1 to 1, or as they are.
float plain_value(std::uint32_t v, unsigned bits, bool normalize) {
    return normalize ? static_cast<float>(v) / static_cast<float>((1u << bits) - 1) : static_cast<float>(v);
}
float signed_value(std::uint32_t v, unsigned bits, bool normalize) {
    const int n = static_cast<int>(v & ((1u << bits) - 1));
    const float whole = static_cast<float>(n < 1 << (bits - 1) ? n : n - (1 << bits));
    return normalize ? std::max(whole / static_cast<float>((1 << (bits - 1)) - 1), -1.0f) : whole;
}

// An unsigned float of 5 bits of exponent and the rest of mantissa
float small_float(std::uint32_t v, unsigned mantissa) {
    const std::uint32_t e = v >> mantissa & 31, m = v & ((1u << mantissa) - 1);
    const float part = static_cast<float>(m) / static_cast<float>(1u << mantissa);
    if (e == 31)
        return m ? std::numeric_limits<float>::quiet_NaN() : std::numeric_limits<float>::infinity();
    return e ? std::ldexp(1.0f + part, static_cast<int>(e) - 15) : std::ldexp(part, -14);
}

// The values that one pixel holds, the one in its lowest bits first. from: its bytes (for P4, its 4 bits).
void values_of(const Shape& s, const std::uint8_t* from, float (&c)[4]) {
    const bool n = s.normalize;
    const std::uint32_t raw = little(from, std::min(s.bits / 8, 4u)), high = s.bits == 64 ? little(from + 4, 4) : 0;
    const auto u = [&](unsigned at, unsigned bits) { return plain_value(raw >> at & ((1u << bits) - 1), bits, n); };
    const auto i = [&](unsigned at, unsigned bits) { return signed_value(raw >> at, bits, n); };
    const auto half = [&](unsigned k) { return little(from + 2 * k, 2); };
    switch (s.format) {
    case kU8:
        c[0] = u(0, 8);
        break;
    case kS8:
        c[0] = i(0, 8);
        break;
    case kU4444:
        for (unsigned k = 0; k < 4; k++)
            c[k] = u(4 * k, 4);
        break;
    case kU8332:  // to the order of a four channel format in ARGB
        c[0] = u(0, 2), c[1] = u(2, 3), c[2] = u(5, 3), c[3] = u(8, 8);
        break;
    case kU1555:
        if (s.swizzle == 2 || s.swizzle == 3 || s.swizzle > 5)
            c[0] = u(0, 1), c[1] = u(1, 5), c[2] = u(6, 5), c[3] = u(11, 5);
        else
            c[0] = u(0, 5), c[1] = u(5, 5), c[2] = u(10, 5), c[3] = u(15, 1);
        break;
    case kU565:
        c[0] = u(0, 5), c[1] = u(5, 6), c[2] = u(11, 5);
        break;
    case kS5S5U6:
        if (s.swizzle == 0)
            c[0] = i(0, 5), c[1] = i(5, 5), c[2] = u(10, 6);
        else
            c[0] = u(0, 6), c[1] = i(6, 5), c[2] = i(11, 5);
        break;
    case kU8U8:
    case kU888:
    case kU8888:
    case kP4:
    case kP8:  // for these two: an entry of the palette
        for (unsigned k = 0; k < (s.format == kU8U8 ? 2u : s.format == kU888 ? 3u : 4u); k++)
            c[k] = u(8 * k, 8);
        break;
    case kS8S8:
    case kS888:
    case kS8888:
        for (unsigned k = 0; k < (s.format == kS8S8 ? 2u : s.format == kS888 ? 3u : 4u); k++)
            c[k] = i(8 * k, 8);
        break;
    case kU16:
    case kU16U16:
    case kU16x4:
        for (unsigned k = 0; k < s.bits / 16; k++)
            c[k] = plain_value(half(k), 16, n);
        break;
    case kS16:
    case kS16S16:
    case kS16x4:
        for (unsigned k = 0; k < s.bits / 16; k++)
            c[k] = signed_value(half(k), 16, n);
        break;
    case kF16:
    case kF16F16:
    case kF16x4:
        for (unsigned k = 0; k < s.bits / 16; k++)
            c[k] = from_half(half(k));
        break;
    case kU2101010:  // always 0 to 1
    case kF101010: {
        const bool low = s.swizzle == 2 || s.swizzle == 3 || s.swizzle > 5;  // the two bits are the lowest ones
        for (unsigned k = 0; k < 3; k++) {
            const std::uint32_t v = raw >> (10 * k + (low ? 2 : 0)) & 1023;
            c[k + (low ? 1 : 0)] = s.format == kU2101010 ? plain_value(v, 10, true) : small_float(v, 5);
        }
        c[low ? 0 : 3] = plain_value(low ? raw & 3 : raw >> 30, 2, true);
        break;
    }
    case kF32:
        c[0] = std::bit_cast<float>(raw);
        break;
    case kF32M:  // without its sign
        c[0] = std::bit_cast<float>(raw & 0x7FFF'FFFF);
        break;
    case kF32F32:
    case kU32U32:  // the bits, whatever they are
        c[0] = std::bit_cast<float>(raw);
        c[1] = std::bit_cast<float>(high);
        break;
    case kU32:
    case kS32:
        c[0] = std::bit_cast<float>(raw);
        break;
    case kX8U24:  // the depth is all there is to read; the other 8 bits are ignored
        c[0] = s.swizzle == 0 ? std::bit_cast<float>(raw & 0xFF'FFFF) : plain_value(raw >> 8, 24, n);
        break;
    case kX8S8S8U8:
        if (s.swizzle == 0)
            c[0] = u(0, 8), c[1] = i(8, 8), c[2] = i(16, 8);
        else
            c[0] = i(0, 8), c[1] = i(8, 8), c[2] = u(16, 8);
        break;
    case kSe5M999:  // one exponent for three mantissas
        for (unsigned k = 0; k < 3; k++)
            c[k] = std::ldexp(static_cast<float>(raw >> (9 * k) & 511), static_cast<int>(raw >> 27) - 24);
        break;
    case kF11F11F10:
        if (s.swizzle == 0)
            c[0] = small_float(raw & 2047, 6), c[1] = small_float(raw >> 11 & 2047, 6), c[2] = small_float(raw >> 22, 5);
        else
            c[0] = small_float(raw & 1023, 5), c[1] = small_float(raw >> 10 & 2047, 6), c[2] = small_float(raw >> 21, 6);
        break;
    default:
        throw GpuUnknown("a texture of format " + hex(s.format));
    }
}

// The finished pixel of values that are in the order of memory
std::array<float, 4> finished(const Shape& s, float (&c)[4]) {
    if (s.gamma && s.channels < 3) {
        c[0] = from_srgb(c[0]);
        if (s.gamma == 3)
            c[1] = from_srgb(c[1]);
    }
    if (s.format == kX8U24)
        return {c[0], 0, 0, 0};
    const bool integers = s.format == kU32 || s.format == kS32 || s.format == kU32U32;
    std::array<float, 4> out = arranged(s.format == kU8332 ? 4 : s.channels, s.format == kU8332 ? 1 : s.swizzle, c,
                                        integers ? std::bit_cast<float>(1u) : 1.0f);
    if (s.gamma && s.channels >= 3)
        for (unsigned n = 0; n < 3; n++)
            out[n] = from_srgb(out[n]);
    return out;
}

// How many channels a query of fewer than four gets, and what the texture is as stored.
void describe(const Shape& s, Texture& t) {
    const bool plain = s.channels >= 3 || s.swizzle <= 1;  // the values are where they were stored
    t.channels = static_cast<std::uint8_t>(s.channels == 3 ? 3 : s.channels < 3 && (s.swizzle <= 1 || (s.channels == 2 && s.swizzle == 5)) ? s.channels : 4);
    unsigned bits = 8;
    Texture::Raw raw = Texture::Raw::Byte;
    switch (s.format) {
    case kU8: case kU8U8: case kU888: case kU8888:
        raw = s.normalize ? Texture::Raw::Byte : Texture::Raw::Unsigned;
        break;
    case kS8: case kS8S8: case kS888: case kS8888:
        raw = Texture::Raw::Signed;
        break;
    case kU16: case kU16U16: case kU16x4:
        raw = Texture::Raw::Unsigned, bits = 16;
        break;
    case kS16: case kS16S16: case kS16x4:
        raw = Texture::Raw::Signed, bits = 16;
        break;
    case kF16: case kF16F16: case kF16x4:
        raw = Texture::Raw::Half, bits = 16;
        break;
    case kF32: case kF32M: case kU32: case kS32: case kF32F32: case kU32U32:
        raw = Texture::Raw::Word, bits = 32;
        break;
    default:
        break;  // taken apart into bytes, which is what they are given as
    }
    if (raw != Texture::Raw::Byte && (!plain || s.gamma))
        raw = Texture::Raw::None;
    t.raw = raw;
    t.raw_bits = static_cast<std::uint8_t>(bits);
    t.raw_scale = !s.normalize || raw == Texture::Raw::Word || raw == Texture::Raw::Half ? 1.0f
                  : static_cast<float>((1u << (raw == Texture::Raw::Signed ? bits - 1 : bits)) - 1);
}

// Addressing modes 4 to 7 are for textures that bring a border: 4 and 6 leave it out.
Texture::Outside outside(std::uint32_t mode) {
    static constexpr Texture::Outside kOf[8] = {Texture::Outside::Repeat, Texture::Outside::Mirror,     Texture::Outside::Clamp,
                                                Texture::Outside::MirrorOnce, Texture::Outside::Repeat, Texture::Outside::FullBorder,
                                                Texture::Outside::Clamp,  Texture::Outside::HalfBorder};
    return kOf[mode];
}

// How long its lines are and how much memory one level takes
void measure(Shape& s) {
    const unsigned across = blocks_of(s.width, s.wide), down = blocks_of(s.height, s.high);
    const auto bytes = [&](std::size_t places) { return (places * s.bits + 7) / 8; };
    if (s.layout == Layout::Swizzled) {
        unsigned a = std::max(s.pot_width / s.wide, 1u), d = std::max(s.pot_height / s.high, 1u);
        if (s.format == kP4)  // at least a square of 4 x 4
            a = std::max(a, 4u), d = std::max(d, 4u);
        s.size = s.step = bytes(std::size_t{a} * d);
    } else if (s.layout == Layout::Tiled) {
        s.size = bytes(std::size_t{(across + 31) / 32} * ((down + 31) / 32) * 1024);
        s.step = bytes(std::size_t{s.pot_width} * s.pot_height);
    } else {
        if (s.layout == Layout::Linear)
            s.stride = s.wide > 1 ? across : (across + 7) & ~7u;
        s.size = bytes(std::size_t{s.stride} * down);
        s.step = bytes(std::size_t{std::max(s.pot_width, 8u)} * s.pot_height);
    }
}

Shape shape_of(const TextureWords& w) {
    Shape s{};
    const std::uint32_t type = w[1] >> 29;
    if (type == 1)
        throw GpuUnknown("a texture of type 1");
    s.layout = type == 3 ? Layout::Linear : type == 4 ? Layout::Tiled : type == 6 ? Layout::Strided : Layout::Swizzled;
    s.cube = type == 2 || type == 7;
    s.format = (w[1] >> 24 & 0x1F) | (w[0] & 0x8000'0000 ? 0x80 : 0);
    s.swizzle = w[3] >> 28 & 7;
    s.at = w[2] & ~3u;
    s.palette = (w[3] & 0x03FF'FFFF) << 6;
    s.width = type == 0 || type == 2 ? 1u << (w[1] >> 16 & 15) : (w[1] >> 12 & 0xFFF) + 1;
    s.height = type == 0 || type == 2 ? 1u << (w[1] & 15) : (w[1] & 0xFFF) + 1;
    s.pot_width = std::bit_ceil(s.width);
    s.pot_height = std::bit_ceil(s.height);
    const Info info = info_of(s.format);
    s.bits = info.bits;
    s.channels = info.channels;
    s.wide = info.wide;
    s.high = info.high;
    const std::string what = "a texture of format " + hex(s.format);
    const bool colour_blocks = pvrt(s.format) || (s.format >= kBc1 && s.format <= kBc3);
    const std::uint32_t orders = s.format == kX8U24 || s.channels == 3 ? 2 : s.channels == 2 ? 6 : 8;
    const bool order = s.format == kU8332   ? s.swizzle == 0
                       : colour_blocks      ? s.swizzle == 0 || s.swizzle == 4
                       : planar(s.format)   ? s.swizzle < 4
                       : s.format == kYuv422 ? true
                                             : s.swizzle < orders;
    if (!order)
        throw GpuUnknown(what + " in the order " + std::to_string(s.swizzle));
    s.gamma = w[0] >> 27 & 3;
    if (s.gamma == 2 || (s.gamma && !info.gamma) || (s.gamma == 3 && s.channels != 2))
        throw GpuUnknown(what + " with the gamma mode " + std::to_string(s.gamma));
    s.normalize = w[3] >> 31 || s.gamma;

    // UBC1 to UBC3 are read line by line too, which the library does not make.
    if ((blocky(s.format) && !(s.format >= kBc1 && s.format <= kBc3) && s.layout != Layout::Swizzled) || (planar(s.format) && s.layout != Layout::Linear) ||
        (s.format == kYuv422 && s.layout == Layout::Swizzled) || (s.cube && yuv(s.format)) || (s.bits == 24 && s.layout == Layout::Strided))
        throw GpuUnknown(what + " in a texture of type " + std::to_string(type));
    // (three planes of one level: the library takes whole 16s of width)
    if (yuv(s.format) && (s.width % (s.format == kYuv420 ? 16 : 2) || (planar(s.format) && s.height % 2)))
        throw GpuUnknown(what + " of " + std::to_string(s.width) + " x " + std::to_string(s.height));

    const std::uint32_t mode_u = w[0] >> 6 & 7, mode_v = w[0] >> 3 & 7;
    s.bordered = s.layout != Layout::Strided && (mode_u >= 4 || mode_v >= 4);
    if (s.bordered && (mode_u < 4 || mode_v < 4 || (type != 0 && type != 5) || yuv(s.format) || blocky(s.format) || s.format == kP4 || s.format == kP8 ||
                       !std::has_single_bit(s.width) || !std::has_single_bit(s.height)))
        throw GpuUnknown(what + " of type " + std::to_string(type) + " with a border");
    if (s.cube && (mode_u != 2 || mode_v != 2))
        throw GpuUnknown("a cube map that does not clamp");

    const unsigned copies = w[0] >> 17 & 15;
    s.tight = s.layout == Layout::Strided || copies == 15;  // 15: made with a count of none at all
    s.levels = s.tight ? 1 : copies + 1;
    if (s.levels > 1) {
        if (s.levels > static_cast<unsigned>(std::bit_width(std::max(s.width, s.height))))
            throw GpuUnknown("a texture with more copies of itself than it has sizes");
        if (yuv(s.format))
            throw GpuUnknown(what + " with smaller copies of itself");
        if (s.layout == Layout::Tiled && std::min(s.width, s.height) >> (s.levels - 1) < 32)
            throw GpuUnknown("a tiled texture with copies smaller than a tile");
    }
    if (s.layout == Layout::Strided)
        s.stride = (((w[0] >> 9 & 7) | (w[0] >> 14 & 0x1FF8) | (w[0] & 6) << 12) + 1) * 32 / s.bits;
    measure(s);
    return s;
}

// The next smaller copy, which lies s.step further on
Shape halved(Shape s) {
    s.width = std::max(s.width / 2, 1u);
    s.height = std::max(s.height / 2, 1u);
    s.pot_width = std::max(s.pot_width / 2, 1u);
    s.pot_height = std::max(s.pot_height / 2, 1u);
    measure(s);
    return s;
}

// From one face of a cube map to the next: room for every copy down to 1 x 1, whether it has
// them or not (none: with a count of none at all), rounded up to 2 KiB for the larger ones.
std::size_t face_step(const Shape& s) {
    if (s.tight)
        return (s.size + 3) & ~std::size_t{3};
    std::size_t all = 0;
    for (Shape level = s;; level = halved(level)) {
        all += level.step;
        if (level.width == 1 && level.height == 1)
            break;
    }
    const unsigned least = blocky(s.format) || s.bits == 8 ? 32 : s.bits == 16 || s.bits == 32 ? 16 : s.bits == 64 ? 8 : 0;
    const std::size_t to = least && std::min(s.width, s.height) >= least ? 2048 : 4;
    return (all + to - 1) / to * to;
}

// The bytes from the first level of a face to the end of its last one
std::size_t chain_bytes(const Shape& s) {
    std::size_t bytes = 0;
    Shape level = s;
    for (unsigned n = 1; n < s.levels; n++, level = halved(level))
        bytes += level.step;
    return bytes + level.size;
}

// Where the planes of a texture in Y, Cb and Cr lie. With a count of copies they are spaced as
// for the powers of 2 that hold the picture; each plane's lines are whole groups of 8.
struct Planes {
    std::size_t luma_stride, chroma_stride, first, second, end;
};
Planes planes_of(const Shape& s) {
    Planes p{};
    p.luma_stride = (s.width + 7) & ~7u;
    p.chroma_stride = (s.width / 2 + 7) & ~7u;
    p.first = s.tight ? p.luma_stride * s.height : std::size_t{std::max(s.pot_width, 8u)} * s.pot_height;
    if (s.format == kYuv420P2) {  // Cb and Cr take turns
        p.chroma_stride *= 2;
        p.end = p.first + p.chroma_stride * (s.height / 2);
        return p;
    }
    p.second = p.first + (s.tight ? p.chroma_stride * (s.height / 2) : std::size_t{std::max(s.pot_width / 2, 8u)} * (s.pot_height / 2));
    p.end = p.second + p.chroma_stride * (s.height / 2);
    return p;
}

// Y for every pixel, and Cb and Cr for every two or four of them.
void from_yuv(const Shape& s, const std::uint8_t* stored, const ColourWords& conversion, Texture& t) {
    const auto number = [&](unsigned n, unsigned bits) {
        const int v = static_cast<int>(conversion[n / 2] >> (n % 2 * 16) & ((1u << bits) - 1));
        return v < 1 << (bits - 1) ? v : v - (1 << bits);
    };
    int by[3][3], add[3];
    for (unsigned c = 0; c < 3; c++) {
        for (unsigned from = 0; from < 3; from++)
            by[c][from] = number(from * 3 + c, 12);
        add[c] = number(9 + c, 13) * 256;
    }
    const Planes p = planes_of(s);
    const bool three = s.format == kYuv420, two = s.format == kYuv420P2;
    // Two in one plane: Y, Cr, Cb and the other Y, in the four bytes of each pair of pixels
    static constexpr std::uint8_t kAt[4][4] = {{1, 3, 2, 0}, {1, 3, 0, 2}, {0, 2, 3, 1}, {0, 2, 1, 3}};  // Y, Y, Cb, Cr
    t.pixels.clear();
    t.pixels.reserve(std::size_t{t.width} * t.height);
    for (unsigned y = 0; y < t.height; y++)
        for (unsigned x = 0; x < t.width; x++) {
            int luma, cb, cr;
            if (three) {
                const std::size_t at = std::size_t{y / 2} * p.chroma_stride + x / 2;
                luma = stored[std::size_t{y} * p.luma_stride + x];
                cb = stored[(s.swizzle & 1 ? p.second : p.first) + at];
                cr = stored[(s.swizzle & 1 ? p.first : p.second) + at];
            } else if (two) {  // the order "YUV" has Cr in the first byte
                const std::uint8_t* const pair = stored + p.first + std::size_t{y / 2} * p.chroma_stride + (x & ~1u);
                luma = stored[std::size_t{y} * p.luma_stride + x];
                cb = pair[s.swizzle & 1 ? 0 : 1];
                cr = pair[s.swizzle & 1 ? 1 : 0];
            } else {
                const std::uint8_t* const four_bytes = stored + place(s, x & ~1u, y) * 2;
                const std::uint8_t* const at = kAt[s.swizzle & 3];
                luma = four_bytes[at[x & 1]];
                cb = four_bytes[at[2]];
                cr = four_bytes[at[3]];
            }
            unsigned out[3];
            for (unsigned c = 0; c < 3; c++)
                out[c] = static_cast<unsigned>(std::clamp((luma * by[c][0] + cb * by[c][1] + cr * by[c][2] + add[c] + 256) >> 9, 0, 255));
            t.pixels.push_back(rgba(out[0], out[1], out[2], 255));
        }
    if (!s.normalize) {
        t.floats.clear();
        for (const std::uint32_t v : t.pixels)
            t.floats.push_back({static_cast<float>(v & 255), static_cast<float>(v >> 8 & 255), static_cast<float>(v >> 16 & 255), 255.0f});
        t.pixels.clear();
    }
}

// A level in blocks: first the values as the blocks hold them, then as the swizzle places them.
void from_blocks(const Shape& s, const std::uint8_t* stored, Texture& t) {
    const unsigned across = blocks_of(s.width, s.wide), down = blocks_of(s.height, s.high), bytes = s.bits / 8;
    const bool is_signed = s.format == kSbc4 || s.format == kSbc5;
    const bool as_bytes = s.normalize && !s.gamma && !is_signed;
    if (as_bytes)
        t.pixels.resize(std::size_t{t.width} * t.height);
    else
        t.floats.resize(std::size_t{t.width} * t.height);
    const auto put = [&](unsigned x, unsigned y, std::uint32_t raw) {
        if (x >= t.width || y >= t.height)
            return;
        const std::size_t to = std::size_t{y} * t.width + x;
        if (as_bytes) {
            t.pixels[to] = colour(s.format, s.swizzle, raw);
            return;
        }
        float c[4];
        for (unsigned k = 0; k < 4; k++)
            c[k] = is_signed ? signed_value(raw >> (8 * k), 8, s.normalize) : plain_value(raw >> (8 * k) & 255, 8, s.normalize);
        t.floats[to] = finished(s, c);
    };
    if (pvrt(s.format)) {
        std::vector<std::array<std::uint32_t, 2>> blocks(std::size_t{across} * down);
        for (unsigned by = 0; by < down; by++)
            for (unsigned bx = 0; bx < across; bx++) {
                const std::uint8_t* const from = stored + place(s, bx, by) * bytes;
                blocks[std::size_t{by} * across + bx] = {little(from, 4), little(from + 4, 4)};
            }
        std::vector<std::uint32_t> picture;
        texture_blocks::pvrt(s.format >= kPvrtII2, s.wide == 8, blocks, across, down, picture);
        for (unsigned y = 0; y < t.height; y++)
            for (unsigned x = 0; x < t.width; x++)
                put(x, y, picture[std::size_t{y} * across * s.wide + x]);
        return;
    }
    for (unsigned by = 0; by < down; by++)
        for (unsigned bx = 0; bx < across; bx++) {
            const std::uint8_t* const from = stored + place(s, bx, by) * bytes;
            std::uint32_t out[16] = {};
            if (s.format >= kBc1 && s.format <= kBc3) {
                texture_blocks::colours(s.format - kBc1 + 1, from, out);
            } else {  // one or two channels, each in 8 bytes
                for (unsigned k = 0; k < s.channels; k++) {
                    int values[16];
                    texture_blocks::ramp(from + 8 * k, is_signed, values);
                    for (unsigned n = 0; n < 16; n++)
                        out[n] |= static_cast<std::uint32_t>(values[n] & 255) << (8 * k);
                }
            }
            for (unsigned n = 0; n < 16; n++)
                put(bx * 4 + n % 4, by * 4 + n / 4, out[n]);
        }
}

// One level of one face, into t.pixels or, where bytes do not hold it, t.floats.
void take_apart(const Shape& s, const std::uint8_t* stored, const std::vector<std::uint8_t>& palette, const ColourWords& conversion, Texture& t) {
    t.pixels.clear();
    t.floats.clear();
    if (yuv(s.format))
        return from_yuv(s, stored, conversion, t);
    if (blocky(s.format))
        return from_blocks(s, stored, t);
    const bool indexed = s.format == kP4 || s.format == kP8;
    const bool as_bytes = s.normalize && !s.gamma &&
                          (indexed || s.format == kU8 || s.format == kU4444 || s.format == kU8332 || s.format == kU1555 || s.format == kU565 ||
                           s.format == kU8U8 || s.format == kU8888 || s.format == kU888);
    // In every layout, x and y each add their own part to the place of a pixel.
    std::vector<std::uint32_t> across(t.width);
    for (unsigned x = 0; x < t.width; x++)
        across[x] = static_cast<std::uint32_t>(place(s, x, 0));
    if (!as_bytes) {
        std::vector<std::array<float, 4>> entries;
        if (indexed) {
            Shape entry = s;
            entry.format = kU8888;
            entry.bits = 32;
            entry.channels = 4;
            entries.resize(palette.size() / 4);
            for (std::size_t n = 0; n < entries.size(); n++) {
                float c[4] = {};
                values_of(entry, palette.data() + 4 * n, c);
                entries[n] = finished(entry, c);
            }
        }
        t.floats.reserve(std::size_t{t.width} * t.height);
        for (unsigned y = 0; y < t.height; y++) {
            const std::size_t row = place(s, 0, y);
            for (unsigned x = 0; x < t.width; x++) {
                const std::size_t at = row + across[x];
                if (indexed) {
                    t.floats.push_back(entries[s.format == kP8 ? stored[at] : stored[at / 2] >> (at % 2 * 4) & 15]);
                } else {
                    float c[4] = {};
                    values_of(s, stored + at * (s.bits / 8), c);
                    t.floats.push_back(finished(s, c));
                }
            }
        }
        return;
    }
    t.pixels.resize(std::size_t{t.width} * t.height);
    std::array<std::uint32_t, 256> colours{};
    for (std::size_t n = 0; n < palette.size() / 4; n++)
        colours[n] = colour(kU8888, s.swizzle, little(palette.data() + 4 * n, 4));
    if (s.format == kU8)
        for (unsigned n = 0; n < 256; n++)
            colours[n] = colour(kU8, s.swizzle, n);
    const bool plain = s.format == kU8888 && s.swizzle == 0;
    std::uint32_t* out = t.pixels.data();
    for (unsigned y = 0; y < t.height; y++, out += t.width) {
        const std::size_t row = place(s, 0, y);
        const std::uint8_t* const line = stored + row * s.bits / 8;
        if (plain && (s.layout == Layout::Linear || s.layout == Layout::Strided)) {
            std::memcpy(out, line, std::size_t{t.width} * 4);
        } else if (plain) {
            for (unsigned x = 0; x < t.width; x++)
                std::memcpy(out + x, line + std::size_t{across[x]} * 4, 4);
        } else if (s.format == kP8 || s.format == kU8) {
            for (unsigned x = 0; x < t.width; x++)
                out[x] = colours[line[across[x]]];
        } else if (s.format == kP4) {
            for (unsigned x = 0; x < t.width; x++) {
                const std::size_t at = row + across[x];
                out[x] = colours[stored[at / 2] >> (at % 2 * 4) & 15];
            }
        } else {
            for (unsigned x = 0; x < t.width; x++)
                out[x] = colour(s.format, s.swizzle, little(line + std::size_t{across[x]} * (s.bits / 8), s.bits / 8));
        }
    }
}

// A level with its border of one pixel. The border comes before the pixels of all levels: the
// corners of 13 sizes from 1 x 1 to 4096 x 4096 (upper left and right, lower left and right),
// then the edges of each size from 1 up to the largest (below, left, right, above), all as if
// the picture were square.
void with_rim(const Shape& s, const std::uint8_t* border, const std::uint8_t* stored, const ColourWords& conversion, Texture& t) {
    const unsigned w = s.width, h = s.height, side = std::max(w, h), bytes = s.bits / 8;
    std::vector<std::uint8_t> padded(std::size_t{w + 2} * (h + 2) * bytes);
    const auto copy = [&](unsigned x, unsigned y, const std::uint8_t* from) {
        std::memcpy(padded.data() + (std::size_t{y} * (w + 2) + x) * bytes, from, bytes);
    };
    const std::uint8_t* const corners = border + std::size_t{4} * static_cast<unsigned>(std::countr_zero(side)) * bytes;
    const std::uint8_t* const edges = border + (std::size_t{52} + 4 * (side - 1)) * bytes;
    copy(0, 0, corners);
    copy(w + 1, 0, corners + bytes);
    copy(0, h + 1, corners + 2 * bytes);
    copy(w + 1, h + 1, corners + 3 * bytes);
    for (unsigned x = 0; x < w; x++) {
        copy(x + 1, h + 1, edges + std::size_t{x} * bytes);
        copy(x + 1, 0, edges + (std::size_t{3} * side + x) * bytes);
    }
    for (unsigned y = 0; y < h; y++) {
        copy(0, y + 1, edges + (std::size_t{side} + y) * bytes);
        copy(w + 1, y + 1, edges + (std::size_t{2} * side + y) * bytes);
        for (unsigned x = 0; x < w; x++)
            copy(x + 1, y + 1, stored + place(s, x, y) * bytes);
    }
    Shape lines = s;
    lines.layout = Layout::Linear;
    lines.width = lines.stride = w + 2;
    lines.height = h + 2;
    t.rim.resize(1);
    t.rim[0].width = lines.width;
    t.rim[0].height = lines.height;
    take_apart(lines, padded.data(), {}, conversion, t.rim[0]);
}

int inside(int at, int size, Texture::Outside mode) {
    switch (mode) {
    case Texture::Outside::Repeat:
        at %= size;
        return at < 0 ? at + size : at;
    case Texture::Outside::Mirror:
        at %= 2 * size;
        at = at < 0 ? at + 2 * size : at;
        return at < size ? at : 2 * size - 1 - at;
    case Texture::Outside::MirrorOnce:
        at = at < 0 ? -1 - at : at;
        break;
    case Texture::Outside::FullBorder:
    case Texture::Outside::HalfBorder:  // the border is one pixel further out on both sides
        return std::clamp(at, -1, size);
    case Texture::Outside::Clamp:
        break;
    }
    return std::clamp(at, 0, size - 1);
}

// Far enough out for every texture, near enough for an int; not a number is 0.
float held(float v) { return v > -1e6f ? (v < 1e6f ? v : 1e6f) : (v <= -1e6f ? -1e6f : 0.0f); }
}  // namespace

float Texture::level(float u_across, float v_across, float u_down, float v_down) const {
    const float w = static_cast<float>(width), h = static_cast<float>(height);
    const float across = u_across * w * u_across * w + v_across * h * v_across * h, down = u_down * w * u_down * w + v_down * h * v_down * h;
    return 0.5f * std::log2(std::max(across, down)) + bias;
}

void Texture::sample_one(float at_u, float at_v, bool smooth, float (&out)[4]) const {
    const int w = static_cast<int>(width), h = static_cast<int>(height);
    float x = held(at_u * static_cast<float>(width)), y = held(at_v * static_cast<float>(height));
    // With a border, the pixels are those of the picture that has it around it.
    const Texture& data = rim.empty() ? *this : rim[0];
    const std::vector<std::uint32_t>& bytes = data.pixels;
    const std::vector<std::array<float, 4>>& values = data.floats;
    const std::ptrdiff_t line = data.width, first = rim.empty() ? 0 : line + 1;
    const auto limit = [](float& value, unsigned size, Outside mode) {
        if (mode == Outside::FullBorder)
            value = std::clamp(value, -0.5f, static_cast<float>(size) + 0.5f);
        else if (mode == Outside::HalfBorder)
            value = std::clamp(value, 0.0f, static_cast<float>(size));
    };
    if (!rim.empty()) {
        limit(x, width, u);
        limit(y, height, v);
    }
    if (!smooth) {
        const std::ptrdiff_t at = first + inside(static_cast<int>(std::floor(y)), h, v) * line + inside(static_cast<int>(std::floor(x)), w, u);
        for (unsigned c = 0; c < 4; c++)
            out[c] = values.empty() ? static_cast<float>(bytes[at] >> (8 * c) & 255) * (1.0f / 255.0f) : values[at][c];
        return;
    }
    const float left = std::floor(x - 0.5f), top = std::floor(y - 0.5f), fx = x - 0.5f - left, fy = y - 0.5f - top;
    const int x0 = static_cast<int>(left), y0 = static_cast<int>(top);
    const std::ptrdiff_t row0 = first + inside(y0, h, v) * line, row1 = first + inside(y0 + 1, h, v) * line;
    const std::ptrdiff_t xa = inside(x0, w, u), xb = inside(x0 + 1, w, u);
    const auto mix = [&](float a, float b, float d, float e) {
        const float upper = a + (b - a) * fx, lower = d + (e - d) * fx;
        return upper + (lower - upper) * fy;
    };
    if (!values.empty()) {
        const float *const a = values[row0 + xa].data(), *const b = values[row0 + xb].data(), *const d = values[row1 + xa].data(), *const e = values[row1 + xb].data();
        for (unsigned c = 0; c < 4; c++)
            out[c] = mix(a[c], b[c], d[c], e[c]);
        return;
    }
    const std::uint32_t a = bytes[row0 + xa], b = bytes[row0 + xb], d = bytes[row1 + xa], e = bytes[row1 + xb];
    for (unsigned c = 0; c < 4; c++)
        out[c] = mix(static_cast<float>(a >> (8 * c) & 255), static_cast<float>(b >> (8 * c) & 255), static_cast<float>(d >> (8 * c) & 255),
                     static_cast<float>(e >> (8 * c) & 255)) * (1.0f / 255.0f);
}

#ifdef VITAEMU_AVX2
namespace {
const bool kEight = [] {  // the processor has AVX2, and the system keeps its registers
    int info[4];
    __cpuid(info, 1);
    if ((info[2] & (1 << 27 | 1 << 28)) != (1 << 27 | 1 << 28) || (_xgetbv(0) & 6) != 6)
        return false;
    __cpuidex(info, 7, 0);
    return (info[1] & 1 << 5) != 0;
}();

// inside() for eight at once: the numbers are small enough for the quotient of two floats to be right.
__m256i inside(__m256i at, unsigned size, Texture::Outside mode) {
    using Outside = Texture::Outside;
    const __m256i last = _mm256_set1_epi32(static_cast<int>(size) - 1);
    if (mode == Outside::MirrorOnce)
        at = _mm256_xor_si256(at, _mm256_srai_epi32(at, 31));
    if (mode == Outside::Clamp || mode == Outside::MirrorOnce)
        return _mm256_min_epi32(_mm256_max_epi32(at, _mm256_setzero_si256()), last);
    const unsigned turn = mode == Outside::Mirror ? 2 * size : size;
    if (std::has_single_bit(turn)) {
        at = _mm256_and_si256(at, _mm256_set1_epi32(static_cast<int>(turn) - 1));
    } else {
        const __m256 turns = _mm256_floor_ps(_mm256_div_ps(_mm256_cvtepi32_ps(at), _mm256_set1_ps(static_cast<float>(turn))));
        at = _mm256_sub_epi32(at, _mm256_mullo_epi32(_mm256_cvttps_epi32(turns), _mm256_set1_epi32(static_cast<int>(turn))));
    }
    if (mode == Outside::Mirror)
        at = _mm256_blendv_epi8(at, _mm256_sub_epi32(_mm256_set1_epi32(static_cast<int>(turn) - 1), at), _mm256_cmpgt_epi32(at, last));
    return at;
}

__m256 held(__m256 v) {
    const __m256 far_out = _mm256_set1_ps(1e6f), number = _mm256_cmp_ps(v, v, _CMP_ORD_Q);
    return _mm256_and_ps(_mm256_max_ps(_mm256_min_ps(v, far_out), _mm256_set1_ps(-1e6f)), number);
}
}  // namespace

// The same steps as in sample_one, so that every bit of the results is the same.
void Texture::sample_eight(const float* at_u, const float* at_v, bool smooth, float (*out)[8]) const {
    const __m256i wide = _mm256_set1_epi32(static_cast<int>(width)), low = _mm256_set1_epi32(255), one = _mm256_set1_epi32(1);
    const __m256 half = _mm256_set1_ps(0.5f), unit = _mm256_set1_ps(1.0f / 255.0f);
    __m256 x = held(_mm256_mul_ps(_mm256_loadu_ps(at_u), _mm256_set1_ps(static_cast<float>(width))));
    __m256 y = held(_mm256_mul_ps(_mm256_loadu_ps(at_v), _mm256_set1_ps(static_cast<float>(height))));
    const auto channel = [&](__m256i at, __m256i four, unsigned c) {
        return floats.empty() ? _mm256_cvtepi32_ps(_mm256_and_si256(_mm256_srl_epi32(four, _mm_cvtsi32_si128(static_cast<int>(8 * c))), low))
                              : _mm256_i32gather_ps(floats[0].data() + c, _mm256_slli_epi32(at, 2), 4);
    };
    const auto pixel_at = [&](__m256i at) {
        return floats.empty() ? _mm256_i32gather_epi32(reinterpret_cast<const int*>(pixels.data()), at, 4) : _mm256_setzero_si256();
    };
    if (!smooth) {
        const __m256i at = _mm256_add_epi32(_mm256_mullo_epi32(inside(_mm256_cvttps_epi32(_mm256_floor_ps(y)), height, v), wide),
                                            inside(_mm256_cvttps_epi32(_mm256_floor_ps(x)), width, u));
        const __m256i four = pixel_at(at);
        for (unsigned c = 0; c < 4; c++) {
            const __m256 value = channel(at, four, c);
            _mm256_storeu_ps(out[c], floats.empty() ? _mm256_mul_ps(value, unit) : value);
        }
        _mm256_zeroupper();
        return;
    }
    x = _mm256_sub_ps(x, half);
    y = _mm256_sub_ps(y, half);
    const __m256 left = _mm256_floor_ps(x), top = _mm256_floor_ps(y), fx = _mm256_sub_ps(x, left), fy = _mm256_sub_ps(y, top);
    const __m256i x0 = _mm256_cvttps_epi32(left), y0 = _mm256_cvttps_epi32(top);
    const __m256i row0 = _mm256_mullo_epi32(inside(y0, height, v), wide), row1 = _mm256_mullo_epi32(inside(_mm256_add_epi32(y0, one), height, v), wide);
    const __m256i xa = inside(x0, width, u), xb = inside(_mm256_add_epi32(x0, one), width, u);
    const __m256i at[4] = {_mm256_add_epi32(row0, xa), _mm256_add_epi32(row0, xb), _mm256_add_epi32(row1, xa), _mm256_add_epi32(row1, xb)};
    const __m256i four[4] = {pixel_at(at[0]), pixel_at(at[1]), pixel_at(at[2]), pixel_at(at[3])};
    for (unsigned c = 0; c < 4; c++) {
        const __m256 a = channel(at[0], four[0], c), b = channel(at[1], four[1], c), d = channel(at[2], four[2], c), e = channel(at[3], four[3], c);
        const __m256 upper = _mm256_add_ps(a, _mm256_mul_ps(_mm256_sub_ps(b, a), fx)), lower = _mm256_add_ps(d, _mm256_mul_ps(_mm256_sub_ps(e, d), fx));
        const __m256 value = _mm256_add_ps(upper, _mm256_mul_ps(_mm256_sub_ps(lower, upper), fy));
        _mm256_storeu_ps(out[c], floats.empty() ? _mm256_mul_ps(value, unit) : value);
    }
    _mm256_zeroupper();
}
#endif

void Texture::sample(const float* at_u, const float* at_v, const float* levels, float (*out)[64], unsigned count) const {
    if (!sides.empty())
        throw GpuUnknown("a cube map read with two coordinates");
    sample_lanes(at_u, at_v, levels, out, count);
}

namespace {
unsigned face_of(float x, float y, float z) {
    const float ax = std::fabs(x), ay = std::fabs(y), az = std::fabs(z);
    if (ax >= ay && ax >= az)
        return x < 0.0f;
    return ay >= az ? 2 + (y < 0.0f) : 4 + (z < 0.0f);
}
// A direction, or how one changes, seen from a face: across it, down it and out of it.
void onto(unsigned face, float x, float y, float z, float& across, float& down, float& out) {
    const float side = face & 1 ? -1.0f : 1.0f;
    if (face < 2)
        across = -side * z, down = -y, out = side * x;
    else if (face < 4)
        across = x, down = side * z, out = side * y;
    else
        across = side * x, down = -y, out = side * z;
}
}  // namespace

void Texture::cube_place(float x, float y, float z, unsigned& face, float& u, float& v) {
    face = face_of(x, y, z);
    float across, down, most;
    onto(face, x, y, z, across, down, most);
    u = most > 0.0f ? (across / most + 1.0f) * 0.5f : 0.5f;
    v = most > 0.0f ? (down / most + 1.0f) * 0.5f : 0.5f;
}

float Texture::cube_level(const float (&d)[3], const float (&across)[3], const float (&down)[3]) const {
    const unsigned n = face_of(d[0], d[1], d[2]);
    float s, t, m, ds[2], dt[2], dm[2];
    onto(n, d[0], d[1], d[2], s, t, m);
    onto(n, across[0], across[1], across[2], ds[0], dt[0], dm[0]);
    onto(n, down[0], down[1], down[2], ds[1], dt[1], dm[1]);
    // How the place in the face, (s / m + 1) / 2, changes
    const float over = m > 0.0f ? 0.5f / (m * m) : 0.0f;
    return face(n).level((ds[0] * m - s * dm[0]) * over, (dt[0] * m - t * dm[0]) * over, (ds[1] * m - s * dm[1]) * over, (dt[1] * m - t * dm[1]) * over);
}

unsigned Texture::registers(As as, unsigned values, const float (*from)[64], std::uint32_t (*out)[64], unsigned count) const {
    if (as == As::Float) {
        for (unsigned c = 0; c < values; c++)
            std::memcpy(out[c], from[c], count * 4);
        return values;
    }
    if (as == As::Half) {
        for (unsigned c = 0; c < values; c++) {
            std::uint32_t half[64];
            to_halves(from[c], half, count);
            for (unsigned n = 0; n < count; n++)
                out[c / 2][n] = c % 2 ? out[c / 2][n] | half[n] << 16 : half[n];
        }
        return (values + 1) / 2;
    }
    if (raw == Raw::Byte) {  // the usual one
        for (unsigned n = 0; n < count; n++) {
            std::uint32_t word = 0;
            for (unsigned c = 0; c < 4; c++)
                word |= static_cast<std::uint32_t>(static_cast<std::int32_t>(std::clamp(from[c][n], 0.0f, 1.0f) * 255.0f + 0.5f)) << (8 * c);
            out[0][n] = word;
        }
        return 1;
    }
    if (raw == Raw::None)
        throw GpuUnknown("a texture that is read as stored, in an order or a format that has no such form");
    // As stored: the channels that the format has, at their width.
    const unsigned wide = raw_bits, stored = channels, each = 32 / wide;
    const unsigned words = (stored * wide + 31) / 32;
    const std::uint32_t all = wide == 32 ? ~0u : (1u << wide) - 1;
    for (unsigned w = 0; w < words; w++)
        std::fill_n(out[w], count, 0u);
    for (unsigned c = 0; c < stored; c++)
        for (unsigned n = 0; n < count; n++) {
            const float value = from[c][n];
            std::uint32_t bits;
            switch (raw) {
            case Raw::Unsigned:
            case Raw::Signed:
                bits = static_cast<std::uint32_t>(static_cast<std::int64_t>(std::llround(value * raw_scale)));
                break;
            case Raw::Half:
                bits = to_half(value);
                break;
            default:
                bits = std::bit_cast<std::uint32_t>(value);
                break;
            }
            out[c / each][n] |= (bits & all) << (c % each * wide);
        }
    return words;
}

void Texture::sample_cube(const float* x, const float* y, const float* z, const float* levels, float (*out)[64], unsigned count) const {
    if (sides.empty())
        throw GpuUnknown("a texture of two coordinates read as a cube map");
    float one[4][64];
    for (unsigned n = 0; n < count; n++) {
        unsigned n_face;
        float at_u, at_v;
        cube_place(x[n], y[n], z[n], n_face, at_u, at_v);
        face(n_face).sample_lanes(&at_u, &at_v, levels ? &levels[n] : nullptr, one, 1);
        for (unsigned c = 0; c < 4; c++)
            out[c][n] = one[c][0];
    }
}

void Texture::sample_lanes(const float* at_u, const float* at_v, const float* levels, float (*out)[64], unsigned count) const {
    if (unfiltered && (smooth_small || smooth_large || (mixes && !smaller.empty())))
        throw GpuUnknown("a texture of 32-bit values with its pixels mixed");
    const float last = static_cast<float>(smaller.size());
    for (unsigned n = 0; n < count; n++) {
#ifdef VITAEMU_AVX2
        if (kEight && n % 8 == 0 && n + 8 <= count && least == 0.0f && rim.empty()) {
            unsigned small = 0;
            for (unsigned k = 0; levels && k < 8; k++)
                small += levels[n + k] > 0.0f;
            if (!small || (small == 8 && smaller.empty())) {
                float eight[4][8];
                sample_eight(at_u + n, at_v + n, small ? smooth_small : smooth_large, eight);
                for (unsigned c = 0; c < 4; c++)
                    std::memcpy(&out[c][n], eight[c], sizeof eight[c]);
                n += 7;
                continue;
            }
        }
#endif
        const bool small = levels && levels[n] > 0.0f;  // not a number is not
        const bool smooth = small ? smooth_small : smooth_large;
        float one[4];
        if (smaller.empty() || (!small && least == 0.0f)) {
            sample_one(at_u[n], at_v[n], smooth, one);
        } else {
            const float at = std::min(small ? std::max(levels[n], least) : least, last);
            const float whole = std::floor(mixes ? at : at + 0.5f), part = mixes ? at - whole : 0.0f;
            const auto numbered = [&](float k) -> const Texture& { return k < 1.0f ? *this : smaller[static_cast<std::size_t>(k) - 1]; };
            numbered(whole).sample_one(at_u[n], at_v[n], smooth, one);
            if (part > 0.0f) {
                float next[4];
                numbered(whole + 1.0f).sample_one(at_u[n], at_v[n], smooth, next);
                for (unsigned c = 0; c < 4; c++)
                    one[c] += (next[c] - one[c]) * part;
            }
        }
        for (unsigned c = 0; c < 4; c++)
            out[c][n] = one[c];
    }
}

namespace {
// Where the parts of a texture are: a border, then its faces, each with its copies
struct Parts {
    unsigned faces;
    std::size_t apart, border, size, palette;
    explicit Parts(const Shape& s)
        : faces(s.cube ? 6 : 1), apart(s.cube ? face_step(s) : 0), border(s.bordered ? (std::size_t{8} * std::max(s.width, s.height) + 48) * (s.bits / 8) : 0),
          size(border + (faces - 1) * apart + (planar(s.format) ? planes_of(s).end : chain_bytes(s))), palette(s.format == kP4 ? 64 : s.format == kP8 ? 1024 : 0) {}
};

// All about a texture but its pixels
void begin(const TextureWords& words, const Shape& s, Texture& t) {
    t.width = s.width;
    t.height = s.height;
    if (s.layout != Layout::Strided) {
        t.u = outside(words[0] >> 6 & 7);
        t.v = outside(words[0] >> 3 & 7);
        t.smooth_small = words[0] >> 10 & 1;
        t.mixes = words[0] >> 9 & 1;
        t.bias = (static_cast<float>(words[0] >> 21 & 63) - 31.0f) / 8.0f;
    } else {
        t.u = t.v = Texture::Outside::Clamp;
        t.smooth_small = words[0] >> 12 & 1;
    }
    t.smooth_large = words[0] >> 12 & 1;
    // The least level: its low two bits are in the fourth word, its high two in the address.
    t.least = s.levels > 1 ? static_cast<float>(std::min((words[3] >> 26 & 3) | (words[2] & 3) << 2, s.levels - 1)) : 0.0f;
    t.unfiltered = words_of_32(s.format);
    describe(s, t);
    if (words[0] >> 13 & 1 || (s.layout != Layout::Strided && words[0] >> 11 & 1))
        throw GpuUnknown("a texture's filter " + hex(words[0] & 0x3C00));
}
}  // namespace

template <typename Work>
bool TextureCache::Pieces::all(Work&& work) const {
    std::size_t done = 0, inside = start;
    for (const std::uint8_t* page : pages) {
        const std::size_t length = std::min<std::size_t>(size - done, GpuView::kPage - inside);
        if (!work(done, page + inside, length))
            return false;
        done += length;
        inside = 0;
    }
    return true;
}

bool TextureCache::Pieces::same(const std::vector<std::uint8_t>& as) const {
    return as.size() == size && all([&](std::size_t done, const std::uint8_t* bytes, std::size_t length) { return !std::memcmp(as.data() + done, bytes, length); });
}

void TextureCache::Pieces::read(std::vector<std::uint8_t>& to) const {
    to.resize(size);
    all([&](std::size_t done, const std::uint8_t* bytes, std::size_t length) {
        std::memcpy(to.data() + done, bytes, length);
        return true;
    });
}

const Texture& TextureCache::get(GpuView& memory, const TextureWords& words, Later* later) {
    const Shape s = shape_of(words);
    const unsigned matrix = planar(s.format) ? s.swizzle >> 1 : s.swizzle >> 2;
    const ColourWords conversion = yuv(s.format) ? conversions[matrix] : ColourWords{};
    if (yuv(s.format) && conversion == ColourWords{})
        throw GpuUnknown("a texture of Y, Cb and Cr outside a picture");
    auto kept = std::find_if(kept_.begin(), kept_.end(), [&](const Kept& k) { return k.words == words && k.conversion == conversion; });
    const bool known = kept != kept_.end();
    if (known && !kept->unused)
        return *kept->texture;  // already used by this scene, whose memory does not change
    const Parts parts(s);
    const auto pieces = [&](std::uint32_t at, std::size_t size) {
        Pieces out;
        out.start = at % GpuView::kPage;
        out.size = size;
        for (std::size_t done = 0; done < size; done += GpuView::kPage - (at + done) % GpuView::kPage)
            out.pages.push_back(memory.page(at + static_cast<std::uint32_t>(done)));
        return out;
    };
    Pieces stored = pieces(s.at, parts.size), palette = pieces(s.palette, parts.palette);
    const bool taken = known && kept->picture > (later ? later->drawn : 0);
    const std::vector<bool> closed = ram_gate::closed(stored.pages), palette_closed = ram_gate::closed(palette.pages);
    const auto any = [](const std::vector<bool>& of) { return std::find(of.begin(), of.end(), true) != of.end(); };
    const bool left = later && (taken || any(closed) || any(palette_closed));
    if (taken && !left && wait)
        wait(kept->picture);
    if (!known) {
        kept = kept_.emplace(kept_.end());
        kept->words = words;
        kept->conversion = conversion;
    }
    try {
        if (!known)
            begin(words, s, *kept->texture);
        if (left) {
            leave(stored, closed, *later);
            leave(palette, palette_closed, *later);
            kept->picture = later->picture;
            later->waiting.push_back({&*kept, std::move(stored), std::move(palette)});
        } else if (!stored.same(kept->stored) || !palette.same(kept->palette)) {
            if (kept->texture.use_count() > 1) {  // a picture that is still being drawn has the old one
                kept->texture = std::make_shared<Texture>();
                begin(words, s, *kept->texture);
            }
            update(*kept, stored, palette);
        }
    } catch (...) {
        kept_.erase(kept);
        throw;
    }
    kept->unused = 0;
    return *kept->texture;
}

void TextureCache::leave(Pieces& pieces, const std::vector<bool>& closed, Later& later) {
    pieces.copies = std::make_unique_for_overwrite<std::uint8_t[]>(static_cast<std::size_t>(std::count(closed.begin(), closed.end(), false)) * GpuView::kPage);
    std::uint8_t* to = pieces.copies.get();
    for (std::size_t n = 0; n < closed.size(); n++) {
        std::uint8_t*& page = pieces.pages[n];
        if (closed[n]) {
            later.pages.push_back(page);
            page = ram_gate::inside(page);
        } else {
            page = static_cast<std::uint8_t*>(std::memcpy(to, page, GpuView::kPage));
            to += GpuView::kPage;
        }
    }
}

void TextureCache::Later::load() {
    // Nobody reads the pixels meanwhile: the pictures before this one are drawn, and those
    // after it wait for their turn.
    for (const Waiting& w : waiting)
        if (!w.stored.same(w.kept->stored) || !w.palette.same(w.kept->palette))
            update(*w.kept, w.stored, w.palette);
}

// What changed is taken apart again in the memory it has: pictures that the GPU draws and
// then reads change with every scene.
void TextureCache::update(Kept& k, const Pieces& stored, const Pieces& palette) {
    const Shape s = shape_of(k.words);
    const Parts parts(s);
    Texture& t = *k.texture;
    try {
        stored.read(k.stored);
        palette.read(k.palette);
        // One face: its copies, each half as large as the one before
        const auto face = [&](Texture& f, std::size_t start) {
            const std::uint8_t* from = k.stored.data() + start;
            f.smaller.clear();
            f.rim.clear();
            f.smaller.reserve(s.levels - 1);
            Shape level = s;
            for (unsigned n = 0; n < s.levels; n++) {
                Texture* to = &f;
                if (n) {
                    to = &f.smaller.emplace_back();
                    to->u = f.u;
                    to->v = f.v;
                    to->width = level.width;
                    to->height = level.height;
                }
                if (s.bordered) {  // the border lies before the pixels
                    with_rim(level, k.stored.data(), from, k.conversion, *to);
                    to->pixels.clear();
                    to->floats.clear();
                }
                take_apart(level, from, k.palette, k.conversion, *to);
                from += level.step;
                if (n + 1 < s.levels)
                    level = halved(level);
            }
        };
        t.sides.clear();
        face(t, parts.border);
        for (unsigned n = 1; n < parts.faces; n++) {
            Texture side;
            side.width = t.width;
            side.height = t.height;
            side.u = t.u;
            side.v = t.v;
            side.smooth_small = t.smooth_small;
            side.smooth_large = t.smooth_large;
            side.mixes = t.mixes;
            side.bias = t.bias;
            side.least = t.least;
            side.unfiltered = t.unfiltered;
            face(side, n * parts.apart);
            t.sides.push_back(std::move(side));
        }
    } catch (...) {
        k.stored.clear();  // like nothing that is in memory
        throw;
    }
}

std::vector<std::shared_ptr<const Texture>> TextureCache::used() const {
    std::vector<std::shared_ptr<const Texture>> out;
    for (const Kept& k : kept_)
        if (!k.unused)
            out.push_back(k.texture);
    return out;
}

void TextureCache::next_scene() {
    constexpr unsigned kScenes = 120;
    for (Kept& k : kept_)
        k.unused++;
    kept_.remove_if([](const Kept& k) { return k.unused > kScenes; });
}

}  // namespace vitaemu
