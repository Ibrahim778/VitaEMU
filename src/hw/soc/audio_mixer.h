// The three audio mixers: small processors of a kind nobody has described, that run a program
// the audio driver loads. Only what that one program does with the words that the driver gives
// it is modelled here: two inputs, each with a gain, their sum with a gain for each side. Any
// other program stops the run. docs/hardware/audio.md.
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "common/bytes.h"
#include "core/device.h"
#include "core/diagnostics.h"
#include "hw/soc/sound_line.h"

namespace vitaemu {

class AudioMixer : public Device {  // 0xE04A0000, 0xE04B0000, 0xE04C0000; size 0x1000
public:
    static constexpr Addr kInput[2] = {0x100, 0x140}, kOutput = 0x200;  // where the DMA controller goes
    static constexpr std::uint32_t kUnity = 0x400000;

    // The program that it takes, by the SHA-256 of its packets: the driver's, or a test's.
    static const Bytes& driver_program();
    AudioMixer(unsigned number, Diagnostics& diag, const Bytes& program = driver_program())
        : name_("audio mixer " + std::to_string(number)), diag_(diag), known_(program) {}

    std::function<void()> before_change;  // what has been played until now is still as it was

    const char* name() const override { return name_.c_str(); }
    std::uint32_t read(Addr offset, unsigned size) override;
    void write(Addr offset, unsigned size, std::uint32_t value) override;
    void reset() override;

    void put(unsigned input, std::uint64_t at, SoundRate rate, bool goes_on, const std::vector<SoundFrame>& frames);
    std::vector<SoundFrame> take(std::uint64_t at, std::size_t count);

private:
    enum class State { Held, Loading, Running };
    void packet();
    void parameters(unsigned first);
    void stop(const std::string& why);

    const std::string name_;
    Diagnostics& diag_;
    State state_ = State::Held;
    const Bytes known_;
    Bytes program_;                             // what was loaded, as words
    std::vector<std::uint32_t> words_;          // of the packet that is being written
    std::array<std::uint32_t, 0x29> given_{};   // the program's words at 0x10 to 0x28
    std::array<std::uint32_t, 8> settings_{};   // 0x80 to 0x9C
    std::array<SoundLine, 2> input_;
};

}  // namespace vitaemu
