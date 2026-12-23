// The numbers of H.264's arithmetic coder (ITU-T H.264, tables 9-12 to 9-23, 9-44, 9-45).
#pragma once

#include <cstdint>

namespace vitaemu::cabac {

struct Start {
    std::int8_t m, n;
};
// ctxIdx 0 to 275 of frame coding without the 8x8 transform: of an I slice, then of a P
// slice with cabac_init_idc 0. Those a slice type does not use are left 0.
extern const Start kStartI[276];
extern const Start kStartP[276];
extern const std::uint8_t kRangeLps[64][4];
extern const std::uint8_t kNextLps[64];

}  // namespace vitaemu::cabac
