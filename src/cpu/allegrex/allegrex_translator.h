// Translates the Allegrex's program into machine code of the PC. docs/translators.md, "How
// the PSP's program is translated".
//
// The interpreter (Allegrex::step) stays the reference. A block calls its function for an instruction
// that is not written out here, that reaches a device or that turns out to be an odd case, with the
// processor as the interpreter would have it. Registers and memory are where the interpreter has
// them after every instruction; only the count of cycles that are left is in a register of the PC.
#pragma once

#include <cstdint>
#include <deque>
#include <unordered_map>
#include <vector>

#include "cpu/allegrex/allegrex.h"
#include "cpu/jit/code_memory.h"
#include "cpu/jit/places.h"

namespace vitaemu {

class AllegrexTranslator {
public:
    explicit AllegrexTranslator(Allegrex& cpu);
    static bool possible();

    // From where the processor is until something is to be looked at or the time is up (true), or until
    // the next instruction is one for the interpreter (false). Not between a branch and its delay slot.
    bool run();

    // The interpreter forgot what it had decoded there.
    void code_changed(Addr phys, std::uint64_t size);
    void forget_all();

    // A place is translated when it was reached more often than this.
    static inline unsigned patience_by_default = 8;
    unsigned patience = patience_by_default;

    std::uint64_t blocks() const { return blocks_; }
    std::uint64_t flushes() const { return flushes_; }
    std::uint64_t ran() const { return ran_; }        // instructions in translated code
    std::uint64_t called() const { return called_; }  // those of them that the interpreter's functions did
    bool translated(std::uint32_t pc) const { return places_.translated(name(pc)); }

private:
    friend class AllegrexWriter;
    enum class Out : std::uint32_t { Next, Linked, Short, One, Stale, Look };
    // An instruction for the interpreter's function.
    struct Call {
        Allegrex::Exec exec;
        std::uint32_t op, pc;
        std::uint32_t after;     // where the program goes on
        bool delay_slot, known;  // known: `after` is; otherwise pc_ says it already
    };
    static constexpr std::uint32_t kPages = 1u << 17;  // of 4 KiB: all physical addresses

    std::uint32_t name(std::uint32_t pc) const { return pc | (cpu_.user_ ? 1u : 0u); }
    static std::uint32_t call(Allegrex* cpu, std::uint32_t left, const Call* what);
    enum class Made { Yes, NotYet, Never };
    Made translate(std::uint32_t name, const std::uint8_t*& code);
    void look_at_memory();
    void write_common();

    Allegrex& cpu_;
    CodeMemory memory_;
    std::uint8_t *start_ = nullptr, *at_ = nullptr;  // after the common parts; where there is room
    const std::uint8_t *way_in_ = nullptr, *way_out_ = nullptr, *indirect_ = nullptr, *look_ = nullptr;
    const std::uint8_t* go_ = nullptr;   // where the way in goes to
    std::uint8_t* link_ = nullptr;       // of the jump that came out
    std::uint32_t left_ = 0;             // after a call that ends the stay
    std::uint64_t end_ = 0, apart_ = 0;  // the time when nothing is left; the time less the instructions
    Places<2> places_;                   // by address, with bit 0 set for user mode
    std::unordered_map<std::uint32_t, std::uint8_t*> stale_;  // blocks of a program that is gone, which others jump to
    std::deque<Call> calls_;
    // By physical page: where its bytes are, less its address, or 0 if it is not memory; how often a
    // program that was translated changed there; and which lines of 64 bytes something was made from.
    std::vector<std::uint64_t> bytes_ = std::vector<std::uint64_t>(kPages);
    std::vector<std::uint32_t> changes_ = std::vector<std::uint32_t>(kPages);
    std::vector<std::uint64_t> made_from_ = std::vector<std::uint64_t>(kPages);
    std::uint64_t memory_version_ = ~0ull;
    bool changed_ = false;
    std::uint64_t blocks_ = 0, flushes_ = 0, ran_ = 0, called_ = 0;
};

}  // namespace vitaemu
