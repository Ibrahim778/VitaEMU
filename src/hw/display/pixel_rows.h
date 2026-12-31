// What the IFTUs do with a row of pixels: eight at a time where the processor can, with the same
// outcome where it cannot (hw/gpu/lanes.h).
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace vitaemu {

// Pixels of four bytes to three colours of 10 bits, the top ones again below, and alpha as it is.
// `red` and `blue` are the bits those two begin at; green is at 8 and alpha at 24.
void split_row(const std::uint8_t* from, unsigned red, unsigned blue, std::uint16_t* const (&to)[4], std::size_t count);

// For each sample of a row that comes out: the two neighbours it is made of, as the place of the first,
// and how much there is of each, in 256ths: the first one's below, the second one's from bit 16 on.
struct Neighbours {
    std::vector<std::int32_t> first;
    std::vector<std::uint32_t> shares;
    bool apart = false;  // the second is the next one, always: otherwise use `second`
    std::vector<std::int32_t> second;
};
void mix_across(const std::uint16_t* from, const Neighbours& of, std::int32_t* to);
// Two such rows, with `share` 256ths of the lower one, back to 10 bits.
void mix_down(const std::int32_t* upper, const std::int32_t* lower, std::int32_t share, std::int32_t* to,
              std::size_t count);

// Three colours through a matrix, 512 is 1: what is taken off before (of the first, down to nothing),
// what is added after, and the limits.
struct ColourMatrix {
    std::int32_t less[3], m[9], add[3], high[3], low[3];
};
void through_matrix(const ColourMatrix& k, std::int32_t* const (&c)[3], std::size_t count);

void to_words(const std::int32_t* from, std::uint16_t* to, std::size_t count);  // of 16 bits at the most
// Three colours of 10 bits to a pixel of four bytes, red in the lowest and all of alpha.
void join_row(const std::uint16_t* red, const std::uint16_t* green, const std::uint16_t* blue, std::uint32_t* to,
              std::size_t count);

}  // namespace vitaemu
