// A software H.264 decoder of slice data (ITU-T H.264): High profile, 4:2:0, 8 bit, frames and
// fields, macroblock pairs.
// Parameter sets, slice headers, the picture buffer, reference lists and output order are the
// caller's: it gives each slice what those said.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>

namespace vitaemu::h264 {

// What direct prediction of a later picture reads of one macroblock. They lie in the frame's
// grid; a field's macroblock at (x, y) is at (x, 2y) or (x, 2y + 1), as a field pair's two are.
struct MotionMb {
    std::int16_t mv[16][2];      // of each 4x4 block in raster order: list 0's, else list 1's
    std::uint32_t reference[4];  // of each 8x8 block: what that vector points at; 0: intra
    std::int8_t index[4];        // and its index in its list; -1: intra
    std::uint8_t field;          // 1: a field macroblock of a pair; 2: of a field picture
};

enum Structure : std::uint8_t { kTop = 1, kBottom = 2, kFrame = 3 };

// One frame buffer. The planes are the caller's memory and may be filled from outside.
struct Picture {
    std::uint8_t* luma = nullptr;  // the frame's top left sample
    std::uint8_t* cb = nullptr;
    std::uint8_t* cr = nullptr;
    int stride = 0, chroma_stride = 0;             // bytes from one row of the frame to the next
    std::int32_t top_order = 0, bottom_order = 0;  // picture order counts
    bool long_term = false;
    std::uint32_t id = 0;        // tells frames apart, from 1
    MotionMb* motion = nullptr;  // width x height of them; written while decoding
};

struct Reference {
    const Picture* picture = nullptr;
    std::uint8_t structure = kFrame;  // a field of it in a field picture's list
};

enum class SliceType : std::uint8_t { P, B, I };
enum class Weighting : std::uint8_t { Default, Explicit, Implicit };

// How many reference lists a slice of this type uses.
constexpr int list_count(SliceType type) {
    if (type == SliceType::B)
        return 2;
    return type == SliceType::P ? 1 : 0;
}

struct Weight {
    std::int16_t weight = 1, offset = 0;
};

// Everything a slice needs, already read from the parameter sets and its header.
struct SliceSetup {
    unsigned width = 0, height = 0;  // of the frame, in macroblocks
    SliceType type = SliceType::I;
    unsigned first_macroblock = 0;  // first_mb_in_slice
    bool cabac = false;
    bool transform_8x8 = false;  // transform_8x8_mode_flag
    bool constrained_intra = false;
    bool direct_8x8_inference = true;
    bool field = false, bottom = false, mbaff = false;
    int qp = 26;  // SliceQPy
    unsigned cabac_init_idc = 0;
    int cb_qp_offset = 0, cr_qp_offset = 0;
    // The scaling matrices in raster order (flat: 16): intra Y, Cb, Cr, inter Y, Cb, Cr; and
    // for 8x8 intra Y, inter Y.
    std::array<std::array<std::uint8_t, 16>, 6> scaling4{};
    std::array<std::array<std::uint8_t, 64>, 2> scaling8{};
    bool direct_spatial = true;
    std::array<unsigned, 2> references = {0, 0};  // num_ref_idx_active of each list
    Weighting weighting = Weighting::Default;
    unsigned luma_denom = 0, chroma_denom = 0;  // log2
    // Explicit weights: list, index, then Y, Cb, Cr.
    std::array<std::array<std::array<Weight, 3>, 32>, 2> weights;
    unsigned disable_deblocking = 0;                // disable_deblocking_filter_idc
    int alpha_offset = 0, beta_offset = 0;          // twice the header's div2 values
    std::array<std::array<Reference, 32>, 2> list;  // final, after modification
    Picture* current = nullptr;                     // its order counts set

    SliceSetup() {
        for (auto& m : scaling4)
            m.fill(16);
        for (auto& m : scaling8)
            m.fill(16);
    }
};

// The slice's data: a NAL unit's payload or a part of it.
struct SliceData {
    std::span<const std::uint8_t> bytes;
    std::size_t first_bit = 0;  // where the slice data begins, counted without the escapes
    bool escaped = false;       // 00 00 03 still stands for 00 00
};

struct SliceResult {
    unsigned macroblocks = 0;  // good ones
    bool fault = false;
};

struct State;

class Decoder {
public:
    Decoder();
    ~Decoder();
    Decoder(const Decoder& /*other*/);
    Decoder& operator=(const Decoder& /*other*/);
    Decoder(Decoder&& /*other*/) noexcept;
    Decoder& operator=(Decoder&& /*other*/) noexcept;

    // Before the first slice of a picture (of each field): forgets what was decoded.
    void begin_picture();
    // Takes the setup and a copy of the data. Throws std::invalid_argument for what this
    // decoder cannot do.
    void begin_slice(const SliceSetup& setup, const SliceData& data);
    // The next macroblock into the current picture; false: the slice has ended, or the stream is
    // broken (fault()) and nothing of this macroblock was written.
    bool macroblock();
    SliceResult decode_slice();  // every macroblock left
    // Filters the edges of the macroblocks this slice decoded, after all of them.
    void deblock();
    // For each macroblock decoded since the last call: copies its samples from the current picture
    // into `out`, then filters its edges there (disable_deblocking_filter_idc 1: only copies).
    // `out` has the current picture's size and is other memory; what earlier slices left in it
    // stays, and the filter changes it over slice edges as idc 0 says. The current picture stays
    // unfiltered, for intra prediction. The same planes as deblock(), without waiting.
    void deblock_into(Picture& out);

    unsigned decoded() const;  // good macroblocks of this slice
    bool ended() const;        // the data said that the slice is over
    bool fault() const;
    unsigned next_address() const;     // CurrMbAddr of the next macroblock
    int qp() const;                    // QPy as it stands
    std::size_t bit_position() const;  // read so far, without the escapes
    // What inter prediction read for the last good macroblock: the areas of reference pictures, one for each
    // block and list, and their samples, with the margins that fractions of a sample need.
    struct Fetched {
        unsigned areas = 0, samples = 0;
    };
    Fetched fetched() const;
    // New bytes (without escapes) behind the same position: the data came in parts.
    void set_data(std::span<const std::uint8_t> bytes);

private:
    std::unique_ptr<State> s_;
};

}  // namespace vitaemu::h264
