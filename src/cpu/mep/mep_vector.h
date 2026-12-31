// The operations of the vector unit (Ivc2) in the PC's vector instructions, up to SSE4.1.
// See mep_translator.h; what each one does is in ivc2.cpp.
#pragma once

#include <cstdint>
#include <initializer_list>

#include "cpu/jit/x64_emitter.h"
#include "cpu/mep/ivc2.h"

namespace vitaemu {

class VectorWriter {
public:
    // `unit` is where the unit's registers are, from rbx.
    VectorWriter(x64::Emitter& e, std::int32_t unit) : e_(e), unit_(unit) {}
    static bool possible();  // the PC has the instructions

    // Works an operation out, from the registers as they are, but changes none of them: the result
    // waits for commit(). Uses eax, ecx, edx and vector registers. False: it is not one of these,
    // and what was written is to be forgotten. Not for moves from and to the core's registers.
    bool work_out(Ivc2::Slot slot, std::uint32_t insn);
    void commit();  // all that wait, in turn; uses eax
    void forget() {
        waiting_count_ = 0;
        busy_ = 0;
    }
    bool changes_flags() const;  // whether kCc is among what waits

    x64::Mem reg(unsigned n) const { return {x64::rbx, unit_ + static_cast<std::int32_t>(8 * n)}; }
    x64::Mem control(unsigned n) const {
        return {x64::rbx, unit_ + static_cast<std::int32_t>(sizeof Ivc2::reg + 4 * n)};
    }

private:
    using Xmm = x64::Xmm;
    enum class What : std::uint8_t { Register, Control, Add, Four };  // Add: more bits; Four: controls from this one on
    struct Waiting {
        What what;
        std::uint8_t number;
        Xmm value;
    };

    Xmm fresh();
    void only(std::initializer_list<Xmm> needed);  // beside what waits
    void op(std::uint32_t code, Xmm to, Xmm from) { e_.vector(0x66, code, to, from); }
    void op(std::uint32_t code, Xmm to, Xmm from, std::uint8_t number) { e_.vector(0x66, code, to, from, number); }
    Xmm copy(Xmm x);
    Xmm read(unsigned n);
    Xmm zero();
    Xmm ones();
    Xmm every(std::uint32_t v);     // in each of the four words
    Xmm constant(std::uint64_t v);  // in the lower half
    void result(unsigned n, Xmm x) { wait(What::Register, n, x); }
    void wait(What what, unsigned number, Xmm x) {
        waiting_[waiting_count_++] = {what, static_cast<std::uint8_t>(number), x};
    }

    Xmm wide(std::uint32_t code, Xmm x, bool upper);  // widens the lower or the upper half of the register
    void choose(Xmm to, Xmm other, Xmm mask);         // to = mask ? other : to
    Xmm funnel_by(unsigned q, unsigned p, unsigned control);
    Xmm flag_mask();                        // kCc's bits as bytes of ones
    void bits_of(Xmm mask, bool inverted);  // eax = a bit for each byte
    bool compare(unsigned which, unsigned q, unsigned p);
    void limited(Xmm unlike_mask, bool inverted);  // elements of the result that were limited, by bytes
    bool one_operand(unsigned which, unsigned q, unsigned o);
    bool three_operands(unsigned which, unsigned q, unsigned p, unsigned o);
    bool with_immediate(unsigned which, unsigned q, unsigned imm, unsigned o);
    bool shift(unsigned kind, unsigned type, Xmm q, unsigned by, unsigned o);
    bool shift_by(unsigned kind, unsigned type, unsigned q, unsigned p, unsigned o);
    void shift_limited(unsigned type, Xmm q, Xmm shifted, Xmm back, unsigned o);
    bool into_accumulators(unsigned which, unsigned q, unsigned p);
    bool from_accumulators(unsigned q, unsigned p, unsigned o);
    bool products(unsigned kind, unsigned which, unsigned q, unsigned p);
    bool scaled(unsigned type, Xmm q, std::int32_t by, bool accumulate);

    unsigned acc() const { return first_ ? Ivc2::kAcc0 : Ivc2::kAcc1; }
    Xmm acc(unsigned four);                           // 0: the lower four, 1: the upper
    void put(unsigned four, Xmm v, bool accumulate);  // words into four accumulators, which may overflow
    void put_words(unsigned type, Xmm words, bool with_sign, bool accumulate);  // eight or four halfwords
    void overflowed(unsigned four, Xmm mask);

    x64::Emitter& e_;
    std::int32_t unit_;
    bool first_ = false;
    std::uint16_t busy_ = 0;
    Waiting waiting_[16]{};
    unsigned waiting_count_ = 0;
};

}  // namespace vitaemu
