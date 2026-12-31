// Writes one block of the Allegrex's program: the integer unit, the FPU, memory and the ways out in
// allegrex_translator.cpp, the vector unit in allegrex_vectors.cpp.
#pragma once

#include <cstdint>
#include <deque>
#include <functional>
#include <initializer_list>
#include <vector>

#include "cpu/allegrex/allegrex_translator.h"
#include "cpu/jit/stubs.h"
#include "cpu/jit/x64_emitter.h"

namespace vitaemu {

class AllegrexWriter {
public:
    using Out = AllegrexTranslator::Out;
    using Made = AllegrexTranslator::Made;
    AllegrexWriter(AllegrexTranslator& owner, std::uint32_t name)
        : owner_(owner), cpu_(owner.cpu_), first_(name & ~3u), user_(name & 1), e_(owner.at_, owner.memory_.end()) {}
    Made write();
    const std::uint8_t* entry() const { return entry_; }
    std::uint8_t* end() const { return e_.here(); }
    std::uint32_t size() const { return static_cast<std::uint32_t>(steps_.size()) * 4; }

    // What the PC's registers hold all the time. rbx is the processor.
    static constexpr x64::Reg kLeft = x64::r15;     // cycles that are left at the beginning of the block
    static constexpr x64::Reg kBytes = x64::r12;    // AllegrexTranslator::bytes_
    static constexpr x64::Reg kChanges = x64::r13;  // and changes_
    static constexpr x64::Reg kNumbers = x64::rbp;  // constants, see Numbers
    struct alignas(16) Numbers {
        std::uint32_t ones[4], minus_ones[4], signs[4], magnitudes[4], infinities[4];
        std::uint32_t no_nan[4];                    // all ones but this is the NaN that a result can be
        std::uint32_t odd_signs[4], last_signs[4];  // of elements 1 and 3, of 2 and 3
        std::uint64_t wide_signs[2];
    };
    static const Numbers kValues;

private:
    using Label = x64::Emitter::Label;
    struct Step {
        std::uint32_t op = 0, pc = 0;
        const AllegrexInsn* insn = nullptr;  // nullptr: none
        Allegrex::Exec exec = nullptr;
    };
    // What is certain at this place, however the program got here.
    enum class Prefixes { Unknown, None, Some };
    struct Known {
        bool fpu = false, vfpu = false;  // may be used
        Prefixes prefixes = Prefixes::Unknown;
    };

    // ---- the block
    bool gather();
    static bool is_branch(const Step& s);
    static bool is_likely(const Step& s);
    static bool always_goes(const Step& s);
    static bool ends(const Step& s);  // the interpreter looks around after it
    void emit(const Step& s, std::uint32_t after, bool delay_slot, bool after_is_known = true);
    void branch(std::size_t n);
    void taken(x64::If c, std::size_t n, std::uint32_t to);
    bool native();
    bool native_vector();

    // ---- operands
    x64::Mem at(const void* member) const {
        return {x64::rbx,
                static_cast<std::int32_t>(static_cast<const char*>(member) - reinterpret_cast<const char*>(&cpu_))};
    }
    unsigned rs() const { return op_ >> 21 & 31; }
    unsigned rt() const { return op_ >> 16 & 31; }
    unsigned rd() const { return op_ >> 11 & 31; }
    unsigned sa() const { return op_ >> 6 & 31; }
    std::uint32_t simm() const { return static_cast<std::uint32_t>(static_cast<std::int16_t>(op_)); }
    x64::Mem gpr(unsigned n) const { return at(&cpu_.gpr[n]); }
    x64::Mem fpr(unsigned n) const { return at(&cpu_.fpr[n]); }
    void get(x64::Reg to, unsigned n) {
        if (n) {
            e_.load(to, gpr(n));
        } else {
            e_.mov(to, 0u);
        }
    }
    void put(unsigned n, x64::Reg from) {
        if (n)
            e_.store(gpr(n), from);
    }
    void put(unsigned n, std::uint32_t value) {
        if (n)
            e_.store(gpr(n), value);
    }

    // ---- memory
    void address(std::uint32_t offset) {  // into eax
        get(x64::rax, rs());
        if (offset)
            e_.alu(x64::Alu::Add, x64::rax, offset);
    }
    // eax: an address, of `size` bytes in one page. Where they are is at [rcx + rax] then.
    void reach(unsigned size);
    static constexpr x64::Mem kThere{x64::rcx, 0, x64::rax};
    void load_or_store();
    void part_of_word();

    // ---- integer and FPU
    void product(bool with_sign, int add);
    void divide(bool with_sign);
    void compare_and_set(unsigned to, x64::If c);
    void trap(bool with_number, x64::If c);
    void need_fpu();
    bool fpu();

    // ---- vectors
    struct Term {
        bool minus;
        unsigned s, t;  // products of elements of the two operands
    };
    void need_vfpu();
    bool no_prefixes();  // false: there are some
    x64::Mem single(unsigned reg) const { return at(&cpu_.vfpu.v[reg]); }
    x64::Mem control(unsigned number) const { return at(&cpu_.vfpu.ctrl[number]); }
    void collect(x64::Xmm to, const VfpuSingles& regs, unsigned n);    // changes xmm4 and xmm5; the rest of `to` is 0
    void scatter(const VfpuSingles& regs, unsigned n, x64::Xmm from);  // changes xmm5
    void get_vector(x64::Xmm to, unsigned name, unsigned n);
    void put_vector(unsigned name, unsigned n, x64::Xmm from);
    void no_nan(x64::Xmm x, x64::Xmm spare);  // the one that a result can be
    void broadcast(x64::Xmm to, std::uint32_t value);
    void sum(x64::Xmm to, std::initializer_list<Term> terms, unsigned s, unsigned t, unsigned n);
    void dot(unsigned to, unsigned s, unsigned t, unsigned n, bool homogeneous);
    void wide_matrix(unsigned name, unsigned n);  // its columns into xmm8 to xmm15, as doubles
    void matrix_times(x64::Xmm to, const VfpuSingles& t, unsigned given, unsigned n);  // changes xmm0 to xmm3
    void compare_vectors(unsigned s, unsigned t, unsigned n);
    void store_constant(unsigned to, unsigned n, const std::array<std::uint32_t, 4>& values);
    bool matrices(unsigned d, unsigned s, unsigned t, unsigned n);
    bool vector_moves();
    bool vector_memory();

    // ---- odd cases and ways out
    void otherwise(x64::If c);  // this instruction is for the interpreter's function then
    void call_function(const Step& s, std::uint32_t after, bool delay_slot, bool known);
    void later(std::function<void()> f) { stubs_.add(std::move(f)); }
    void hand_over(unsigned done, std::uint32_t pc);
    void leave(Out why);
    void count(unsigned done) {
        if (done)
            e_.alu(x64::Alu::Sub, kLeft, done);
    }
    void go_to(std::uint32_t pc);

    AllegrexTranslator& owner_;
    Allegrex& cpu_;
    const std::uint32_t first_;
    const bool user_;
    x64::Emitter e_;
    std::vector<Step> steps_;
    bool finished_ = false;   // the last one always goes elsewhere
    bool open_ = false;       // it is one branch whose delay slot nobody has seen yet
    std::uint32_t op_ = 0;    // the instruction that is being written
    std::uint32_t kind_ = 0;  // its row's `match`
    unsigned done_ = 0;       // instructions before it, on the way it is reached
    Known known_;
    Label* odd_ = nullptr;  // where its odd cases go
    bool has_odd_ = false;
    const std::uint8_t* entry_ = nullptr;
    std::deque<Label> labels_;
    Stubs stubs_;
};

}  // namespace vitaemu
