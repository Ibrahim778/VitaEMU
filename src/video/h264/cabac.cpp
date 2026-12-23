#include "video/h264/cabac.h"

#include "video/h264/tables.h"

namespace vitaemu::h264 {

void Cabac::contexts(unsigned model, int qp) {
    for (unsigned i = 0; i < 460; i++) {
        const int pre = clip3(1, 126, ((kCabacStart[model][i][0] * clip3(0, 51, qp)) >> 4) + kCabacStart[model][i][1]);
        state_[i] = static_cast<std::uint8_t>(pre <= 63 ? (63 - pre) << 1 : (pre - 64) << 1 | 1);
    }
}

void Cabac::start(const std::uint8_t* data, std::size_t size, std::size_t at) {
    data_ = data;
    size_ = size;
    at_ = at;
    range_ = 510;
    value_ = 0;
    for (int i = 0; i < 5; i++, at_++)
        value_ = value_ << 8 | (at_ < size_ ? data_[at_] : 0);
    bits_ = 40 - 9;
}

void Cabac::move(const std::uint8_t* data, std::size_t size) {
    // What was read ahead is read again from the new bytes.
    const std::size_t read = position();
    const int ahead = bits_;
    const std::uint64_t offset = value_ >> ahead;
    data_ = data;
    size_ = size;
    at_ = read / 8;
    value_ = offset;
    bits_ = 0;
    if (read % 8) {
        const std::uint8_t byte = at_ < size_ ? data_[at_] : 0;
        bits_ = 8 - static_cast<int>(read % 8);
        value_ = value_ << bits_ | (byte & ((1u << bits_) - 1));
        at_++;
    }
    refill();
}

}  // namespace vitaemu::h264
