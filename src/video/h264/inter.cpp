// Inter prediction: the quarter and eighth sample filters and the weights (ITU-T H.264, 8.4.2).
// SSE2, eight samples at a time.
#include "common/simd.h"

#include <algorithm>
#include <cstdlib>

#include "video/h264/internal.h"

namespace vitaemu::h264 {
namespace {

constexpr int kRow = 32;  // of the buffers for a block, and for a reference beyond the edge

__m128i load8(const std::uint8_t* p) { return _mm_loadl_epi64(reinterpret_cast<const __m128i*>(p)); }
__m128i wide(const std::uint8_t* p) { return _mm_unpacklo_epi8(load8(p), _mm_setzero_si128()); }
void store(std::uint8_t* p, __m128i v, int w) {
    if (w >= 8) {
        _mm_storel_epi64(reinterpret_cast<__m128i*>(p), v);
    } else {
        const int low = _mm_cvtsi128_si32(v);
        std::memcpy(p, &low, static_cast<std::size_t>(w));
    }
}

// The six taps over `p` and its neighbours `step` apart, neither rounded nor limited.
__m128i six(const std::uint8_t* p, int step) {
    const __m128i ends = _mm_add_epi16(wide(p - 2 * step), wide(p + 3 * step));
    const __m128i near = _mm_add_epi16(wide(p - step), wide(p + 2 * step));
    const __m128i middle = _mm_add_epi16(wide(p), wide(p + step));
    // 20 middle - 5 near = 5 (4 middle - near)
    __m128i t = _mm_sub_epi16(_mm_slli_epi16(middle, 2), near);
    t = _mm_add_epi16(t, _mm_slli_epi16(t, 2));
    return _mm_add_epi16(t, ends);
}
__m128i half(__m128i t) {
    t = _mm_srai_epi16(_mm_add_epi16(t, _mm_set1_epi16(16)), 5);
    return _mm_packus_epi16(t, t);
}

void copy(std::uint8_t* d, int ds, const std::uint8_t* s, int ss, int w, int h) {
    for (int y = 0; y < h; y++, d += ds, s += ss)
        std::memcpy(d, s, static_cast<std::size_t>(w));
}
void average(std::uint8_t* d, int ds, const std::uint8_t* a, int as, const std::uint8_t* b, int bs, int w, int h) {
    for (int x = 0; x < w; x += 8) {
        for (int y = 0; y < h; y++)
            store(d + y * ds + x, _mm_avg_epu8(load8(a + y * as + x), load8(b + y * bs + x)), w - x);
    }
}
// Half samples beside (`step` 1) or below (`step` the stride) each sample.
void filter(std::uint8_t* d, int ds, const std::uint8_t* s, int ss, int step, int w, int h) {
    for (int x = 0; x < w; x += 8) {
        for (int y = 0; y < h; y++)
            store(d + y * ds + x, half(six(s + y * ss + x, step)), w - x);
    }
}
// Half samples in both directions.
void centre(std::uint8_t* d, int ds, const std::uint8_t* s, int ss, int w, int h) {
    alignas(16) std::int16_t rows[21][8];
    const __m128i taps01 = _mm_set_epi16(-5, 1, -5, 1, -5, 1, -5, 1);
    const __m128i taps23 = _mm_set1_epi16(20);
    const __m128i taps45 = _mm_set_epi16(1, -5, 1, -5, 1, -5, 1, -5);
    for (int x = 0; x < w; x += 8) {
        for (int y = 0; y < h + 5; y++)
            _mm_store_si128(reinterpret_cast<__m128i*>(rows[y]), six(s + (y - 2) * ss + x, 1));
        for (int y = 0; y < h; y++) {
            __m128i r[6];
            for (int i = 0; i < 6; i++)
                r[i] = _mm_load_si128(reinterpret_cast<const __m128i*>(rows[y + i]));
            __m128i low = _mm_madd_epi16(_mm_unpacklo_epi16(r[0], r[1]), taps01);
            __m128i high = _mm_madd_epi16(_mm_unpackhi_epi16(r[0], r[1]), taps01);
            low = _mm_add_epi32(low, _mm_madd_epi16(_mm_unpacklo_epi16(r[2], r[3]), taps23));
            high = _mm_add_epi32(high, _mm_madd_epi16(_mm_unpackhi_epi16(r[2], r[3]), taps23));
            low = _mm_add_epi32(low, _mm_madd_epi16(_mm_unpacklo_epi16(r[4], r[5]), taps45));
            high = _mm_add_epi32(high, _mm_madd_epi16(_mm_unpackhi_epi16(r[4], r[5]), taps45));
            const __m128i round = _mm_set1_epi32(512);
            low = _mm_srai_epi32(_mm_add_epi32(low, round), 10);
            high = _mm_srai_epi32(_mm_add_epi32(high, round), 10);
            const __m128i v = _mm_packs_epi32(low, high);
            store(d + y * ds + x, _mm_packus_epi16(v, v), w - x);
        }
    }
}

// The `bw` x `bh` samples at (x, y) of a plane of `width` x `height`: where they are, or a copy
// in `buffer` with the edges repeated.
const std::uint8_t* samples(const Plane& plane, int width, int height, int x, int y, int bw, int bh,
                            std::uint8_t* buffer, int& stride) {
    if (x >= 0 && y >= 0 && x + bw <= width && y + bh <= height) {
        stride = plane.stride;
        return plane.data + static_cast<std::ptrdiff_t>(y) * plane.stride + x;
    }
    for (int j = 0; j < bh; j++) {
        const std::uint8_t* row = plane.data + static_cast<std::ptrdiff_t>(clip3(0, height - 1, y + j)) * plane.stride;
        for (int i = 0; i < bw; i++)
            buffer[j * kRow + i] = row[clip3(0, width - 1, x + i)];
    }
    stride = kRow;
    return buffer;
}

// Figure 8-4: the sample at quarters (fx, fy) of each position.
void luma(std::uint8_t* d, int ds, const Plane& plane, int width, int height, int x, int y, int fx, int fy, int w,
          int h) {
    alignas(16) std::uint8_t edge[kRow * 24];
    alignas(16) std::uint8_t one[kRow * 16];
    alignas(16) std::uint8_t two[kRow * 16];
    int ss;
    const std::uint8_t* s = samples(plane, width, height, x - 2, y - 2, std::max(w, 8) + 5, h + 5, edge, ss);
    s += 2 * ss + 2;
    if (!fx && !fy) {
        copy(d, ds, s, ss, w, h);
    } else if (!fy) {
        if (fx == 2) {
            filter(d, ds, s, ss, 1, w, h);
        } else {
            filter(one, kRow, s, ss, 1, w, h);
            average(d, ds, one, kRow, s + (fx == 3), ss, w, h);
        }
    } else if (!fx) {
        if (fy == 2) {
            filter(d, ds, s, ss, ss, w, h);
        } else {
            filter(one, kRow, s, ss, ss, w, h);
            average(d, ds, one, kRow, s + (fy == 3 ? ss : 0), ss, w, h);
        }
    } else if (fx == 2 && fy == 2) {
        centre(d, ds, s, ss, w, h);
    } else if (fx == 2) {
        centre(one, kRow, s, ss, w, h);
        filter(two, kRow, s + (fy == 3 ? ss : 0), ss, 1, w, h);
        average(d, ds, one, kRow, two, kRow, w, h);
    } else if (fy == 2) {
        centre(one, kRow, s, ss, w, h);
        filter(two, kRow, s + (fx == 3), ss, ss, w, h);
        average(d, ds, one, kRow, two, kRow, w, h);
    } else {
        filter(one, kRow, s + (fy == 3 ? ss : 0), ss, 1, w, h);
        filter(two, kRow, s + (fx == 3), ss, ss, w, h);
        average(d, ds, one, kRow, two, kRow, w, h);
    }
}

void chroma(std::uint8_t* d, int ds, const Plane& plane, int width, int height, int x, int y, int dx, int dy, int w,
            int h) {
    alignas(16) std::uint8_t edge[kRow * 10];
    int ss;
    const std::uint8_t* s = samples(plane, width, height, x, y, 9, h + 1, edge, ss);
    const __m128i a = _mm_set1_epi16(static_cast<short>((8 - dx) * (8 - dy)));
    const __m128i b = _mm_set1_epi16(static_cast<short>(dx * (8 - dy)));
    const __m128i c = _mm_set1_epi16(static_cast<short>((8 - dx) * dy));
    const __m128i e = _mm_set1_epi16(static_cast<short>(dx * dy));
    for (int j = 0; j < h; j++, d += ds, s += ss) {
        __m128i v = _mm_add_epi16(_mm_mullo_epi16(wide(s), a), _mm_mullo_epi16(wide(s + 1), b));
        v = _mm_add_epi16(v, _mm_add_epi16(_mm_mullo_epi16(wide(s + ss), c), _mm_mullo_epi16(wide(s + ss + 1), e)));
        v = _mm_srli_epi16(_mm_add_epi16(v, _mm_set1_epi16(32)), 6);
        store(d, _mm_packus_epi16(v, v), w);
    }
}

// (p0 w0 + p1 w1 + round) >> shift, plus the offset.
struct Mix {
    int w0, w1, round, shift, offset;
    void apply(std::uint8_t* d, int ds, const std::uint8_t* p0, const std::uint8_t* p1, int w, int h) const {
        const __m128i weights = _mm_set_epi16(static_cast<short>(w1), static_cast<short>(w0), static_cast<short>(w1),
                                              static_cast<short>(w0), static_cast<short>(w1), static_cast<short>(w0),
                                              static_cast<short>(w1), static_cast<short>(w0));
        const __m128i r = _mm_set1_epi32(round);
        const __m128i o = _mm_set1_epi32(offset);
        const __m128i count = _mm_cvtsi32_si128(shift);
        for (int y = 0; y < h; y++, d += ds, p0 += kRow, p1 += kRow) {
            for (int x = 0; x < w; x += 8) {
                const __m128i a = wide(p0 + x);
                const __m128i b = wide(p1 + x);
                __m128i low = _mm_add_epi32(_mm_madd_epi16(_mm_unpacklo_epi16(a, b), weights), r);
                __m128i high = _mm_add_epi32(_mm_madd_epi16(_mm_unpackhi_epi16(a, b), weights), r);
                low = _mm_add_epi32(_mm_sra_epi32(low, count), o);
                high = _mm_add_epi32(_mm_sra_epi32(high, count), o);
                const __m128i v = _mm_packs_epi32(low, high);
                store(d + x, _mm_packus_epi16(v, v), w - x);
            }
        }
    }
};

// Of one plane, the mix for the lists a block uses; false: its samples as they are.
bool mix_of(const State& s, int plane, int ref0, int ref1, Mix& mix) {
    const SliceSetup& set = s.set;
    const bool both = ref0 >= 0 && ref1 >= 0;
    if (set.weighting == Weighting::Explicit) {
        const int denom = static_cast<int>(plane ? set.chroma_denom : set.luma_denom);
        const int shift = set.mbaff && s.field_mb ? 1 : 0;  // a pair's field macroblock: the frame's weights
        const Weight a = ref0 >= 0 ? set.weights[0][ref0 >> shift][plane] : Weight{0, 0};
        const Weight b = ref1 >= 0 ? set.weights[1][ref1 >> shift][plane] : Weight{0, 0};
        if (both) {
            mix = {a.weight, b.weight, 1 << denom, denom + 1, (a.offset + b.offset + 1) >> 1};
        } else {
            const Weight& one = ref0 >= 0 ? a : b;
            mix = {one.weight, 0, denom ? 1 << (denom - 1) : 0, denom, one.offset};
        }
        return true;
    }
    if (set.weighting == Weighting::Implicit && both) {
        const int w1 = s.implicit[s.table()][ref0][ref1];
        if (w1 == 32)
            return false;
        mix = {64 - w1, w1, 32, 6, 0};
        return true;
    }
    return false;
}

// One block of the macroblock, `w` x `h` luma samples at (x, y) in it.
void block(State& s, int x, int y, int w, int h) {
    const MbInfo& info = *s.mb_info;
    const int quarter = (y / 8) * 2 + x / 8;
    const int cell = (y / 4) * 4 + x / 4;
    const int ref0 = info.ref[0][quarter];
    const int ref1 = info.ref[1][quarter];
    const int left = static_cast<int>(s.mbx) * 16 + x;
    const int top = static_cast<int>(s.mby) * 16 + y;
    const int width = static_cast<int>(s.width) * 16;
    const unsigned areas = (ref0 >= 0) + (ref1 >= 0);
    s.fetched.areas += areas;
    s.fetched.samples += areas * static_cast<unsigned>((w + 5) * (h + 5) + 2 * (w / 2 + 1) * (h / 2 + 1));
    alignas(16) std::uint8_t held[2][kRow * 16];
    for (int plane = 0; plane < 3; plane++) {
        const Plane& out = plane == 0 ? s.y : plane == 1 ? s.cb : s.cr;
        const int shrink = plane ? 1 : 0;
        const int bw = w >> shrink;
        const int bh = h >> shrink;
        std::uint8_t* d = out.data + static_cast<std::ptrdiff_t>(top >> shrink) * out.stride + (left >> shrink);
        Mix mix{};
        const bool mixed = mix_of(s, plane, ref0, ref1, mix);
        const bool both = ref0 >= 0 && ref1 >= 0;
        const bool direct = !mixed && !both;
        for (int list = 0, used = 0; list < 2; list++) {
            const int ref = list ? ref1 : ref0;
            if (ref < 0)
                continue;
            const Ref r = s.ref(list, ref);
            const bool field = r.structure != kFrame;
            const bool low = r.structure == kBottom;
            const int height = static_cast<int>(s.height) * (field ? 8 : 16);
            const Picture& p = *r.picture;
            const auto view = [&](std::uint8_t* data, int stride) {
                return Plane{data + (low ? stride : 0), field ? stride * 2 : stride};
            };
            const int mx = info.mv[list][cell][0];
            const int my = info.mv[list][cell][1];
            std::uint8_t* to = direct ? d : held[used++];
            const int ts = direct ? out.stride : kRow;
            if (!plane) {
                luma(to, ts, view(p.luma, p.stride), width, height, left + (mx >> 2), top + (my >> 2), mx & 3, my & 3,
                     bw, bh);
                continue;
            }
            // The chroma samples of a field of the other parity lie a quarter of a line away.
            const int cy = field ? my + 2 * (static_cast<int>(s.parity) - low) : my;
            chroma(to, ts, view(plane == 1 ? p.cb : p.cr, p.chroma_stride), width / 2, height / 2,
                   (left >> 1) + (mx >> 3), (top >> 1) + (cy >> 3), mx & 7, cy & 7, bw, bh);
        }
        if (mixed) {
            mix.apply(d, out.stride, held[0], both ? held[1] : held[0], bw, bh);
        } else if (both) {
            average(d, out.stride, held[0], kRow, held[1], kRow, bw, bh);
        }
    }
}

bool same_motion(const MbInfo& m, int a, int b) {
    return !std::memcmp(m.mv[0][a], m.mv[0][b], 4) && !std::memcmp(m.mv[1][a], m.mv[1][b], 4);
}
bool quarter_is_one(const MbInfo& m, int q) {
    const int a = q / 2 * 8 + q % 2 * 2;
    return same_motion(m, a, a + 1) && same_motion(m, a, a + 4) && same_motion(m, a, a + 5);
}

}  // namespace

void predict_inter(State& s) {
    const MbInfo& info = *s.mb_info;
    bool whole = true;
    for (int q = 0; q < 4 && whole; q++) {
        whole = quarter_is_one(info, q) && same_motion(info, 0, q / 2 * 8 + q % 2 * 2) &&
                info.ref[0][q] == info.ref[0][0] && info.ref[1][q] == info.ref[1][0];
    }
    if (whole) {
        block(s, 0, 0, 16, 16);
        return;
    }
    for (int q = 0; q < 4; q++) {
        const int x = q % 2 * 8;
        const int y = q / 2 * 8;
        if (quarter_is_one(info, q)) {
            block(s, x, y, 8, 8);
        } else {
            for (int i = 0; i < 4; i++)
                block(s, x + (i & 1) * 4, y + (i >> 1) * 4, 4, 4);
        }
    }
}

void prepare_weights(State& s) {
    if (s.set.weighting != Weighting::Implicit)
        return;
    const Picture& current = *s.set.current;
    for (unsigned t = 0; t < (s.set.mbaff ? 3u : 1u); t++) {
        const std::int32_t order = t == 1 || (s.set.field && !s.set.bottom) ? current.top_order
                                   : t == 2 || s.set.field                  ? current.bottom_order
                                                           : std::min(current.top_order, current.bottom_order);
        for (unsigned i = 0; i < 32; i++) {
            for (unsigned j = 0; j < 32; j++) {
                s.implicit[t][i][j] = 32;
                const Ref a = t ? field_of(s.refs[0][i >> 1], (t - 1) ^ (i & 1)) : s.refs[0][i];
                const Ref b = t ? field_of(s.refs[1][j >> 1], (t - 1) ^ (j & 1)) : s.refs[1][j];
                if (!a.picture || !b.picture || a.picture->long_term || b.picture->long_term)
                    continue;
                const int td = clip3(-128, 127, b.order - a.order);
                if (!td)
                    continue;
                const int tb = clip3(-128, 127, order - a.order);
                const int tx = (16384 + std::abs(td / 2)) / td;
                const int scale = clip3(-1024, 1023, (tb * tx + 32) >> 6) >> 2;
                if (scale >= -64 && scale <= 128)
                    s.implicit[t][i][j] = static_cast<std::int16_t>(scale);
            }
        }
    }
}

}  // namespace vitaemu::h264
