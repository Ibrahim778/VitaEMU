// The VIP's bitstream unit, registers 7001-7021 of its first core (PU0).
//
// It reads a NAL unit from the read stream buffer (bank 1, 0x000: two halves of 512 bytes),
// hands bits and exp-Golomb codes to the core, parses SPS, PPS and slice headers into words at
// bank 1 + 0x800, and writes slice data to the write stream buffer (bank 1, 0x400).
#pragma once

#include <cstddef>
#include <cstdint>
#include <functional>
#include <span>
#include <vector>

namespace vitaemu {

class VipBits {
public:
    // `bank1`: PU0's local RAM bank 1, stored so that a core's access of size bytes at a is a
    // little-endian access at a ^ (8 - size). `finished` raises interrupt 5; `half_done` raises
    // 6 or 7 (read half 0 or 1 wanted) and 9 or 10 (write half 0 or 1 filled).
    VipBits(std::span<std::uint8_t> bank1, std::function<void()> finished,
            std::function<void(bool write_stream, unsigned half)> half_done);

    std::uint32_t read(unsigned reg);
    void write(unsigned reg, std::uint32_t value);
    void reset();

private:
    struct NeedData {};  // the next byte is in a half that is not there yet

    // The NAL unit's bytes without emulation prevention, taken as they are asked for.
    bool pull();                         // false at the unit's end (register 7017)
    bool have(std::size_t byte);         // pulled up to there
    std::uint32_t bits(unsigned count);  // zeros past the end, and overrun_
    bool flag() { return bits(1) != 0; }
    std::uint32_t golomb(unsigned& length);
    std::uint32_t ue(std::uint32_t most);
    std::int32_t se(std::int32_t least, std::int32_t most);
    bool more_data();

    void load();
    void command(std::uint32_t code);
    void advance();  // go on with a command that finishes by interrupt
    void done();
    std::vector<std::uint32_t> parse_sps();
    std::vector<std::uint32_t> parse_pps();
    std::vector<std::uint32_t> parse_slice_header();
    void scaling_list(std::vector<std::uint32_t>& words, unsigned size);
    void list_changes();
    void weights(std::vector<std::uint32_t>& words, std::size_t at, unsigned type, unsigned count0, unsigned count1);
    void marking(std::vector<std::uint32_t>& words, std::size_t at);

    void start_data(bool cabac);
    void take_data();  // one more byte of slice data
    void put(std::uint32_t value, unsigned count);
    bool place();  // the output so far into the write stream; false while a half is full
    std::uint8_t& byte_at(std::size_t offset) { return bank1_[offset ^ 7]; }

    std::span<std::uint8_t> bank1_;
    std::function<void()> finished_;
    std::function<void(bool, unsigned)> half_done_;

    std::uint32_t enable_ = 0, mode_ = 0, pending_ = 0, status_ = 0;
    std::uint32_t nal_header_ = 0, slice_setup_ = 0, cabac_setup_ = 0, picture_setup_ = 0;
    std::uint32_t small_ = 0, width_ = 0, start_ = 0, nal_bits_ = 0;
    std::uint32_t length_ = 0, value_ = 0, golomb_bits_ = 0, write_words_ = 0;
    bool read_ready_[2] = {}, write_ready_[2] = {};

    // the read stream
    std::vector<std::uint8_t> bytes_;
    std::vector<std::uint32_t> raw_;          // each byte's place in the unit, from the load
    std::uint32_t next_raw_ = 0, shift_ = 0;  // a byte's place in the buffer is (place + shift) % 1024
    unsigned zeros_ = 0, read_half_ = 0;
    std::size_t at_ = 0;      // bit
    bool streaming_ = false;  // the command asks for halves and waits for them; reads do not
    bool overrun_ = false;

    // slice data
    bool header_ok_ = false, cabac_ = false, source_done_ = false, data_error_ = false;
    std::uint32_t held_ = 0, total_bits_ = 0;
    std::size_t data_from_ = 0;  // of them, those in front of slice_data()
    unsigned held_count_ = 0, accumulator_count_ = 0;
    std::uint64_t held_zeros_ = 0;
    std::uint32_t accumulator_ = 0;
    std::vector<std::uint8_t> out_;
    std::size_t out_head_ = 0, placed_ = 0;
    unsigned write_half_ = 0;
};

}  // namespace vitaemu
