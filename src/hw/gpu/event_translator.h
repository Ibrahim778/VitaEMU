// Translates the GPU's own control program, the microkernel, into machine code of the PC.
// docs/translators.md, "How the GPU's control program is translated".
//
// The interpreter (EventCore::step) stays the reference. It does what is not written out here, and everything
// after which a task may not go on: its end, a lock that is taken, a write whose time has not come.
#pragma once

#include <cstdint>
#include <deque>
#include <vector>

#include "cpu/jit/code_memory.h"
#include "cpu/jit/places.h"
#include "hw/gpu/event_core.h"

namespace vitaemu {

class EventTranslator {
public:
    explicit EventTranslator(EventCore& core);
    static bool possible() { return CodeMemory::possible(); }

    // Does as many of the task's next instructions as it can, and no more than `most`. How many that were;
    // 0: the next one is for the interpreter. Throws what the GPU's memory and registers throw.
    std::uint64_t run(EventCore::Task& task, std::uint64_t most);
    void forget_all();

    // A place is translated when it was reached more often than this.
    static inline unsigned patience_by_default = 8;
    unsigned patience = patience_by_default;

    std::uint64_t blocks() const { return made_; }
    std::uint64_t ran() const { return ran_; }  // instructions in translated code

private:
    friend class EventWriter;
    enum class Out : std::uint32_t { Next, Linked, Short, One, Stale };
    struct Block {
        std::uint32_t address = 0;         // of its first instruction
        std::vector<std::uint64_t> words;  // what it was made from
        std::uint64_t checked = 0;         // the epoch in which that was last seen in memory
    };
    static constexpr unsigned kAtBits =
        20;  // of an instruction's number; above them in a place's name is which base it counts from

    const std::uint8_t* code_at(std::uint32_t address);  // nullptr: nothing there
    const std::uint8_t* translate(std::uint32_t name, std::uint32_t base);
    void write_common();

    // What translated code calls. `left`: how many instructions there are to go, this one included
    static std::uint32_t check(EventTranslator* t, Block* block);
    static std::uint32_t word(EventTranslator* t, std::uint32_t left, std::uint32_t at);
    static void set_word(EventTranslator* t, std::uint32_t left, std::uint32_t at, std::uint32_t value);
    static std::uint32_t read_register(EventTranslator* t, std::uint32_t left, std::uint32_t offset);
    static std::uint32_t write_register(EventTranslator* t, std::uint32_t left, std::uint32_t offset,
                                        std::uint32_t value);  // 0: not yet
    static void step(EventTranslator* t, std::uint32_t left, EventCore::Task* task);

    EventCore& core_;
    CodeMemory memory_;
    Places<0> places_;
    std::deque<Block> blocks_;
    std::vector<std::uint32_t> bases_;
    std::unordered_map<std::uint32_t, std::uint8_t*>
        stale_;  // blocks whose code has changed, to be sent on to what takes their place
    // Goes up whenever memory may have changed: then each block looks at its words again before it runs.
    std::uint64_t epoch_ = 1;
    std::uint64_t until_ = 0;                               // what the core's count is when none are left
    std::uint32_t *primary_ = nullptr, *shared_ = nullptr;  // of the task at hand, as its instructions name them
    const std::uint8_t *go_ = nullptr, *way_in_ = nullptr, *indirect_ = nullptr;
    std::uint8_t *link_ = nullptr, *at_ = nullptr, *start_ = nullptr;
    std::uint64_t made_ = 0, ran_ = 0;
};

}  // namespace vitaemu
