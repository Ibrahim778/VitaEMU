// Venezia's macroblock unit writing: it codes the macroblocks the firmware's encoder decided
// on as the data of an H.264 slice with variable length codes.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

#include "hw/venezia/avc_slice.h"

namespace vitaemu {

class AvcWriter {
public:
    void begin(bool predicted, unsigned width);  // a slice
    // Where the stream goes on. The two bytes before say what may not follow them.
    void load(std::span<std::uint8_t> room, std::uint8_t two_back, std::uint8_t one_back);
    void put(std::uint32_t value, unsigned count);
    // The next macroblock of a row, from the row's tables, which move on. False: not one
    // this is known to code.
    bool macroblock(AvcSlice::Tables& tables);
    void end();  // the run of skipped ones, and rbsp_trailing_bits
    bool overflowed() const { return overflow_; }
    std::size_t bytes() const { return at_; }

private:
    void ue(std::uint32_t value);
    void se(std::int32_t value) { ue(value > 0 ? 2 * value - 1 : -2 * value); }
    void byte(std::uint8_t value);
    bool block(const std::int16_t* from, int context, unsigned count);
    bool luma(AvcSlice::Tables& tables, bool intra16, unsigned pattern, std::uint32_t coded);
    bool chroma(AvcSlice::Tables& tables, unsigned pattern, std::uint32_t coded);
    int context(unsigned plane, unsigned x, unsigned y) const;
    void counted(unsigned plane, unsigned x, unsigned y, unsigned count);

    std::span<std::uint8_t> room_;
    std::size_t at_ = 0;
    std::uint32_t held_ = 0;
    unsigned held_bits_ = 0, zeros_ = 0;
    bool overflow_ = false, predicted_ = false;
    unsigned width_ = 0, column_ = 0, done_ = 0, skipped_ = 0;
    std::array<std::uint8_t, 8> left_ = {};  // as AvcSlice has them
    std::vector<std::array<std::uint8_t, 8>> above_;
};

}  // namespace vitaemu
