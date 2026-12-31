// The macroblock layer (ITU-T H.264, 7.3.5) over both entropy codings (9.1 to 9.3).
#include <algorithm>
#include <cstdlib>

#include "video/h264/cavlc.h"
#include "video/h264/internal.h"

namespace vitaemu::h264 {
namespace {

// Partitions of a macroblock or of its quarters, in 4x4 blocks.
struct Shape {
    std::uint8_t lists;  // bit 0: list 0, bit 1: list 1; 0: direct
    std::uint8_t count, w, h;
};
constexpr Shape kPSub[4] = {{1, 1, 2, 2}, {1, 2, 2, 1}, {1, 2, 1, 2}, {1, 4, 1, 1}};
constexpr Shape kBSub[13] = {{0, 4, 1, 1}, {1, 1, 2, 2}, {2, 1, 2, 2}, {3, 1, 2, 2}, {1, 2, 2, 1},
                             {1, 2, 1, 2}, {2, 2, 2, 1}, {2, 2, 1, 2}, {3, 2, 2, 1}, {3, 2, 1, 2},
                             {1, 4, 1, 1}, {2, 4, 1, 1}, {3, 4, 1, 1}};
// Table 7-14: the lists of the halves of the B types 4, 6, ... 20.
constexpr std::uint8_t kHalves[9][2] = {{1, 1}, {2, 2}, {1, 2}, {2, 1}, {1, 3}, {2, 3}, {3, 1}, {3, 2}, {3, 3}};
constexpr unsigned kPIntra = 5, kBIntra = 23, kIPcm = 25;

// How many mb_type values of a slice of this type come before the intra ones.
unsigned inter_types(SliceType type) {
    if (type == SliceType::I)
        return 0;
    return type == SliceType::P ? kPIntra : kBIntra;
}

unsigned limited(std::uint32_t value, unsigned most) {
    if (value > most)
        throw BrokenStream{};
    return value;
}

template <typename T>
void fill(T* cache, int x, int y, int w, int h, T value) {
    for (int j = 0; j < h; j++) {
        for (int i = 0; i < w; i++)
            cache[at(x + i, y + j)] = value;
    }
}

// ---- Variable length codes ----

struct Cavlc {
    State& s;
    unsigned mb_type() { return limited(s.bits.ue(), inter_types(s.set.type) + kIPcm); }
    unsigned sub_type() { return limited(s.bits.ue(), s.set.type == SliceType::P ? 3 : 12); }
    bool transform_flag() { return s.bits.read(1); }
    int intra_mode() { return s.bits.read(1) ? -1 : static_cast<int>(s.bits.read(3)); }
    unsigned chroma_mode() { return limited(s.bits.ue(), 3); }
    unsigned ref_index(unsigned /*unused*/, int /*unused*/, int /*unused*/, unsigned count) {
        return count == 2 ? !s.bits.read(1) : limited(s.bits.ue(), count - 1);
    }
    void mvd(unsigned /*unused*/, int /*unused*/, int /*unused*/, std::int16_t out[2]) {
        out[0] = static_cast<std::int16_t>(s.bits.se());
        out[1] = static_cast<std::int16_t>(s.bits.se());
    }
    unsigned cbp(bool intra) {
        static const std::uint8_t kPatterns[2][48] = {
            {47, 31, 15, 0,  23, 27, 29, 30, 7, 11, 13, 14, 39, 43, 45, 46, 16, 3,  5,  10, 12, 19, 21, 26,
             28, 35, 37, 42, 44, 1,  2,  4,  8, 17, 18, 20, 24, 6,  9,  22, 25, 32, 33, 34, 36, 40, 38, 41},
            {0,  16, 1,  2,  4,  8,  32, 3,  5,  10, 12, 15, 47, 7,  11, 13, 14, 6,  9,  31, 35, 37, 42, 44,
             33, 34, 36, 40, 39, 43, 45, 46, 17, 18, 20, 24, 19, 21, 26, 28, 23, 27, 29, 30, 22, 25, 38, 41}};
        return kPatterns[!intra][limited(s.bits.ue(), 47)];
    }
    int qp_delta() { return s.bits.se(); }

    int context(unsigned plane, int x, int y) const {
        const unsigned a = s.cache.nz[plane][at(x - 1, y)];
        const unsigned b = s.cache.nz[plane][at(x, y - 1)];
        if (a != kNoBlock && b != kNoBlock)
            return static_cast<int>((a + b + 1) >> 1);
        if (a != kNoBlock)
            return static_cast<int>(a);
        return b != kNoBlock ? static_cast<int>(b) : 0;
    }
    void luma_dc(std::int16_t* out) {
        if (read_block(s.bits, out, scan4(), 0, 1, context(0, 0, 0), 16))
            s.mb.dc_coded |= 1u << 24;
    }
    // A 4x4 block of luma (plane 0) or chroma, from coefficient `first`.
    unsigned block(unsigned plane, int x, int y, std::int16_t* out, unsigned first) {
        return read_block(s.bits, out, scan4(), first, 1, context(plane, x, y), 16 - first);
    }
    void block8(int x, int y, std::int16_t* out) {
        const std::uint8_t* scan = s.field_mb ? kField8 : kZigzag8;
        for (int i = 0; i < 4; i++) {
            const int bx = x + (i & 1);
            const int by = y + (i >> 1);
            const unsigned count = read_block(s.bits, out, scan, i, 4, context(0, bx, by), 16);
            s.cache.nz[0][at(bx, by)] = static_cast<std::uint8_t>(count);
        }
    }
    void chroma_dc(unsigned c, std::int16_t* out) {
        if (read_block(s.bits, out, nullptr, 0, 1, -1, 4))
            s.mb.dc_coded |= 2u << (24 + c);
    }
    void pcm(std::uint8_t* out) {
        s.bits.align();
        for (unsigned i = 0; i < 384; i++)
            out[i] = static_cast<std::uint8_t>(s.bits.read(8));
    }
    const std::uint8_t* scan4() const { return s.field_mb ? kField4 : kZigzag4; }
};

// ---- Arithmetic coding ----

struct Arithmetic {
    State& s;
    unsigned bin(unsigned context) { return s.cabac.decision(context); }

    unsigned intra_type(unsigned first, bool in_i_slice) {
        // Table 9-36: 0 for I_NxN, then whether PCM, the luma and chroma patterns and the mode.
        unsigned context = first;
        if (in_i_slice) {
            unsigned inc = 0;
            inc += s.left && !(s.left->flags & kNxN);
            inc += s.top && !(s.top->flags & kNxN);
            if (!bin(context + inc))
                return 0;
            context += 2;
        } else if (!bin(context)) {
            return 0;
        }
        if (s.cabac.terminate())
            return kIPcm;
        unsigned type = 1;
        type += 12 * bin(context + 1);
        if (bin(context + 2))
            type += 4 + 4 * bin(context + 2 + in_i_slice);
        type += 2 * bin(context + 3 + in_i_slice);
        type += bin(context + 3 + 2 * in_i_slice);
        return type;
    }
    unsigned mb_type() {
        if (s.set.type == SliceType::I)
            return intra_type(3, true);
        if (s.set.type == SliceType::P) {
            if (bin(14))
                return kPIntra + intra_type(17, false);
            if (!bin(15))
                return bin(16) ? 3 : 0;
            return bin(17) ? 1 : 2;
        }
        unsigned inc = 0;
        inc += s.left && !(s.left->flags & kDirect16);
        inc += s.top && !(s.top->flags & kDirect16);
        if (!bin(27 + inc))
            return 0;
        if (!bin(27 + 3))
            return 1 + bin(27 + 5);
        unsigned v = bin(27 + 4) << 3;
        v |= bin(27 + 5) << 2;
        v |= bin(27 + 5) << 1;
        v |= bin(27 + 5);
        if (v < 8)
            return v + 3;
        if (v == 13)
            return kBIntra + intra_type(32, false);
        if (v == 14)
            return 11;
        if (v == 15)
            return 22;
        return ((v << 1) | bin(27 + 5)) - 4;
    }
    unsigned sub_type() {
        if (s.set.type == SliceType::P) {
            if (bin(21))
                return 0;
            if (!bin(22))
                return 1;
            return bin(23) ? 2 : 3;
        }
        if (!bin(36))
            return 0;
        if (!bin(37))
            return 1 + bin(39);
        unsigned type = 3;
        if (bin(38)) {
            if (bin(39))
                return 11 + bin(39);
            type = 7;
        }
        type += 2 * bin(39);
        return type + bin(39);
    }
    bool transform_flag() {
        unsigned inc = 0;
        inc += s.left && (s.left->flags & kT8x8);
        inc += s.top && (s.top->flags & kT8x8);
        return bin(399 + inc);
    }
    int intra_mode() {
        if (bin(68))
            return -1;
        unsigned mode = bin(69);
        mode |= bin(69) << 1;
        mode |= bin(69) << 2;
        return static_cast<int>(mode);
    }
    unsigned chroma_mode() {
        unsigned inc = 0;
        inc += s.left && s.left->chroma_mode;
        inc += s.top && s.top->chroma_mode;
        if (!bin(64 + inc))
            return 0;
        if (!bin(64 + 3))
            return 1;
        return bin(64 + 3) ? 3 : 2;
    }
    unsigned ref_index(unsigned list, int x, int y, unsigned count) {
        unsigned context = 54 + s.cache.refgt[list][at(x - 1, y)] + 2 * s.cache.refgt[list][at(x, y - 1)];
        unsigned value = 0;
        while (bin(context)) {
            if (++value >= count)
                throw BrokenStream{};
            context = 54 + (value == 1 ? 4 : 5);
        }
        return value;
    }
    std::int16_t component(unsigned base, unsigned sum) {
        unsigned context = base + (sum >= 3) + (sum > 32);
        int value = 0;
        while (value < 9 && bin(context)) {
            value++;
            context = base + std::min(value + 2, 6);
        }
        if (value == 9)
            value += static_cast<int>(exp_golomb(3));
        if (value && s.cabac.bypass())
            value = -value;
        return static_cast<std::int16_t>(value);
    }
    void mvd(unsigned list, int x, int y, std::int16_t out[2]) {
        const std::uint8_t* a = s.cache.mvd[list][at(x - 1, y)];
        const std::uint8_t* b = s.cache.mvd[list][at(x, y - 1)];
        out[0] = component(40, a[0] + b[0]);
        out[1] = component(47, a[1] + b[1]);
    }
    std::uint32_t exp_golomb(unsigned k) {
        std::uint32_t value = 0;
        while (s.cabac.bypass()) {
            value += 1u << k;
            if (++k > 20)
                throw BrokenStream{};
        }
        while (k--)
            value += s.cabac.bypass() << k;
        return value;
    }
    unsigned cbp(bool /*unused*/) {
        // The bins of a quarter or of chroma that is not coded beside and above.
        const auto absent = [](const MbInfo* m, unsigned quarter) {
            return m && !(m->flags & kPcm) && !(m->cbp >> quarter & 1);
        };
        const auto absent_left = [&](unsigned half) {
            const Near a = s.left_of(static_cast<int>(half) * 8, 16);
            return absent(a.mb, a.line >= 8 ? 3 : 1);
        };
        unsigned pattern = 0;
        for (unsigned i = 0; i < 4; i++) {
            const bool a = i & 1 ? !(pattern >> (i - 1) & 1) : absent_left(i / 2);
            const bool b = i & 2 ? !(pattern >> (i - 2) & 1) : absent(s.top, i + 2);
            pattern |= bin(73 + a + 2 * b) << i;
        }
        const unsigned a = s.left ? s.left->cbp >> 4 : 0;
        const unsigned b = s.top ? s.top->cbp >> 4 : 0;
        if (bin(77 + (a != 0) + 2 * (b != 0)))
            pattern |= (bin(81 + (a == 2) + 2 * (b == 2)) ? 2u : 1u) << 4;
        return pattern;
    }
    int qp_delta() {
        if (!bin(60 + s.qp_changed))
            return 0;
        int k = 1;
        unsigned context = 62;
        while (bin(context)) {
            context = 63;
            if (++k > 52)
                throw BrokenStream{};
        }
        return k & 1 ? (k + 1) / 2 : -(k / 2);
    }

    // coded_block_flag and the coefficients of a block of one of the categories of table 9-42:
    // coefficient i goes to out[scan[first + i]]; returns how many there are.
    unsigned residual(unsigned category, unsigned flag_inc, std::int16_t* out, const std::uint8_t* scan, unsigned first,
                      unsigned count) {
        static constexpr std::uint16_t kSig[5] = {0, 15, 29, 44, 47};
        static constexpr std::uint16_t kAbs[5] = {0, 10, 20, 30, 39};
        const bool field = s.field_mb;
        unsigned significant;
        unsigned last;
        unsigned levels;
        if (category == 5) {
            significant = field ? 436 : 402;
            last = field ? 451 : 417;
            levels = 426;
        } else {
            if (!bin(85 + category * 4 + flag_inc))
                return 0;
            significant = (field ? 277 : 105) + kSig[category];
            last = (field ? 338 : 166) + kSig[category];
            levels = 227 + kAbs[category];
        }
        std::uint8_t places[64];
        unsigned found = 0;
        unsigned i = 0;
        for (; i < count - 1; i++) {
            // Outside category 5 both contexts go up with the position, in chroma DC only to 2.
            const unsigned position = category == 3 ? std::min(i, 2u) : i;
            const unsigned inc = category == 5 ? kSig8[field][i] : position;
            if (bin(significant + inc)) {
                places[found++] = static_cast<std::uint8_t>(i);
                const unsigned end = category == 5 ? kLast8[i] : position;
                if (bin(last + end))
                    break;
            }
        }
        if (i == count - 1)
            places[found++] = static_cast<std::uint8_t>(i);
        unsigned ones = 0;
        unsigned larger = 0;
        for (unsigned n = found; n--;) {
            int value = 1;
            if (bin(levels + (larger ? 0 : std::min(4u, 1 + ones)))) {
                const unsigned context = levels + 5 + std::min(4u - (category == 3), larger);
                value = 2;
                while (value < 15 && bin(context))
                    value++;
                if (value == 15)
                    value += static_cast<int>(exp_golomb(0));
                larger++;
            } else {
                ones++;
            }
            const unsigned place = first + places[n];
            out[scan ? scan[place] : place] = static_cast<std::int16_t>(s.cabac.bypass() ? -value : value);
        }
        return found;
    }
    // coded_block_flag's neighbours: a block that is not available counts as coded in an intra
    // macroblock.
    unsigned coded_inc(unsigned a, unsigned b) const {
        const unsigned intra = s.mb_info->flags & kIntra;
        return (a == kNoBlock ? intra : a != 0) + 2 * (b == kNoBlock ? intra : b != 0);
    }
    unsigned dc_inc(unsigned bit) const {
        const auto value = [bit](const MbInfo* m) -> unsigned {
            if (!m)
                return kNoBlock;
            return (m->flags & kPcm) ? 1 : m->coded >> bit & 1;
        };
        return coded_inc(value(s.left), value(s.top));
    }
    const std::uint8_t* scan4() const { return s.field_mb ? kField4 : kZigzag4; }
    void luma_dc(std::int16_t* out) {
        if (residual(0, dc_inc(24), out, scan4(), 0, 16))
            s.mb.dc_coded |= 1u << 24;
    }
    unsigned block(unsigned plane, int x, int y, std::int16_t* out, unsigned first) {
        unsigned category = 4;  // chroma AC
        if (!plane)
            category = first ? 1 : 2;  // luma: AC only, or all
        return residual(category, coded_inc(s.cache.nz[plane][at(x - 1, y)], s.cache.nz[plane][at(x, y - 1)]), out,
                        scan4(), first, 16 - first);
    }
    void block8(int x, int y, std::int16_t* out) {
        const bool field = s.field_mb;
        const unsigned count = residual(5, 0, out, field ? kField8 : kZigzag8, 0, 64);
        fill(s.cache.nz[0], x, y, 2, 2, static_cast<std::uint8_t>(std::min(count, 16u)));
    }
    void chroma_dc(unsigned c, std::int16_t* out) {
        if (residual(3, dc_inc(25 + c), out, nullptr, 0, 4))
            s.mb.dc_coded |= 2u << (24 + c);
    }
    void pcm(std::uint8_t* out) {
        // The terminating bin's last bit ends a byte or is followed by zeros up to one.
        std::size_t from = (s.cabac.position() + 7) / 8;
        if (from + 384 > s.rbsp.size())
            throw BrokenStream{};
        std::memcpy(out, s.rbsp.data() + from, 384);
        s.cabac.start(s.rbsp.data(), s.rbsp.size(), from + 384);
    }
};

// ---- The layer ----

void check_mode(int mode, bool left, bool top, bool corner) {
    // Table 8-2 and 8-3: what each mode of an NxN block reads.
    static constexpr std::uint8_t kNeeds[9] = {2, 1, 0, 2, 7, 7, 7, 2, 1};
    const unsigned have = (left ? 1 : 0) | (top ? 2 : 0) | (corner ? 4 : 0);
    if (kNeeds[mode] & ~have)
        throw BrokenStream{};
}

template <typename E>
void intra_modes(State& s, E& e, bool t8x8) {
    Macroblock& mb = s.mb;
    const int size = t8x8 ? 2 : 1;
    for (int i = 0; i < 16; i += size * size) {
        const int raster = kBlockAt[i];
        const int x = raster & 3;
        const int y = raster >> 2;
        const int predicted = predicted_mode(s.cache, at(x, y));
        const int rem = e.intra_mode();
        int mode = predicted;  // rem -1: as predicted
        if (rem >= 0)
            mode = rem < predicted ? rem : rem + 1;
        check_mode(mode, x || s.use_left[y / 2], y || s.use_top, has_corner(s, x, y));
        mb.modes[raster] = static_cast<std::int8_t>(mode);
        fill(s.cache.modes, x, y, size, size, static_cast<std::int8_t>(mode));
    }
}

template <typename E>
void motion_syntax(State& s, E& e, unsigned type, bool& no_small) {
    Macroblock& mb = s.mb;
    const bool b = s.set.type == SliceType::B;
    struct Part {
        std::uint8_t lists, x, y, w, h, count, sub_w, sub_h;
    } parts[4];
    unsigned count = 0;
    if (b ? type == 22 : type >= 3) {
        count = 4;
        for (unsigned i = 0; i < 4; i++) {
            mb.sub[i] = static_cast<std::uint8_t>(e.sub_type());
            const Shape shape = b ? kBSub[mb.sub[i]] : kPSub[mb.sub[i]];
            parts[i] = {shape.lists,
                        static_cast<std::uint8_t>(i % 2 * 2),
                        static_cast<std::uint8_t>(i / 2 * 2),
                        2,
                        2,
                        shape.count,
                        shape.w,
                        shape.h};
            if (b && mb.sub[i] == 0) {
                no_small &= s.set.direct_8x8_inference;
                s.mb_info->direct |= 1u << i;
            } else {
                no_small &= shape.count == 1;
            }
        }
    } else if (b && type == 0) {
        s.mb_info->flags |= kDirect16;
        s.mb_info->direct = 15;
        no_small = s.set.direct_8x8_inference;
    } else if (b ? type < 4 : type == 0) {
        count = 1;
        parts[0] = {static_cast<std::uint8_t>(b ? type : 1), 0, 0, 4, 4, 1, 4, 4};
    } else {
        count = 2;
        const bool tall = b ? (type & 1) : type == 2;  // 8x16
        for (unsigned i = 0; i < 2; i++) {
            const std::uint8_t lists = b ? kHalves[type / 2 - 2][i] : 1;
            const std::uint8_t w = tall ? 2 : 4;
            const std::uint8_t h = tall ? 4 : 2;
            parts[i] = {lists,
                        static_cast<std::uint8_t>(tall ? i * 2 : 0),
                        static_cast<std::uint8_t>(tall ? 0 : i * 2),
                        w,
                        h,
                        1,
                        w,
                        h};
        }
    }
    const bool zero_refs = !b && type == 4;  // P_8x8ref0
    for (unsigned list = 0; list < 2; list++) {
        const unsigned refs = s.ref_count(static_cast<int>(list));
        for (unsigned i = 0; i < count; i++) {
            const Part& p = parts[i];
            if (!(p.lists >> list & 1))
                continue;
            unsigned ref = 0;
            if (refs > 1 && !zero_refs)
                ref = e.ref_index(list, p.x, p.y, refs);
            if (ref >= refs)
                throw BrokenStream{};
            mb.ref[list][i] = static_cast<std::int8_t>(ref);
            fill(s.cache.refgt[list], p.x, p.y, p.w, p.h, static_cast<std::int8_t>(ref > 0));
        }
    }
    for (unsigned list = 0; list < 2; list++) {
        for (unsigned i = 0; i < count; i++) {
            const Part& p = parts[i];
            if (!(p.lists >> list & 1))
                continue;
            for (unsigned n = 0; n < p.count; n++) {
                const int x = p.x + static_cast<int>(n % (p.w / p.sub_w)) * p.sub_w;
                const int y = p.y + static_cast<int>(n / (p.w / p.sub_w)) * p.sub_h;
                std::int16_t* out = mb.mvd[list][i * 4 + n];
                e.mvd(list, x, y, out);
                for (int j = 0; j < p.sub_h; j++) {
                    for (int k = 0; k < p.sub_w; k++) {
                        std::uint8_t* held = s.cache.mvd[list][at(x + k, y + j)];
                        held[0] = static_cast<std::uint8_t>(std::min(std::abs(out[0]), 127));
                        held[1] = static_cast<std::uint8_t>(std::min(std::abs(out[1]), 127));
                    }
                }
            }
        }
    }
}

template <typename E>
void residual(State& s, E& e) {
    Macroblock& mb = s.mb;
    const bool intra16 = mb.kind == Macroblock::kI16x16;
    if (intra16) {
        std::ranges::fill(mb.luma_dc, std::int16_t{0});
        e.luma_dc(mb.luma_dc);
    }
    for (unsigned q = 0; q < 4; q++) {
        const int x = static_cast<int>(q % 2 * 2);
        const int y = static_cast<int>(q / 2 * 2);
        const bool coded = mb.cbp >> q & 1;
        if (!coded) {
            fill(s.cache.nz[0], x, y, 2, 2, std::uint8_t{0});
        } else if (mb.t8x8) {
            std::fill_n(mb.luma + q * 64, 64, std::int16_t{0});
            e.block8(x, y, mb.luma + q * 64);
        } else {
            for (unsigned i = q * 4; i < q * 4 + 4; i++) {
                const int raster = kBlockAt[i];
                const int bx = raster & 3;
                const int by = raster >> 2;
                std::int16_t* out = mb.luma + i * 16;
                std::fill_n(out, 16, std::int16_t{0});
                s.cache.nz[0][at(bx, by)] = static_cast<std::uint8_t>(e.block(0, bx, by, out, intra16));
            }
        }
    }
    if (mb.cbp >> 4) {
        for (unsigned c = 0; c < 2; c++) {
            std::ranges::fill(mb.chroma_dc[c], std::int16_t{0});
            e.chroma_dc(c, mb.chroma_dc[c]);
        }
    }
    const bool ac = mb.cbp >> 4 == 2;
    for (unsigned c = 0; c < 2; c++) {
        if (ac)
            std::ranges::fill(mb.chroma[c], std::int16_t{0});
        for (int i = 0; i < 4; i++) {
            s.cache.nz[1 + c][at(i & 1, i >> 1)] =
                ac ? static_cast<std::uint8_t>(e.block(1 + c, i & 1, i >> 1, mb.chroma[c] + i * 16, 1)) : 0;
        }
    }
}

template <typename E>
void layer(State& s, E& e) {
    Macroblock& mb = s.mb;
    MbInfo& info = *s.mb_info;
    unsigned type = e.mb_type();
    const unsigned others = inter_types(s.set.type);
    const bool intra = type >= others;
    mb.cbp = 0;
    mb.t8x8 = false;
    mb.dc_coded = 0;
    if (intra) {
        type -= others;
        info.flags |= kIntra;
    }
    mb.type = static_cast<std::uint8_t>(type);
    if (intra && type == kIPcm) {
        mb.kind = Macroblock::kPcm;
        info.flags |= kPcm;
        e.pcm(mb.pcm);
        fill(s.cache.nz[0], 0, 0, 4, 4, std::uint8_t{16});
        for (unsigned c = 1; c < 3; c++)
            fill(s.cache.nz[c], 0, 0, 2, 2, std::uint8_t{16});
        mb.cbp = 0x2F;
        mb.dc_coded = 7u << 24;
        s.qp_changed = false;
        return;
    }
    bool no_small = true;
    if (intra && type == 0) {
        if (s.set.transform_8x8)
            mb.t8x8 = e.transform_flag();
        mb.kind = mb.t8x8 ? Macroblock::kI8x8 : Macroblock::kI4x4;
        info.flags |= kNxN;
        intra_modes(s, e, mb.t8x8);
    } else if (intra) {
        mb.kind = Macroblock::kI16x16;
        info.flags |= kI16;
        mb.pred16 = static_cast<std::uint8_t>((type - 1) % 4);
        mb.cbp = static_cast<std::uint8_t>((type - 1) / 4 % 3 << 4 | (type >= 13 ? 15 : 0));
        static constexpr std::uint8_t kNeeds[4] = {2, 1, 0, 7};
        const unsigned have = (s.use_left[0] && s.use_left[1] ? 1 : 0) | (s.use_top ? 2 : 0) | (s.use_top_left ? 4 : 0);
        if (kNeeds[mb.pred16] & ~have)
            throw BrokenStream{};
    }
    if (intra) {
        mb.chroma_mode = static_cast<std::uint8_t>(e.chroma_mode());
        static constexpr std::uint8_t kNeeds[4] = {0, 1, 2, 7};
        const unsigned have = (s.use_left[0] && s.use_left[1] ? 1 : 0) | (s.use_top ? 2 : 0) | (s.use_top_left ? 4 : 0);
        if (kNeeds[mb.chroma_mode] & ~have)
            throw BrokenStream{};
    } else {
        mb.kind = s.set.type == SliceType::P ? Macroblock::kP : Macroblock::kB;
        motion_syntax(s, e, type, no_small);
    }
    if (mb.kind != Macroblock::kI16x16) {
        mb.cbp = static_cast<std::uint8_t>(e.cbp(intra && type == 0));
        if ((mb.cbp & 15) && s.set.transform_8x8 && !intra && no_small) {
            info.cbp = mb.cbp;
            mb.t8x8 = e.transform_flag();
        }
    }
    if (mb.t8x8)
        info.flags |= kT8x8;
    if (mb.cbp || mb.kind == Macroblock::kI16x16) {
        const int delta = e.qp_delta();
        if (delta < -26 || delta > 25)
            throw BrokenStream{};
        s.qp = (s.qp + delta + 52) % 52;
        s.qp_changed = delta != 0;
    } else {
        s.qp_changed = false;
    }
    residual(s, e);
}

}  // namespace

void parse_cavlc(State& s) {
    Cavlc e{s};
    layer(s, e);
}

void parse_cabac(State& s) {
    Arithmetic e{s};
    layer(s, e);
}

bool cabac_skip_flag(State& s) {
    unsigned inc = 0;
    inc += s.left && !(s.left->flags & kSkip);
    inc += s.top && !(s.top->flags & kSkip);
    return s.cabac.decision((s.set.type == SliceType::P ? 11 : 24) + inc);
}

bool cabac_field_flag(State& s) { return s.cabac.decision(70 + s.a.field() + s.b.field()); }

}  // namespace vitaemu::h264
