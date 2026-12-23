// The second register set behind the `dsp` instruction: Venezia's H.264 encoder packs its
// CABAC bins into words with it (docs/hardware/venezia-video.md).
#pragma once

#include <cstdint>

namespace vitaemu {

class BinWriter {
public:
    // `dsp rn, rm, code`. False: not something this unit is known to do.
    bool execute(std::uint16_t code, std::uint32_t& rn, std::uint32_t rm);

private:
    // The registers a program saves and restores; the numbers are theirs. Of CONTROL,
    // STATE4, STATUS and the last nothing is known but that they are kept.
    enum { kControl, kFilling, kWord, kFree, kFourth, kStatus, kSixth, kRegisters };
    std::uint32_t reg_[kRegisters] = {0, 0, 0, 32};
};

}  // namespace vitaemu
