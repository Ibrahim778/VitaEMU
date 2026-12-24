// Pictures in memory as the IFTUs know them: 21 pixel formats, three planes, padding at the
// end of each row. Here a pixel is three 10-bit components and an alpha.
// docs/hardware/display.md.
#pragma once

#include <cstdint>
#include <vector>

#include "core/bus.h"

namespace vitaemu {

struct Pixel {
    std::uint16_t c[3];  // red, green, blue; or Y, Cb, Cr
    std::uint16_t alpha;  // 0-255
};

// The VIP's own layout. Its address has the line and the column of 8 bytes, and which of two
// memories; at[1] is where that memory begins.
inline constexpr std::uint32_t kVipPicture = 0x8014'0000;

// Of a picture of two fields: all lines, or those of the upper field (0, 2, ...) or the lower.
enum class Lines { All, Upper, Lower };

struct Surface {
    std::uint32_t format = 0;
    unsigned width = 0, height = 0;
    Addr at[3] = {};
    unsigned padding = 0, chroma_padding = 0;  // bytes at the end of a row: plane 0; 1 and 2
    Lines lines = Lines::All;  // which to load: a field comes out half as high (kVipPicture only)
};

// The matrix is not between formats of one kind, only from one to the other. 0x1000 to 0x8000
// are Converted too, though they are laid out as the packed Plain ones (Y, Cb and Cr for red, green and blue).
enum class PixelKind { Unknown, Plain, Converted };
PixelKind kind_of(std::uint32_t format);

// Whole surfaces. False: a format or a size that is not modelled, or not all of it is memory.
bool load_surface(Bus& bus, const Surface& from, std::vector<Pixel>& to);
bool store_surface(Bus& bus, const Surface& to, const std::vector<Pixel>& from);

struct Picture {  // what a panel shows: red in the low byte, 8 bits each
    unsigned width = 0, height = 0;
    std::vector<std::uint32_t> pixels;
};

}  // namespace vitaemu
