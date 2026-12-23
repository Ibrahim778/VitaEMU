#include "hw/board/camera_sensor.h"

#include <algorithm>
#include <array>

namespace vitaemu {

namespace {
constexpr std::uint16_t kIdentity = 0x300A, kRevision = 0x302A, kSends = 0x0100, kReset = 0x0103;
constexpr std::uint16_t kDivider = 0x3035, kMultiplier = 0x3036, kFirstDivider = 0x3037, kLine = 0x380C, kLines = 0x380E, kLimit = 0x4302;  // of the clock; clocks, lines; of Y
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
// seconds. The front camera's bars run the other way.
CameraPicture CameraSensor::see(std::uint64_t number, unsigned width, unsigned height) const {
    static constexpr std::array<std::uint8_t, 8> kBars = {7, 3, 6, 2, 5, 1, 4, 0};  // red 1, green 2, blue 4
    // The largest Y it is let send, in ten bits, tells the range: 235 of 255, or all.
    const bool narrow = word(kLimit) == 235 * 4;
    const unsigned mark = static_cast<unsigned>(number % 60 * width / 60);
    CameraPicture seen{width, height, {}};
    for (auto& plane : seen.planes)
        plane.reserve(std::size_t{width} * height);
    for (unsigned y = 0; y < height; y++)
        for (unsigned x = 0; x < width; x += 2) {
            int cb = 0, cr = 0;
            for (unsigned at = x; at < x + 2; at++) {
                const unsigned bar = at * 8 / width, colour = kBars[front_ ? 7 - bar : bar];
                int c[3] = {colour & 1 ? 255 : 0, colour & 2 ? 255 : 0, colour & 4 ? 255 : 0};
                if (y * 4 >= height * 3)
                    c[0] = c[1] = c[2] = static_cast<int>(bar * 255 / 7);
                else if (y * 8 >= height * 5)
                    c[0] = c[1] = c[2] = at >= mark && at < mark + width / 32 ? 255 : 32;
                // BT.601 in thousandths
                const int luma = 299 * c[0] + 587 * c[1] + 114 * c[2];
                seen.planes[0].push_back(static_cast<std::uint8_t>(narrow ? 16 + luma * 219 / 255000 : luma / 1000));
                cb += (c[2] * 1000 - luma) / 177;
                cr += (c[0] * 1000 - luma) / 140;
            }
            const auto put = [&](unsigned plane, int sum) {  // of two, in tenths
                seen.planes[plane].push_back(static_cast<std::uint8_t>(std::clamp((narrow ? sum * 224 / 255 : sum) / 20 + 128, 0, 255)));
            };
            put(1, cb);
            put(2, cr);
        }
    return seen;
}

}  // namespace vitaemu
