// Translates the motion chip's program into machine code of the PC. docs/translators.md, "The Cortex-M3".
//
// The interpreter (CortexM3::State::step) stays the reference, and does every instruction that reaches
// a peripheral or a system register, sleeps, returns from an exception or would stop the run. Only what
// is in flash is translated. Registers, flags and memory are where the interpreter has them after every
// instruction; only the counts are in the PC's registers in between.
#pragma once

#include <cstdint>
#include <vector>

#include "cpu/cortexm/cortex_m3_state.h"
#include "cpu/jit/code_memory.h"
#include "cpu/jit/places.h"

namespace vitaemu {

class CortexM3Translator {
public:
    explicit CortexM3Translator(CortexM3::State& cpu);
    static bool possible() { return CodeMemory::possible(); }

    enum class Then {
        Look,  // `left` is used up
        One,   // the next instruction is for the interpreter
        Rest,  // so little is left that all of it is
    };
    // From where the processor is, for `left` cycles, of which there are some: nothing may be due
    // before they are over. Takes from `left` what it used.
    Then run(std::int64_t& left);

    void flash_changed(std::uint32_t address, std::uint32_t size);

    // A place is translated when it was reached more often than this.
    static inline unsigned patience_by_default = 8;
    unsigned patience = patience_by_default;

    std::uint64_t blocks() const { return blocks_; }
    std::uint64_t flushes() const { return flushes_; }
    std::uint64_t ran() const { return ran_; }  // instructions in translated code
    bool translated(std::uint32_t pc) const { return places_.translated(pc); }

private:
    friend class CortexM3Writer;
    enum class Out : std::uint32_t { Next, Linked, Short, One };

    const std::uint8_t* translate(std::uint32_t pc);
    void forget_all();
    void write_common();

    CortexM3::State& cpu_;
    CodeMemory memory_;
    std::uint8_t *start_ = nullptr, *at_ = nullptr;  // after the common parts; where there is room
    const std::uint8_t *way_in_ = nullptr, *way_out_ = nullptr, *indirect_ = nullptr;
    const std::uint8_t* go_ = nullptr;  // where the way in goes to
    std::uint8_t* link_ = nullptr;      // of the jump that came out
    Places<1> places_;
    static constexpr std::uint32_t kPage = 0x400;
    std::vector<bool> page_is_used_;  // of the flash: something was made from it
    std::uint64_t blocks_ = 0, flushes_ = 0, ran_ = 0;
};

}  // namespace vitaemu
