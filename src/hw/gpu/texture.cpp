#include "hw/gpu/texture.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <utility>

#include "hw/gpu/usse.h"

#if defined(_M_X64) || defined(__x86_64__)
#include <immintrin.h>
#include <intrin.h>
#define VITAEMU_AVX2 1
#endif

namespace vitaemu {

namespace {
std::string hex(std::uint32_t v) {
    char text[16];
    std::snprintf(text, sizeof text, "0x%x", static_cast<unsigned>(v));
    return text;
}

enum class Layout { Swizzled = 0, Linear = 3, Tiled = 4, Strided = 6 };
enum Format : std::uint32_t {
    kU8 = 0x00, kU4444 = 0x02, kU1555 = 0x04, kU565 = 0x05, kU8U8 = 0x07, kF16 = 0x0B, kU8888 = 0x0C, kF16x4 = 0x1B,
    kBc1 = 0x85, kBc2 = 0x86, kBc3 = 0x87, kYuv420 = 0x91, kP4 = 0x94, kP8 = 0x95, kU888 = 0x98,
};

struct Shape {
    Layout layout;
    std::uint32_t format, swizzle, at, palette;
    unsigned width, height, stride;  // stride in pixels, or in blocks of 4 x 4
    unsigned bits;                   // of a pixel, or of a block
    bool blocks;
    std::size_t size;
    unsigned levels;  // the picture itself and its smaller copies
};

unsigned bits_of(std::uint32_t format) {
    switch (format) {
    case kP4:
        return 4;
    case kU8:
    case kP8:
        return 8;
    case kYuv420:
        return 12;  // with its share of the other two planes
    case kU4444:
    case kU1555:
    case kU565:
    case kU8U8:
    case kF16:
        return 16;
    case kU888:
        return 24;
    case kU8888:
        return 32;
    case kF16x4:
    case kBc1:
        return 64;
    case kBc2:
    case kBc3:
        return 128;
    default:
        throw GpuUnknown("a texture of format " + hex(format));
    }
}

// The place of x and y with their bits taken in turns, y first, for as long as both have some.
std::size_t swizzled(unsigned x, unsigned y, unsigned width, unsigned height) {
    const unsigned shared = static_cast<unsigned>(std::countr_zero(std::min(width, height)));
    std::size_t at = 0;
    for (unsigned n = 0; n < shared; n++)
        at |= static_cast<std::size_t>((y >> n & 1) | (x >> n & 1) << 1) << (2 * n);
    return at | static_cast<std::size_t>((width > height ? x : y) >> shared) << (2 * shared);
}

std::size_t place(const Shape& s, unsigned x, unsigned y, unsigned width, unsigned height) {
    switch (s.layout) {
    case Layout::Swizzled:
        return swizzled(x, y, width, height);
    case Layout::Tiled:
        return (std::size_t{x / 32} + std::size_t{y / 32} * ((width + 31) / 32)) * 1024 + (y % 32) * 32 + x % 32;
    default:
        return std::size_t{y} * s.stride + x;
    }
}

std::uint32_t rgba(unsigned r, unsigned g, unsigned b, unsigned a) { return r | g << 8 | b << 16 | a << 24; }
unsigned wider(unsigned value, unsigned bits) {  // to 8 bits
    return bits == 1 ? value * 255 : bits == 4 ? value * 17 : bits == 5 ? value << 3 | value >> 2 : value << 2 | value >> 4;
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

// A block of 4 x 4 pixels: two colours and what lies between them, and a pick for every pixel.
void block(std::uint32_t format, const std::uint8_t* from, std::uint32_t (&out)[16]) {
    const std::uint8_t* colours = format == kBc1 ? from : from + 8;
    const std::uint32_t c0 = little(colours, 2), c1 = little(colours + 2, 2), picks = little(colours + 4, 4);
    int c[4][3] = {{static_cast<int>(wider(c0 >> 11, 5)), static_cast<int>(wider(c0 >> 5 & 63, 6)), static_cast<int>(wider(c0 & 31, 5))},
                   {static_cast<int>(wider(c1 >> 11, 5)), static_cast<int>(wider(c1 >> 5 & 63, 6)), static_cast<int>(wider(c1 & 31, 5))}, {}, {}};
    const bool three = format == kBc1 && c0 <= c1;
    for (unsigned n = 0; n < 3; n++) {
        c[2][n] = three ? (c[0][n] + c[1][n]) / 2 : (2 * c[0][n] + c[1][n]) / 3;
        c[3][n] = three ? 0 : (c[0][n] + 2 * c[1][n]) / 3;
    }
    unsigned alphas[8] = {from[0], from[1]};
    for (unsigned n = 1; n < 7; n++)
        alphas[n + 1] = alphas[0] > alphas[1] ? ((7 - n) * alphas[0] + n * alphas[1]) / 7
                        : n < 5               ? ((5 - n) * alphas[0] + n * alphas[1]) / 5
                        : n == 5              ? 0
                                              : 255;
    std::uint64_t alpha_picks = little(from + 2, 4) | static_cast<std::uint64_t>(little(from + 6, 2)) << 32;
    for (unsigned n = 0; n < 16; n++) {
        const unsigned pick = picks >> (2 * n) & 3;
        unsigned alpha = three && pick == 3 ? 0 : 255;
        if (format == kBc2)
            alpha = (from[n / 2] >> (n % 2 * 4) & 15) * 17;
        else if (format == kBc3)
            alpha = alphas[alpha_picks >> (3 * n) & 7];
        out[n] = rgba(static_cast<unsigned>(c[pick][0]), static_cast<unsigned>(c[pick][1]), static_cast<unsigned>(c[pick][2]), alpha);
    }
}

Texture::Outside outside(std::uint32_t mode) {
    if (mode > 3)
        throw GpuUnknown("a texture with a border");
    return static_cast<Texture::Outside>(mode);
}

// How long its lines are and how much memory it takes
void measure(Shape& s) {
    const unsigned across = s.blocks ? (s.width + 3) / 4 : s.width, down = s.blocks ? (s.height + 3) / 4 : s.height;
    s.stride = s.blocks ? across : (across + 7) & ~7u;
    s.size = s.layout == Layout::Tiled      ? std::size_t{(across + 31) / 32} * ((down + 31) / 32) * 1024
             : s.layout == Layout::Swizzled ? std::size_t{across} * down
                                            : std::size_t{s.stride} * down;
    s.size = (s.size * s.bits + 7) / 8;
}

Shape shape_of(const TextureWords& w) {
    Shape s{};
    const std::uint32_t type = w[1] >> 29;
    if (type != 0 && type != 3 && type != 4 && type != 6)
        throw GpuUnknown("a texture of type " + std::to_string(type));
    s.layout = static_cast<Layout>(type);
    s.format = (w[1] >> 24 & 0x1F) | (w[0] & 0x8000'0000 ? 0x80 : 0);
    s.swizzle = w[3] >> 28 & 7;
    s.at = w[2] & ~3u;
    s.palette = (w[3] & 0x03FF'FFFF) << 6;
    s.width = type == 0 ? 1u << (w[1] >> 16 & 15) : (w[1] >> 12 & 0xFFF) + 1;
    s.height = type == 0 ? 1u << (w[1] & 15) : (w[1] & 0xFFF) + 1;
    s.bits = bits_of(s.format);
    s.blocks = s.format >= kBc1 && s.format <= kBc3;
    if (!(w[3] & 0x8000'0000))
        throw GpuUnknown("a texture whose addresses count pixels");
    if (w[0] & 0x1800'0000)
        throw GpuUnknown("a texture with gamma");
    const unsigned copies = w[0] >> 17 & 15;
    s.levels = type == 6 || copies == 15 ? 1 : copies + 1;  // 15: made with a count of none at all
    if (s.levels > 1) {
        if (s.layout == Layout::Tiled || !std::has_single_bit(s.width) || !std::has_single_bit(s.height))
            throw GpuUnknown("a texture of type " + std::to_string(type) + " and " + std::to_string(s.width) + " x " + std::to_string(s.height) + " with smaller copies of itself");
        if (s.levels > static_cast<unsigned>(std::bit_width(std::max(s.width, s.height))))
            throw GpuUnknown("a texture with more copies of itself than it has sizes");
        if (w[2] & 3 || w[3] & 0x0C00'0000)
            throw GpuUnknown("a texture whose largest copies are left out");
    }
    if (s.format == kYuv420 && (s.layout != Layout::Linear || s.levels > 1 || s.width % 16 || s.height % 2 || s.swizzle > 3))
        throw GpuUnknown("a texture in three planes of type " + std::to_string(type) + ", " + std::to_string(s.width) + " x " + std::to_string(s.height) + " and order " + std::to_string(s.swizzle));
    measure(s);
    if (type == 6) {
        s.stride = (((w[0] >> 9 & 7) | (w[0] >> 14 & 0x1FF8) | (w[0] & 6) << 12) + 1) * 32 / s.bits;
        s.size = (std::size_t{s.stride} * (s.blocks ? (s.height + 3) / 4 : s.height) * s.bits + 7) / 8;
    }
    return s;
}

// The next smaller copy, which lies right behind this one
Shape halved(Shape s) {
    s.width = std::max(s.width / 2, 1u);
    s.height = std::max(s.height / 2, 1u);
    measure(s);
    return s;
}

// The same orders as for bytes.
std::array<float, 4> halves(std::uint32_t format, std::uint32_t swizzle, const std::uint8_t* from) {
    if (format == kF16) {
        const float v = from_half(little(from, 2)), other = swizzle == 2 || swizzle == 7 ? 1.0f : 0.0f;
        if (swizzle < 3)
            return {v, other, other, other};
        if (swizzle > 5)
            return {other, other, other, v};
        return {v, v, v, swizzle == 3 ? v : swizzle == 4 ? 0.0f : 1.0f};
    }
    static constexpr std::uint8_t kOrder[4][4] = {{0, 1, 2, 3}, {2, 1, 0, 3}, {3, 2, 1, 0}, {1, 2, 3, 0}};
    std::array<float, 4> out;
    for (unsigned c = 0; c < 4; c++)
        out[c] = c == 3 && swizzle > 3 ? 1.0f : from_half(little(from + 2 * kOrder[swizzle & 3][c], 2));
    return out;
}

// Y for every pixel, then Cb and Cr, or Cr and Cb, for every four.
void planes(const Shape& s, const std::uint8_t* stored, const ColourWords& conversion, Texture& t) {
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
    const std::uint8_t* first = stored + std::size_t{s.width} * s.height;
    const std::uint8_t* second = first + std::size_t{s.width} * s.height / 4;
    if (s.swizzle & 1)
        std::swap(first, second);
    t.pixels.clear();
    t.pixels.reserve(std::size_t{t.width} * t.height);
    for (unsigned y = 0; y < t.height; y++)
        for (unsigned x = 0; x < t.width; x++) {
            const std::size_t at = std::size_t{y / 2} * (s.width / 2) + x / 2;
            const int luma = stored[std::size_t{y} * s.width + x], cb = first[at], cr = second[at];
            unsigned out[3];
            for (unsigned c = 0; c < 3; c++)
                out[c] = static_cast<unsigned>(std::clamp((luma * by[c][0] + cb * by[c][1] + cr * by[c][2] + add[c] + 256) >> 9, 0, 255));
            t.pixels.push_back(rgba(out[0], out[1], out[2], 255));
        }
}

void take_apart(const Shape& s, const std::uint8_t* stored, const std::vector<std::uint8_t>& palette, const ColourWords& conversion, Texture& t) {
    if (s.format == kYuv420)
        return planes(s, stored, conversion, t);
    if (s.format == kF16x4 || s.format == kF16) {
        t.floats.clear();
        t.floats.reserve(std::size_t{t.width} * t.height);
        for (unsigned y = 0; y < t.height; y++)
            for (unsigned x = 0; x < t.width; x++)
                t.floats.push_back(halves(s.format, s.swizzle, stored + place(s, x, y, s.width, s.height) * (s.bits / 8)));
        return;
    }
    t.pixels.resize(std::size_t{t.width} * t.height);
    if (s.blocks) {
        const unsigned across = (s.width + 3) / 4, down = (s.height + 3) / 4;
        for (unsigned by = 0; by < down; by++)
            for (unsigned bx = 0; bx < across; bx++) {
                std::uint32_t out[16];
                block(s.format, stored + place(s, bx, by, across, down) * (s.bits / 8), out);
                for (unsigned y = 0; y < 4 && by * 4 + y < t.height; y++)
                    for (unsigned x = 0; x < 4 && bx * 4 + x < t.width; x++)
                        t.pixels[std::size_t{by * 4 + y} * t.width + bx * 4 + x] = s.swizzle & 1 ? out[y * 4 + x] | 0xFF00'0000 : out[y * 4 + x];
            }
        return;
    }
    std::array<std::uint32_t, 256> colours{};
    for (std::size_t n = 0; n < palette.size() / 4; n++)
        colours[n] = colour(kU8888, s.swizzle, little(palette.data() + 4 * n, 4));
    if (s.format == kU8)
        for (unsigned n = 0; n < 256; n++)
            colours[n] = colour(kU8, s.swizzle, n);
    const bool plain = s.format == kU8888 && s.swizzle == 0;
    // In every layout, x and y each add their own part to the place of a pixel.
    std::vector<std::uint32_t> across(t.width);
    for (unsigned x = 0; x < t.width; x++)
        across[x] = static_cast<std::uint32_t>(place(s, x, 0, s.width, s.height));
    std::uint32_t* out = t.pixels.data();
    for (unsigned y = 0; y < t.height; y++, out += t.width) {
        const std::size_t row = place(s, 0, y, s.width, s.height);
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
    const float x = held(at_u * static_cast<float>(width)), y = held(at_v * static_cast<float>(height));
    if (!smooth) {
        const std::size_t at = static_cast<std::size_t>(inside(static_cast<int>(std::floor(y)), h, v)) * width +
                               static_cast<std::size_t>(inside(static_cast<int>(std::floor(x)), w, u));
        for (unsigned c = 0; c < 4; c++)
            out[c] = floats.empty() ? static_cast<float>(pixels[at] >> (8 * c) & 255) * (1.0f / 255.0f) : floats[at][c];
        return;
    }
    const float left = std::floor(x - 0.5f), top = std::floor(y - 0.5f), fx = x - 0.5f - left, fy = y - 0.5f - top;
    const int x0 = static_cast<int>(left), y0 = static_cast<int>(top);
    const std::size_t row0 = static_cast<std::size_t>(inside(y0, h, v)) * width, row1 = static_cast<std::size_t>(inside(y0 + 1, h, v)) * width;
    const std::size_t xa = static_cast<std::size_t>(inside(x0, w, u)), xb = static_cast<std::size_t>(inside(x0 + 1, w, u));
    const auto mix = [&](float a, float b, float d, float e) {
        const float upper = a + (b - a) * fx, lower = d + (e - d) * fx;
        return upper + (lower - upper) * fy;
    };
    if (!floats.empty()) {
        const float *const a = floats[row0 + xa].data(), *const b = floats[row0 + xb].data(), *const d = floats[row1 + xa].data(), *const e = floats[row1 + xb].data();
        for (unsigned c = 0; c < 4; c++)
            out[c] = mix(a[c], b[c], d[c], e[c]);
        return;
    }
    const std::uint32_t a = pixels[row0 + xa], b = pixels[row0 + xb], d = pixels[row1 + xa], e = pixels[row1 + xb];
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
    const float last = static_cast<float>(smaller.size());
    for (unsigned n = 0; n < count; n++) {
#ifdef VITAEMU_AVX2
        if (kEight && n % 8 == 0 && n + 8 <= count) {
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
        if (!small || smaller.empty()) {
            sample_one(at_u[n], at_v[n], smooth, one);
        } else {
            const float at = std::min(levels[n], last), whole = std::floor(mixes ? at : at + 0.5f), part = mixes ? at - whole : 0.0f;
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

const Texture& TextureCache::get(GpuView& memory, const TextureWords& words) {
    const Shape s = shape_of(words);
    const std::size_t colours = s.format == kP4 ? 64 : s.format == kP8 ? 1024 : 0;
    const ColourWords conversion = s.format == kYuv420 ? conversions[s.swizzle >> 1] : ColourWords{};
    if (s.format == kYuv420 && conversion == ColourWords{})
        throw GpuUnknown("a texture of Y, Cb and Cr outside a picture");
    std::size_t size = 0;
    for (auto [n, level] = std::pair{0u, s}; n < s.levels; n++, level = halved(level))
        size += level.size;
    const auto found = std::find_if(kept_.begin(), kept_.end(), [&](const Kept& k) { return k.words == words && k.conversion == conversion; });
    if (found != kept_.end()) {
        if (!found->unused)
            return found->texture;  // already used by this scene, whose memory does not change
        if (memory.same(s.at, found->stored.data(), size) && memory.same(s.palette, found->palette.data(), colours)) {
            found->unused = 0;
            return found->texture;
        }
    }
    // What changed is taken apart again in the memory it has: pictures that the GPU draws and
    // then reads change with every scene.
    const auto kept = found != kept_.end() ? found : kept_.emplace(kept_.end());
    Kept& k = *kept;
    k.words = words;
    k.conversion = conversion;
    k.unused = 0;
    Texture& t = k.texture;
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
    if (words[0] >> 13 & 1 || (s.layout != Layout::Strided && words[0] >> 11 & 1)) {
        kept_.erase(kept);
        throw GpuUnknown("a texture's filter " + hex(words[0] & 0x3C00));
    }
    try {
        k.stored.resize(size);
        memory.read(s.at, k.stored.data(), size);
        k.palette.resize(colours);
        memory.read(s.palette, k.palette.data(), colours);
        const std::uint8_t* from = k.stored.data();
        t.smaller.clear();
        take_apart(s, from, k.palette, conversion, t);
        Texture smaller;
        smaller.u = t.u;
        smaller.v = t.v;
        t.smaller.reserve(s.levels - 1);
        for (Shape level = s; t.smaller.size() + 1 < s.levels;) {
            from += level.size;
            level = halved(level);
            smaller.width = level.width;
            smaller.height = level.height;
            take_apart(level, from, k.palette, conversion, t.smaller.emplace_back(smaller));
        }
    } catch (...) {
        kept_.erase(kept);
        throw;
    }
    return t;
}

void TextureCache::next_scene() {
    constexpr unsigned kScenes = 120;
    for (Kept& k : kept_)
        k.unused++;
    kept_.remove_if([](const Kept& k) { return k.unused > kScenes; });
}

}  // namespace vitaemu
