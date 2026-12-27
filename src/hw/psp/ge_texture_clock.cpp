#include "hw/psp/ge_texture_clock.h"

#include <algorithm>

namespace vitaemu {
namespace {

// Eighths of a clock of the bus for 16 bytes from the video RAM and from main memory; a line is eight of those, one for
// each row. From two sprites that were timed on a PSP (a texture of 256 by 256 over the whole screen: 6 ms and 41 ms)
// and the 20,548 lines that this cache brings for them.
constexpr unsigned kVideo = 29, kMain = 218, kReads = 8;

// Bits of the set that the column gives, by the bits of a texel.
constexpr unsigned column_bits(unsigned texel_bits) {
    switch (texel_bits) {
    case 32: return 3;
    case 4: return 1;
    default: return 2;
    }
}

}  // namespace

// Swizzled, a line is one piece of memory: only its first read waits for main memory. Nobody has published times of
// that. A block of a compressed texture is half a line's texels, which are kept as the colours they stand for.
GeTextureClock::Level GeTextureClock::level(unsigned format, bool swizzled, bool video) {
    static constexpr unsigned kBits[] = {16, 16, 16, 32, 4, 8, 16, 32, 32, 32, 32};
    const unsigned reads = format >= 8 ? 2 : kReads;
    const unsigned one = video ? kVideo : kMain;
    return {kBits[format], ((swizzled ? one + (reads - 1) * kVideo : reads * one) + 4) / 8};
}

void GeTextureClock::read(const Level& level, unsigned number, unsigned x, unsigned y) {
    const unsigned column = x * level.bits / 128;
    const unsigned band = y / 8;
    const unsigned across = column_bits(level.bits);
    auto& set = sets_[(column & ((1u << across) - 1)) | (band << across & (kSets - 1))];
    const std::uint32_t line = 1u << 31 | number << 24 | band << 12 | column;
    if (set[0] == line)
        return;
    const auto at = std::find(set.begin() + 1, set.end(), line);
    if (at == set.end()) {
        std::ranges::rotate(set, set.end() - 1);
        set[0] = line;
        clocks_ += level.line;
        lines_++;
    } else {
        std::rotate(set.begin(), at, at + 1);
    }
}

}  // namespace vitaemu
