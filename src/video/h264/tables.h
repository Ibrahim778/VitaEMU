// Scans, scales and thresholds of ITU-T H.264.
#pragma once

#include <algorithm>
#include <cstdint>

namespace vitaemu::h264 {

extern const std::uint8_t kZigzag4[16], kField4[16];  // scan position to raster position
extern const std::uint8_t kZigzag8[64], kField8[64];
extern const std::uint8_t kNormAdjust4[6][3], kNormAdjust8[6][6];
extern const std::uint8_t kChromaQp[52];
extern const std::uint8_t kAlpha[52], kBeta[52], kTc0[52][3];
// Table 9-43: ctxIdxInc of the flags of an 8x8 block, by scan position: of frame and of
// field coding, then of the last flag.
extern const std::uint8_t kSig8[2][63], kLast8[63];

// luma4x4BlkIdx to raster position and back.
constexpr std::uint8_t kBlockAt[16] = {0, 1, 4, 5, 2, 3, 6, 7, 8, 9, 12, 13, 10, 11, 14, 15};

inline int clip3(int low, int high, int value) { return std::clamp(value, low, high); }
inline std::uint8_t clip1(int value) { return static_cast<std::uint8_t>(clip3(0, 255, value)); }

}  // namespace vitaemu::h264
