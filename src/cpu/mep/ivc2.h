// The vector coprocessor of Venezia's cores (Toshiba's IVC2): 32 registers of 64 bits,
// two sets of eight 32-bit accumulators and the operations on bytes, halfwords and
// words packed in a register, element 0 in the lowest bits. docs/hardware/ivc2.md.
//
// An operation comes from one of four places: a 32-bit instruction of the core's own
// mode, or one of the slots of a 64-bit bundle. All of them are brought into one form
// of 28 bits here: [immediate 8][operation 5][q 5][p 5][o 5].
#pragma once

#include <cstdint>

namespace vitaemu {

class Ivc2 {
public:
    enum class Slot {
        P0Short,  // the 20-bit slot beside a 16-bit core instruction
        P0,       // the 28-bit first slot of a bundle without a core instruction
        P1,       // the 28-bit second slot of every bundle; core mode has these too
    };

    // Control registers, as cmovc numbers them.
    static constexpr unsigned kCsar0 = 0, kCc = 1, kCofr0 = 4, kCofr1 = 5, kCofa0 = 6, kCofa1 = 7, kShuffle0 = 8,
                              kCsar1 = 15, kAcc0 = 16, kAcc1 = 24;

    // What an operation changes. The slots of a bundle all see the registers as they were
    // before it, so nothing is changed until every slot has been worked out.
    struct Writes {
        int reg = -1, gpr = -1;
        std::uint64_t value = 0;
        std::uint32_t gpr_value = 0;
        unsigned controls = 0;
        struct {
            unsigned number;
            std::uint32_t value;
        } control[17]{};
        void set_control(unsigned number, std::uint32_t v) { control[controls++] = {number, v}; }
    };

    void reset() { *this = Ivc2{}; }

    // False: the slot has no such operation, or it is one whose meaning is not known.
    bool work_out(Slot slot, std::uint32_t insn, const std::uint32_t* gpr, Writes& out) const;
    void commit(const Writes& writes, std::uint32_t* gpr);

    // The slot and the 28-bit form of a core-mode instruction 1111 .... .... 0111.
    // False: reserved.
    static bool from_core_form(std::uint32_t first, std::uint32_t second, Slot& slot, std::uint32_t& insn);

    std::uint64_t reg[32] = {};
    std::uint32_t control[32] = {};
};

}  // namespace vitaemu
