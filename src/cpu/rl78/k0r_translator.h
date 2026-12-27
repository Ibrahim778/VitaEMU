// Translates the syscon's program into machine code of the PC. docs/translators.md, "The 78K0R".
//
// The interpreter (K0rCpu::step) stays the reference, and does every instruction that reaches a
// register of the chip, or would stop the run. Registers and memory are where the interpreter has
// them after every instruction; only PSW and the counts are in the PC's registers in between.
#pragma once

#include <cstdint>
#include <unordered_map>
#include <vector>

#include "common/bytes.h"
#include "cpu/jit/code_memory.h"
#include "cpu/rl78/k0r.h"

namespace vitaemu {

class K0rTranslator {
public:
    explicit K0rTranslator(const K0rCpu& cpu);
    static bool possible();

    enum class Then {
        Look,  // between two instructions: run() looks at everything again
        One,   // the next instruction is for the interpreter
        Rest,  // so little is left that all of it is
    };
    // From where the processor is, for `left` clocks, of which there are some. No interrupt may be
    // due, nor held back only by hold_.
    Then run(K0rCpu& cpu, std::int64_t& left);

    // Somebody may have written the flash: what was translated from other bytes is forgotten.
    void look_at_flash();

    // A place is translated when it was reached more often than this.
    static inline unsigned patience_by_default = 8;
    unsigned patience = patience_by_default;

    std::uint64_t blocks() const { return blocks_; }
    std::uint64_t flushes() const { return flushes_; }
    std::uint64_t ran() const { return ran_; }  // instructions in translated code
    bool translated(std::uint32_t pc, std::uint8_t psw) const {  // what begins there
        const auto it = codes_.find(pc | bank(psw) << 20);
        return it != codes_.end() && it->second;
    }

private:
    friend class K0rWriter;
    enum class Out : std::uint32_t { Next, Linked, Short, One, Look };

    // Where a program can go: pc, and from bit 20 on the register bank.
    struct Place {
        std::uint32_t name = kNowhere, seen = 0;
        const std::uint8_t* code = nullptr;
    };
    static constexpr std::uint32_t kNowhere = 0xFFFFFFFF, kNever = 0xFFFFFFFF;
    static constexpr unsigned kPlaces = 4096;
    static std::uint32_t index(std::uint32_t name) { return (name >> 11 ^ name) & (kPlaces - 1); }
    static std::uint32_t bank(std::uint8_t psw) { return (psw >> 3 & 1u) | (psw >> 4 & 2u); }

    Place& find(std::uint32_t name);
    const std::uint8_t* translate(const K0rCpu& cpu, std::uint32_t name);
    void forget_all();
    void write_common(const K0rCpu& cpu);
    void made_from(std::uint32_t address, unsigned size);  // bytes of the flash

    CodeMemory memory_;
    std::uint8_t *start_ = nullptr, *at_ = nullptr;  // after the common parts; where there is room
    const std::uint8_t *way_in_ = nullptr, *way_out_ = nullptr, *indirect_ = nullptr;
    std::vector<Place> places_;
    std::unordered_map<std::uint32_t, const std::uint8_t*> codes_;  // nullptr: not to be translated
    ByteSpan flash_;
    static constexpr std::uint32_t kPage = 0x400;
    Bytes copy_;                     // of the flash, page by page, as it was when something was made from it
    std::vector<bool> page_is_used_;
    std::uint64_t blocks_ = 0, flushes_ = 0, ran_ = 0;
};

}  // namespace vitaemu
