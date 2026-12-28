// Translates the program of an audio mixer into machine code of the PC. docs/translators.md, "The sound mixers".
//
// The interpreter (MixerCore::go_on) stays the reference, and does what is rare: words of a
// command, and everything that brings the processor into trouble. In translated code the
// accumulators, r02, r03 and the flags are in the PC's registers, all else is in its MixerCore.
#pragma once

#include <cstdint>
#include <vector>

#include "cpu/jit/code_memory.h"

namespace vitaemu {

class MixerCore;

class MixerTranslator {
public:
    MixerTranslator();
    static bool possible() { return CodeMemory::possible(); }

    // Goes on from where the processor is. False: the next instruction is for the interpreter;
    // true: there is nothing more to do (MixerCore::go).
    bool run(MixerCore& core);
    void forget();  // there is another program

    // A place is translated when it was reached more often than this.
    static inline unsigned patience_by_default = 8;
    unsigned patience = patience_by_default;

    std::uint64_t blocks() const { return blocks_; }
    std::uint64_t ran() const { return ran_; }                  // instructions in translated code
    std::uint64_t handed_over() const { return handed_over_; }  // to the interpreter

private:
    friend class MixerWriter;
    enum class Out : std::uint32_t { Next, Linked, One, Over };

    // Where a program can go: the address, and from bit 12 on which accumulator still gets a product (Quick::late_to).
    struct Place {
        const std::uint8_t* code = nullptr;
        std::uint64_t seen = 0;
    };
    static constexpr std::uint64_t kNever = ~std::uint64_t{0};
    static constexpr unsigned kPlaces = 3 << 12;

    const std::uint8_t* translate(const MixerCore& core, unsigned name);

    CodeMemory memory_;
    std::uint8_t *start_ = nullptr, *at_ = nullptr;  // after the common parts; where there is room
    const std::uint8_t *way_in_ = nullptr, *way_out_ = nullptr;
    std::vector<Place> places_;
    std::uint64_t blocks_ = 0, ran_ = 0, handed_over_ = 0;
};

}  // namespace vitaemu
