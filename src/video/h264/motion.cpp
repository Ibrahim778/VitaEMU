// Motion vector prediction and the direct modes (ITU-T H.264, 8.4.1).
#include <algorithm>
#include <cstdlib>

#include "video/h264/internal.h"

namespace vitaemu::h264 {
namespace {

struct Vector {
    std::int16_t x = 0, y = 0;
};

Vector get(const Cache& c, int list, int i) { return {c.mv[list][i][0], c.mv[list][i][1]}; }

void set(Cache& c, int list, int x, int y, int w, int h, int ref, Vector mv) {
    for (int j = 0; j < h; j++)
        for (int i = 0; i < w; i++) {
            const int cell = at(x + i, y + j);
            c.ref[list][cell] = static_cast<std::int8_t>(ref);
            c.mv[list][cell][0] = mv.x;
            c.mv[list][cell][1] = mv.y;
        }
}

int median(int a, int b, int c) { return std::max(std::min(a, b), std::min(std::max(a, b), c)); }

enum class Side { None, Above, Left, Corner };  // which neighbour a half takes if it can

// The vector a partition at (x, y), `w` blocks wide, is predicted as (8.4.1.3).
Vector predict(const Cache& c, int list, int x, int y, int w, int ref, Side side) {
    const int a = at(x - 1, y), b = at(x, y - 1);
    int corner = at(x + w, y - 1);
    if (c.ref[list][corner] == kNoPartition)
        corner = at(x - 1, y - 1);
    const int ra = c.ref[list][a], rb = c.ref[list][b], rc = c.ref[list][corner];
    if (side == Side::Above && rb == ref)
        return get(c, list, b);
    if (side == Side::Left && ra == ref)
        return get(c, list, a);
    if (side == Side::Corner && rc == ref)
        return get(c, list, corner);
    if (rb == kNoPartition && rc == kNoPartition && ra != kNoPartition)
        return get(c, list, a);
    const int same = (ra == ref) + (rb == ref) + (rc == ref);
    if (same == 1)
        return get(c, list, ra == ref ? a : rb == ref ? b : corner);
    const Vector va = get(c, list, a), vb = get(c, list, b), vc = get(c, list, corner);
    return {static_cast<std::int16_t>(median(va.x, vb.x, vc.x)), static_cast<std::int16_t>(median(va.y, vb.y, vc.y))};
}

void store(State& s) {
    MbInfo& info = *s.mb_info;
    for (int list = 0; list < 2; list++) {
        for (int i = 0; i < 16; i++) {
            const int cell = at(i & 3, i >> 2);
            info.mv[list][i][0] = s.cache.mv[list][cell][0];
            info.mv[list][i][1] = s.cache.mv[list][cell][1];
        }
        for (int q = 0; q < 4; q++) {
            const int ref = s.cache.ref[list][at(q % 2 * 2, q / 2 * 2)];
            info.ref[list][q] = static_cast<std::int8_t>(ref < 0 ? kNoReference : ref);
            info.refid[list][q] = ref < 0 ? 0 : s.refs[list][ref].id;
        }
    }
}

// The direct prediction of the quarters in `mask`.
struct Direct {
    State& s;
    const MotionMb* col;
    int ref[2] = {kNoReference, kNoReference};  // spatial
    Vector mvp[2];

    Direct(State& state) : s(state) {
        const Picture* picture = s.refs[1][0].picture;
        if (!picture || !picture->motion)
            throw BrokenStream{};
        col = &picture->motion[s.mb_index()];
        if (!s.set.direct_spatial)
            return;
        const Cache& c = s.cache;
        for (int list = 0; list < 2; list++) {
            int corner = at(4, -1);
            if (c.ref[list][corner] == kNoPartition)
                corner = at(-1, -1);
            // MinPositive of the three neighbours' indices.
            const auto least = [](int a, int b) { return a >= 0 && b >= 0 ? std::min(a, b) : std::max(a, b); };
            ref[list] = least(c.ref[list][at(-1, 0)], least(c.ref[list][at(0, -1)], c.ref[list][corner]));
            if (ref[list] < 0)
                ref[list] = kNoReference;
        }
        if (ref[0] < 0 && ref[1] < 0) {
            ref[0] = ref[1] = 0;
        } else {
            for (int list = 0; list < 2; list++)
                if (ref[list] >= 0)
                    mvp[list] = predict(c, list, 0, 0, 4, ref[list], Side::None);
        }
    }

    void quarter(int q) {
        const int x0 = q % 2 * 2, y0 = q / 2 * 2;
        static constexpr int kCorner[4] = {0, 3, 12, 15};
        const bool inference = s.set.direct_8x8_inference;
        for (int i = 0; i < (inference ? 1 : 4); i++) {
            const int x = x0 + (i & 1), y = y0 + (i >> 1), size = inference ? 2 : 1;
            const int block = inference ? kCorner[q] : y * 4 + x;
            const int col_ref = col->index[(block >> 3) * 2 + (block >> 1 & 1)];
            const Vector col_mv = {col->mv[block][0], col->mv[block][1]};
            if (s.set.direct_spatial) {
                const bool still = !s.refs[1][0].picture->long_term && col_ref == 0 && std::abs(col_mv.x) <= 1 &&
                                   std::abs(col_mv.y) <= 1;
                for (int list = 0; list < 2; list++) {
                    const bool zero = ref[list] < 0 || (ref[list] == 0 && still);
                    set(s.cache, list, x, y, size, size, ref[list], zero ? Vector{} : mvp[list]);
                }
            } else {
                int index = 0;
                Vector mv;
                if (col_ref >= 0) {
                    const std::uint32_t id = col->reference[(block >> 3) * 2 + (block >> 1 & 1)];
                    while (index < 32 && !(s.refs[0][index].picture && s.refs[0][index].id >> 2 == id >> 2))
                        index++;
                    if (index >= static_cast<int>(s.set.references[0]))
                        throw BrokenStream{};
                    mv = col_mv;
                }
                const int scale = s.direct_scale[index];
                const Vector forward = {static_cast<std::int16_t>((scale * mv.x + 128) >> 8),
                                        static_cast<std::int16_t>((scale * mv.y + 128) >> 8)};
                set(s.cache, 0, x, y, size, size, index, forward);
                set(s.cache, 1, x, y, size, size, 0,
                    {static_cast<std::int16_t>(forward.x - mv.x), static_cast<std::int16_t>(forward.y - mv.y)});
            }
        }
    }
};

void check_reference(const State& s, int list, int ref) {
    if (ref >= 0 && !s.refs[list][ref].picture)
        throw BrokenStream{};
}

}  // namespace

void prepare_direct(State& s) {
    const Picture& current = *s.set.current;
    const std::int32_t order = std::min(current.top_order, current.bottom_order);
    const Picture* first = s.refs[1][0].picture;
    for (unsigned i = 0; i < 32; i++) {
        s.direct_scale[i] = 256;
        const Picture* ref = s.refs[0][i].picture;
        if (!ref || !first || ref->long_term)
            continue;
        const int td = clip3(-128, 127, s.refs[1][0].order - s.refs[0][i].order);
        if (!td)
            continue;
        const int tb = clip3(-128, 127, order - s.refs[0][i].order);
        const int tx = (16384 + std::abs(td / 2)) / td;
        s.direct_scale[i] = clip3(-1024, 1023, (tb * tx + 32) >> 6);
    }
}

void predict_motion(State& s) {
    Macroblock& mb = s.mb;
    MbInfo& info = *s.mb_info;
    Cache& c = s.cache;
    const bool b = s.set.type == SliceType::B;
    if (mb.skip && !b) {
        const int a = at(-1, 0), above = at(0, -1);
        Vector mv;
        const auto still = [&](int cell) { return c.ref[0][cell] == 0 && !c.mv[0][cell][0] && !c.mv[0][cell][1]; };
        if (c.ref[0][a] != kNoPartition && c.ref[0][above] != kNoPartition && !still(a) && !still(above))
            mv = predict(c, 0, 0, 0, 4, 0, Side::None);
        set(c, 0, 0, 0, 4, 4, 0, mv);
        set(c, 1, 0, 0, 4, 4, kNoReference, {});
    } else if (info.flags & kDirect16) {
        Direct direct(s);
        for (int q = 0; q < 4; q++)
            direct.quarter(q);
    } else if (b ? mb.type == 22 : mb.type >= 3) {
        static constexpr std::uint8_t kPShapes[4][3] = {{1, 2, 2}, {2, 2, 1}, {2, 1, 2}, {4, 1, 1}};  // count, w, h
        static constexpr std::uint8_t kBShapes[13][4] = {{0, 0, 0, 0}, {1, 1, 2, 2}, {2, 1, 2, 2}, {3, 1, 2, 2},
            {1, 2, 2, 1}, {1, 2, 1, 2}, {2, 2, 2, 1}, {2, 2, 1, 2}, {3, 2, 2, 1}, {3, 2, 1, 2}, {1, 4, 1, 1},
            {2, 4, 1, 1}, {3, 4, 1, 1}};  // lists, count, w, h
        // Spatial direct reads only neighbours outside the macroblock.
        for (int q = 0; q < 4; q++) {
            if (b && mb.sub[q] == 0) {
                Direct(s).quarter(q);
                continue;
            }
            const int x0 = q % 2 * 2, y0 = q / 2 * 2;
            const int lists = b ? kBShapes[mb.sub[q]][0] : 1;
            const int count = b ? kBShapes[mb.sub[q]][1] : kPShapes[mb.sub[q]][0];
            const int w = b ? kBShapes[mb.sub[q]][2] : kPShapes[mb.sub[q]][1];
            const int h = b ? kBShapes[mb.sub[q]][3] : kPShapes[mb.sub[q]][2];
            for (int n = 0; n < count; n++) {
                const int x = x0 + n % (2 / w) * w, y = y0 + n / (2 / w) * h;
                for (int list = 0; list < 2; list++) {
                    if (!(lists >> list & 1)) {
                        set(c, list, x, y, w, h, kNoReference, {});
                        continue;
                    }
                    const int ref = mb.ref[list][q];
                    check_reference(s, list, ref);
                    Vector mv = predict(c, list, x, y, w, ref, Side::None);
                    mv.x = static_cast<std::int16_t>(mv.x + mb.mvd[list][q * 4 + n][0]);
                    mv.y = static_cast<std::int16_t>(mv.y + mb.mvd[list][q * 4 + n][1]);
                    set(c, list, x, y, w, h, ref, mv);
                }
            }
        }
    } else {
        // One partition or two halves.
        const int count = (b ? mb.type < 4 : mb.type == 0) ? 1 : 2;
        const bool tall = b ? (mb.type & 1) : mb.type == 2;
        static constexpr std::uint8_t kHalves[9][2] = {{1, 1}, {2, 2}, {1, 2}, {2, 1}, {1, 3}, {2, 3}, {3, 1}, {3, 2}, {3, 3}};
        for (int i = 0; i < count; i++) {
            const int lists = !b ? 1 : count == 1 ? mb.type : kHalves[mb.type / 2 - 2][i];
            const int w = count == 2 && tall ? 2 : 4, h = count == 2 && !tall ? 2 : 4;
            const int x = tall && count == 2 ? i * 2 : 0, y = !tall && count == 2 ? i * 2 : 0;
            const Side side = count == 1 ? Side::None : !tall ? (i ? Side::Left : Side::Above) : (i ? Side::Corner : Side::Left);
            for (int list = 0; list < 2; list++) {
                if (!(lists >> list & 1)) {
                    set(c, list, x, y, w, h, kNoReference, {});
                    continue;
                }
                const int ref = mb.ref[list][i];
                check_reference(s, list, ref);
                Vector mv = predict(c, list, x, y, w, ref, side);
                mv.x = static_cast<std::int16_t>(mv.x + mb.mvd[list][i * 4][0]);
                mv.y = static_cast<std::int16_t>(mv.y + mb.mvd[list][i * 4][1]);
                set(c, list, x, y, w, h, ref, mv);
            }
        }
    }
    for (int list = 0; list < 2; list++)
        for (int q = 0; q < 4; q++)
            check_reference(s, list, c.ref[list][at(q % 2 * 2, q / 2 * 2)]);
    store(s);
}

}  // namespace vitaemu::h264
