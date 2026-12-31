// Our own formats for what the VIP's first core's bitstream unit hands to the second core's
// picture units and the firmware only carries. The chip's are not known.
//
// CAVLC slice data: one to eight bits of ours, zeros and then a one, up to where slice_data() began
// in its byte of the unit, since macroblocks of plain samples (I_PCM) start at a whole byte; then
// slice_data() itself without the trailing bits. The record and its padding record give the length
// of both in bits.
//
// CABAC slice data: four bytes of ours, then the slice's bytes from the first byte of the
// arithmetic code (after cabac_alignment_one_bit), emulation prevention removed, up to the
// NAL unit's last byte that is not zero. The record's size covers both.
#pragma once

#include <array>
#include <bit>
#include <cstddef>
#include <cstdint>
#include <span>
#include <stdexcept>

namespace vitaemu {

// The bits in front of slice_data(), from the first byte; 9 when it is not of the bitstream unit.
constexpr unsigned vip_cavlc_start(std::uint8_t first) { return static_cast<unsigned>(std::countl_zero(first)) + 1; }

struct VipCabacSlice {
    unsigned cabac_init_idc = 0;  // 0 for I slices
    unsigned qp = 0;              // register 7012: the slice QP mod 64 (over 51 only in a broken stream)
    unsigned slice_type = 0;      // 0 P, 1 B, 2 I
    std::span<const std::uint8_t> bytes;
};

constexpr std::size_t kVipCabacHeader = 4;
constexpr std::uint8_t kVipCabacTag = 0xcb;  // so that a slice of another make is not taken

inline std::array<std::uint8_t, kVipCabacHeader> vip_cabac_header(unsigned cabac_init_idc, unsigned qp,
                                                                  unsigned slice_type) {
    return {kVipCabacTag, static_cast<std::uint8_t>(cabac_init_idc), static_cast<std::uint8_t>(qp),
            static_cast<std::uint8_t>(slice_type)};
}

// `data` in stream order (a core's byte order).
inline VipCabacSlice vip_read_cabac_slice(std::span<const std::uint8_t> data) {
    if (data.size() < kVipCabacHeader || data[0] != kVipCabacTag || data[1] > 2 || data[2] > 63 || data[3] > 2)
        throw std::runtime_error("VIP: not CABAC slice data of the bitstream unit");
    return {data[1], data[2], data[3], data.subspan(kVipCabacHeader)};
}

// The 128 words of pred_weight_table() (unit RAM 0 of the second core): two words for each
// reference, list 0's 32 and then list 1's. The bitstream unit fills in the default weights
// where the stream has none, so a reader takes every entry as it stands.
struct VipWeights {
    std::array<int, 3> weight{};  // Y, Cb, Cr
    std::array<int, 3> offset{};
};

constexpr std::size_t kVipWeightWords = 128;

// The first of a reference's two words.
constexpr std::size_t vip_weight_index(unsigned list, unsigned reference) { return 2 * (32 * list + reference); }

// Offsets as bytes (Y in bits 16-23, Cb 8-15, Cr 0-7); weights in ten bits each (Y 20-29,
// Cb 10-19, Cr 0-9).
inline std::array<std::uint32_t, 2> vip_pack_weights(const VipWeights& w) {
    std::array<std::uint32_t, 2> words{};
    for (unsigned c = 0; c < 3; c++) {
        words[0] |= (static_cast<std::uint32_t>(w.offset[c]) & 0xff) << (16 - 8 * c);
        words[1] |= (static_cast<std::uint32_t>(w.weight[c]) & 0x3ff) << (20 - 10 * c);
    }
    return words;
}

inline VipWeights vip_unpack_weights(std::uint32_t first, std::uint32_t second) {
    VipWeights w;
    for (unsigned c = 0; c < 3; c++) {
        w.offset[c] = int{static_cast<std::int8_t>(first >> (16 - 8 * c))};
        const int bits = static_cast<int>(second >> (20 - 10 * c) & 0x3ff);
        w.weight[c] = bits < 0x200 ? bits : bits - 0x400;
    }
    return w;
}

}  // namespace vitaemu
