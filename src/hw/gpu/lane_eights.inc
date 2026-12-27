// Included by lanes.h, and by eight_recorder.cpp: see chip_eights.inc.
// What to_shader_half gives (usse.h); of a move, what is not a number keeps its bits.
template <bool kMoves = false>
VITAEMU_AVX2 VITAEMU_ALWAYS __m128i shader_halves(__m256 v) {
    const __m128i rounded = _mm256_cvtps_ph(v, 0);
    const __m128i most = _mm_set1_epi16(0x7C00);
    const __m128i odd = _mm_cmpeq_epi16(_mm_and_si128(rounded, most), most);
    return rarely(odd, rounded, [&]() VITAEMU_AVX2 {
        const auto narrow = [](__m256 mask) VITAEMU_AVX2 {
            const __m256i words = _mm256_castps_si256(mask);
            return _mm_packs_epi32(_mm256_castsi256_si128(words), _mm256_extracti128_si256(words, 1));
        };
        const __m256 size = _mm256_andnot_ps(_mm256_set1_ps(-0.0f), v);
        const __m256 beyond = _mm256_and_ps(_mm256_cmp_ps(size, _mm256_set1_ps(kInfinite), _CMP_LT_OQ),
                                            _mm256_cmp_ps(size, _mm256_set1_ps(65536.0f), _CMP_GE_OQ));
        const __m128i finite = narrow(beyond);
        const __m128i none = narrow(_mm256_cmp_ps(v, v, _CMP_UNORD_Q));
        __m128i out = _mm_add_epi16(rounded, _mm_and_si128(odd, finite));  // one less
        if constexpr (!kMoves)
            out = _mm_or_si128(out, _mm_srli_epi16(none, 1));
        return out;
    });
}
// The same steps as in log2_of and exp2_of. What is not a number comes out as one that is not.
VITAEMU_AVX2 VITAEMU_ALWAYS __m256 log2_eights(__m256 v) {
    const __m256 zero = _mm256_setzero_ps();
    const __m256 one = _mm256_set1_ps(1.0f);
    const __m256 small = _mm256_cmp_ps(v, _mm256_set1_ps(0x1p-126f), _CMP_LT_OQ);
    const __m256i bits = _mm256_castps_si256(_mm256_blendv_ps(v, _mm256_mul_ps(v, _mm256_set1_ps(0x1p24f)), small));
    const __m256i turns =
        _mm256_srai_epi32(_mm256_sub_epi32(bits, _mm256_set1_epi32(static_cast<int>(kRootOfHalf))), 23);
    const __m256 m = _mm256_castsi256_ps(_mm256_sub_epi32(bits, _mm256_slli_epi32(turns, 23)));
    const __m256 whole = _mm256_sub_ps(_mm256_cvtepi32_ps(turns), _mm256_and_ps(small, _mm256_set1_ps(24.0f)));
    const __m256 s = _mm256_div_ps(_mm256_sub_ps(m, one), _mm256_add_ps(m, one));
    const __m256 square = _mm256_mul_ps(s, s);
    __m256 sum = _mm256_set1_ps(kLog2[0]);
    for (unsigned n = 1; n < 5; n++)
        sum = _mm256_add_ps(_mm256_mul_ps(sum, square), _mm256_set1_ps(kLog2[n]));
    __m256 out = _mm256_add_ps(whole, _mm256_mul_ps(sum, s));
    out = _mm256_blendv_ps(out, _mm256_set1_ps(-kInfinite), _mm256_cmp_ps(v, zero, _CMP_EQ_OQ));
    out = _mm256_blendv_ps(out, v, _mm256_cmp_ps(v, _mm256_set1_ps(kInfinite), _CMP_EQ_OQ));
    return _mm256_or_ps(out, _mm256_cmp_ps(v, zero, _CMP_NGE_UQ));  // all ones is not a number either
}
VITAEMU_AVX2 VITAEMU_ALWAYS __m256 exp2_eights(__m256 v) {
    const __m256 held =
        _mm256_max_ps(_mm256_set1_ps(kLeastExp2), _mm256_min_ps(_mm256_set1_ps(kMostExp2), v));  // not a number stays
    const __m256 whole = _mm256_floor_ps(_mm256_add_ps(held, _mm256_set1_ps(0.5f)));
    const __m256 f = _mm256_sub_ps(held, whole);
    __m256 sum = _mm256_set1_ps(kExp2[0]);
    for (unsigned n = 1; n < 7; n++)
        sum = _mm256_add_ps(_mm256_mul_ps(sum, f), _mm256_set1_ps(kExp2[n]));
    sum = _mm256_add_ps(_mm256_mul_ps(sum, f), _mm256_set1_ps(1.0f));
    // In two steps, for what is smaller than a normal number
    const __m256i turns = _mm256_cvttps_epi32(whole);
    const __m256i first = _mm256_srai_epi32(turns, 1);
    const __m256i bias = _mm256_set1_epi32(127);
    const auto power = [&](__m256i n) VITAEMU_AVX2 {
        return _mm256_castsi256_ps(_mm256_slli_epi32(_mm256_add_epi32(n, bias), 23));
    };
    return _mm256_mul_ps(_mm256_mul_ps(sum, power(first)), power(_mm256_sub_epi32(turns, first)));
}
