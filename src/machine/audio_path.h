// The way of a sound: memory, mixer, I2S, codec, and what leaves the codec is heard. DMA
// controller 4 moves the samples; this is what is at the other ends of its transfers.
// docs/hardware/audio.md.
#pragma once

#include <array>
#include <functional>
#include <memory>

#include "hw/board/audio_codec.h"
#include "hw/register_list.h"
#include "hw/soc/audio_mixer.h"
#include "hw/soc/dmac.h"

namespace vitaemu {

class AudioPath : public SoundPorts {
public:
    // `clocks`: the audio clocks at 0xE04DC000. `speaker_port`: the I2S port that the codec plays, number 7.
    AudioPath(Diagnostics& diag, std::shared_ptr<AudioCodec> codec, std::shared_ptr<RegisterList> clocks,
              std::shared_ptr<RegisterList> speaker_port, const Bytes& program = AudioMixer::driver_program());

    const std::array<std::shared_ptr<AudioMixer>, 3> mixers;
    // What the codec's output gives, and when. Nothing is said of a time without a sound.
    std::function<void(Picoseconds from, ByteSpan samples)> on_sound;

    // The same for what leaves through S/PDIF, which is HDMI's sound.
    std::function<void(Picoseconds from, ByteSpan samples)> on_digital_sound;

    // What an I2S port records, from this frame on (sound_frame); none: silence.
    std::function<std::vector<SoundFrame>(Addr from, std::uint64_t at, std::size_t count)> on_record;

    std::optional<SoundRate> rate(std::optional<Addr> from, std::optional<Addr> to) override;
    unsigned order(std::optional<Addr> from) const override;
    std::vector<SoundFrame> take(Addr from, std::uint64_t at, std::size_t count) override;
    void give(Addr to, std::uint64_t at, SoundRate rate, bool goes_on, const std::vector<SoundFrame>& frames) override;

private:
    const std::shared_ptr<AudioCodec> codec_;
    const std::shared_ptr<RegisterList> clocks_, speaker_port_;
};

}  // namespace vitaemu
