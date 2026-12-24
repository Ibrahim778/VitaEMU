// What the drawing does for many pixels at once: eight at a time where the processor can,
// with the same outcome where it cannot.
#pragma once

#include <cstdint>

#if defined(_M_X64) || defined(__x86_64__)
#include <immintrin.h>
#define VITAEMU_EIGHTS 1
#ifdef _MSC_VER
#define VITAEMU_AVX2
#define VITAEMU_ALWAYS __forceinline
#else
#define VITAEMU_AVX2 __attribute__((target("avx2,f16c")))
#define VITAEMU_ALWAYS inline __attribute__((always_inline))
#endif
#endif

namespace vitaemu {

// The processor has AVX2 and 16-bit floats, the system keeps their registers, and nobody has
// asked to do without them.
bool eights();
void allow_eights(bool allowed);  // for tests, while nothing is drawn

// The pixels of a tile are done in groups of up to four pieces of 8 x 2. A piece has 16 lanes:
// its upper line, then its lower one.
inline constexpr unsigned kPiece = 16, kBelow = 8;

// value[0] + value[1] * x + value[2] * y at each lane, times w if there is one.
void interpolate(const float* value, const float* x, const float* y, const float* w, float* out, unsigned lanes);

// The middles of eight pixels of a line, the first of which is the pixel `first`, less `from`.
void middles(unsigned first, float from, float out[8]);
// 1 / v at each lane.
void invert(float* v, unsigned lanes);

// For 32 pixels of a row, a bit for each: none of the three sides' values is below 0. They are
// `start` at the first pixel, and `across` more at each next one.
std::uint32_t inside_sides(const std::int64_t start[3], const std::int64_t across[3]);

// The same for the lines `first` to `last` of a tile, of which only the pixels of `columns` count:
// the values are `down` more on each next line. All that comes up fits into 32 bits if `narrow`.
struct Sides {
    std::int64_t start[3], across[3], down[3];
    bool narrow;
};
void inside_lines(const Sides& sides, unsigned first, unsigned last, std::uint32_t columns, std::uint32_t lines[32]);

// Pairs of values as 16-bit floats, the first ones in the low half; and four values, held
// between 0 and 1, as bytes, the first one the lowest.
void as_halves(const float* low, const float* high, std::uint32_t* out, unsigned lanes);
void as_bytes(const float* const from[4], std::uint32_t* out, unsigned lanes);

// The depth test of a row of 32 pixels: of those in `bits`, the ones that pass.
struct DepthRow {
    float start, across, down;  // the plane of the depth
    float left, x, y;           // the row's first pixel on the screen, and what it is off by in the plane; its line in it
    std::uint32_t compare;      // a bit each for less, equal and greater
    bool stays;                 // what passes does not leave its depth there
};
std::uint32_t test_depth(const DepthRow& row, std::uint32_t bits, float kept[32]);

// Of eight pixels, those whose bit is set, over the ones that are there; and one colour for the
// pixels of a row of 32 whose bits are set.
void place_eight(std::uint32_t* to, const std::uint32_t* from, unsigned bits);
void place_colour(std::uint32_t* to, std::uint32_t colour, std::uint32_t bits);

// A bit for each pixel of two rows of 32 that is not the same in both.
std::uint32_t unlike(const std::uint32_t* a, const std::uint32_t* b);

// The mean of four samples of each pixel of a row of 32, byte by byte, into the first.
void mean_of_bytes(std::uint32_t* a, const std::uint32_t* b, const std::uint32_t* c, const std::uint32_t* d);

}  // namespace vitaemu
