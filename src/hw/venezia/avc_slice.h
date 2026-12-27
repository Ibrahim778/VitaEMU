// An H.264 slice coded with variable length codes, taken apart macroblock by macroblock into
// the tables Venezia's firmware decodes from (docs/hardware/venezia-video.md).
#pragma once

#include <array>
#include <cstdint>

#include <vector>

#include "hw/venezia/stream_bits.h"

namespace vitaemu {

class AvcSlice {
public:
    // The tables, each written from its start in every row of macroblocks.
    enum Table {
        kMacroblocks,
        kIntraModes,
        kChromaModes,
        kReferences,
        kVectors,
        kLuma,
        kCb,
        kCr,
        kPcmLuma,
        kPcmCb,
        kPcmCr,
        kTables
    };
    enum Type { kP, kB, kI };
    static constexpr std::uint8_t kSubVectors[4] = {1, 2, 2, 4};  // of each sub_mb_type of P
    struct Setup {
        Type type = kI;
        std::array<unsigned, 2> references = {};  // of each list, less one, and 2 for more
        unsigned width = 0;                       // of the picture, in macroblocks
        unsigned column = 0;                      // of the first
    };
    enum class State { GoesOn, Ended, Broken };

    void begin(const Setup& setup, StreamBits bits);
    StreamBits& bits() { return bits_; }
    unsigned column() const { return column_; }

    // The next macroblock, its parts to `tables`, which move on. They belong to a row: where
    // column() is 0 again, the next row's are to be given.
    struct Room {
        std::uint8_t *at = nullptr, *end = nullptr;
    };
    using Tables = std::array<Room, kTables>;
    State macroblock(Tables& tables);

private:
    void layer(Tables& tables);
    void intra_modes(Tables& tables, bool nxn);
    void motion(Tables& tables, unsigned type, const std::array<std::uint8_t, 4>& quarters);
    std::uint32_t luma(Tables& tables, bool intra16, unsigned pattern);
    std::uint32_t chroma(Tables& tables, unsigned pattern);
    unsigned block(std::int16_t* out, int context, unsigned count, bool scanned);
    int context(unsigned plane, unsigned x, unsigned y) const;
    void counted(unsigned plane, unsigned x, unsigned y, unsigned count);
    void counted_all(unsigned count);

    Setup setup_;
    StreamBits bits_;
    unsigned column_ = 0, done_ = 0;
    int skip_ = -1;  // left to skip before the next that is coded; -1: to be read
    // How many coefficients the blocks to the left and above had: 4 of luma, 2 of Cb and of
    // Cr, each with an edge of the macroblock.
    std::array<std::uint8_t, 8> left_ = {};
    std::vector<std::array<std::uint8_t, 8>> above_;
};

}  // namespace vitaemu
