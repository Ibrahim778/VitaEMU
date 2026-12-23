// The variable length codes of an H.264 slice for writing one, from the tables it is read by
// (avc_slice.cpp). A code of no length: there is none.
#pragma once

#include <cstdint>

namespace vitaemu::avc {

struct Bits {
    std::uint32_t value = 0;
    unsigned length = 0;
};
// coeff_token by nC (-1: chroma DC, to 7: variable lengths), total_zeros, run_before.
Bits coefficient_code(int context, unsigned total, unsigned ones);
Bits zeros_code(bool chroma_dc, unsigned total, unsigned zeros);
Bits run_code(unsigned left, unsigned run);
std::uint32_t pattern_code(bool intra, unsigned pattern);  // of coded_block_pattern; 48: none

}  // namespace vitaemu::avc
