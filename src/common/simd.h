// The instructions of x86 that work on several values at once, by their usual names. An ARM
// processor does the same with its own: SIMDe (third party, headers only) has each of them in
// NEON, with the same outcome.
#pragma once

#if defined(_M_X64) || defined(__x86_64__)
#include <immintrin.h>
#else
#define SIMDE_ENABLE_NATIVE_ALIASES
#include <simde/x86/avx2.h>
#include <simde/x86/f16c.h>

// SIMDe takes the 16-bit floats one by one, and leaves a signalling NaN signalling. NEON's own
// instructions for them do what x86's do; the rounding is always to the nearest here. The first
// way is hidden from the compiler, which else takes there and back again for nothing at all.
#undef _mm256_cvtph_ps
#undef _mm256_cvtps_ph
inline __m256 _mm256_cvtph_ps(__m128i halves) {
    const int64x2_t from = simde__m128i_to_neon_i64(halves);
    float32x4_t low, high;
    __asm__("fcvtl %0.4s, %1.4h" : "=w"(low) : "w"(from));
    __asm__("fcvtl2 %0.4s, %1.8h" : "=w"(high) : "w"(from));
    return _mm256_set_m128(simde__m128_from_neon_f32(high), simde__m128_from_neon_f32(low));
}
inline __m128i _mm256_cvtps_ph(__m256 values, int) {
    const float16x4_t low = vcvt_f16_f32(simde__m128_to_neon_f32(_mm256_castps256_ps128(values)));
    return simde__m128i_from_neon_i64(vreinterpretq_s64_f16(vcvt_high_f16_f32(low, simde__m128_to_neon_f32(_mm256_extractf128_ps(values, 1)))));
}
#ifndef _mm256_zeroupper
#define _mm256_zeroupper() static_cast<void>(0)  // for x86's own registers
#endif
#endif
