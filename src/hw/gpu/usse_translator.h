// Shaders as machine code of the PC. A program that has run a few times is translated: stretches of
// instructions that there are kernels for (usse_eights.cpp) become code that goes over all lanes, eight at a
// time; the others are done one by one in between, as before. What comes out is the same to the last bit, so
// it does not matter which of the threads that draw is the one that translates, and when.
#pragma once

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

#include "cpu/jit/code_memory.h"
#include "hw/gpu/usse.h"

namespace vitaemu {

struct UsseTranslation {
    struct Piece {
        std::uint32_t first = 0, end = 0;  // its instructions
        const std::uint8_t* code[2]{};  // for all lanes, and for those that take part; none: it is one instruction, to
                                        // be done as before
    };
    std::vector<Piece> pieces;            // all instructions, in order
    std::vector<std::uint32_t> piece_of;  // by the number of its first instruction
    bool whole = false;                   // the program is one piece of code, for which no register has to be 0
    std::shared_ptr<const CodeMemory> memory;
};

// How often a program has run, and its translation once it was often enough.
class UsseRuns {
public:
    static inline unsigned patience_by_default = 100;

    // For one more run. None: it is not translated, or cannot be.
    const UsseTranslation* again(const UsseProgram& program);

private:
    std::atomic<const UsseTranslation*> made_ = nullptr;
    std::atomic<unsigned> runs_ = 0;
    unsigned patience_ = patience_by_default;
    std::unique_ptr<const UsseTranslation> kept_;
};

class UsseTranslator {
public:
    static bool possible();
    // None if there is nothing in it that could be translated.
    static std::unique_ptr<const UsseTranslation> translate(const UsseProgram& program);
    // How many programs there were so far, and how many bytes they took.
    struct Made {
        std::uint64_t programs, bytes;
    };
    static Made made();
};

}  // namespace vitaemu
