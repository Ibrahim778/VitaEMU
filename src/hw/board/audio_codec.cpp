#include "hw/board/audio_codec.h"

#include <algorithm>
#include <cmath>

namespace vitaemu {

namespace {
constexpr unsigned kIdentity = 1, kBusy = 0x5D;
constexpr std::uint16_t kRevision1 = 0x1000;

// Of recording, with the names of the WM8962, whose registers these are
constexpr unsigned kReset = 0x0F, kPower = 0x19, kMixers = 0x1F, kMixerVolume = 0x20, kMixerInputs = 0x22, kAmplifier = 0x25;
constexpr unsigned kControl = 0x05, kInterface = 0x07, kSequencer = 0x5A;
constexpr std::uint16_t kStart = 0x80, kInputUp = 0x12, kChipDown = 0x1B;  // of the sequencer: go, and where
constexpr unsigned kVolumes[] = {0x00, 0x01, 0x15, 0x16};
constexpr std::uint16_t kUpdate = 0x100, kMute = 0x80;
constexpr int kMixerDecibels[] = {0, 6, 13, 18, 20, 24, 27, 30};
// How far the microphone's strongest sound is below the converter's: what the driver makes up
// for with its settings for the console's own microphone (docs/STANDINS.md).
constexpr int kMicrophone = -26;
}  // namespace

AudioCodec::AudioCodec() { defaults(); }

void AudioCodec::defaults() {
    registers_.fill(0);
    registers_[kIdentity] = kRevision1;
    registers_[kMixerVolume] = registers_[kMixerVolume + 1] = 0x145;
    registers_[kMixerInputs] = 0x009;
    registers_[kAmplifier] = registers_[kAmplifier + 1] = 0x008;
    given_ = level_ = {0x09F, 0x09F, 0x0C0, 0x0C0};
}

void AudioCodec::set(std::uint16_t value) {
    if (at_ == kReset)
        return defaults();
    if (const auto volume = std::find(std::begin(kVolumes), std::end(kVolumes), at_); volume != std::end(kVolumes)) {
        const std::size_t n = static_cast<std::size_t>(volume - std::begin(kVolumes)), pair = n & ~std::size_t{1};
        given_[n] = value;
        if (value & kUpdate)
            level_[pair] = given_[pair], level_[pair + 1] = given_[pair + 1];
    }
    // The sequencer's own lists of writes, of which the driver starts these two by their place
    if (at_ == kSequencer && value == (kStart | kInputUp))
        registers_[kMixers] = 0x03;
    if (at_ == kSequencer && value == (kStart | kChipDown))
        registers_[kPower] = registers_[kMixers] = 0;
    // What it says of itself stays: its revision, and that it is done with everything.
    if (at_ != kIdentity && at_ != kBusy)
        registers_[at_] = value;
}

Bytes AudioCodec::record(const std::vector<std::int16_t>& heard) const {
    // Of the four inputs of the left amplifier the first is the console's microphone. The others,
    // and all of the right one's, lead to plugs with nothing in them.
    const bool on = (registers_[kPower] & 0x28) == 0x28 && (registers_[kAmplifier] & 0x18) == 0x18 &&
                    (registers_[kMixerInputs] & 0x08) && (registers_[kMixers] & 0x0A) == 0x02 &&
                    !(given_[0] & kMute) && (level_[2] & 0xFF);
    Bytes out(4 * heard.size());
    if (!on)
        return out;
    // In eighths of a decibel: the amplifier has steps of 3/4, the mixer its list, the converter 3/8.
    const int gain = 6 * ((level_[0] & 0x3F) - 0x1F) + 8 * kMixerDecibels[registers_[kMixerVolume] >> 3 & 7] +
                     3 * ((level_[2] & 0xFF) - 0xC0) + 8 * kMicrophone;
    // Whole numbers from here on, so that a run comes out the same everywhere.
    const std::int64_t factor = std::llround(std::pow(10.0, gain / 160.0) * 65536) * (registers_[kControl] & 0x20 ? -1 : 1);
    const std::size_t side = registers_[kInterface] & 0x100 ? 2 : 0;  // the two swapped
    for (std::size_t i = 0; i < heard.size(); i++)
        wr16(out, 4 * i + side, static_cast<std::uint16_t>(std::clamp<std::int64_t>((heard[i] * factor + 0x8000) >> 16, -32768, 32767)));
    return out;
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
    set(static_cast<std::uint16_t>(high_ << 8 | byte));
    next();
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
