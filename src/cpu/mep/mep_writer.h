// Writes one translated block. See mep_translator.h.
#pragma once

#include <array>
#include <cstdint>
#include <deque>
#include <functional>
#include <vector>

#include "cpu/jit/x64_emitter.h"
#include "cpu/mep/mep_translator.h"
#include "cpu/mep/mep_vector.h"

namespace vitaemu {

// One for every row of mep_table(), in its order.
enum class MepOp : std::uint16_t {
#define MEP_INSN(name, p0, p1, ...) name,
#include "cpu/mep/mep_insn.inc"
#undef MEP_INSN
};

class MepWriter {
public:
    MepWriter(MepTranslator& owner, const MepCpu& cpu, std::uint32_t name);

    // False: there is nothing to translate where `name` is.
    bool gather();
    // The block, whose first byte is the way in for everybody; `otherwise` becomes the jump for when
    // it does not fit.
    const std::uint8_t* write(std::uint8_t*& otherwise);
    std::uint8_t* end() const { return e_.here(); }

private:
    using Out = MepTranslator::Out;
    using Label = x64::Emitter::Label;

    struct Insn {
        MepCpu::Step step;
        MepCpu::VectorPart part;
        MepOp op = MepOp::syncm;
        std::uint32_t pc = 0;
    };

    // ---- the core's registers in the PC's
    static constexpr unsigned kNobody = 16;
    x64::Reg get(unsigned g);     // its value, to be read
    x64::Reg change(unsigned g);  // its value, to be read and changed
    x64::Reg set(unsigned g);     // to be written: what is in there is something else
    x64::Reg place_for(unsigned g);
    void write_back();  // all that changed; they stay
    void forget();      // after write_back
    struct Changed {
        std::array<x64::Reg, 16> in;
    };
    Changed changed() const;
    void put_back(const Changed& c);

    // ---- where the core's things are, from rbx
    x64::Mem gpr(unsigned n) const { return at(like_.gpr + n); }
    x64::Mem ctrl(unsigned n) const { return at(like_.ctrl + n); }
    x64::Mem vreg(unsigned n) const { return at(like_.vector.reg + n); }
    x64::Mem vctrl(unsigned n) const { return at(like_.vector.control + n); }
    template <class T>
    x64::Mem at(const T* member) const {
        return {x64::rbx, static_cast<std::int32_t>(reinterpret_cast<const char*>(member) -
                                                    reinterpret_cast<const char*>(&like_))};
    }

    // ---- ways out
    void later(std::function<void()> stub) { stubs_.push_back(std::move(stub)); }
    // How things are before this instruction, for as long as nothing changed that it changes.
    struct Before {
        Changed kept;
        std::uint32_t rest, access;
        std::size_t insn;
        bool tail;
    };
    Before before_this() const { return {changed(), rest(), access_, now_, in_tail_}; }
    // Has the interpreter's function do the instruction from there on, and leaves the block:
    // under a condition, or at once.
    void hand_over(x64::If c);
    void hand_over_now(const Before& b);
    void leave(Out why);
    void note_access() { note_access(access_); }
    void note_access(std::uint32_t access);
    // To a place that is known: the jump is set when that place is translated.
    void go_to(std::uint32_t name);
    // To the place whose name is in eax.
    void go_to_eax();
    // Under a condition out of the block to a place, after this instruction.
    void go_to_if(x64::If c, std::uint32_t name);
    void add_to_left(std::uint32_t n);

    // ---- instructions
    void one(std::size_t n);
    bool natively(const Insn& i);
    bool bundle(const Insn& i);
    bool vector_insn(Ivc2::Slot slot, std::uint32_t first, std::uint32_t second, const Insn* beside);
    // A move between the core's registers and the vector unit's.
    void vector_move(std::uint32_t insn);
    bool core_insn(const Insn& i);
    bool control_flow(const Insn& i);
    bool memory_insn(const Insn& i);
    bool vector_memory(const Insn& i);
    void by_function(const Insn& i);
    // The call of one of the translator's functions; the flags are those of its result.
    void perform(const Insn& i, std::uint32_t rest, bool tail, const void* function);
    void go_on(const Insn& i, std::uint32_t rest);  // where pc_ is
    void leave_unfinished(std::uint32_t rest);
    static bool ends(const Insn& i);  // nothing follows it in the block
    // rdx becomes where rm + disp is in the host's memory, or the instruction is handed over.
    void reach(unsigned rm, std::int32_t disp, unsigned size, bool to_write);
    void reach_eax(unsigned size, bool to_write);
    void load(x64::Reg to, unsigned size, bool with_sign);
    void store(unsigned size, x64::Reg from);
    void set_flag(x64::If c, unsigned g);  // the register g = whether
    void set_hi_lo(bool to_register, unsigned n);
    void product(bool with_sign, unsigned n, unsigned m);

    std::uint32_t mode() const { return name_ & 1; }
    std::uint32_t target(std::uint32_t pc) const { return mode() ? (pc & ~7u) | 1 : pc & ~1u; }
    std::uint32_t rest() const { return count_ - static_cast<std::uint32_t>(now_); }  // with this one

    MepTranslator& owner_;
    const MepCpu& like_;
    std::uint32_t name_, pc_;
    x64::Emitter e_;
    VectorWriter vector_;
    std::vector<Insn> insns_;
    std::uint32_t count_ = 0;
    std::size_t now_ = 0;
    const std::uint8_t* code_ = nullptr;  // the 8 bytes the block begins in, in the host's memory
    std::vector<std::uint64_t> words_;    // from there on
    std::uint32_t loop_end_ = 1;          // $rpe, if the block it ends ends in here
    std::uint32_t length_ = 0;            // bytes of instructions
    bool has_tail_ = false;
    std::uint32_t access_ = 1;  // of this block's instructions: the last that reached plain memory
    bool in_tail_ = false;
    Label body_;
    std::deque<std::function<void()>> stubs_;  // some add others
    std::deque<Label> labels_;                 // theirs

    struct Homes {
        std::array<x64::Reg, 16> in{};  // by the core's register, or none
        std::uint16_t dirty = 0;
        std::array<std::uint8_t, 16> who{};  // by the PC's
        std::array<std::uint32_t, 16> used{};
        std::uint32_t clock = 0;
        std::uint16_t locked = 0;  // by the PC's: needed by this instruction
    } homes_;
};

}  // namespace vitaemu
