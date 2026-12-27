// Scaling and the inverse transforms (ITU-T H.264, 8.5). Conforming streams keep every value
// inside 16 bits.
#include "common/simd.h"

#include "video/h264/internal.h"

namespace vitaemu::h264 {
namespace {

__m128i add(__m128i a, __m128i b) { return _mm_add_epi16(a, b); }
__m128i sub(__m128i a, __m128i b) { return _mm_sub_epi16(a, b); }
__m128i half(__m128i a) { return _mm_srai_epi16(a, 1); }
__m128i quarter(__m128i a) { return _mm_srai_epi16(a, 2); }

// One dimension over four vectors, each of four lanes.
void four(__m128i v[4]) {
    const __m128i e0 = add(v[0], v[2]);
    const __m128i e1 = sub(v[0], v[2]);
    const __m128i e2 = sub(half(v[1]), v[3]);
    const __m128i e3 = add(v[1], half(v[3]));
    v[0] = add(e0, e3);
    v[1] = add(e1, e2);
    v[2] = sub(e1, e2);
    v[3] = sub(e0, e3);
}
void transpose4(__m128i v[4]) {
    const __m128i a = _mm_unpacklo_epi16(v[0], v[1]);
    const __m128i b = _mm_unpacklo_epi16(v[2], v[3]);
    v[0] = _mm_unpacklo_epi32(a, b);
    v[2] = _mm_unpackhi_epi32(a, b);
    v[1] = _mm_srli_si128(v[0], 8);
    v[3] = _mm_srli_si128(v[2], 8);
}

void eight(__m128i d[8]) {
    const __m128i e0 = add(d[0], d[4]);
    const __m128i e2 = sub(d[0], d[4]);
    const __m128i e1 = sub(sub(sub(d[5], d[3]), d[7]), half(d[7]));
    const __m128i e3 = sub(sub(add(d[1], d[7]), d[3]), half(d[3]));
    const __m128i e4 = sub(half(d[2]), d[6]);
    const __m128i e5 = add(add(sub(d[7], d[1]), d[5]), half(d[5]));
    const __m128i e6 = add(d[2], half(d[6]));
    const __m128i e7 = add(add(add(d[3], d[5]), d[1]), half(d[1]));
    const __m128i f0 = add(e0, e6);
    const __m128i f1 = add(e1, quarter(e7));
    const __m128i f2 = add(e2, e4);
    const __m128i f3 = add(e3, quarter(e5));
    const __m128i f4 = sub(e2, e4);
    const __m128i f5 = sub(quarter(e3), e5);
    const __m128i f6 = sub(e0, e6);
    const __m128i f7 = sub(e7, quarter(e1));
    d[0] = add(f0, f7);
    d[1] = add(f2, f5);
    d[2] = add(f4, f3);
    d[3] = add(f6, f1);
    d[4] = sub(f6, f1);
    d[5] = sub(f4, f3);
    d[6] = sub(f2, f5);
    d[7] = sub(f0, f7);
}
void transpose8(__m128i v[8]) {
    __m128i a[8];
    __m128i b[8];
    for (int i = 0; i < 4; i++) {
        a[2 * i] = _mm_unpacklo_epi16(v[2 * i], v[2 * i + 1]);
        a[2 * i + 1] = _mm_unpackhi_epi16(v[2 * i], v[2 * i + 1]);
    }
    for (int i = 0; i < 2; i++) {
        b[4 * i] = _mm_unpacklo_epi32(a[4 * i], a[4 * i + 2]);
        b[4 * i + 1] = _mm_unpackhi_epi32(a[4 * i], a[4 * i + 2]);
        b[4 * i + 2] = _mm_unpacklo_epi32(a[4 * i + 1], a[4 * i + 3]);
        b[4 * i + 3] = _mm_unpackhi_epi32(a[4 * i + 1], a[4 * i + 3]);
    }
    for (int i = 0; i < 4; i++) {
        v[2 * i] = _mm_unpacklo_epi64(b[i], b[i + 4]);
        v[2 * i + 1] = _mm_unpackhi_epi64(b[i], b[i + 4]);
    }
}

// (v + 32) >> 6 onto four or eight samples.
void apply(std::uint8_t* d, __m128i v, int width) {
    v = _mm_srai_epi16(_mm_adds_epi16(v, _mm_set1_epi16(32)), 6);
    __m128i s;
    if (width == 8) {
        s = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(d));
    } else {
        int low;
        std::memcpy(&low, d, 4);
        s = _mm_cvtsi32_si128(low);
    }
    s = _mm_adds_epi16(_mm_unpacklo_epi8(s, _mm_setzero_si128()), v);
    s = _mm_packus_epi16(s, s);
    if (width == 8) {
        _mm_storel_epi64(reinterpret_cast<__m128i*>(d), s);
    } else {
        const int low = _mm_cvtsi128_si32(s);
        std::memcpy(d, &low, 4);
    }
}

std::int16_t scaled(int level, std::int32_t scale, int shift) {  // shift: left, or right with rounding
    const std::int64_t value = static_cast<std::int64_t>(level) * scale;
    return static_cast<std::int16_t>(shift >= 0 ? value << shift
                                                : (value + (std::int64_t{1} << (-shift - 1))) >> -shift);
}

}  // namespace

void add_residual4(std::uint8_t* dst, int stride, const std::int16_t* levels, const std::int32_t* scale, int qp,
                   const int* dc) {
    alignas(16) std::int16_t d[16];
    const int shift = qp / 6 - 4;
    bool ac = false;
    for (int i = 0; i < 16; i++) {
        d[i] = levels && levels[i] ? scaled(levels[i], scale[i], shift) : 0;
        ac |= i && d[i];
    }
    if (dc)
        d[0] = static_cast<std::int16_t>(*dc);
    if (!ac) {
        const __m128i flat = _mm_set1_epi16(d[0]);
        for (int y = 0; y < 4; y++)
            apply(dst + y * stride, flat, 4);
        return;
    }
    __m128i v[4];
    for (int i = 0; i < 4; i++)
        v[i] = _mm_loadl_epi64(reinterpret_cast<const __m128i*>(d + 4 * i));
    transpose4(v);
    four(v);  // along the rows
    transpose4(v);
    four(v);
    for (int y = 0; y < 4; y++)
        apply(dst + y * stride, v[y], 4);
}

void add_residual8(std::uint8_t* dst, int stride, const std::int16_t* levels, const std::int32_t* scale, int qp) {
    alignas(16) std::int16_t d[64];
    const int shift = qp / 6 - 6;
    for (int i = 0; i < 64; i++)
        d[i] = levels[i] ? scaled(levels[i], scale[i], shift) : 0;
    __m128i v[8];
    for (int i = 0; i < 8; i++)
        v[i] = _mm_load_si128(reinterpret_cast<const __m128i*>(d + 8 * i));
    transpose8(v);
    eight(v);
    transpose8(v);
    eight(v);
    for (int y = 0; y < 8; y++)
        apply(dst + y * stride, v[y], 8);
}

void luma_dc(int out[16], const std::int16_t* levels, const std::int32_t* scale, int qp) {
    int f[16];
    for (int i = 0; i < 4; i++) {
        const std::int16_t* c = levels + 4 * i;
        const int a = c[0] + c[1];
        const int b = c[2] + c[3];
        const int d = c[0] - c[1];
        const int e = c[2] - c[3];
        f[4 * i] = a + b;
        f[4 * i + 1] = a - b;
        f[4 * i + 2] = d - e;
        f[4 * i + 3] = d + e;
    }
    const int shift = qp / 6 - 6;
    for (int i = 0; i < 4; i++) {
        const int a = f[i] + f[4 + i];
        const int b = f[8 + i] + f[12 + i];
        const int d = f[i] - f[4 + i];
        const int e = f[8 + i] - f[12 + i];
        const int column[4] = {a + b, a - b, d - e, d + e};
        for (int j = 0; j < 4; j++)
            out[4 * j + i] = scaled(column[j], scale[0], shift);
    }
}

void chroma_dc(int out[4], const std::int16_t* levels, const std::int32_t* scale, int qp) {
    const int a = levels[0] + levels[1];
    const int b = levels[2] + levels[3];
    const int c = levels[0] - levels[1];
    const int d = levels[2] - levels[3];
    const int f[4] = {a + b, c + d, a - b, c - d};
    for (int i = 0; i < 4; i++)
        out[i] = ((f[i] * scale[0]) << (qp / 6)) >> 5;
}

void prepare_scales(State& s) {
    for (int m = 0; m < 6; m++) {
        for (int list = 0; list < 6; list++) {
            for (int i = 0; i < 16; i++) {
                const int x = i % 4 & 1;
                const int y = i / 4 & 1;
                s.scales.four[list][m][i] = s.set.scaling4[list][i] * kNormAdjust4[m][x == y ? x : 2];
            }
        }
        for (int list = 0; list < 2; list++) {
            for (int i = 0; i < 64; i++) {
                const int x = i % 8;
                const int y = i / 8;
                const int kind = x % 4 == 0 && y % 4 == 0                                   ? 0
                                 : x % 2 && y % 2                                           ? 1
                                 : x % 4 == 2 && y % 4 == 2                                 ? 2
                                 : (x % 4 == 0 && y % 2) || (x % 2 && y % 4 == 0)           ? 3
                                 : (x % 4 == 0 && y % 4 == 2) || (x % 4 == 2 && y % 4 == 0) ? 4
                                                                                            : 5;
                s.scales.eight[list][m][i] = s.set.scaling8[list][i] * kNormAdjust8[m][kind];
            }
        }
    }
}

void add_inter_residual(State& s) {
    const Macroblock& mb = s.mb;
    std::uint8_t* dst = s.y.data + static_cast<std::ptrdiff_t>(s.mby) * 16 * s.y.stride + s.mbx * 16;
    for (int i = 0; i < 16; i++) {
        if (mb.t8x8) {
            const int q = i / 4;
            if (i % 4 == 0 && (mb.cbp >> q & 1)) {
                add_residual8(dst + (q / 2) * 8 * s.y.stride + q % 2 * 8, s.y.stride, mb.luma + q * 64,
                              s.scales.eight[1][s.qp % 6], s.qp);
            }
        } else {
            const int raster = kBlockAt[i];
            const int x = raster & 3;
            const int y = raster >> 2;
            if (s.cache.nz[0][at(x, y)]) {
                add_residual4(dst + y * 4 * s.y.stride + x * 4, s.y.stride, mb.luma + i * 16,
                              s.scales.four[3][s.qp % 6], s.qp, nullptr);
            }
        }
    }
}

void add_chroma_residual(State& s) {
    const Macroblock& mb = s.mb;
    if (!(mb.cbp >> 4))
        return;
    const bool intra = s.mb_info->flags & kIntra;
    for (int c = 0; c < 2; c++) {
        const Plane& plane = c ? s.cr : s.cb;
        std::uint8_t* dst = plane.data + static_cast<std::ptrdiff_t>(s.mby) * 8 * plane.stride + s.mbx * 8;
        const int qp = kChromaQp[clip3(0, 51, s.qp + (c ? s.set.cr_qp_offset : s.set.cb_qp_offset))];
        const std::int32_t* scale = s.scales.four[(intra ? 1 : 4) + c][qp % 6];
        int dc[4] = {0, 0, 0, 0};
        if (mb.dc_coded >> (25 + c) & 1)
            chroma_dc(dc, mb.chroma_dc[c], scale, qp);
        for (int i = 0; i < 4; i++) {
            const bool ac = s.cache.nz[1 + c][at(i & 1, i >> 1)] != 0;
            if (ac || dc[i]) {
                add_residual4(dst + (i >> 1) * 4 * plane.stride + (i & 1) * 4, plane.stride,
                              ac ? mb.chroma[c] + i * 16 : nullptr, scale, qp, &dc[i]);
            }
        }
    }
}

}  // namespace vitaemu::h264
