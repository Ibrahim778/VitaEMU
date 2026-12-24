#include "hw/soc/audio_mixer.h"

#include <algorithm>
#include <cstdio>

#include "common/bytes.h"
#include "crypto/crypto.h"

namespace vitaemu {

namespace {
constexpr Addr kWords = 0x00, kPacket = 0x80, kBusy = 0x84, kEnable = 0x90;  // from kEnable: inputs 0 and 1, the output, a second one
constexpr std::uint32_t kGiveUp = 0x100, kOn = 0x10001;

// The first word of a packet: for the mixer's own loader, or for the program (kGive | where << 8 | words - 1).
constexpr std::uint32_t kRestart = 0x20, kStart = 0x00, kLoad = 0x60, kGive = 0x200000;

// Where the program keeps what the driver gives it.
constexpr unsigned kFirstWord = 0x10, kRateCode = 0x10, kSecondOff = 0x11, kMaster = 0x12, kRun = 0x19, kGain = 0x1A, kOut = 0x1C, kLastWord = 0x28;
constexpr std::uint32_t k48000 = 1;

std::int64_t scaled(std::int64_t sample, std::uint32_t gain) { return sample * gain / AudioMixer::kUnity; }
std::int16_t clamped(std::int64_t v) { return static_cast<std::int16_t>(std::clamp<std::int64_t>(v, -32768, 32767)); }
}  // namespace

const Bytes& AudioMixer::driver_program() {
    static const Bytes digest = {
        0x1C, 0xED, 0x1A, 0xA6, 0x6E, 0x36, 0x88, 0xD6, 0x59, 0x3A, 0xEF, 0xCD, 0xC6, 0xEB, 0xF0, 0x98,
        0xC1, 0xF3, 0x5C, 0x9E, 0x9F, 0xB7, 0x93, 0x3A, 0x12, 0x92, 0xED, 0x97, 0x57, 0x2D, 0x9E, 0x91};
    return digest;
}

void AudioMixer::stop(const std::string& why) { diag_.stop("unknown audio mixer operation", name_ + ": " + why); }

void AudioMixer::reset() {
    state_ = State::Held;
    program_.clear();
    words_.clear();
    given_ = {};
    settings_ = {};
    input_ = {};
}

std::uint32_t AudioMixer::read(Addr offset, unsigned size) {
    if (size == 4 && offset == kBusy)
        return 0;  // never busy, never failed
    if (size != 4 || offset % 4 || offset < kPacket || offset >= kPacket + 0x20)
        throw UnmappedOffset(name(), offset);
    return settings_[(offset - kPacket) / 4];
}

void AudioMixer::write(Addr offset, unsigned size, std::uint32_t value) {
    if (size != 4)
        throw UnmappedOffset(name(), offset);
    if (offset == kWords) {
        words_.push_back(value);
        return;
    }
    if (offset != kPacket && (offset < kEnable || offset > kEnable + 12 || offset % 4))
        throw UnmappedOffset(name(), offset);
    if (before_change)
        before_change();
    settings_[(offset - kPacket) / 4] = value;
    if (offset != kPacket) {
        if (value && value != kOn)
            stop("a port is switched in a way that was not seen before");
    } else if (value == 1) {
        packet();
        words_.clear();
    } else if (value == 0 || value == kGiveUp) {
        words_.clear();
    } else {
        stop("a packet that neither begins nor ends");
    }
}

void AudioMixer::packet() {
    if (words_.empty())
        return stop("an empty packet");
    const std::uint32_t what = words_[0];
    char text[64];
    std::snprintf(text, sizeof text, "a packet 0x%08x of %u words", static_cast<unsigned>(what), static_cast<unsigned>(words_.size()));
    if (what == kRestart && words_.size() == 1) {
        state_ = State::Loading;
        program_.clear();
        given_ = {};
    } else if (state_ == State::Loading && what == kStart && words_.size() == 1) {
        if (sha256(program_) != known_)
            return stop("the program that was loaded is not the one that is known");
        state_ = State::Running;
    } else if (state_ == State::Loading && (what & 0xFFFF) == kLoad) {
        for (const std::uint32_t word : words_)
            for (unsigned n = 0; n < 4; n++)
                program_.push_back(static_cast<std::uint8_t>(word >> 8 * n));
    } else if (state_ == State::Running && (what & 0xFFFF0000) == kGive) {
        const unsigned first = what >> 8 & 0xFF, count = (what & 0xFF) + 1;
        if (first < kFirstWord || first + count > kLastWord + 1 || words_.size() != count + 1)
            return stop(text);
        std::copy(words_.begin() + 1, words_.end(), given_.begin() + first);
        parameters(first);
    } else {
        stop(text);
    }
}

// What the program could do and is not modelled: another rate at its output, and gains of its limiter.
void AudioMixer::parameters(unsigned first) {
    if (first <= kRateCode && given_[kRateCode] != k48000)
        stop("an output that is not at 48,000 samples a second is not modelled");
    if (first >= kGain && (given_[kOut] && given_[kOut] != kUnity))
        stop("a limiter with a gain is not modelled");
    for (const unsigned gain : {kMaster, kMaster + 1, kGain, kGain + 1})
        if (given_[gain] > kUnity)
            stop("a gain above one was not seen before");
}

void AudioMixer::put(unsigned input, std::uint64_t at, SoundRate rate, bool goes_on, const std::vector<SoundFrame>& frames) {
    input_.at(input).put(at, rate, goes_on, frames);
}

std::vector<SoundFrame> AudioMixer::take(std::uint64_t at, std::size_t count) {
    std::vector<SoundFrame> out(count);
    const auto on = [this](unsigned port) { return settings_[(kEnable - kPacket) / 4 + port] == kOn; };
    const bool runs = state_ == State::Running && given_[kRun] == 1 && on(2);
    const bool first = runs && on(0), second = runs && on(1) && !(given_[kSecondOff] & 1);
    for (SoundFrame& frame : out) {
        const SoundFrame a = input_[0].take(at), b = input_[1].take(at);
        at++;
        for (unsigned side = 0; side < 2; side++) {
            const std::int64_t sum = (first ? scaled(a[side], given_[kGain]) : 0) + (second ? scaled(b[side], given_[kGain + 1]) : 0);
            frame[side] = clamped(scaled(sum, given_[kMaster + side]));
        }
    }
    return out;
}

}  // namespace vitaemu
