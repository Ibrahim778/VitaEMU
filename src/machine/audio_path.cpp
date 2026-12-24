#include "machine/audio_path.h"

#include <numeric>

namespace vitaemu {

namespace {
constexpr Addr kNothing = 0x1D000000;  // reads as zero, takes anything
constexpr Addr kI2s0 = 0xE0420000, kPort = 0x10000, kI2sData = 0x100, kCodecPort = 7, kMixer0 = 0xE04A0000, kDigital = 0xE04D8000;
constexpr std::uint32_t kMasterClock = 512;  // of the clocks' source for one sample at 48,000 a second

bool is_i2s(Addr at) { return at >= kI2s0 && at < kMixer0 && at % kPort == kI2sData && (at - kI2s0) / kPort != 6; }
bool is_mixer(Addr at) { return at >= kMixer0 && at < kMixer0 + 3 * kPort; }
unsigned mixer_of(Addr at) { return static_cast<unsigned>((at - kMixer0) / kPort); }
std::optional<unsigned> input_of(Addr at) {
    for (unsigned n = 0; n < 2; n++)
        if (is_mixer(at) && at % kPort == AudioMixer::kInput[n])
            return n;
    return std::nullopt;
}
bool is_output(Addr at) { return is_mixer(at) && at % kPort == AudioMixer::kOutput; }

Bytes bytes_of(const std::vector<SoundFrame>& frames) {
    Bytes out;
    for (const SoundFrame& frame : frames)
        for (const std::int16_t side : frame)
            out.push_back(static_cast<std::uint8_t>(side)), out.push_back(static_cast<std::uint8_t>(side >> 8));
    return out;
}
}  // namespace

AudioPath::AudioPath(Diagnostics& diag, std::shared_ptr<AudioCodec> codec, std::shared_ptr<RegisterList> clocks,
                     std::shared_ptr<RegisterList> speaker_port, const Bytes& program)
    : mixers{std::make_shared<AudioMixer>(0, diag, program), std::make_shared<AudioMixer>(1, diag, program),
             std::make_shared<AudioMixer>(2, diag, program)},
      codec_(std::move(codec)), clocks_(std::move(clocks)), speaker_port_(std::move(speaker_port)) {}

// The rate of a transfer is that of the mixer's input it goes to; all else has 48,000 a second.
std::optional<SoundRate> AudioPath::rate(std::optional<Addr> from, std::optional<Addr> to) {
    if (from && *from != kNothing && !is_i2s(*from) && !is_output(*from))
        return std::nullopt;
    if (!to || *to == kNothing || *to == kI2s0 + kCodecPort * kPort + kI2sData || *to == kDigital)
        return SoundRate{};
    const std::optional<unsigned> input = input_of(*to);
    if (!input)
        return std::nullopt;
    // Two dividers take turns: so many periods of the one, then so many of the other.
    const unsigned mixer = mixer_of(*to);
    const Addr divider = 0x08 + 0x18 * mixer + 8 * *input;
    const std::uint32_t one = clocks_->peek(divider), other = clocks_->peek(divider + 4);
    const std::uint32_t periods = (one >> 16) + (other >> 16), ticks = (one >> 16) * (one & 0xFFFF) + (other >> 16) * (other & 0xFFFF);
    if (!(clocks_->peek(0) >> (3 * mixer + *input) & 1) || !periods || !ticks)
        return std::nullopt;
    const std::uint32_t frames = periods * kMasterClock, common = std::gcd(frames, ticks);
    if (frames > ticks || ticks / common > 1000)
        return std::nullopt;  // faster than 48,000, or a fraction that no rate of the driver's has
    return SoundRate{frames / common, ticks / common};
}

// Who gives comes before who takes: memory and I2S, then one mixer after the other.
unsigned AudioPath::order(std::optional<Addr> from) const { return from && is_mixer(*from) ? 1 + mixer_of(*from) : 0; }

std::vector<SoundFrame> AudioPath::take(Addr from, std::uint64_t at, std::size_t count) {
    if (is_output(from))
        return mixers[mixer_of(from)]->take(at, count);
    return on_record && is_i2s(from) ? on_record(from, at, count) : std::vector<SoundFrame>(count);
}

void AudioPath::give(Addr to, std::uint64_t at, SoundRate rate, bool goes_on, const std::vector<SoundFrame>& frames) {
    if (const std::optional<unsigned> input = input_of(to))
        return mixers[mixer_of(to)]->put(*input, at, rate, goes_on, frames);
    if (to == kDigital) {
        if (on_digital_sound)
            on_digital_sound(sound_time(at), bytes_of(frames));
        return;
    }
    // Bit 0 of 0x04 and of 0x24 is set for a port that is on.
    if (to == kNothing || !on_sound || !(speaker_port_->peek(0x04) & speaker_port_->peek(0x24) & 1))
        return;
    on_sound(sound_time(at), bytes_of(codec_->play(frames)));
}

}  // namespace vitaemu
