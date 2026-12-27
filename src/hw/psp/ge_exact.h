// The numbers of the PSP's graphics engine and what it does with them, as others measured it on a
// PSP and published it: https://www.ppsspp.org/docs/psp-hardware/gpu/arithmetic/ and the pages
// beside it. A number there is a float with 15 bits after the point instead of 23; what does not
// fit is cut off, a denormal is nothing, and there is no division: reciprocals come from tables.
//
// The tables' values are those of PPSSPP (GPU/Software/GEMath.cpp, Copyright (c) 2012- PPSSPP
// Project, GNU General Public License 2.0 or later); the code is not.
//
// Used with --psp-exact (docs/hardware/psp.md, "Exactly").
#pragma once

#include <bit>
#include <cstdint>
#include <initializer_list>

namespace vitaemu::ge_exact {

inline std::uint32_t bits(float v) { return std::bit_cast<std::uint32_t>(v); }
inline unsigned exponent(float v) { return bits(v) >> 23 & 0xFF; }  // 127 for 1; 0 for nothing, 255 for no number
inline bool finite(float v) { return exponent(v) != 255; }

// A float as the engine keeps it.
inline float cut(float v) { return std::bit_cast<float>(exponent(v) ? bits(v) & 0xFFFFFF00 : bits(v) & 0x80000000); }

float product(float a, float b);  // cut
// Without spare bits: both are first cut to the last place of the larger. The sum may have one bit
// more than fits; sum() cuts it.
float add(float a, float b);
inline float sum(float a, float b) { return cut(add(a, b)); }

// A sum of products has no order: all are cut to the last place of the one with the highest, and
// only the sum is cut again.
struct Term {
    std::int64_t part = 0;
    int place = kNone;  // of its last bit
    static constexpr int kNone = -100000;
};
Term term(float a, float b);  // neither is cut first
float sum(std::initializer_list<Term> terms);
inline float dot(const float* a, const float* b) { return sum({term(a[0], b[0]), term(a[1], b[1]), term(a[2], b[2])}); }

float reciprocal(float v);
float root(float v);           // 1 / sqrt(v), for v above 0
float normalize(float* v);     // three numbers, to length 1; returns the length, 0 for one that stays as it is
// u or v of a pixel, from what goes straight across the screen: 24 bits instead of 16.
float texture_coordinate(float straight, float reciprocal_of_q);

// v to the power of e, for light: log2 and its inverse are straight lines between the powers of 2.
float power(float v, float e);
float exponent_register(float e);  // of a light or a material: four bits after the point, up to 496
int log16(float v);                // log2 in sixteenths, the same way

// The colour arithmetic: 255 is one.
inline int times(int a, int b) { return (2 * a + 1) * (2 * b + 1) >> 10; }
int scaled(int color, float factor);  // factor from 0 to 1

// Straight lines and planes across the screen. The slopes come from one reciprocal of the
// primitive's size, not from a division for each.
struct Setup {
    explicit Setup(std::uint64_t size);  // above 0, below 2^47
    // change / size in 1/2^14, for a change that is a product of a value and a distance
    std::int64_t slope(std::int64_t change) const;
    std::int64_t part;
    int shift;
};

// Where the engine keeps what belongs at `offset` of the video RAM in a depth buffer, from
// https://www.ppsspp.org/docs/psp-hardware/gpu/image-formats/. `order`: 0, or the power of two
// that the driver chose; `wide`: the picture drawn with it has 32 bits a pixel. It only moves
// pieces of 32 bytes, and none out of its block of depth_block(order) bytes.
std::uint32_t depth_place(std::uint32_t offset, std::uint32_t order, bool wide);
constexpr std::uint32_t depth_block(std::uint32_t order) { return order ? order << 4 : 0x800; }

}  // namespace vitaemu::ge_exact
