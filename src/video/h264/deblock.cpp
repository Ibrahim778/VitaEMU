// The deblocking filter (ITU-T H.264, 8.7), eight lines of an edge at a time.
#include <emmintrin.h>

#include <cstdlib>

#include "video/h264/internal.h"

namespace vitaemu::h264 {
namespace {

__m128i add(__m128i a, __m128i b) { return _mm_add_epi16(a, b); }
__m128i sub(__m128i a, __m128i b) { return _mm_sub_epi16(a, b); }
__m128i constant(int v) { return _mm_set1_epi16(static_cast<short>(v)); }
__m128i absolute(__m128i a) { return _mm_max_epi16(a, sub(_mm_setzero_si128(), a)); }
__m128i below(__m128i a, __m128i b, __m128i limit) { return _mm_cmplt_epi16(absolute(sub(a, b)), limit); }
__m128i pick(__m128i mask, __m128i yes, __m128i no) { return _mm_or_si128(_mm_and_si128(mask, yes), _mm_andnot_si128(mask, no)); }
__m128i within(__m128i v, __m128i limit) { return _mm_max_epi16(_mm_min_epi16(v, limit), sub(_mm_setzero_si128(), limit)); }

struct Edge {
    bool strong;            // bS 4
    int alpha, beta;
    std::int16_t tc0[8];    // of each line; -1: not filtered
};

// v: p3 p2 p1 p0 q0 q1 q2 q3, a lane a line.
void filter(__m128i v[8], const Edge& edge, bool chroma) {
    const __m128i p3 = v[0], p2 = v[1], p1 = v[2], p0 = v[3], q0 = v[4], q1 = v[5], q2 = v[6], q3 = v[7];
    const __m128i alpha = constant(edge.alpha), beta = constant(edge.beta);
    __m128i mask = _mm_and_si128(below(p0, q0, alpha), _mm_and_si128(below(p1, p0, beta), below(q1, q0, beta)));
    const __m128i two = constant(2), four = constant(4);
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
    const __m128i ap = _mm_and_si128(mask, below(p2, p0, beta)), aq = _mm_and_si128(mask, below(q2, q0, beta));
    const __m128i tc = chroma ? add(tc0, constant(1)) : sub(sub(tc0, ap), aq);  // a true lane is -1
    __m128i delta = add(add(_mm_slli_epi16(sub(q0, p0), 2), sub(p1, q1)), four);
    delta = _mm_and_si128(mask, within(_mm_srai_epi16(delta, 3), tc));
    const __m128i most = constant(255), least = _mm_setzero_si128();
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
    __m128i a[8], b[8];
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
    const int pq = (p / 8) * 2 + (p % 4) / 2, qq = (q / 8) * 2 + (q % 4) / 2;
    const unsigned shift = fields ? 0 : 2;  // a frame's two fields are one picture
    const std::uint32_t p0 = a.refid[0][pq] >> shift, p1 = a.refid[1][pq] >> shift;
    const std::uint32_t q0 = b.refid[0][qq] >> shift, q1 = b.refid[1][qq] >> shift;
    const bool straight = p0 == q0 && p1 == q1, crossed = p0 == q1 && p1 == q0;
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

}  // namespace

void deblock_macroblock(State& s, unsigned x, unsigned y, const SliceInfo& slice) {
    const MbInfo& q = s.mbs[y * s.width + x];
    const bool field = s.set.field;
    for (int direction = 0; direction < 2; direction++) {  // vertical edges, then horizontal
        const MbInfo* outside = nullptr;
        if (direction == 0 ? x > 0 : y > 0) {
            const MbInfo& m = s.mbs[y * s.width + x - (direction == 0 ? 1 : s.width)];
            if (m.slice >= s.first_number && (slice.disable != 2 || m.slice == q.slice))
                outside = &m;
        }
        for (int e = 0; e < 4; e++) {
            if (e == 0 && !outside)
                continue;
            if ((e & 1) && (q.flags & kT8x8))
                continue;
            const MbInfo& p = e ? q : *outside;
            std::uint8_t strength[4];
            if ((p.flags | q.flags) & kIntra) {
                const std::uint8_t v = e == 0 && !(field && direction == 1) ? 4 : 3;
                std::memset(strength, v, 4);
            } else {
                for (int k = 0; k < 4; k++) {
                    const int block = direction == 0 ? k * 4 + e : e * 4 + k;
                    const int before = direction == 0 ? k * 4 + (e ? e - 1 : 3) : (e ? e - 1 : 3) * 4 + k;
                    strength[k] = has_coefficients(q, block) || has_coefficients(p, before) ? 2
                                  : moves(p, before, q, block, field, 4) ? 1 : 0;
                }
            }
            if (!(strength[0] | strength[1] | strength[2] | strength[3]))
                continue;
            // The planes: Y, then Cb and Cr, whose edges are those of Y at 0 and 8.
            for (int plane = 0; plane < (e & 1 ? 1 : 3); plane++) {
                int qpp = p.qp, qpq = q.qp;
                if (plane) {
                    const int offset = plane == 1 ? s.set.cb_qp_offset : s.set.cr_qp_offset;
                    qpp = kChromaQp[clip3(0, 51, qpp + offset)];
                    qpq = kChromaQp[clip3(0, 51, qpq + offset)];
                }
                const int average = (qpp + qpq + 1) >> 1;
                const int index = clip3(0, 51, average + slice.alpha);
                Edge edge;
                edge.strong = strength[0] == 4;
                edge.alpha = kAlpha[index];
                edge.beta = kBeta[clip3(0, 51, average + slice.beta)];
                if (!edge.alpha || !edge.beta)
                    continue;
                const Plane& out = plane == 0 ? s.y : plane == 1 ? s.cb : s.cr;
                const int size = plane ? 8 : 16;
                const int step = direction == 0 ? 1 : out.stride, along = direction == 0 ? out.stride : 1;
                std::uint8_t* at_edge = out.data + static_cast<std::ptrdiff_t>(y) * size * out.stride + x * size +
                                        e * (plane ? 2 : 4) * step;
                for (int half = 0; half < (plane ? 1 : 2); half++) {
                    if (!edge.strong) {
                        bool any = false;
                        for (int line = 0; line < 8; line++) {
                            const int bs = strength[plane ? line / 2 : half * 2 + line / 4];
                            edge.tc0[line] = static_cast<std::int16_t>(bs ? kTc0[index][bs - 1] : -1);
                            any |= bs != 0;
                        }
                        if (!any)
                            continue;
                    }
                    lines(at_edge + half * 8 * static_cast<std::ptrdiff_t>(along), step, along, edge, plane != 0);
                }
            }
        }
    }
}

}  // namespace vitaemu::h264
