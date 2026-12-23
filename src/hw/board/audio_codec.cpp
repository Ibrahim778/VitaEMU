#include "hw/board/audio_codec.h"

namespace vitaemu {

namespace {
constexpr unsigned kIdentity = 1, kBusy = 0x5D;
constexpr std::uint16_t kRevision1 = 0x1000;
}  // namespace

AudioCodec::AudioCodec() { registers_[kIdentity] = kRevision1; }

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
        registers_[at_] = static_cast<std::uint16_t>(high_ << 8 | byte);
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
