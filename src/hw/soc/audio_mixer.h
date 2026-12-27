// The three audio mixers: small processors that run a program the audio driver loads. That
// program runs here (MixerCore), or a model takes its place, which does in short what this one
// program does with the words that the driver gives it: two inputs, each with its gains, and
// their sum. The model stops the run for any other program. docs/hardware/audio.md.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <optional>
#include <string>
#include <utility>
#include <vector>

#include "common/bytes.h"
#include "core/device.h"
#include "core/diagnostics.h"
#include "hw/soc/mixer_core.h"
#include "hw/soc/sound_line.h"

namespace vitaemu {

class AudioMixer : public Device {  // 0xE04A0000, 0xE04B0000, 0xE04C0000; size 0x1000
public:
    static constexpr Addr kInput[2] = {0x100, 0x140}, kOutput = 0x200;  // where the DMA controller goes
    static constexpr std::uint32_t kUnity = 0x400000;

    // How fast the clocks of the two inputs go against the output's; none: that one does not run.
    using Clocks = std::array<std::optional<SoundRate>, 2>;

    // The program that the model takes, by the SHA-256 of its packets: the driver's, or a test's.
    static const Bytes& driver_program();
    AudioMixer(unsigned number, Diagnostics& diag, Bytes program = driver_program())
        : name_("audio mixer " + std::to_string(number)), diag_(diag), known_(std::move(program)) {}

    // Whether the program runs or the model stands for it. Before anything is loaded.
    void run_program(bool runs) { runs_ = runs; }

    std::function<void()> before_change;  // what has been played until now is still as it was

    const char* name() const override { return name_.c_str(); }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

    void put(unsigned input, std::uint64_t at, SoundRate rate, bool goes_on, const std::vector<SoundFrame>& frames);
    std::vector<SoundFrame> take(std::uint64_t at, std::size_t count, const Clocks& clocks = {});
    // These two may be called on another thread, as long as nothing else is called meanwhile. So
    // whoever does that has to ask whether the program is in trouble; empty: it is not.
    std::string trouble() const { return core_.trouble().empty() ? std::string() : name_ + ": " + core_.trouble(); }
    std::int32_t program_value(unsigned a_register) const { return core_.value(a_register); }

private:
    struct Coming {  // a sound on its way to the program, at an input
        struct Frame {
            std::uint64_t at;  // in this frame of the output it is there
            SoundFrame frame;
        };
        SoundRate rate;
        std::uint64_t began = 0, count = 0;
        std::deque<Frame> frames;
    };
    enum class State { Held, Loading, Running };
    void packet();
    bool load();
    void parameters(unsigned first);
    SoundFrame run_frame(const Clocks& clocks);
    bool on(unsigned port) const;
    void stop(const std::string& why);

    const std::string name_;
    Diagnostics& diag_;
    State state_ = State::Held;
    const Bytes known_;
    Bytes program_;                            // what was loaded, as words
    std::vector<std::uint32_t> words_;         // of the packet that is being written
    std::array<std::uint32_t, 0x29> given_{};  // the program's words at 0x10 to 0x28
    std::array<std::uint32_t, 8> settings_{};  // 0x80 to 0x9C
    std::array<SoundLine, 2> input_;

    bool runs_ = true;
    MixerCore core_;
    std::array<Coming, 2> coming_;
    std::uint64_t next_ = 0;  // the frame of the output that the program makes next
};

}  // namespace vitaemu
