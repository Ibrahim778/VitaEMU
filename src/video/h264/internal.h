// What the parts of the decoder share.
#pragma once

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
    kNxN = 128,      // I_NxN
};

// What later macroblocks and the deblocking filter read of one that was decoded.
struct MbInfo {
    std::uint32_t slice = 0;  // the number of the slice that decoded it; 0: none
    std::uint16_t flags = 0;
    std::uint8_t qp = 0;      // QPy, 0 for I_PCM
    std::uint8_t cbp = 0;     // luma bits 0-3, chroma 4-5
    std::uint8_t chroma_mode = 0;
    std::uint8_t direct = 0;  // 8x8 blocks predicted direct
    std::uint32_t coded = 0;  // bits 24-26: the DC blocks of Y, Cb, Cr had coefficients
    std::uint8_t nz[24] = {};     // coefficients of each 4x4 block: Y in raster order, Cb, Cr
    std::int8_t modes[16] = {};   // intra NxN, raster order
    std::int16_t mv[2][16][2] = {};
    std::int8_t ref[2][4] = {};   // index in the list; -1: not used
    std::uint32_t refid[2][4] = {};  // what it points at; 0: not used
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
    std::uint8_t type;       // mb_type within its kind of slice; intra: within the I table
    std::uint8_t pred16;     // Intra16x16PredMode
    std::uint8_t chroma_mode;
    std::uint8_t cbp;
    std::uint8_t sub[4];     // sub_mb_type
    std::int8_t modes[16];   // of each 4x4 (8x8: of each quarter): rem_intra_mode, -1: as predicted
    std::int8_t ref[2][4];   // by partition
    std::int16_t mvd[2][16][2];  // by partition * 4 + sub-partition
    std::uint32_t dc_coded;  // as MbInfo::coded
    std::int16_t luma[256];  // 16 blocks of 16 by luma4x4BlkIdx, or 4 blocks of 64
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

struct RefPlanes {
    const Picture* picture = nullptr;
    Plane y, cb, cr;
    std::uint32_t id = 0;
    std::int32_t order = 0;
};

struct State {
    SliceSetup set;
    std::vector<std::uint8_t> rbsp;
    StreamBits bits;
    Cabac cabac;
    std::size_t stop = 0;  // where the last one bit is: no more CAVLC data there

    std::vector<MbInfo> mbs;
    std::uint32_t number = 0, first_number = 1;  // of this slice, of this picture's first

    unsigned width = 0, rows = 0;  // of the picture, in macroblocks
    unsigned address = 0, good = 0, first_address = 0;
    unsigned copied = 0;      // macroblocks of this slice that deblock_into has had
    bool done = true, broken = false;
    int skips = -1;           // CAVLC: left to skip before a coded one; -1: to be read
    bool use_left = false, use_top = false, use_top_left = false, use_top_right = false;  // for intra samples
    int qp = 0;
    bool qp_changed = false;  // the last macroblock had a mb_qp_delta other than 0

    // The current macroblock.
    unsigned mbx = 0, mby = 0;
    MbInfo* mb_info = nullptr;
    const MbInfo *left = nullptr, *top = nullptr, *top_right = nullptr, *top_left = nullptr;
    Macroblock mb;
    Cache cache;
    Plane y, cb, cr;  // of the current picture or field

    Scales scales;
    RefPlanes refs[2][32];
    std::int16_t implicit[32][32];  // w1 of each pair
    int direct_scale[32];           // DistScaleFactor of list 0's entries

    unsigned mb_index() const { return mby * width + mbx; }
    // A neighbour that was decoded in this slice.
    const MbInfo* available(int column, int row) const {
        if (column < 0 || row < 0 || column >= static_cast<int>(width) || row >= static_cast<int>(rows))
            return nullptr;
        const MbInfo& m = mbs[row * width + column];
        return m.slice == number ? &m : nullptr;
    }
};

// parse.cpp: the macroblock layer of one coded, not skipped, macroblock. Both throw
// BrokenStream.
void parse_cavlc(State& s);
void parse_cabac(State& s);
bool cabac_skip_flag(State& s);
// What an intra NxN block's mode is predicted as.
inline int predicted_mode(const Cache& c, int i) {
    const int a = c.modes[i - 1], b = c.modes[i - 8];
    return a < 0 || b < 0 ? 2 : a < b ? a : b;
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
void deblock_macroblock(State& s, const Plane (&planes)[3], unsigned x, unsigned y, const SliceInfo& slice);

}  // namespace vitaemu::h264
