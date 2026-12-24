// What the console's own microphone hears: a WAV file, from the moment the run begins, and
// silence after its end. Never the PC's microphone. docs/hardware/audio.md.
#pragma once

#include <cstdint>
#include <vector>

#include "common/bytes.h"
#include "core/scheduler.h"

namespace vitaemu {

class Microphone {
public:
    // PCM of 16 bits at 8,000 to 192,000 a second; several channels are heard as their mean.
    // std::runtime_error for anything else.
    explicit Microphone(ByteSpan wav);
    // How strong it is then, on a straight line between two samples of the file.
    std::int16_t at(Picoseconds time) const;

private:
    std::vector<std::int16_t> samples_;
    std::uint32_t rate_ = 0;
};

}  // namespace vitaemu
