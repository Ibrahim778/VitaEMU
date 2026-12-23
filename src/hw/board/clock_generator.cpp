#include "hw/board/clock_generator.h"

namespace vitaemu {

void ClockGenerator::start(bool read) {
    if (!read)
        addressed_ = false;
}

void ClockGenerator::write(std::uint8_t byte) {
    if (!addressed_) {
        addressed_ = true;
        at_ = byte & 0x7F;
        return;
    }
    if (at_ != 0)  // it stays what it is
        registers_[at_] = byte;
    at_ = (at_ + 1) & 0x7F;
}

std::uint8_t ClockGenerator::read() {
    const std::uint8_t byte = registers_[at_];
    at_ = (at_ + 1) & 0x7F;
    return byte;
}

}  // namespace vitaemu
