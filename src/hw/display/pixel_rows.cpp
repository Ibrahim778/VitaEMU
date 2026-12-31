#include "hw/display/pixel_rows.h"

#include <algorithm>
#include <cstring>

#include "hw/gpu/lanes.h"

namespace vitaemu {

namespace {

#if VITAEMU_EIGHTS

VITAEMU_AVX2 __m256i load(const void* from) { return _mm256_loadu_si256(static_cast<const __m256i*>(from)); }
VITAEMU_AVX2 void store(void* to, __m256i v) { _mm256_storeu_si256(static_cast<__m256i*>(to), v); }
// Two times eight numbers below 65536 to sixteen of 16 bits, in order
VITAEMU_AVX2 __m256i words(__m256i a, __m256i b) { return _mm256_permute4x64_epi64(_mm256_packus_epi32(a, b), 0xD8); }

VITAEMU_AVX2 std::size_t split_eights(const std::uint8_t* from, unsigned red, unsigned blue,
                                      std::uint16_t* const (&to)[4], std::size_t count) {
    const __m256i byte = _mm256_set1_epi32(0xFF);
    const unsigned at[4] = {red, 8, blue, 24};
    std::size_t n = 0;
    for (; n + 16 <= count; n += 16) {
        const __m256i a = load(from + 4 * n);
        const __m256i b = load(from + 4 * n + 32);
        for (unsigned i = 0; i < 4; i++) {
            const __m128i by = _mm_cvtsi32_si128(static_cast<int>(at[i]));
            const __m256i v =
                words(_mm256_and_si256(_mm256_srl_epi32(a, by), byte), _mm256_and_si256(_mm256_srl_epi32(b, by), byte));
            store(to[i] + n, i == 3 ? v : _mm256_or_si256(_mm256_slli_epi16(v, 2), _mm256_srli_epi16(v, 6)));
        }
    }
    return n;
}

VITAEMU_AVX2 std::size_t across_eights(const std::uint16_t* from, const Neighbours& of, std::int32_t* to,
                                       std::size_t count) {
    std::size_t n = 0;
    for (; n + 8 <= count; n += 8) {
        const __m256i both = _mm256_i32gather_epi32(reinterpret_cast<const int*>(from), load(of.first.data() + n), 2);
        store(to + n, _mm256_madd_epi16(both, load(of.shares.data() + n)));
    }
    return n;
}

VITAEMU_AVX2 std::size_t down_eights(const std::int32_t* upper, const std::int32_t* lower, std::int32_t share,
                                     std::int32_t* to, std::size_t count) {
    const __m256i above = _mm256_set1_epi32(256 - share);
    const __m256i below = _mm256_set1_epi32(share);
    std::size_t n = 0;
    for (; n + 8 <= count; n += 8) {
        store(to + n, _mm256_srai_epi32(_mm256_add_epi32(_mm256_mullo_epi32(load(upper + n), above),
                                                         _mm256_mullo_epi32(load(lower + n), below)),
                                        16));
    }
    return n;
}

VITAEMU_AVX2 std::size_t matrix_eights(const ColourMatrix& k, std::int32_t* const (&c)[3], std::size_t count) {
    std::size_t n = 0;
    for (; n + 8 <= count; n += 8) {
        __m256i v[3];
        for (unsigned i = 0; i < 3; i++)
            v[i] = _mm256_sub_epi32(load(c[i] + n), _mm256_set1_epi32(k.less[i]));
        v[0] = _mm256_max_epi32(v[0], _mm256_setzero_si256());
        for (unsigned i = 0; i < 3; i++) {
            __m256i sum = _mm256_set1_epi32(256);
            for (unsigned j = 0; j < 3; j++)
                sum = _mm256_add_epi32(sum, _mm256_mullo_epi32(v[j], _mm256_set1_epi32(k.m[3 * i + j])));
            sum = _mm256_add_epi32(_mm256_srai_epi32(sum, 9), _mm256_set1_epi32(k.add[i]));
            store(c[i] + n,
                  _mm256_min_epi32(_mm256_max_epi32(sum, _mm256_set1_epi32(k.low[i])), _mm256_set1_epi32(k.high[i])));
        }
    }
    return n;
}

VITAEMU_AVX2 std::size_t words_eights(const std::int32_t* from, std::uint16_t* to, std::size_t count) {
    std::size_t n = 0;
    for (; n + 16 <= count; n += 16)
        store(to + n, words(load(from + n), load(from + n + 8)));
    return n;
}

VITAEMU_AVX2 std::size_t join_eights(const std::uint16_t* red, const std::uint16_t* green, const std::uint16_t* blue,
                                     std::uint32_t* to, std::size_t count) {
    std::size_t n = 0;
    for (; n + 16 <= count; n += 16) {
        const __m256i r = _mm256_srli_epi16(load(red + n), 2);
        const __m256i g = _mm256_srli_epi16(load(green + n), 2);
        const __m256i b = _mm256_srli_epi16(load(blue + n), 2);
        const __m256i low = _mm256_or_si256(r, _mm256_slli_epi16(g, 8));
        const __m256i high = _mm256_or_si256(b, _mm256_set1_epi16(-256));
        const __m256i first = _mm256_unpacklo_epi16(low, high);
        const __m256i second = _mm256_unpackhi_epi16(low, high);
        store(to + n, _mm256_permute2x128_si256(first, second, 0x20));
        store(to + n + 8, _mm256_permute2x128_si256(first, second, 0x31));
    }
    return n;
}

#endif

}  // namespace

void split_row(const std::uint8_t* from, unsigned red, unsigned blue, std::uint16_t* const (&to)[4],
               std::size_t count) {
    std::size_t n = 0;
#if VITAEMU_EIGHTS
    if (eights())
        n = split_eights(from, red, blue, to, count);
#endif
    const auto ten = [](std::uint32_t v) { return static_cast<std::uint16_t>((v & 0xFF) << 2 | (v & 0xFF) >> 6); };
    for (; n < count; n++) {
        std::uint32_t v;
        std::memcpy(&v, from + 4 * n, 4);
        to[0][n] = ten(v >> red);
        to[1][n] = ten(v >> 8);
        to[2][n] = ten(v >> blue);
        to[3][n] = static_cast<std::uint16_t>(v >> 24);
    }
}

void mix_across(const std::uint16_t* from, const Neighbours& of, std::int32_t* to) {
    std::size_t n = 0;
    const std::size_t count = of.first.size();
#if VITAEMU_EIGHTS
    if (of.apart && eights())
        n = across_eights(from, of, to, count);
#endif
    for (; n < count; n++) {
        to[n] = from[of.first[n]] * static_cast<std::int32_t>(of.shares[n] & 0xFFFF) +
                from[of.second[n]] * static_cast<std::int32_t>(of.shares[n] >> 16);
    }
}

void mix_down(const std::int32_t* upper, const std::int32_t* lower, std::int32_t share, std::int32_t* to,
              std::size_t count) {
    std::size_t n = 0;
#if VITAEMU_EIGHTS
    if (eights())
        n = down_eights(upper, lower, share, to, count);
#endif
    for (; n < count; n++)
        to[n] = (upper[n] * (256 - share) + lower[n] * share) >> 16;
}

void through_matrix(const ColourMatrix& k, std::int32_t* const (&c)[3], std::size_t count) {
    std::size_t n = 0;
#if VITAEMU_EIGHTS
    if (eights())
        n = matrix_eights(k, c, count);
#endif
    for (; n < count; n++) {
        const std::int32_t v[3] = {std::max(c[0][n] - k.less[0], 0), c[1][n] - k.less[1], c[2][n] - k.less[2]};
        for (unsigned i = 0; i < 3; i++) {
            const std::int32_t sum =
                ((k.m[3 * i] * v[0] + k.m[3 * i + 1] * v[1] + k.m[3 * i + 2] * v[2] + 256) >> 9) + k.add[i];
            c[i][n] = std::min(std::max(sum, k.low[i]), k.high[i]);
        }
    }
}

void to_words(const std::int32_t* from, std::uint16_t* to, std::size_t count) {
    std::size_t n = 0;
#if VITAEMU_EIGHTS
    if (eights())
        n = words_eights(from, to, count);
#endif
    for (; n < count; n++)
        to[n] = static_cast<std::uint16_t>(from[n]);
}

void join_row(const std::uint16_t* red, const std::uint16_t* green, const std::uint16_t* blue, std::uint32_t* to,
              std::size_t count) {
    std::size_t n = 0;
#if VITAEMU_EIGHTS
    if (eights())
        n = join_eights(red, green, blue, to, count);
#endif
    for (; n < count; n++) {
        to[n] = std::uint32_t{red[n]} >> 2 | std::uint32_t{green[n]} >> 2 << 8 | std::uint32_t{blue[n]} >> 2 << 16 |
                0xFF000000;
    }
}

}  // namespace vitaemu
