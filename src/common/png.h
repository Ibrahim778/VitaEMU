// A picture as a PNG file, not compressed.
#pragma once

#include <cstdint>
#include <span>

#include "common/bytes.h"

namespace vitaemu {

// Red in the low byte of a pixel, then green and blue; the top byte is left out.
Bytes png_file(unsigned width, unsigned height, std::span<const std::uint32_t> pixels);

}  // namespace vitaemu
