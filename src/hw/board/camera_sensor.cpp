#include "hw/board/camera_sensor.h"

#include <algorithm>
#include <array>

namespace vitaemu {

namespace {
constexpr std::uint16_t kIdentity = 0x300A, kRevision = 0x302A, kSends = 0x0100, kReset = 0x0103;
constexpr std::uint16_t kDivider = 0x3035, kMultiplier = 0x3036, kFirstDivider = 0x3037, kLine = 0x380C, kLines = 0x380E;  // of the clock; clocks, lines
}  // namespace

CameraSensor::CameraSensor(bool front) : front_(front), registers_(0x10000) { clear(); }

void CameraSensor::clear() {
    std::fill(registers_.begin(), registers_.end(), std::uint8_t{0});
    registers_[kIdentity] = 0x77;
    registers_[kIdentity + 1] = 0x35;
    registers_[kRevision] = 0xE0;
}

void CameraSensor::start(bool read) {
    if (!read)
        addressed_ = 0;
}

void CameraSensor::write(std::uint8_t byte) {
    if (addressed_ < 2) {
        at_ = static_cast<std::uint16_t>(addressed_++ == 0 ? byte << 8 : (at_ & 0xFF00) | byte);
        return;
    }
    if (at_ != kIdentity && at_ != kIdentity + 1 && at_ != kRevision)
        registers_[at_] = byte;
    if (at_ == kReset && (byte & 1))
        clear();
    at_++;
}

std::uint8_t CameraSensor::read() { return registers_[at_++]; }

bool CameraSensor::sends() const { return (registers_[kSends] & 1) && period(); }

// The pixels' clock goes with the multiplier and the two dividers. How fast it is altogether is
// from the driver, which has 65.7 microseconds for a line at 30 pictures a second: 12 MHz with
// 0x44 over 2 and 2 (docs/STANDINS.md).
Picoseconds CameraSensor::period() const {
    const Picoseconds multiplier = registers_[kMultiplier], dividers = Picoseconds{registers_[kDivider]} / 16 * (registers_[kFirstDivider] & 0xF);
    return multiplier ? Picoseconds{word(kLine)} * word(kLines) * dividers * 17'000'000 / (12 * multiplier) : 0;
}

// Eight bars of colour, grey steps below them, and a white mark that goes across in two
// seconds. The front camera's is seen from its bars, which run the other way.
Picture CameraSensor::see(std::uint64_t number, unsigned width, unsigned height) const {
    static constexpr std::array<std::uint32_t, 8> kBars = {0xFFFFFF, 0x00FFFF, 0xFFFF00, 0x00FF00, 0xFF00FF, 0x0000FF, 0xFF0000, 0x000000};
    Picture seen{width, height, std::vector<std::uint32_t>(std::size_t{width} * height)};
    const unsigned mark = static_cast<unsigned>(number % 60 * width / 60);
    for (unsigned y = 0; y < height; y++)
        for (unsigned x = 0; x < width; x++) {
            const unsigned bar = x * 8 / width;
            std::uint32_t colour = kBars[front_ ? 7 - bar : bar];
            if (y * 4 >= height * 3)
                colour = bar * 255 / 7 * 0x010101;
            if (y * 8 >= height * 5 && y * 4 < height * 3)
                colour = x >= mark && x < mark + width / 32 ? 0xFFFFFF : 0x202020;
            seen.pixels[std::size_t{y} * width + x] = colour;
        }
    return seen;
}

}  // namespace vitaemu
