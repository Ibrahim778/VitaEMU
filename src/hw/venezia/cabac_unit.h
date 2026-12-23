// Venezia's CABAC engine: it writes an H.264 slice for the encoder, the header from
// registers and the macroblocks from the bins the cores pack (docs/hardware/venezia-video.md).
#pragma once

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "core/bus.h"
#include "core/device.h"

namespace vitaemu {

class CabacUnit : public Device {
public:
    static constexpr Addr kSize = 0x1020;  // the registers, and the slice header's at 0x1000
    static constexpr unsigned kBuffer = 512;
    // Its buffers: two of bins, then two of output.
    static constexpr Addr kBuffersSize = 4 * kBuffer;

    explicit CabacUnit(std::shared_ptr<Ram> buffers) : buffers_(std::move(buffers)) {}
    const char* name() const override { return "venezia's CABAC engine"; }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

private:
    // Of a macroblock already coded, what a neighbour's contexts depend on.
    struct Seen {
        bool there = false, skip = false, intra = false, nxn = false, chroma_mode = false;
        std::uint8_t cbp = 0;
        std::uint32_t coded = 0;  // bits 0-15 luma, 16-23 chroma AC, 24 luma DC, 25, 26 chroma DC
        std::array<std::array<std::uint16_t, 2>, 16> mvd = {};  // magnitudes, by x + 4 * y
    };
    // All that a macroblock changes: kept to go back to where the bins end within one.
    struct State {
        std::array<std::uint8_t, 276> context = {};  // state << 1 | the more probable symbol
        std::uint32_t low = 0, range = 510, outstanding = 0, held = 0;
        unsigned held_bits = 0, zeros = 0, count = 0;  // macroblocks
        bool first_bit = true, qp_changed = false, ended = false;
        std::size_t at = 0;  // the next bin
        Seen left;
        std::vector<Seen> above;
    };

    void command(std::uint32_t word);
    void slice_header();
    void slice_init();
    void code();
    void macroblock();
    void residual(unsigned category, unsigned count);
    unsigned bin();
    unsigned decision(unsigned context);
    unsigned bypass();
    unsigned terminate();
    std::uint32_t exp_golomb(unsigned order);
    void put_bit(unsigned bit);
    void renormalize();
    void write_bit(unsigned bit);
    void write_bits(std::uint32_t value, unsigned count);
    void ue(std::uint32_t value);
    void emit(std::uint8_t byte);
    [[noreturn]] void refuse(Addr offset) const { throw UnmappedOffset(name(), offset); }

    std::shared_ptr<Ram> buffers_;
    std::array<std::uint32_t, 8> header_ = {};
    std::uint32_t picture_ = 0, slice_ = 0, header_word_ = 0, width_ = 0, bits_ = 0, value_ = 0;
    std::uint32_t pending_ = 0, work_ = 0, nal_ = 0;
    bool write_ = false, coding_ = false, took_ = false;
    unsigned buffer_ = 0, position_ = 0, bins_buffer_ = 0;
    std::vector<std::uint32_t> bins_;
    std::vector<std::uint8_t> output_;  // made, not yet in a buffer
    State state_;
    Seen now_;
};

}  // namespace vitaemu
