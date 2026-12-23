// H.264's arithmetic decoding engine (ITU-T H.264, 9.3).
#pragma once

#include <bit>
#include <cstddef>
#include <cstdint>

namespace vitaemu::h264 {

extern const std::int8_t kCabacStart[4][460][2];
extern const std::uint8_t kRangeLps[64][4];
extern const std::uint8_t kNextLps[64];

class Cabac {
public:
    // The contexts for a slice: `model` 0 for I, else cabac_init_idc + 1.
    void contexts(unsigned model, int qp);
    // Begins (again, after I_PCM samples) at a byte of the data, which the caller keeps.
    void start(const std::uint8_t* data, std::size_t size, std::size_t at);
    void move(const std::uint8_t* data, std::size_t size);  // the same data, elsewhere or longer

    void rebase(const std::uint8_t* data) { data_ = data; }  // the same bytes, copied

    unsigned decision(unsigned context) {
        std::uint8_t& s = state_[context];  // pStateIdx * 2 + valMPS
        const unsigned index = s >> 1;
        unsigned bin = s & 1;
        const std::uint32_t lps = kRangeLps[index][range_ >> 6 & 3];
        range_ -= lps;
        const std::uint64_t scaled = static_cast<std::uint64_t>(range_) << bits_;
        if (value_ >= scaled) {
            value_ -= scaled;
            range_ = lps;
            s = static_cast<std::uint8_t>(kNextLps[index] << 1 | (index ? bin : bin ^ 1));
            bin ^= 1;
        } else {
            s = static_cast<std::uint8_t>((index < 62 ? index + 1 : index) << 1 | bin);
        }
        const int shift = std::countl_zero(range_) - 23;
        range_ <<= shift;
        bits_ -= shift;
        refill();
        return bin;
    }
    unsigned bypass() {
        bits_--;
        const std::uint64_t scaled = static_cast<std::uint64_t>(range_) << bits_;
        const unsigned bin = value_ >= scaled;
        if (bin)
            value_ -= scaled;
        refill();
        return bin;
    }
    unsigned terminate() {
        range_ -= 2;
        if (value_ >= static_cast<std::uint64_t>(range_) << bits_)
            return 1;
        const int shift = std::countl_zero(range_) - 23;
        range_ <<= shift;
        bits_ -= shift;
        refill();
        return 0;
    }
    std::size_t position() const { return at_ * 8 - bits_; }  // bits of the data read

private:
    void refill() {
        if (bits_ >= 8)
            return;
        for (int i = 0; i < 4; i++, at_++)
            value_ = value_ << 8 | (at_ < size_ ? data_[at_] : 0);
        bits_ += 32;
    }

    const std::uint8_t* data_ = nullptr;
    std::size_t size_ = 0, at_ = 0;
    std::uint64_t value_ = 0;  // codIOffset above `bits_` bits read ahead
    int bits_ = 0;
    std::uint32_t range_ = 510;
    std::uint8_t state_[460] = {};
};

}  // namespace vitaemu::h264
