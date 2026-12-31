// How the shader processor adds, multiplies and works out its functions with 32-bit floats: its
// own ways, short of what a PC's processor does, found on a dev kit and the same bit for bit
// (docs/hardware/gpu.md, "What a shader makes of 32-bit floats"). One number at a time, and eight.
//
// What is smaller than a normal number is 0, given or taken. What is not a number is 7FFFFFFF.
#pragma once

#include <cstdint>

#include "hw/gpu/lanes.h"

namespace vitaemu::chip {

float product(float a, float b);
float sum(float a, float b);  // of a product and a third number too: that has no way of its own
float sum_of_products(const float* a, const float* b, unsigned count);  // up to four, cut off once
float reciprocal(float v);
float reciprocal_root(float v);
float log2(float v);
float exp2(float v);

// The functions are parabolas, one for each stretch: the start times 2^15, the slope times the
// place from the stretch's middle, and the square of that place without its two lowest bits, over
// 2^15; all as whole numbers, and rounded once.
struct Parabola {
    std::int32_t start, slope, square;
};
extern const Parabola kReciprocal[128];      // of 1 to 2
extern const Parabola kReciprocalRoot[128];  // of 1 to 2, then of 2 to 4
extern const Parabola kLog2[64];             // of 1 to 2
extern const Parabola kExp2[64];             // of 0 to 1

#if VITAEMU_EIGHTS
// For eight. FlushDenormals has to be there.
namespace eights {
// What `slow` gives if there is anything in the mask, which hardly ever happens. That has to be `usual`
// for each of the eight that is not in it.
VITAEMU_AVX2 VITAEMU_ALWAYS bool any(__m256i mask) { return !_mm256_testz_si256(mask, mask); }
template <class Slow>
VITAEMU_AVX2 VITAEMU_ALWAYS __m256i rarely(__m256i mask, __m256i usual, const Slow& slow) {
    if (any(mask)) [[unlikely]]
        return slow();
    return usual;
}
VITAEMU_ALWAYS void better_order(__m256i& /*unused*/, __m256i& /*unused*/) {}
#include "hw/gpu/chip_eights.inc"
}  // namespace eights
#endif

}  // namespace vitaemu::chip
