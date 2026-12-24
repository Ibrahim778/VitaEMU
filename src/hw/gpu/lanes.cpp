#include "hw/gpu/lanes.h"

#ifdef _MSC_VER
#include <intrin.h>
#endif

namespace vitaemu {

const bool kEights = [] {
#if !VITAEMU_EIGHTS
    return false;
#elif defined(_MSC_VER)
    int info[4];
    __cpuid(info, 1);
    const int needed = 1 << 29 | 1 << 28 | 1 << 27;
    if ((info[2] & needed) != needed || (_xgetbv(0) & 6) != 6)
        return false;
    __cpuidex(info, 7, 0);
    return (info[1] & 1 << 5) != 0;
#else
    __builtin_cpu_init();
    return __builtin_cpu_supports("avx2") && __builtin_cpu_supports("f16c");
#endif
}();

#if VITAEMU_EIGHTS
namespace {
VITAEMU_AVX2 void interpolate_eights(const float* value, const float* x, const float* y, const float* w, float* out, unsigned lanes) {
    const __m256 start = _mm256_set1_ps(value[0]), across = _mm256_set1_ps(value[1]), down = _mm256_set1_ps(value[2]);
    for (unsigned n = 0; n < lanes; n += 8) {
        __m256 v = _mm256_add_ps(_mm256_add_ps(start, _mm256_mul_ps(across, _mm256_loadu_ps(x + n))), _mm256_mul_ps(down, _mm256_loadu_ps(y + n)));
        if (w)
            v = _mm256_mul_ps(v, _mm256_loadu_ps(w + n));
        _mm256_storeu_ps(out + n, v);
    }
    _mm256_zeroupper();
}

VITAEMU_AVX2 std::uint32_t inside_eights(const std::int64_t start[3], const std::int64_t across[3]) {
    __m256i side[3], step[3];
    for (unsigned n = 0; n < 3; n++) {
        const std::int64_t a = across[n];
        side[n] = _mm256_add_epi64(_mm256_set1_epi64x(start[n]), _mm256_setr_epi64x(0, a, 2 * a, 3 * a));
        step[n] = _mm256_set1_epi64x(4 * a);
    }
    std::uint32_t outside = 0;
    for (unsigned x = 0; x < 32; x += 4) {
        const __m256i any = _mm256_or_si256(_mm256_or_si256(side[0], side[1]), side[2]);
        outside |= static_cast<std::uint32_t>(_mm256_movemask_pd(_mm256_castsi256_pd(any))) << x;
        for (unsigned n = 0; n < 3; n++)
            side[n] = _mm256_add_epi64(side[n], step[n]);
    }
    _mm256_zeroupper();
    return ~outside;
}

VITAEMU_AVX2 void spread_eights(std::uint32_t bits, std::uint32_t out[32]) {
    const __m256i each = _mm256_setr_epi32(1, 2, 4, 8, 16, 32, 64, 128);
    for (unsigned n = 0; n < 32; n += 8) {
        const __m256i own = _mm256_and_si256(_mm256_set1_epi32(static_cast<int>(bits >> n)), each);
        _mm256_storeu_si256(reinterpret_cast<__m256i*>(out + n), _mm256_cmpeq_epi32(own, each));
    }
    _mm256_zeroupper();
}
}  // namespace
#endif

void interpolate(const float* value, const float* x, const float* y, const float* w, float* out, unsigned lanes) {
#if VITAEMU_EIGHTS
    if (kEights && lanes % 8 == 0)
        return interpolate_eights(value, x, y, w, out, lanes);
#endif
    for (unsigned n = 0; n < lanes; n++) {
        out[n] = value[0] + value[1] * x[n] + value[2] * y[n];
        if (w)
            out[n] *= w[n];
    }
}

std::uint32_t inside_sides(const std::int64_t start[3], const std::int64_t across[3]) {
#if VITAEMU_EIGHTS
    if (kEights)
        return inside_eights(start, across);
#endif
    std::uint32_t out = 0;
    for (unsigned x = 0; x < 32; x++) {
        const auto side = [&](unsigned n) { return start[n] + across[n] * x; };
        if ((side(0) | side(1) | side(2)) >= 0)
            out |= 1u << x;
    }
    return out;
}

void spread(std::uint32_t bits, std::uint32_t out[32]) {
#if VITAEMU_EIGHTS
    if (kEights)
        return spread_eights(bits, out);
#endif
    for (unsigned n = 0; n < 32; n++)
        out[n] = bits >> n & 1 ? ~0u : 0;
}

}  // namespace vitaemu
