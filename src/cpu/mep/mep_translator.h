// Translates the MeP core's programs into machine code of the PC. docs/hardware/mep.md, "Translated".
//
// The interpreter (MepCpu::run_some) stays the reference, and does what is out of the ordinary:
// whatever is not in plain memory, what changes the code that is running, the end of a turn. Every
// register is where the interpreter has it whenever somebody can look: outside of run(), and at
// every access that reaches a device.
#pragma once

#include <cstdint>
#include <deque>
#include <unordered_map>
#include <vector>

#include "cpu/jit/code_memory.h"
#include "cpu/mep/mep.h"

namespace vitaemu {

class MepTranslator {
public:
    // For cores that have the same bus, and are of the same kind as this one.
    explicit MepTranslator(const MepCpu& like);

    enum class Then : std::uint32_t {
        Go,         // between two instructions; there may be nothing left to do
        Interpret,  // the same, and as many of the next as follow each other are for the interpreter
        InterpretOne,
        Finish,  // the instruction at pc_ is done, but for what run() does after one
    };
    // From where the core is, at most `left` instructions. `left` becomes what is left of them.
    Then run(MepCpu& cpu, std::uint32_t& left);

    // A place is translated when it was reached more often than this.
    static inline unsigned patience_by_default = 8;
    unsigned patience = patience_by_default;

    std::uint64_t blocks() const { return blocks_; }
    std::uint64_t flushes() const { return flushes_; }
    std::uint64_t ran() const { return ran_; }  // instructions in translated code

private:
    friend class MepWriter;
    // What translated code leaves with.
    enum class Out : std::uint32_t { Next, NextLinked, Unlike, Short, One, Finish };

    // One instruction that translated code has the interpreter's function do.
    struct Site {
        MepCpu::Step step;
        MepCpu::VectorPart part;
        std::uint32_t pc = 0, rest = 0;      // how many of the block were not done before it
        const std::uint8_t* code = nullptr;  // the block's, in the host's memory
        std::size_t bytes = 0;
        std::uint32_t loop_end = 1;  // where a repeat block ends when it runs; 1: nowhere here
        bool tail = false;           // the last one of a repeat block
    };
    // 0: the instruction is to be finished by run(). 1: on to the next one. 2: it was finished, and
    // the program goes on where pc_ is.
    static std::uint32_t perform(MepCpu* cpu, const Site* site, std::uint32_t left);
    // The same without 1, for one that translated code left before.
    static std::uint32_t perform_apart(MepCpu* cpu, const Site* site, std::uint32_t left);
    static bool finish(MepCpu& cpu, const Site& site);

    // Where a program can go: pc, and in bit 0 whether the core runs bundles.
    struct Place {
        std::uint32_t name = kNowhere, seen = 0;
        const std::uint8_t* code = nullptr;
    };
    static constexpr std::uint32_t kNowhere = 0xFFFFFFFE;
    static constexpr unsigned kPlaces = 4096;
    static std::uint32_t index(std::uint32_t name) { return ((name >> 9 ^ name) >> 1) & (kPlaces - 1); }
    // The translations of one place: for different code there, and for different ends of a repeat
    // block. Each goes on to the next one if it does not fit.
    struct Versions {
        const std::uint8_t* first = nullptr;
        std::uint8_t* otherwise = nullptr;  // the last one's jump, for set_jump
        unsigned count = 0;
    };
    static constexpr unsigned kMostVersions = 12;
    // With that many at one place everything is forgotten, for what was there first hardly comes
    // back; but not again before so many instructions. Until then the place is interpreted.
    static constexpr std::uint64_t kBetweenFlushes = 5'000'000;

    const std::uint8_t* find(std::uint32_t name);
    const std::uint8_t* translate(MepCpu& cpu, std::uint32_t name);
    void forget_all();
    void write_common(const MepCpu& like);

    CodeMemory memory_;
    std::uint8_t *start_ = nullptr, *at_ = nullptr;  // after the common parts; where there is room
    const std::uint8_t *find_window_ = nullptr, *indirect_ = nullptr;
    std::vector<Place> places_;
    std::unordered_map<std::uint32_t, Versions> versions_;
    std::deque<Site> sites_;
    std::size_t mappings_ = 0;
    std::uint64_t blocks_ = 0, flushes_ = 0;
    std::uint64_t ran_ = 0, flushed_at_ = 0;  // instructions; and how many when everything was forgotten
};

}  // namespace vitaemu
