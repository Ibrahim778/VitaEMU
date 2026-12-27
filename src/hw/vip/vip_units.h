// The picture units of the VIP's second core, PU1 (docs/hardware/vip.md): what its firmware sets
// for a picture and a slice, the reference lists, the channels that name where each macroblock
// goes, and one H.264 decoder behind all of them. The firmware moves the finished macroblocks to
// memory itself, out of the units' RAM.
#pragma once

#include <array>
#include <bitset>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <vector>

#include "core/bus.h"
#include "core/diagnostics.h"
#include "hw/vip/vip_control.h"
#include "video/h264/h264.h"

namespace vitaemu {

class VipUnits : public VipControl::Units {
public:
    static constexpr std::uint32_t kFirst = 0x5000, kEnd = 0x7800;

    // `ram`: the units' RAM, bank 1 of the core. `work`: the two spaces of the work memory.
    // `raise` raises an interrupt of the core.
    VipUnits(Bus& bus, Ram& ram, std::array<Addr, 2> work, Diagnostics& diag, std::function<void(unsigned)> raise);
    ~VipUnits() override;

    bool read(std::uint32_t reg, std::uint32_t& value) override;
    bool write(std::uint32_t reg, std::uint32_t value) override;
    void before_sending(std::uint32_t external, std::uint32_t local) override;

    // With one, the motion unit is busy for as long as it reads the reference pictures; without, it is done at once.
    std::function<std::uint64_t()> clock;

private:
    struct Entry {  // of a reference list
        std::uint32_t picture = 0, order = 0, number = 0, second_order = 0;
    };
    struct Frame;

    std::uint32_t& reg(std::uint32_t n) { return regs_[n - kFirst]; }
    std::uint32_t reg(std::uint32_t n) const { return regs_[n - kFirst]; }
    std::uint32_t word(std::uint32_t at) const;
    void set_word(std::uint32_t at, std::uint32_t value);
    std::uint8_t byte(std::uint32_t at) const { return ram_[at ^ 7]; }

    void start_channel(std::uint32_t channel);
    void divide();
    void take_weights();
    void make_lists();
    void start_picture();
    void take_data();
    void macroblock();
    bool begin_slice();
    void fill_slot();

    struct Place {  // in the picture, as pack() counts
        unsigned column, row;
    };
    Place place(unsigned x, unsigned y, bool pair_of_fields, unsigned block) const;
    unsigned channel_rows() const;  // of macroblocks or pairs
    bool decoded(unsigned number) const;

    bool field() const { return reg(0x7415) != 0; }
    bool mbaff() const { return reg(0x7410) != 0 && !field(); }
    std::uint32_t picture_address() const;  // of the picture being decoded
    Frame& frame(std::uint32_t address);
    Frame& reference(const Entry& entry);  // with its samples as memory has them now
    // 8 bytes of a picture as memory has them: column `c` of 4 a macroblock, row `r` of 12.
    static std::uint64_t pack(const h264::Picture& p, unsigned c, unsigned r);
    static void unpack(h264::Picture& p, unsigned c, unsigned r, std::uint64_t bytes);
    unsigned width() const { return (reg(0x7010) >> 23 & 0x7F) + 1; }
    unsigned height() const { return ((reg(0x7010) >> 16 & 0x7F) + 1) * (reg(0x7010) >> 15 & 1 ? 1 : 2); }

    Bus& bus_;
    std::span<std::uint8_t> ram_;
    std::array<Addr, 2> work_;
    Diagnostics& diag_;
    std::function<void(unsigned)> raise_;
    std::array<std::uint32_t, kEnd - kFirst> regs_ = {};

    std::array<std::uint32_t, 128> weights_ = {};
    std::array<std::array<Entry, 32>, 2> lists_ = {};

    std::map<std::uint32_t, std::unique_ptr<Frame>> frames_;
    Frame* current_ = nullptr;
    std::unique_ptr<Frame> unfiltered_;
    std::vector<bool> decoded_;  // which macroblocks of the picture came from the decoder
    h264::Decoder decoder_;
    std::uint64_t motion_ready_ = 0;  // on `clock`

    // The slice.
    std::vector<std::uint8_t> data_;
    unsigned half_ = 0;           // of the read stream's buffer, to be taken next
    std::uint32_t entropy_ = 0;   // the macroblock command that waits for data
    bool fresh_ = false;          // no macroblock of the slice was asked for yet
    std::uint32_t filled_ = ~0u;  // what the decoder put in which slot: slot << 16 | macroblock
};

}  // namespace vitaemu
