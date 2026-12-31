// The way of a sound: memory, mixer, I2S, codec, and what leaves the codec is heard. DMA
// controller 4 moves the samples; this is what is at the other ends of its transfers.
// docs/hardware/audio.md.
//
// The program of a mixer needs a good part of a processor of this computer. So each mixer has a
// thread of its own, and what it gives is a promise at first. What is heard of it is told on the
// thread that everything else is done on, and at a time that the console's clock decides: a run
// is the same each time.
#pragma once

#include <array>
#include <deque>
#include <functional>
#include <future>
#include <memory>
#include <optional>
#include <string>

#include "common/lane.h"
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

    ~AudioPath() override;

    const std::array<std::shared_ptr<AudioMixer>, 3> mixers;
    void run_programs(bool run);  // AudioMixer::run_program, for all of them
    // What was played by the end of this frame of the machine's, but for the last tenth of a second: on_sound
    // and on_digital_sound are told, and a program that is in trouble stops the run.
    void hand_out(std::uint64_t until);
    // For who listens while it is made: what is mixed by now, at once and without waiting for the rest. When that is
    // depends on this computer, so nothing of the console's may hang on it. `known`: Dmac::sound_known. What comes back
    // is the frame up to which nothing more will be told. The first call tells nothing yet.
    std::uint64_t hear(std::uint64_t known, const std::function<void(Picoseconds from, ByteSpan samples)>& hears);
    // All of it, and nothing is left to do. Before anything on the way changes.
    void finish();

    // What the codec's output gives, and when. Nothing is said of a time without a sound.
    std::function<void(Picoseconds from, ByteSpan samples)> on_sound;

    // The same for what leaves through S/PDIF, which is HDMI's sound. Whether somebody hears it is
    // asked when it leaves, and it may be told of later; none: yes.
    std::function<void(Picoseconds from, ByteSpan samples)> on_digital_sound;
    std::function<bool()> digital_is_heard;

    // What an I2S port records, from this frame on (sound_frame); none: silence.
    std::function<std::vector<SoundFrame>(Addr from, std::uint64_t at, std::size_t count)> on_record;

    std::optional<SoundRate> rate(std::optional<Addr> from, std::optional<Addr> to) override;
    unsigned order(std::optional<Addr> from) const override;
    std::vector<SoundFrame> take(Addr from, std::uint64_t at, std::size_t count) override;
    void give(Addr to, std::uint64_t at, SoundRate rate, bool goes_on, std::vector<SoundFrame> frames) override;
    void pass(Addr from, Addr to, std::uint64_t at, SoundRate rate, bool goes_on, std::size_t count) override;

private:
    struct Mixed {
        std::vector<SoundFrame> frames;
        std::string trouble;
    };
    using Piece = std::shared_future<Mixed>;
    struct Played {
        Addr to;
        std::uint64_t at, end;
        Piece piece;
    };
    std::optional<SoundRate> clock(unsigned mixer, unsigned input) const;
    Piece mix(Addr from, std::uint64_t at, std::size_t count);
    void send(Addr to, std::uint64_t at, SoundRate rate, bool goes_on, const Piece& piece, std::size_t count);
    void later(unsigned mixer, std::function<void()> job);
    void tell(const Played& played);
    struct Heard {
        Played played;
        std::optional<Bytes> samples;  // once they are known, as loud as the codec made them then
    };
    bool make(Heard& heard) const;

    Diagnostics& diag_;
    const std::shared_ptr<AudioCodec> codec_;
    const std::shared_ptr<RegisterList> clocks_, speaker_port_;
    bool programs_ = true;
    std::deque<Played> played_;  // what nobody was told of yet
    bool listened_ = false;
    std::deque<Heard> to_hear_;  // what `hear` has not told yet
    std::array<Lane, 3> lanes_;  // gone before anything that their jobs need
};

}  // namespace vitaemu
