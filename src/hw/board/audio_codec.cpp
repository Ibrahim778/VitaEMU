#include "hw/board/audio_codec.h"

#include <algorithm>
#include <cmath>

namespace vitaemu {

namespace {
constexpr unsigned kIdentity = 1, kBusy = 0x5D;
constexpr std::uint16_t kRevision1 = 0x1000;

// The registers of the WM8962 family, whose documents are public. Volumes: left, then right.
constexpr unsigned kVolume[3] = {0x02, 0x0A, 0x28};  // headphones, converter, speakers
constexpr std::uint16_t kUpdate = 0x100;             // of a volume: both sides change now
constexpr unsigned kConverter = 0x05, kPower = 0x1A, kSpeakers = 0x31, kHeadphones = 0x45;
constexpr std::uint16_t kMute = 0x08;                // of the converter
constexpr int kConverterEven = 0xC0, kEven = 0x79;   // the codes for 0 dB: steps of 3/8 dB, 0 mutes; steps of 1 dB
constexpr int kLowest = 0x30;                        // -73 dB; below it an output is mute
constexpr std::int64_t kUnity = 1 << 24;             // of a gain
}  // namespace

AudioCodec::AudioCodec() {
    registers_[kIdentity] = kRevision1;
    for (unsigned side = 0; side < 2; side++)
        volumes_[2 + side] = registers_[kVolume[1] + side] = kConverterEven;
}

void AudioCodec::start(bool read) {
    if (!read)
        written_ = 0;
    low_ = false;
}

void AudioCodec::next() {
    at_ = static_cast<std::uint16_t>((at_ + 1) % kRegisters);
    low_ = false;
}

void AudioCodec::write(std::uint8_t byte) {
    if (written_ < 2) {
        at_ = static_cast<std::uint16_t>(written_++ == 0 ? byte << 8 : ((at_ & 0xFF00) | byte) % kRegisters);
        return;
    }
    if (!low_) {
        high_ = byte;
        low_ = true;
        return;
    }
    // What it says of itself stays: its revision, and that it is done with everything.
    if (at_ != kIdentity && at_ != kBusy)
        set(static_cast<std::uint16_t>(high_ << 8 | byte));
    next();
}

void AudioCodec::set(std::uint16_t value) {
    if (before_change)
        before_change();
    registers_[at_] = value;
    for (std::size_t n = 0; n < 3; n++)
        if (at_ / 2u == kVolume[n] / 2 && (value & kUpdate))
            for (unsigned side = 0; side < 2; side++)
                volumes_[2 * n + side] = registers_[kVolume[n] + side] & (n == 1 ? 0xFF : 0x7F);
}

std::int32_t AudioCodec::gain(unsigned side) const {
    const auto on = [&](unsigned at, unsigned left_bit) { return (registers_[at] >> (left_bit - side) & 1) != 0; };
    const bool speakers = (registers_[kSpeakers] & 0xC0) != 0;
    // Of the left side the higher bit, but for the speakers' amplifier.
    const bool open = speakers ? on(kPower, 4) && (registers_[kSpeakers] >> (6 + side) & 1)
                               : on(kPower, 6) && !on(kPower, 1) && (registers_[kHeadphones] >> (side ? 0 : 4) & 0xF) == 0xF;
    const int converter = volumes_[2 + side], output = volumes_[(speakers ? 4 : 0) + side];
    if (!open || !on(kPower, 8) || (registers_[kConverter] & kMute) || !converter || output < kLowest)
        return 0;
    const int eighths = 8 * (output - kEven) + 3 * (converter - kConverterEven);
    return static_cast<std::int32_t>(std::lround(std::pow(10.0, eighths / 160.0) * kUnity));
}

std::vector<SoundFrame> AudioCodec::play(const std::vector<SoundFrame>& frames) const {
    const std::int64_t gains[2] = {gain(0), gain(1)};
    std::vector<SoundFrame> out(frames);
    for (SoundFrame& frame : out)
        for (unsigned side = 0; side < 2; side++)
            frame[side] = static_cast<std::int16_t>(std::clamp<std::int64_t>((gains[side] * frame[side] + kUnity / 2) >> 24, -32768, 32767));
    return out;
}

std::uint8_t AudioCodec::read() {
    if (!low_) {
        low_ = true;
        return static_cast<std::uint8_t>(registers_[at_] >> 8);
    }
    const auto byte = static_cast<std::uint8_t>(registers_[at_]);
    next();
    return byte;
}

}  // namespace vitaemu
