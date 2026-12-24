// What the drawing does for many pixels at once: eight at a time where the processor can,
// with the same outcome where it cannot.
#pragma once

#include <cstdint>

#if defined(_M_X64) || defined(__x86_64__)
#include <immintrin.h>
#define VITAEMU_EIGHTS 1
#ifdef _MSC_VER
#define VITAEMU_AVX2
#else
#define VITAEMU_AVX2 __attribute__((target("avx2,f16c")))
#endif
#endif

namespace vitaemu {

// The processor has AVX2 and 16-bit floats, and the system keeps their registers.
extern const bool kEights;

// value[0] + value[1] * x + value[2] * y at each lane, times w if there is one.
void interpolate(const float* value, const float* x, const float* y, const float* w, float* out, unsigned lanes);

// For 32 pixels of a row, a bit for each: none of the three sides' values is below 0. They are
// `start` at the first pixel, and `across` more at each next one.
std::uint32_t inside_sides(const std::int64_t start[3], const std::int64_t across[3]);

// All ones for each lane whose bit is set.
void spread(std::uint32_t bits, std::uint32_t out[32]);

}  // namespace vitaemu
