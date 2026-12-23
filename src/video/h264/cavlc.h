// The residual blocks of the variable length coding (ITU-T H.264, 9.2), from the codes in
// hw/venezia/avc_codes.h.
#pragma once

#include <cstdint>

#include "hw/venezia/stream_bits.h"

namespace vitaemu::h264 {

// One block of up to `count` coefficients (4: chroma DC): coefficient i of it goes to
// out[scan[first + i * step]] (no scan: out[i]). `context` is nC, -1 for chroma DC. Returns how
// many there were; throws BrokenStream. `out` is zeros before.
unsigned read_block(StreamBits& bits, std::int16_t* out, const std::uint8_t* scan, unsigned first, unsigned step,
                    int context, unsigned count);

}  // namespace vitaemu::h264
