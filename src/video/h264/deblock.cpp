// The deblocking filter (ITU-T H.264, 8.7), eight lines of an edge at a time.
#include "common/simd.h"

#include <cstdlib>

#include "video/h264/internal.h"

namespace vitaemu::h264 {
namespace {

__m128i add(__m128i a, __m128i b) { return _mm_add_epi16(a, b); }
__m128i sub(__m128i a, __m128i b) { return _mm_sub_epi16(a, b); }
__m128i constant(int v) { return _mm_set1_epi16(static_cast<short>(v)); }
__m128i absolute(__m128i a) { return _mm_max_epi16(a, sub(_mm_setzero_si128(), a)); }
__m128i below(__m128i a, __m128i b, __m128i limit) { return _mm_cmplt_epi16(absolute(sub(a, b)), limit); }
__m128i pick(__m128i mask, __m128i yes, __m128i no) {
    return _mm_or_si128(_mm_and_si128(mask, yes), _mm_andnot_si128(mask, no));
}
__m128i within(__m128i v, __m128i limit) {
    return _mm_max_epi16(_mm_min_epi16(v, limit), sub(_mm_setzero_si128(), limit));
}

struct Edge {
    bool strong;  // bS 4
    int alpha, beta;
    std::int16_t tc0[8];  // of each line; -1: not filtered
};

// v: p3 p2 p1 p0 q0 q1 q2 q3, a lane a line.
void filter(__m128i v[8], const Edge& edge, bool chroma) {
    const __m128i p3 = v[0];
    const __m128i p2 = v[1];
    const __m128i p1 = v[2];
    const __m128i p0 = v[3];
    const __m128i q0 = v[4];
    const __m128i q1 = v[5];
    const __m128i q2 = v[6];
    const __m128i q3 = v[7];
    const __m128i alpha = constant(edge.alpha);
    const __m128i beta = constant(edge.beta);
    __m128i mask = _mm_and_si128(below(p0, q0, alpha), _mm_and_si128(below(p1, p0, beta), below(q1, q0, beta)));
    const __m128i two = constant(2);
    const __m128i four = constant(4);
    if (edge.strong) {
        if (chroma) {
            v[3] = pick(mask, _mm_srai_epi16(add(add(add(p1, p1), add(p0, q1)), two), 2), p0);
            v[4] = pick(mask, _mm_srai_epi16(add(add(add(q1, q1), add(q0, p1)), two), 2), q0);
            return;
        }
        const __m128i close = below(p0, q0, constant((edge.alpha >> 2) + 2));
        const auto side = [&](__m128i a3, __m128i a2, __m128i a1, __m128i a0, __m128i b0, __m128i b1, __m128i& n0,
                              __m128i& n1, __m128i& n2) {
            const __m128i wide = _mm_and_si128(mask, _mm_and_si128(close, below(a2, a0, beta)));
            const __m128i sum = add(add(a1, a0), b0);
            const __m128i s0 = _mm_srai_epi16(add(add(add(a2, b1), add(sum, sum)), four), 3);
            const __m128i s1 = _mm_srai_epi16(add(add(a2, sum), two), 2);
            const __m128i s2 = _mm_srai_epi16(add(add(add(a3, a3), add(add(a2, a2), a2)), add(sum, four)), 3);
            const __m128i weak = _mm_srai_epi16(add(add(add(a1, a1), add(a0, b1)), two), 2);
            n0 = pick(wide, s0, pick(mask, weak, a0));
            n1 = pick(wide, s1, a1);
            n2 = pick(wide, s2, a2);
        };
        side(p3, p2, p1, p0, q0, q1, v[3], v[2], v[1]);
        side(q3, q2, q1, q0, p0, p1, v[4], v[5], v[6]);
        return;
    }
    const __m128i tc0 = _mm_loadu_si128(reinterpret_cast<const __m128i*>(edge.tc0));
    mask = _mm_and_si128(mask, _mm_cmpgt_epi16(tc0, constant(-1)));
    const __m128i ap = _mm_and_si128(mask, below(p2, p0, beta));
    const __m128i aq = _mm_and_si128(mask, below(q2, q0, beta));
    const __m128i tc = chroma ? add(tc0, constant(1)) : sub(sub(tc0, ap), aq);  // a true lane is -1
    __m128i delta = add(add(_mm_slli_epi16(sub(q0, p0), 2), sub(p1, q1)), four);
    delta = _mm_and_si128(mask, within(_mm_srai_epi16(delta, 3), tc));
    const __m128i most = constant(255);
    const __m128i least = _mm_setzero_si128();
    v[3] = _mm_max_epi16(least, _mm_min_epi16(most, add(p0, delta)));
    v[4] = _mm_max_epi16(least, _mm_min_epi16(most, sub(q0, delta)));
    if (chroma)
        return;
    const __m128i mean = _mm_avg_epu16(p0, q0);
    const auto second = [&](__m128i a2, __m128i a1, __m128i on) {
        const __m128i change = within(_mm_srai_epi16(sub(add(a2, mean), add(a1, a1)), 1), tc0);
        return add(a1, _mm_and_si128(on, change));
    };
    v[2] = second(p2, p1, ap);
    v[5] = second(q2, q1, aq);
}

void transpose(__m128i v[8]) {  // 8 x 8 of 16 bits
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

// Eight lines of the edge at `q`: `across` from a sample to the next of a line, `along` from a
// line to the next.
void lines(std::uint8_t* q, int across, int along, const Edge& edge, bool chroma) {
    __m128i v[8];
    const __m128i zero = _mm_setzero_si128();
    const bool vertical = across == 1;
    for (int i = 0; i < 8; i++) {
        const std::uint8_t* from = vertical ? q + i * along - 4 : q + (i - 4) * across;
        v[i] = _mm_unpacklo_epi8(_mm_loadl_epi64(reinterpret_cast<const __m128i*>(from)), zero);
    }
    if (vertical)
        transpose(v);
    filter(v, edge, chroma);
    if (vertical)
        transpose(v);
    for (int i = 0; i < 8; i++) {
        std::uint8_t* to = vertical ? q + i * along - 4 : q + (i - 4) * across;
        _mm_storel_epi64(reinterpret_cast<__m128i*>(to), _mm_packus_epi16(v[i], v[i]));
    }
}

// Whether block `q` of `b` and block `p` of `a` move differently enough to be an edge.
bool moves(const MbInfo& a, int p, const MbInfo& b, int q, bool fields, int least_y) {
    const int pq = (p / 8) * 2 + (p % 4) / 2;
    const int qq = (q / 8) * 2 + (q % 4) / 2;
    const unsigned shift = fields ? 0 : 2;
    const std::uint32_t p0 = a.refid[0][pq] >> shift;
    const std::uint32_t p1 = a.refid[1][pq] >> shift;
    const std::uint32_t q0 = b.refid[0][qq] >> shift;
    const std::uint32_t q1 = b.refid[1][qq] >> shift;
    const bool straight = p0 == q0 && p1 == q1;
    const bool crossed = p0 == q1 && p1 == q0;
    if (!straight && !crossed)
        return true;
    const auto differ = [least_y](const std::int16_t* x, const std::int16_t* y) {
        return std::abs(x[0] - y[0]) >= 4 || std::abs(x[1] - y[1]) >= least_y;
    };
    // An unused list's vector is zero and its picture 0, on both sides alike.
    const bool apart = !straight || differ(a.mv[0][p], b.mv[0][q]) || differ(a.mv[1][p], b.mv[1][q]);
    const bool over = !crossed || differ(a.mv[0][p], b.mv[1][q]) || differ(a.mv[1][p], b.mv[0][q]);
    return apart && over;
}

bool has_coefficients(const MbInfo& m, int block) {
    if (!(m.flags & kT8x8))
        return m.nz[block] != 0;
    const int first = block / 8 * 8 + block % 4 / 2 * 2;
    return m.nz[first] | m.nz[first + 1] | m.nz[first + 4] | m.nz[first + 5];
}

// One line across an edge, at `q`.
void line(std::uint8_t* q, int across, const Edge& edge, bool chroma) {
    __m128i v[8];
    for (int i = 0; i < 8; i++)
        v[i] = constant(chroma && (i < 2 || i > 5) ? 0 : q[static_cast<std::ptrdiff_t>(i - 4) * across]);
    filter(v, edge, chroma);
    for (int i = chroma ? 2 : 0; i < (chroma ? 6 : 8); i++)
        q[static_cast<std::ptrdiff_t>(i - 4) * across] = static_cast<std::uint8_t>(_mm_cvtsi128_si32(v[i]));
}

// The thresholds of an edge between two quantizers; false: nothing to filter.
bool thresholds(const State& s, const SliceInfo& slice, const MbInfo& p, const MbInfo& q, int plane, Edge& edge,
                int& index) {
    int qpp = p.qp;
    int qpq = q.qp;
    if (plane) {
        const int offset = plane == 1 ? s.set.cb_qp_offset : s.set.cr_qp_offset;
        qpp = kChromaQp[clip3(0, 51, qpp + offset)];
        qpq = kChromaQp[clip3(0, 51, qpq + offset)];
    }
    const int average = (qpp + qpq + 1) >> 1;
    index = clip3(0, 51, average + slice.alpha);
    edge.alpha = kAlpha[index];
    edge.beta = kBeta[clip3(0, 51, average + slice.beta)];
    return edge.alpha && edge.beta;
}

// Sixteen luma or eight chroma lines of an edge between two macroblocks, four strengths along
// it; `at_edge` is the first sample behind it.
void edge_of(const State& s, const SliceInfo& slice, const MbInfo& p, const MbInfo& q, int plane,
             const std::uint8_t (&strength)[4], std::uint8_t* at_edge, int step, int along) {
    Edge edge{};
    int index;
    edge.strong = strength[0] == 4;
    if (!thresholds(s, slice, p, q, plane, edge, index))
        return;
    for (int half = 0; half < (plane ? 1 : 2); half++) {
        if (!edge.strong) {
            bool any = false;
            for (int n = 0; n < 8; n++) {
                const int bs = strength[plane ? n / 2 : half * 2 + n / 4];
                edge.tc0[n] = static_cast<std::int16_t>(bs ? kTc0[index][bs - 1] : -1);
                any |= bs != 0;
            }
            if (!any)
                continue;
        }
        lines(at_edge + half * 8 * static_cast<std::ptrdiff_t>(along), step, along, edge, plane != 0);
    }
}

// The left edge between a field pair and a frame pair (8.7): each line has its own
// macroblock on the left, and with it its strength and quantizer.
void mixed_left(const State& s, const SliceInfo& slice, const Plane (&planes)[3], unsigned x, unsigned y) {
    const MbInfo& q = s.mbs[y * s.width + x];
    const bool field = q.flags & kFieldMb;
    const int k = static_cast<int>(y & 1);
    const MbInfo* left = &s.mbs[(y & ~1u) * s.width + x - 1];
    for (int plane = 0; plane < 3; plane++) {
        const int size = plane ? 8 : 16;
        const Plane& out = planes[plane];
        const int stride = field ? out.stride * 2 : out.stride;
        std::uint8_t* first = out.data + static_cast<std::ptrdiff_t>((field ? y & ~1u : y)) * size * out.stride +
                              (field ? k * out.stride : 0) + x * size;
        for (int n = 0; n < size; n++) {
            const int row = field ? n * 2 + k : n + size * k;  // of the pair, and of the left one
            const int which = field ? row >= size : n & 1;
            const int in = field ? row % size : row >> 1;
            const MbInfo& p = left[which * static_cast<int>(s.width)];
            const int luma = plane ? 2 : 1;
            const std::uint8_t bs =
                (p.flags | q.flags) & kIntra                                                              ? 4
                : has_coefficients(q, (n * luma / 4) * 4) || has_coefficients(p, (in * luma / 4) * 4 + 3) ? 2
                                                                                                          : 1;
            Edge edge{};
            int index;
            edge.strong = bs == 4;
            if (!thresholds(s, slice, p, q, plane, edge, index))
                continue;
            for (std::int16_t& t : edge.tc0)
                t = static_cast<std::int16_t>(bs < 4 ? kTc0[index][bs - 1] : -1);
            line(first + static_cast<std::ptrdiff_t>(n) * stride, 1, edge, plane != 0);
        }
    }
}

}  // namespace

// The macroblock at (x, y) of the frame's (field picture: the field's) grid.
void deblock_macroblock(State& s, const Plane (&planes)[3], unsigned x, unsigned y, const SliceInfo& slice) {
    const MbInfo& q = s.mbs[y * s.width + x];
    const bool mbaff = s.set.mbaff;
    const bool field = q.flags & kFieldMb;
    const bool pair_field = mbaff && field;
    const unsigned k = mbaff ? y & 1 : 0;
    const unsigned py = mbaff ? y >> 1 : y;
    const auto usable = [&](const MbInfo& m) {
        return m.slice >= s.first_number && (slice.disable != 2 || m.slice == q.slice);
    };
    for (int direction = 0; direction < 2; direction++) {  // vertical edges, then horizontal
        const MbInfo* outside = nullptr;
        bool mixed = false;           // the edge lies between a field and a frame macroblock
        const MbInfo* two = nullptr;  // a frame macroblock under a field pair: its top one
        if (direction == 0 && x > 0) {
            const MbInfo& m = s.mbs[y * s.width + x - 1];
            if (usable(m)) {
                if (mbaff && static_cast<bool>(m.flags & kFieldMb) != field) {
                    mixed_left(s, slice, planes, x, y);
                } else {
                    outside = &m;
                }
            }
        } else if (direction == 1) {
            if (!mbaff) {
                if (y > 0 && usable(s.mbs[(y - 1) * s.width + x]))
                    outside = &s.mbs[(y - 1) * s.width + x];
            } else if (!field && k) {
                outside = &s.mbs[(y - 1) * s.width + x];
            } else if (py > 0 && usable(s.mbs[(py * 2 - 2) * s.width + x])) {
                const MbInfo* pair = &s.mbs[(py * 2 - 2) * s.width + x];
                const bool above_field = pair->flags & kFieldMb;
                mixed = above_field != field;
                if (!field && above_field) {
                    two = pair;
                } else {
                    outside = pair + (above_field == field && field ? k : 1) * s.width;
                }
            }
        }
        // The planes' samples of this macroblock: a pair's field macroblock has every other row.
        const auto origin = [&](int plane, int size) {
            const Plane& out = planes[plane];
            return out.data + static_cast<std::ptrdiff_t>(pair_field ? y - k : y) * size * out.stride +
                   (pair_field ? k * out.stride : 0) + x * size;
        };
        const auto strength_of = [&](const MbInfo& p, int e, std::uint8_t(&strength)[4]) {
            const bool outer = e == 0;
            if ((p.flags | q.flags) & kIntra) {
                // Horizontal edges of fields are filtered with less.
                const bool fields = field || (p.flags & kFieldMb);
                const std::uint8_t v = outer && !(fields && direction == 1) ? 4 : 3;
                std::memset(strength, v, 4);
                return;
            }
            for (int n = 0; n < 4; n++) {
                const int block = direction == 0 ? n * 4 + e : e * 4 + n;
                const int before = direction == 0 ? n * 4 + (e ? e - 1 : 3) : (e ? e - 1 : 3) * 4 + n;
                strength[n] = has_coefficients(q, block) || has_coefficients(p, before) ? 2
                              : (outer && mixed) || moves(p, before, q, block, field, field ? 2 : 4)
                                  ? 1
                                  : 0;  // quarters of a field's line
            }
        };
        if (two) {
            for (unsigned f = 0; f < 2; f++) {
                const MbInfo& p = two[f * s.width];
                std::uint8_t strength[4];
                strength_of(p, 0, strength);
                for (int plane = 0; plane < 3; plane++) {
                    const int size = plane ? 8 : 16;
                    const int stride = planes[plane].stride;
                    edge_of(s, slice, p, q, plane, strength, origin(plane, size) + f * stride, stride * 2, 1);
                }
            }
        }
        for (int e = 0; e < 4; e++) {
            if (e == 0 && !outside)
                continue;
            if ((e & 1) && (q.flags & kT8x8))
                continue;
            const MbInfo& p = e ? q : *outside;
            std::uint8_t strength[4];
            strength_of(p, e, strength);
            if (!(strength[0] | strength[1] | strength[2] | strength[3]))
                continue;
            // The planes: Y, then Cb and Cr, whose edges are those of Y at 0 and 8.
            for (int plane = 0; plane < (e & 1 ? 1 : 3); plane++) {
                const int size = plane ? 8 : 16;
                const int stride = planes[plane].stride * (pair_field ? 2 : 1);
                const int step = direction == 0 ? 1 : stride;
                const int along = direction == 0 ? stride : 1;
                edge_of(s, slice, p, q, plane, strength, origin(plane, size) + e * (plane ? 2 : 4) * step, step, along);
            }
        }
    }
}

}  // namespace vitaemu::h264
