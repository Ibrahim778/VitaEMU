#include "hw/soc/audio_mixer.h"

#include <algorithm>
#include <cstdio>

#include "common/bytes.h"
#include "crypto/crypto.h"

namespace vitaemu {

namespace {
constexpr Addr kWords = 0x00, kPacket = 0x80, kBusy = 0x84,
               kEnable = 0x90;  // from kEnable: inputs 0 and 1, the output, a second one
constexpr std::uint32_t kGiveUp = 0x100, kOn = 0x10001;

// What waits at an input for so many frames is lost, and a time without a transfer that is
// longer than so many is passed over: STANDINS.md, 261.
constexpr std::uint64_t kLongestWait = 4096, kLongestGap = 3072;

// The first word of a packet: for the mixer's own loader, or for the program (kGive | where << 8 | words - 1).
constexpr std::uint32_t kRestart = 0x20, kStart = 0x00, kLoad = 0x60, kGive = 0x200000;

// Where the program keeps what the driver gives it.
constexpr unsigned kFirstWord = 0x10, kRateCode = 0x10, kSecondOff = 0x11, kVolume = 0x12, kMaster = 0x16, kRun = 0x19,
                   kGain = 0x1A, kOut = 0x1C, kLast = 0x28;
constexpr std::uint32_t k48000 = 1, kMasterUnity = 0x80000, kLastUnity = 0x7FFFFF;

// A gain of one, in the units of the gain at this place.
std::uint32_t unity_of(unsigned gain) {
    if (gain == kMaster)
        return kMasterUnity;
    return gain == kLast ? kLastUnity : AudioMixer::kUnity;
}

std::int64_t scaled(std::int64_t sample, std::uint32_t gain, std::uint32_t one = AudioMixer::kUnity) {
    return sample * gain / one;
}
std::int16_t clamped(std::int64_t v) { return static_cast<std::int16_t>(std::clamp<std::int64_t>(v, -32768, 32767)); }
}  // namespace

const Bytes& AudioMixer::driver_program() {
    static const Bytes digest = {0x1C, 0xED, 0x1A, 0xA6, 0x6E, 0x36, 0x88, 0xD6, 0x59, 0x3A, 0xEF,
                                 0xCD, 0xC6, 0xEB, 0xF0, 0x98, 0xC1, 0xF3, 0x5C, 0x9E, 0x9F, 0xB7,
                                 0x93, 0x3A, 0x12, 0x92, 0xED, 0x97, 0x57, 0x2D, 0x9E, 0x91};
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
    core_.reset();
    coming_ = {};
    next_ = 0;
}

bool AudioMixer::on(unsigned port) const { return settings_[(kEnable - kPacket) / 4 + port] == kOn; }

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
    if (before_change && (offset != kPacket || value == 1))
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
    if (words_.empty()) {
        stop("an empty packet");
        return;
    }
    const std::uint32_t what = words_[0];
    char text[64];
    std::snprintf(text, sizeof text, "a packet 0x%08x of %u words", static_cast<unsigned>(what),
                  static_cast<unsigned>(words_.size()));
    if (what == kRestart && words_.size() == 1) {
        state_ = State::Loading;
        program_.clear();
        given_ = {};
        core_.reset();
    } else if (state_ == State::Loading && what == kStart && words_.size() == 1) {
        if (runs_) {
            core_.start();
        } else if (sha256(program_) != known_) {
            stop("the program that was loaded is not the one that is known");
            return;
        }
        state_ = State::Running;
    } else if (state_ == State::Loading && (what & 0xFFFF) == kLoad && runs_) {
        if (!load())
            stop(text);
    } else if (state_ == State::Running && runs_ && (what & 0xFFFF) != kLoad) {
        core_.command(words_);
    } else if (state_ == State::Loading && (what & 0xFFFF) == kLoad) {
        for (const std::uint32_t word : words_) {
            for (unsigned n = 0; n < 4; n++)
                program_.push_back(static_cast<std::uint8_t>(word >> 8 * n));
        }
    } else if (state_ == State::Running && (what & 0xFFFF0000) == kGive) {
        const unsigned first = what >> 8 & 0xFF;
        const unsigned count = (what & 0xFF) + 1;
        if (first < kFirstWord || first + count > kLast + 1 || words_.size() != count + 1) {
            stop(text);
            return;
        }
        std::copy(words_.begin() + 1, words_.end(), given_.begin() + first);
        parameters(first);
    } else {
        stop(text);
    }
    if (!core_.trouble().empty())
        stop(core_.trouble());
}

// The loader has four places that its driver names. Nobody has seen others.
bool AudioMixer::load() {
    const std::vector<std::uint32_t> words(words_.begin() + 1, words_.end());
    switch (words_[0] >> 16) {
    case 0x00: return core_.load(0, words);
    case 0x12: return core_.load(0x100, words);
    case 0x28: return core_.load_y(0x400, words);
    case 0x30: return core_.load_y(0x800, words);
    default: return false;
    }
}

// What the program could do and is not modelled: another rate at its output, and gains of its limiter.
void AudioMixer::parameters(unsigned first) {
    if (first <= kRateCode && given_[kRateCode] != k48000)
        stop("an output that is not at 48,000 samples a second is not modelled");
    if (first >= kGain && (given_[kOut] && given_[kOut] != kUnity))
        stop("a limiter with a gain is not modelled");
    for (const unsigned gain : {kVolume, kVolume + 1, kGain, kGain + 1, kMaster, kLast}) {
        if (given_[gain] > unity_of(gain))
            stop("a gain above one was not seen before");
    }
}

void AudioMixer::put(unsigned input, std::uint64_t at, SoundRate rate, bool goes_on,
                     const std::vector<SoundFrame>& frames) {
    if (!runs_) {
        input_.at(input).put(at, rate, goes_on, frames);
        return;
    }
    Coming& in = coming_.at(input);
    if (!goes_on || in.rate != rate) {
        in.rate = rate;
        in.began = at;
        in.count = 0;
    }
    for (const SoundFrame& frame : frames) {
        in.count++;
        in.frames.push_back({in.began + (in.count * rate.of + rate.frames - 1) / rate.frames - 1, frame});
    }
}

// The clock of an input tells the program to read its port, whether something is there or not.
// The end of a frame has it make the next one.
SoundFrame AudioMixer::run_frame(const Clocks& clocks) {
    for (unsigned n = 0; n < 2; n++) {
        std::deque<Coming::Frame>& frames = coming_[n].frames;
        while (!frames.empty() && frames.front().at + kLongestWait < next_)
            frames.pop_front();
        if (!clocks[n] || !on(n))
            continue;
        const auto by = [&](std::uint64_t frame) { return frame * clocks[n]->frames / clocks[n]->of; };
        for (std::uint64_t ticks = by(next_ + 1) - by(next_); ticks; ticks--) {
            if (!core_.waiting(n) && !frames.empty() && frames.front().at <= next_) {
                core_.give(n, frames.front().frame);
                frames.pop_front();
            }
            core_.tick(n);
        }
    }
    return on(2) ? core_.frame()[0] : SoundFrame{};
}

std::vector<SoundFrame> AudioMixer::take(std::uint64_t at, std::size_t count, const Clocks& clocks) {
    if (runs_) {
        const std::uint64_t first = std::max(at, next_);
        next_ = std::max(next_, first - std::min(first, kLongestGap));
        std::vector<SoundFrame> made;
        for (; next_ < first + count; next_++) {
            const SoundFrame frame = state_ == State::Running ? run_frame(clocks) : SoundFrame{};
            if (next_ >= first)
                made.push_back(frame);
        }
        return made;
    }
    std::vector<SoundFrame> out(count);
    const bool runs = state_ == State::Running && given_[kRun] == 1 && on(2);
    const bool first = runs && on(0);
    const bool second = runs && on(1) && !(given_[kSecondOff] & 1);
    for (SoundFrame& frame : out) {
        const SoundFrame a = input_[0].take(at);
        const SoundFrame b = input_[1].take(at);
        at++;
        const auto input = [this](bool is_on, std::int16_t sample, unsigned n) {
            return is_on ? scaled(scaled(sample, given_[kGain + n]), given_[kVolume + n]) : 0;
        };
        for (unsigned side = 0; side < 2; side++) {
            frame[side] = clamped(
                scaled(scaled(input(first, a[side], 0) + input(second, b[side], 1), given_[kMaster], kMasterUnity),
                       given_[kLast], kLastUnity));
        }
    }
    return out;
}

}  // namespace vitaemu
