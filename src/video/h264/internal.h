// What the parts of the decoder share.
#pragma once

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include "hw/venezia/stream_bits.h"
#include "video/h264/cabac.h"
#include "video/h264/h264.h"
#include "video/h264/tables.h"

namespace vitaemu::h264 {

// MbInfo::flags
enum : std::uint16_t {
    kIntra = 1,
    kI16 = 2,
    kPcm = 4,
    kSkip = 8,
    kDirect16 = 16,  // B_Skip or B_Direct_16x16
    kT8x8 = 32,
    kFieldMb = 64,
    kNxN = 128,  // I_NxN
};

// What later macroblocks and the deblocking filter read of one that was decoded.
struct MbInfo {
    std::uint32_t slice = 0;  // the number of the slice that decoded it; 0: none
    std::uint16_t flags = 0;
    std::uint8_t qp = 0;   // QPy, 0 for I_PCM
    std::uint8_t cbp = 0;  // luma bits 0-3, chroma 4-5
    std::uint8_t chroma_mode = 0;
    std::uint8_t direct = 0;     // 8x8 blocks predicted direct
    std::uint32_t coded = 0;     // bits 24-26: the DC blocks of Y, Cb, Cr had coefficients
    std::uint8_t nz[24] = {};    // coefficients of each 4x4 block: Y in raster order, Cb, Cr
    std::int8_t modes[16] = {};  // intra NxN, raster order
    std::int16_t mv[2][16][2] = {};
    std::int8_t ref[2][4] = {};       // index in the list; -1: not used
    std::uint32_t refid[2][4] = {};   // what it points at; 0: not used
    std::uint8_t mvd[2][16][2] = {};  // |mvd|, held to 127
};

// Of a slice, for the deblocking filter.
struct SliceInfo {
    std::uint8_t disable = 0;
    int alpha = 0, beta = 0;
};

// The syntax of the macroblock being decoded.
struct Macroblock {
    enum Kind : std::uint8_t { kI4x4, kI8x8, kI16x16, kPcm, kP, kB };
    Kind kind;
    bool skip, t8x8;
    std::uint8_t type;    // mb_type within its kind of slice; intra: within the I table
    std::uint8_t pred16;  // Intra16x16PredMode
    std::uint8_t chroma_mode;
    std::uint8_t cbp;
    std::uint8_t sub[4];         // sub_mb_type
    std::int8_t modes[16];       // of each 4x4 (8x8: of each quarter): rem_intra_mode, -1: as predicted
    std::int8_t ref[2][4];       // by partition
    std::int16_t mvd[2][16][2];  // by partition * 4 + sub-partition
    std::uint32_t dc_coded;      // as MbInfo::coded
    std::int16_t luma[256];      // 16 blocks of 16 by luma4x4BlkIdx, or 4 blocks of 64
    std::int16_t luma_dc[16];
    std::int16_t chroma_dc[2][4];
    std::int16_t chroma[2][64];
    std::uint8_t pcm[384];
};

// Neighbour data around the current macroblock, 8 entries a row: x from -1, y from -1.
constexpr int kCache = 48;
constexpr int at(int x, int y) { return (y + 1) * 8 + x + 1; }

constexpr std::uint8_t kNoBlock = 0xFF;  // nz of a block that is not available
constexpr std::int8_t kNoPartition = -2, kNoReference = -1;

struct Cache {
    std::uint8_t nz[3][kCache];  // Y, Cb, Cr
    std::int16_t mv[2][kCache][2];
    std::int8_t ref[2][kCache];
    std::uint8_t mvd[2][kCache][2];
    std::int8_t refgt[2][kCache];  // ref_idx above 0, for its own context
    std::int8_t modes[kCache];     // intra NxN; -1: predicts DC
};

struct Scales {  // LevelScale of each matrix and qp % 6
    std::int32_t four[6][6][16];
    std::int32_t eight[2][6][64];
};

struct Plane {
    std::uint8_t* data = nullptr;
    int stride = 0;
};

// A list's entry: a frame, or one field of it.
struct Ref {
    const Picture* picture = nullptr;
    std::uint8_t structure = kFrame;
    std::uint32_t id = 0;    // the frame's id * 4 + structure
    std::int32_t order = 0;  // of the field, or the smaller of the two
};

// Of one field of a frame, or of a frame: the smaller of its two.
inline std::int32_t order_of(const Picture& p, unsigned structure) {
    if (structure == kTop)
        return p.top_order;
    if (structure == kBottom)
        return p.bottom_order;
    return std::min(p.top_order, p.bottom_order);
}

// The order count that the weights and scales of table `t` (State::table) are made for: of the
// top field (1), of the bottom field (2), or of the picture as it is coded (0).
inline std::int32_t current_order(const SliceSetup& set, unsigned t) {
    unsigned structure = kFrame;
    if (t == 1 || (set.field && !set.bottom)) {
        structure = kTop;
    } else if (t == 2 || set.field) {
        structure = kBottom;
    }
    return order_of(*set.current, structure);
}

// The field `parity` (1: bottom) of a frame in a list.
inline Ref field_of(Ref r, unsigned parity) {
    if (!r.picture)
        return r;
    r.structure = parity ? kBottom : kTop;
    r.id = r.id - kFrame + r.structure;
    r.order = parity ? r.picture->bottom_order : r.picture->top_order;
    return r;
}

// A macroblock beside or above the current one, and the line of its samples that touches it.
struct Near {
    const MbInfo* mb = nullptr;
    int line = 0;
};

// The two macroblocks of a neighbouring pair; without pairs only the first, the neighbour.
struct Pair {
    const MbInfo* mb[2] = {nullptr, nullptr};
    bool field() const { return mb[0] && (mb[0]->flags & kFieldMb); }
};

struct State {
    SliceSetup set;
    std::vector<std::uint8_t> rbsp;
    StreamBits bits;
    Cabac cabac;
    std::size_t stop = 0;  // where the last one bit is: no more CAVLC data there

    std::vector<MbInfo> mbs;
    std::uint32_t number = 0, first_number = 1;  // of this slice, of this picture's first

    unsigned width = 0, rows = 0;  // of the picture (of a field picture: the field), in macroblocks
    unsigned height = 0;           // of the frame
    unsigned address = 0, good = 0, first_address = 0;  // CurrMbAddr
    unsigned copied = 0;                                // macroblocks of this slice that deblock_into has had
    bool done = true, broken = false;
    int skips = -1;  // CAVLC: left to skip before a coded one; -1: to be read
    // For intra samples: the left neighbours of lines 0 to 7 and of 8 to 15, and the others.
    bool use_left[2] = {}, use_top = false, use_top_left = false, use_top_right = false;
    // Lines from the current macroblock's first one up to the samples above it, in its own
    // lines: 1, but half of one where a field macroblock has a frame pair above.
    Decoder::Fetched fetched;  // for this macroblock
    int qp = 0;
    bool qp_changed = false;  // the last macroblock had a mb_qp_delta other than 0

    // The current macroblock. A field macroblock's planes are its field's, and mby counts in
    // them.
    unsigned mbx = 0, mby = 0;
    unsigned index = 0;   // of mbs: the frame's grid, a pair's macroblocks above one another
    unsigned bottom = 0;  // MBAFF: the second of its pair
    bool field_mb = false;
    unsigned parity = 0;                                                   // of a field macroblock
    bool pair_field = false, inferred_field = false, top_skipped = false;  // MBAFF
    Pair a, b, c, d;                                                       // left, above, above right, above left
    MbInfo* mb_info = nullptr;
    const MbInfo *left = nullptr, *top = nullptr;  // mbAddrA and mbAddrB
    Macroblock mb{};
    Cache cache{};
    Plane y, cb, cr;  // of the current picture or field
    // Plane 0 (luma), 1 (Cb) or 2 (Cr) of them.
    const Plane& plane(int i) const {
        if (i == 0)
            return y;
        return i == 1 ? cb : cr;
    }

    Scales scales{};
    Ref refs[2][32];
    // Of the list as given (0) and of each parity's field macroblocks in MBAFF (1, 2).
    std::int16_t implicit[3][32][32]{};  // w1 of each pair
    int direct_scale[3][32]{};           // DistScaleFactor of list 0's entries

    unsigned table() const { return set.mbaff && field_mb ? 1 + parity : 0; }
    // An entry of the current macroblock's list: in a field macroblock of an MBAFF picture
    // each frame's two fields, its own parity first.
    Ref ref(int list, int i) const {
        return set.mbaff && field_mb ? field_of(refs[list][i >> 1], parity ^ (i & 1)) : refs[list][i];
    }
    unsigned ref_count(int list) const { return set.references[list] * (set.mbaff && field_mb ? 2 : 1); }

    // Table 6-4: what is left of line `at_line` of the current macroblock, of `lines` lines (16 of
    // luma, 8 of chroma).
    Near left_of(int at_line, int lines) const {
        if (!set.mbaff || !a.mb[0])
            return {a.mb[0], at_line};
        if (a.field() == field_mb)
            return {a.mb[bottom], at_line};
        if (!field_mb)  // every line of the pair is the field of its parity's
            return {a.mb[at_line & 1], (at_line + lines * static_cast<int>(bottom)) >> 1};
        const int line = at_line * 2 + static_cast<int>(bottom);
        return {a.mb[line >= lines], line % lines};
    }
    // ... and of the sample above that column.
    Near corner(int lines) const {
        if (!set.mbaff)
            return {d.mb[0], lines - 1};
        if (!field_mb && bottom) {
            if (a.field())
                return {a.mb[1], (lines - 1) / 2};
            return {a.mb[0], lines - 1};
        }
        return {d.mb[field_mb && !bottom && d.field() ? 0 : 1], lines - 1};
    }
    // The macroblock above the current one in `pair` (b or c), by its last line.
    const MbInfo* above(const Pair& pair) const {
        if (!set.mbaff)
            return pair.mb[0];
        if (!field_mb && bottom)
            return &pair == &b ? &mbs[index - width] : nullptr;
        return pair.mb[field_mb && !bottom && pair.field() ? 0 : 1];
    }
};

// parse.cpp: the macroblock layer of one coded, not skipped, macroblock. Both throw
// BrokenStream.
void parse_cavlc(State& s);
void parse_cabac(State& s);
bool cabac_skip_flag(State& s);
bool cabac_field_flag(State& s);  // mb_field_decoding_flag
// What an intra NxN block's mode is predicted as.
inline int predicted_mode(const Cache& c, int i) {
    const std::int8_t a = c.modes[i - 1];
    const std::int8_t b = c.modes[i - 8];
    return a < 0 || b < 0 ? 2 : std::min(a, b);
}
// Whether the sample above and to the left of the block at (x, y) of the macroblock is there.
inline bool has_corner(const State& s, int x, int y) {
    if (x && y)
        return true;
    if (x)
        return s.use_top;
    return y ? s.use_left[(y - 1) / 2] : s.use_top_left;
}

// motion.cpp: fills the cache's motion and gives the macroblock's, to mb_info.
void predict_motion(State& s);
void prepare_direct(State& s);

// inter.cpp
void predict_inter(State& s);
void prepare_weights(State& s);

// intra.cpp: the intra prediction and residual of the whole macroblock.
void reconstruct_intra(State& s);

// transform.cpp
void prepare_scales(State& s);
void add_residual4(std::uint8_t* dst, int stride, const std::int16_t* levels, const std::int32_t* scale, int qp,
                   const int* dc);
void add_residual8(std::uint8_t* dst, int stride, const std::int16_t* levels, const std::int32_t* scale, int qp);
void luma_dc(int out[16], const std::int16_t* levels, const std::int32_t* scale, int qp);
void chroma_dc(int out[4], const std::int16_t* levels, const std::int32_t* scale, int qp);
void add_inter_residual(State& s);
void add_chroma_residual(State& s);  // both planes, over the prediction

// deblock.cpp
// planes: the Y, Cb and Cr to filter.
void deblock_macroblock(State& s, const std::array<Plane, 3>& planes, unsigned x, unsigned y, const SliceInfo& slice);

}  // namespace vitaemu::h264
