// The way of recorded sound: the codec sends to I2S port 1, a transfer that never ends takes
// it from there to mixer 2, and another one from the mixer to memory. All three are at the
// same moment of the sound, so what the mixer gives is asked of the codec when it is taken.
// docs/hardware/audio.md.
#pragma once

#include <cstddef>
#include <functional>

#include "common/bytes.h"
#include "core/bus.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"

namespace vitaemu {

class SoundInput {
public:
    static constexpr Addr kPort = 0xE0430100, kMixerIn = 0xE04C0100, kMixerOut = 0xE04C0200;

    explicit SoundInput(Diagnostics& diag) : diag_(diag) {}

    std::function<bool()> port_on;  // I2S port 1 was switched on
    // What the codec sends from then on: frames of two channels of 16 bits, 48,000 a second.
    std::function<Bytes(Picoseconds from, std::size_t frames)> codec;

    // A transfer from one sound device to another begins, and lasts so long.
    void passes(Addr from, Addr to, Picoseconds began, Picoseconds ends);
    // What a transfer from a sound device to memory has brought since it began.
    Bytes taken(Addr from, Picoseconds began, std::size_t size) const;

private:
    Diagnostics& diag_;
    Picoseconds fed_from_ = 0, fed_until_ = 0;  // when the mixer last had the codec's sound without a gap
};

}  // namespace vitaemu
