// The bit reader each of Venezia's cores has beside its vector unit: the firmware's video
// decoders read headers through it with the `dsp` instruction (docs/hardware/venezia-video.md).
#pragma once

#include <cstdint>

namespace vitaemu {

class BitReader {
public:
    // `dsp rn, rm, code`. False: not something this unit is known to do.
    bool execute(std::uint16_t code, std::uint32_t& rn, std::uint32_t rm);

private:
    void push(std::uint32_t& wanted, std::uint8_t byte);

    // The registers a program saves and restores; the numbers are theirs.
    enum { kControl, kWord, kExtra, kExtraCount, kPosition, kStatus, kSixth, kRegisters };
    std::uint32_t reg_[kRegisters] = {};
};

}  // namespace vitaemu
