// The Emitter of x64_emitter.h for a PC with an ARM64 processor (with FEAT_FlagM2: Apple's, among others). The
// translators go on thinking in x86-64's registers, instructions and flags; each is written here as what does the same.
//
// Registers: the first four arguments of a function are where Windows has them, so rcx, rdx, r8 and r9 are x0 to x3;
// those that a function leaves alone are such ones here too. x11 to x17 and v16 to v31 are this class's own. A stack
// that calls inside translated code need is x27, for the real one only takes 16 bytes at a time.
//
// Flags: an instruction that sets them does so at once where ARM64 has a form of it that does, and otherwise only when
// somebody asks. ARM64's carry is the opposite of x86-64's after a subtraction; `carry_` knows how it is now. What the
// flags say does not go through a label: asking there is an error (std::logic_error), and so is asking for one that is
// not to be had. It does go through ret().
#pragma once

#include <bit>

namespace vitaemu::x64 {

namespace arm64 {
// Translated code is written at another address than it runs at: how far that is, or 0 for any other memory.
std::ptrdiff_t written_at(const std::uint8_t* code);
void changed(const std::uint8_t* from, const std::uint8_t* to);  // before it runs
constexpr std::uint8_t kHost[16] = {8, 0, 1, 19, 27, 20, 21, 22, 2, 3, 9, 10, 23, 24, 25, 26};
}  // namespace arm64

class Emitter {
public:
    struct OutOfRoom : std::runtime_error {
        OutOfRoom() : std::runtime_error("no room for translated code") {}
    };
    Emitter(std::uint8_t* at, std::uint8_t* end) : at_(at), end_(end), first_(at), apart_(arm64::written_at(at)) {}
    Emitter(const Emitter&) = default;
    Emitter& operator=(const Emitter&) = default;
    ~Emitter() {
        if (apart_ && at_ != first_)
            arm64::changed(first_, at_);
    }

    std::uint8_t* here() const { return at_; }

    // ---- moves
    void mov(Reg to, Reg from) {
        if (to != from) {
            change(to);
            insn(0x2A0003E0 | h(from) << 16 | h(to));
        }
    }
    void mov64(Reg to, Reg from) {
        if (to != from) {
            change(to);
            insn(0xAA0003E0 | h(from) << 16 | h(to));
        }
    }
    void mov(Reg to, std::uint32_t v) {
        change(to);
        number(false, h(to), v);
    }
    void keep(Reg to, std::uint32_t v) { mov(to, v); }
    void mov64(Reg to, std::uint64_t v) {
        change(to);
        number(true, h(to), v);
    }
    void address(Reg to, const void* p) { mov64(to, reinterpret_cast<std::uint64_t>(p)); }
    void load(Reg to, Mem m) {
        change(to);
        access(0xB9400000, h(to), m, 2);
    }
    void load64(Reg to, Mem m) {
        change(to);
        access(0xF9400000, h(to), m, 3);
    }
    void load8(Reg to, Mem m) {
        change(to);
        access(0x39400000, h(to), m, 0);
    }
    void load16(Reg to, Mem m) {
        change(to);
        access(0x79400000, h(to), m, 1);
    }
    void load8s(Reg to, Mem m) {
        change(to);
        access(0x39C00000, h(to), m, 0);
    }
    void load16s(Reg to, Mem m) {
        change(to);
        access(0x79C00000, h(to), m, 1);
    }
    void load32s(Reg to, Mem m) {
        change(to);
        access(0xB9800000, h(to), m, 2);
    }
    void store(Mem m, Reg from) { access(0xB9000000, h(from), m, 2); }
    void store64(Mem m, Reg from) { access(0xF9000000, h(from), m, 3); }
    void store16(Mem m, Reg from) { access(0x79000000, h(from), m, 1); }
    void store8(Mem m, Reg from) { access(0x39000000, h(from), m, 0); }
    void store(Mem m, std::uint32_t v) { access(0xB9000000, v ? (number(false, kValue, v), kValue) : kZero, m, 2); }
    void store8(Mem m, std::uint8_t v) { access(0x39000000, v ? (number(false, kValue, v), kValue) : kZero, m, 0); }
    void lea(Reg to, Mem m) {
        change(to);
        sum(false, h(to), m);
    }
    void lea64(Reg to, Mem m) {
        change(to);
        sum(true, h(to), m);
    }
    void zero8(Reg to, Reg from) {
        change(to);
        insn(0x53001C00 | h(from) << 5 | h(to));
    }
    void zero16(Reg to, Reg from) {
        change(to);
        insn(0x53003C00 | h(from) << 5 | h(to));
    }
    void sign8(Reg to, Reg from) {
        change(to);
        insn(0x13001C00 | h(from) << 5 | h(to));
    }
    void sign16(Reg to, Reg from) {
        change(to);
        insn(0x13003C00 | h(from) << 5 | h(to));
    }
    void sign32(Reg to, Reg from) {
        change(to);
        insn(0x93407C00 | h(from) << 5 | h(to));
    }
    void swap(Reg a, Reg b) {
        change(a);
        change(b);
        insn(0x2A0003E0 | h(a) << 16 | kValue);
        insn(0x2A0003E0 | h(b) << 16 | h(a));
        insn(0x2A0003E0 | kValue << 16 | h(b));
    }

    // ---- arithmetic
    void alu(Alu op, Reg to, Reg from) { alu_registers(false, op, h(to), h(from)); }
    void alu64(Alu op, Reg to, Reg from) { alu_registers(true, op, h(to), h(from)); }
    void alu(Alu op, Reg to, Mem m) {
        access(0xB9400000, kValue, m, 2);
        alu_registers(false, op, h(to), kValue);
    }
    void alu64(Alu op, Reg to, Mem m) {
        access(0xF9400000, kValue, m, 3);
        alu_registers(true, op, h(to), kValue);
    }
    void alu(Alu op, Reg to, std::uint32_t v) { alu_number(false, op, h(to), v); }
    void alu64(Alu op, Reg to, std::int32_t v) {
        alu_number(true, op, h(to), static_cast<std::uint64_t>(std::int64_t{v}));
    }
    void alu(Alu op, Mem m, Reg from) {
        in_memory(op, m, [&] { alu_registers(false, op, kResult, h(from)); });
    }
    void alu(Alu op, Mem m, std::uint32_t v) {
        in_memory(op, m, [&] { alu_number(false, op, kResult, v); });
    }
    void alu8(Alu op, Reg to, Reg from) {
        insn(0x53001C00 | h(from) << 5 | kNumber);
        alu_small(op, h(to), 7);
    }
    void alu8(Alu op, Reg to, std::uint32_t v) {
        number(false, kNumber, v & 0xFF);
        alu_small(op, h(to), 7);
    }
    void alu16(Alu op, Reg to, Reg from) {
        insn(0x53003C00 | h(from) << 5 | kNumber);
        alu_small(op, h(to), 15);
    }
    void bit_test(Reg r, unsigned bit) {
        insn(0xBA000400 | ((bit - 1) & 63) << 15 | h(r) << 5 | 2);
        later_ = Later::Nothing;
        known_ = false;
        carry_ = Carry::Same;
    }
    void flags_into_eax(std::uint32_t wanted = 0xFF) {
        if (later_ != Later::Small)
            throw std::logic_error("Emitter: these flags are only there after alu8 and alu16");
        const unsigned eax = h(rax);
        number(false, eax, 2);
        if (wanted & 0x01) {
            insn(0x53000000 | (small_ + 1) << 16 | (small_ + 1) << 10 | kSmall << 5 | kValue);  // ubfx
            insn(0x2A000000 | kValue << 16 | eax << 5 | eax);
        }
        if (wanted & 0x04) {
            for (unsigned by : {4u, 2u, 1u})
                insn(0x4A400000 | (by == 4 ? kSmall : kValue) << 16 | by << 10 | (by == 4 ? kSmall : kValue) << 5 |
                     kValue);
            insn(0x2A200000 | kValue << 16 | kZero << 5 | kValue);  // mvn
            insn(0x531E0000 | kValue << 5 | kValue);                // ubfiz: one bit, to 2
            insn(0x2A000000 | kValue << 16 | eax << 5 | eax);
        }
        if (wanted & 0x10) {
            insn(0x4A000000 | kSmall << 16 | kUnlike << 5 | kUnlike);
            insn(0x121C0000 | kUnlike << 5 | kUnlike);  // and 0x10
            insn(0x2A000000 | kUnlike << 16 | eax << 5 | eax);
        }
        if (wanted & 0x40) {
            settle_small();
            insn(0x1A9F07E0 | 1u << 12 | kValue);  // cset eq
            insn(0x2A000000 | kValue << 16 | 6u << 10 | eax << 5 | eax);
        }
        if (wanted & 0x80) {
            insn(0x53000000 | small_ << 16 | small_ << 10 | kSmall << 5 | kValue);
            insn(0x2A000000 | kValue << 16 | 7u << 10 | eax << 5 | eax);
        }
        forget_flags();
    }
    void test(Reg a, Reg b) { test_registers(false, a, b); }
    void test64(Reg a, Reg b) { test_registers(true, a, b); }
    void test(Reg a, std::uint32_t v) { test_number(h(a), v); }
    void test(Mem m, std::uint32_t v) {
        access(0xB9400000, kValue, m, 2);
        test_number(kValue, v);
    }
    void neg(Reg r) {
        insn(0x6B0003E0 | h(r) << 16 | h(r));
        set_flags(Carry::Opposite);
    }
    void neg64(Reg r) {
        insn(0xEB0003E0 | h(r) << 16 | h(r));
        set_flags(Carry::Opposite);
    }
    void invert(Reg r) {
        change(r);
        insn(0x2A2003E0 | h(r) << 16 | h(r));
    }
    void imul(Reg to, Reg from) {
        insn(0x1B007C00 | h(from) << 16 | h(to) << 5 | h(to));
        forget_flags();
    }
    void imul64(Reg to, Reg from) {
        insn(0x9B007C00 | h(from) << 16 | h(to) << 5 | h(to));
        forget_flags();
    }
    void mul64(Reg by) {
        insn(0x9BC07C00 | h(by) << 16 | h(rax) << 5 | kValue);
        insn(0x9B007C00 | h(by) << 16 | h(rax) << 5 | h(rax));
        insn(0xAA0003E0 | kValue << 16 | h(rdx));
        forget_flags();
    }
    // What x86-64 refuses, a division by 0 or a result that does not fit, does something else here.
    void divide(Reg by) {
        insn(0x2A0003E0 | h(by) << 16 | kPlace);
        divide(0x9AC00800);
    }
    void divide_signed(Reg by) {
        insn(0x93407C00 | h(by) << 5 | kPlace);
        divide(0x9AC00C00);
    }
    void sign_into_edx() {
        change(rdx);
        insn(0x131F7C00 | h(rax) << 5 | h(rdx));
    }
    void shift(Shift op, Reg r, unsigned by) { shift_by(false, op, h(r), by); }
    void shift64(Shift op, Reg r, unsigned by) { shift_by(true, op, h(r), by); }
    void shift_cl(Shift op, Reg r) { shift_by_cl(false, op, h(r)); }
    void shift64_cl(Shift op, Reg r) { shift_by_cl(true, op, h(r)); }
    void shift_in_cl(Reg r, Reg from) {
        insn(0x2A2003E0 | h(rcx) << 16 | kNumber);  // 63 - cl, of which the lowest six bits count
        insn(0xD341FC00 | h(from) << 5 | kValue);   // from >> 1
        insn(0x9AC02400 | kNumber << 16 | kValue << 5 | kValue);
        insn(0x9AC02000 | h(rcx) << 16 | h(r) << 5 | h(r));
        insn(0xAA000000 | kValue << 16 | h(r) << 5 | h(r));
        forget_flags();
    }
    void highest_bit(Reg to, Reg from) {
        insn(0x7100001F | h(from) << 5);
        set_flags(Carry::Unknown);
        insn(0x5AC01000 | h(from) << 5 | kValue);
        insn(0x52001000 | kValue << 5 | kValue);                          // eor 31
        insn(0x9A800000 | h(to) << 16 | 1u << 12 | kValue << 5 | h(to));  // csel ne
    }
    void set(If c, Reg r) {
        const unsigned cond = condition(c);
        insn(0x1A9F07E0 | (cond ^ 1) << 12 | kValue);
        insn(0x33001C00 | kValue << 5 | h(r));
    }
    void move_if(If c, Reg to, Reg from) {
        const unsigned cond = condition(c);
        insn(0x1A800000 | h(to) << 16 | cond << 12 | h(from) << 5 | h(to));
    }
    void carry_on() {
        insn(0x2B1F03FF);
        set_flags(Carry::Opposite);
    }

    // ---- control
    void ret() {
        if (later_ != Later::Nothing || known_)
            want(Carry::Opposite);
        insn(0xF8408400 | kStack << 5 | 30);
        insn(0xD65F03C0);
    }
    void jump(Reg r) { insn(0xD61F0000 | h(r) << 5); }
    void jump(Mem m) {
        access(0xF9400000, kValue, m, 3);
        insn(0xD61F0000 | kValue << 5);
    }
    void trap() { insn(0xD4200000); }

    struct Label {
        std::uint8_t* at = nullptr;
        std::vector<std::uint8_t*> waiting;  // the jumps
    };
    void bind(Label& l) {
        forget_flags();
        l.at = at_;
        for (std::uint8_t* n : l.waiting)
            put_jump(n, at_, apart_);
        l.waiting.clear();
    }
    // The result is the jump: for set_jump.
    std::uint8_t* jump(Label& l) { return distance(0x14000000, l); }
    std::uint8_t* jump(If c, Label& l) { return distance(conditional(c), l); }
    std::uint8_t* call(Label& l) {
        save_way_back();
        return called(distance(0x94000000, l));
    }
    std::uint8_t* jump_to(const std::uint8_t* to) { return distance(0x14000000, to); }
    std::uint8_t* jump_to(If c, const std::uint8_t* to) {
        const std::uint32_t over = conditional(c) ^ (later_ == Later::Nothing ? 1u : 1u << 24);  // the opposite
        insn(over | 2u << 5);
        return distance(0x14000000, to);
    }
    std::uint8_t* call_to(const std::uint8_t* to) {
        save_way_back();
        return called(distance(0x94000000, to));
    }
    std::uint8_t* jump_next() { return distance(0x14000000, at_ + 4); }
    static void set_jump(std::uint8_t* jump, const std::uint8_t* to) {
        put_jump(jump, to, arm64::written_at(jump));
        arm64::changed(jump, jump + 4);
    }
    // cmp with a number that set_number() says later.
    std::uint8_t* compare_later(Reg r) {
        std::uint8_t* const n = at_;
        insn(0x52800000 | kNumber);
        insn(0x72A00000 | kNumber);
        alu_registers(false, Alu::Cmp, h(r), kNumber);
        return n;
    }
    void set_number(std::uint8_t* n, std::uint32_t v) {
        for (unsigned half = 0; half < 2; half++) {
            const std::uint32_t code = (half ? 0x72A00000 : 0x52800000) | (v >> 16 * half & 0xFFFF) << 5 | kNumber;
            std::memcpy(n + apart_ + 4 * half, &code, 4);
        }
    }
    // Any function of the program; it may change what the calling convention lets it, and every vector register.
    void call(const void* function) {
        number(true, kValue, reinterpret_cast<std::uint64_t>(function));
        insn(0xD63F0000 | kValue << 5);
        insn(0xAA0003E0 | 0u << 16 | h(rax));
        forget_flags();
    }

    // ---- vectors: those of x86-64's instructions that the translators use, by their numbers
    void vector(std::uint8_t prefix, std::uint32_t op, Xmm to, Xmm from) {
        if (points(prefix, op, to, from))
            return;
        const auto three = [&](std::uint32_t code, unsigned size) {
            insn(code | size << 22 | v(from) << 16 | v(to) << 5 | v(to));
        };
        const auto two = [&](std::uint32_t code, unsigned size) { insn(code | size << 22 | v(from) << 5 | v(to)); };
        const auto widen = [&](std::uint32_t code, unsigned size) {
            insn(code | (8u << size) << 16 | v(from) << 5 | v(to));
        };
        const auto narrow = [&](std::uint32_t lower, unsigned size) {
            insn(lower | size << 22 | v(to) << 5 | 16);
            insn(lower | 0x40000000 | size << 22 | v(from) << 5 | 16);
            vector_copy(v(to), 16);
        };
        const auto product = [&](std::uint32_t code) {  // of the lower halves of 64 bits
            insn(0x0EA12800 | v(to) << 5 | 16);
            insn(0x0EA12800 | v(from) << 5 | 17);
            insn(code | 17u << 16 | 16u << 5 | v(to));
        };
        switch (op) {
        case 0x0FFC:
        case 0x0FFD:
        case 0x0FFE: return three(0x4E208400, op - 0x0FFC);  // padd
        case 0x0FD4: return three(0x4E208400, 3);
        case 0x0FF8:
        case 0x0FF9:
        case 0x0FFA:
        case 0x0FFB: return three(0x6E208400, op - 0x0FF8);  // psub
        case 0x0FED: return three(0x4E200C00, 1);
        case 0x0FE9: return three(0x4E202C00, 1);
        case 0x0FD8: return three(0x6E202C00, 0);
        case 0x0FDB: return three(0x4E201C00, 0);
        case 0x0FDF: insn(0x4E601C00 | v(to) << 16 | v(from) << 5 | v(to)); return;  // from & ~to
        case 0x0FEB: return three(0x4E201C00, 2);
        case 0x0FEF: return three(0x6E201C00, 0);
        case 0x0FE0: return three(0x6E201400, 0);
        case 0x0FE3: return three(0x6E201400, 1);
        case 0x0F3801: return three(0x4E20BC00, 1);
        case 0x0F3802: return three(0x4E20BC00, 2);
        case 0x0F3804:  // bytes without a sign times bytes with one, two sums each
            for (unsigned upper : {0u, 0x40000000u}) {
                const unsigned at = upper ? 18 : 16;
                insn(0x2F08A400 | upper | v(to) << 5 | at);
                insn(0x0F08A400 | upper | v(from) << 5 | (at + 1));
                insn(0x4E609C00 | (at + 1) << 16 | at << 5 | at);
            }
            insn(0x4E401800 | 18u << 16 | 16u << 5 | 17);
            insn(0x4E405800 | 18u << 16 | 16u << 5 | 19);
            insn(0x4E600C00 | 19u << 16 | 17u << 5 | v(to));
            return;
        case 0x0FDE: return three(0x6E206400, 0);
        case 0x0FDA: return three(0x6E206C00, 0);
        case 0x0FEE: return three(0x4E206400, 1);
        case 0x0FEA: return three(0x4E206C00, 1);
        case 0x0F383C: return three(0x4E206400, 0);
        case 0x0F3838: return three(0x4E206C00, 0);
        case 0x0F383F: return three(0x6E206400, 2);
        case 0x0F383B: return three(0x6E206C00, 2);
        case 0x0F383D: return three(0x4E206400, 2);
        case 0x0F3839: return three(0x4E206C00, 2);
        case 0x0F74:
        case 0x0F75:
        case 0x0F76: return three(0x6E208C00, op - 0x0F74);
        case 0x0F3829: return three(0x6E208C00, 3);
        case 0x0F64:
        case 0x0F65:
        case 0x0F66: return three(0x4E203400, op - 0x0F64);
        case 0x0F60:
        case 0x0F61:
        case 0x0F62: return three(0x4E003800, op - 0x0F60);
        case 0x0F6C: return three(0x4E003800, 3);
        case 0x0F68:
        case 0x0F69:
        case 0x0F6A: return three(0x4E007800, op - 0x0F68);
        case 0x0F6D: return three(0x4E007800, 3);
        case 0x0F63: return narrow(0x0E214800, 0);
        case 0x0F67: return narrow(0x2E212800, 0);
        case 0x0F6B: return narrow(0x0E214800, 1);
        case 0x0F382B: return narrow(0x2E212800, 1);
        case 0x0F3800:              // from an index with its highest bit comes 0, and so it does from one over 15
            insn(0x4F04E5E0 | 16);  // movi 0x8F
            insn(0x4E201C00 | 16u << 16 | v(from) << 5 | 16);
            insn(0x4E000000 | 16u << 16 | v(to) << 5 | v(to));
            return;
        case 0x0F381C:
        case 0x0F381D:
        case 0x0F381E: return two(0x4E20B800, op - 0x0F381C);
        case 0x0F3820: return widen(0x0F00A400, 0);
        case 0x0F3823: return widen(0x0F00A400, 1);
        case 0x0F3825: return widen(0x0F00A400, 2);
        case 0x0F3830: return widen(0x2F00A400, 0);
        case 0x0F3833: return widen(0x2F00A400, 1);
        case 0x0F3835: return widen(0x2F00A400, 2);
        case 0x0FD5: return three(0x4E209C00, 1);
        case 0x0F3840: return three(0x4E209C00, 2);
        case 0x0FE5:
            insn(0x0E60C000 | v(from) << 16 | v(to) << 5 | 16);
            insn(0x4E60C000 | v(from) << 16 | v(to) << 5 | 17);
            insn(0x4E405800 | 17u << 16 | 16u << 5 | v(to));
            return;
        case 0x0F3828: return product(0x0EA0C000);
        case 0x0FF4: return product(0x2EA0C000);
        case 0x0FD1:
        case 0x0FD2:
        case 0x0FD3: return shift_by_vector(0x6E204400, op - 0x0FD0, true, to, from);
        case 0x0FE1:
        case 0x0FE2: return shift_by_vector(0x4E204400, op - 0x0FE0, true, to, from);
        case 0x0FF1:
        case 0x0FF2:
        case 0x0FF3: return shift_by_vector(0x6E204400, op - 0x0FF0, false, to, from);
        default: throw std::logic_error("Emitter: a vector instruction that is not here");
        }
    }
    void vector(std::uint8_t prefix, std::uint32_t op, Xmm to, Xmm from, std::uint8_t number) {
        const bool words = prefix == 0x66;
        if (prefix == 0 && op == 0x0FC2)
            return compare(to, from, number);
        if (prefix == 0 && op == 0x0FC6) {
            vector_copy(16, v(to));
            vector_copy(17, v(from));
            for (unsigned n = 0; n < 4; n++)
                insn(0x6E000400 | (n << 3 | 4) << 16 | (number >> 2 * n & 3) << 13 | (n < 2 ? 16u : 17u) << 5 | v(to));
            return;
        }
        if (op != 0x0F70 || (!words && prefix != 0xF2))
            throw std::logic_error("Emitter: a vector instruction that is not here");
        if (words && number % 0x55 == 0) {
            insn(0x4E000400 | ((number & 3u) << 3 | 4) << 16 | v(from) << 5 | v(to));  // dup
            return;
        }
        vector_copy(16, v(from));
        for (unsigned n = 0; n < 4; n++) {
            const unsigned k = number >> 2 * n & 3;
            if (k != n) {
                insn(0x6E000400 | (words ? n << 3 | 4 : n << 2 | 2) << 16 | (words ? k << 2 : k << 1) << 11 |
                     v(from) << 5 | 16);
            }
        }
        vector_copy(v(to), 16);
    }
    void vector(std::uint8_t prefix, std::uint32_t op, Xmm to, Mem m) {
        if (prefix == 0x66 && op == 0x0F6E)
            return access(0xBD400000, v(to), m, 2);
        if (prefix == 0x66 && op == 0x0F7E)
            return access(0xBD000000, v(to), m, 2);
        if (prefix == 0xF3 && op == 0x0F10)
            return access(0xBD400000, v(to), m, 2);
        if (prefix == 0xF3 && op == 0x0F11)
            return access(0xBD000000, v(to), m, 2);
        if (prefix == 0xF3 || (prefix == 0 && op == 0x0F2E))
            access(0xBD400000, 20, m, 2);
        else if (prefix == 0xF2)
            access(0xFD400000, 20, m, 3);
        else
            access(0x3DC00000, 20, m, 4);
        vector(prefix, op, to, static_cast<Xmm>(20));
    }
    void vector_shift(std::uint8_t op, unsigned which, Xmm r, std::uint8_t by) {
        const unsigned bits = 16u << (op - 0x71);
        const auto nothing = [&] { insn(0x6E201C00 | v(r) << 16 | v(r) << 5 | v(r)); };
        if (which == 3 || which == 7) {  // by bytes
            if (by > 15)
                return nothing();
            insn(0x4F00E400 | 16);  // 0
            which == 3 ? insn(0x6E000000 | 16u << 16 | by << 11 | v(r) << 5 | v(r))
            : by       ? insn(0x6E000000 | v(r) << 16 | (16u - by) << 11 | 16u << 5 | v(r))
                       : void();
            return;
        }
        if (by == 0)
            return;
        if (by >= bits && which != 4)
            return nothing();
        const unsigned right = 2 * bits - std::min<unsigned>(by, bits);
        insn((which == 6 ? 0x4F005400 | (bits + by) << 16 : (which == 4 ? 0x4F000400 : 0x6F000400) | right << 16) |
             v(r) << 5 | v(r));
    }

    void load64(Xmm to, Mem m) { access(0xFD400000, v(to), m, 3); }
    void store64(Mem m, Xmm from) { access(0xFD000000, v(from), m, 3); }
    void load128(Xmm to, Mem m) { access(0x3DC00000, v(to), m, 4); }
    void store128(Mem m, Xmm from) { access(0x3D800000, v(from), m, 4); }
    void copy(Xmm to, Xmm from) {
        if (to != from)
            vector_copy(v(to), v(from));
    }
    void mov64(Xmm to, Reg from) { insn(0x9E670000 | h(from) << 5 | v(to)); }
    void mov64(Reg to, Xmm from) {
        change(to);
        insn(0x9E660000 | v(from) << 5 | h(to));
    }
    void mov(Xmm to, Reg from) { insn(0x1E270000 | h(from) << 5 | v(to)); }
    void mov(Reg to, Xmm from) {
        change(to);
        insn(0x1E260000 | v(from) << 5 | h(to));
    }
    void signs32(Reg to, Xmm from) {
        change(to);
        insn(0x6F210400 | v(from) << 5 | 16);  // each to its lowest bit
        insn(0x0E612800 | 16u << 5 | 16);      // and into 64 bits
        insn(0x9E660000 | 16u << 5 | kValue);
        insn(0xAA400000 | kValue << 16 | 15u << 10 | kValue << 5 | kValue);
        insn(0xAA400000 | kValue << 16 | 30u << 10 | kValue << 5 | kValue);
        insn(0x12000C00 | kValue << 5 | h(to));
    }
    void signs(Reg to, Xmm from) {
        change(to);
        insn(0x4F090400 | v(from) << 5 | 16);
        number(true, kNumber, 0x8040201008040201);
        insn(0x4E080C00 | kNumber << 5 | 17);
        insn(0x4E201C00 | 17u << 16 | 16u << 5 | 16);
        for (int n = 0; n < 3; n++)
            insn(0x4E20BC00 | 16u << 16 | 16u << 5 | 16);
        insn(0x0E023C00 | 16u << 5 | h(to));
    }

    void byte(std::uint32_t b) {
        if (at_ >= end_)
            throw OutOfRoom();
        at_[apart_] = static_cast<std::uint8_t>(b);
        at_++;
    }
    void align(unsigned to) {
        while (reinterpret_cast<std::uintptr_t>(at_) % to)
            trap();
    }

    // ---- what thinks in ARM64's instructions itself; the flags are its own business
    void code(std::uint32_t one) { insn(one); }
    void word(std::uint32_t v) { insn(v); }
    void jump_with(std::uint32_t one, Label& l) { distance(one, l); }  // a branch that has 0 where the distance goes

private:
    static constexpr unsigned kNumber = 11, kResult = 12, kOperand = 13, kSmall = 14, kUnlike = 15, kValue = 16,
                              kPlace = 17, kStack = 27, kZero = 31;
    enum class Carry : std::uint8_t { Unknown, Same, Opposite };
    // The flags are those of a number that a register has, of 32 or 64 bits, or of alu8 or alu16: kSmall is what came
    // out, with the carry above it, and kUnlike where the operands differed.
    enum class Later : std::uint8_t { Nothing, Result, Result64, Small };

    static unsigned h(Reg r) { return arm64::kHost[r]; }
    static unsigned v(Xmm x) { return x; }
    void insn(std::uint32_t code) {
        if (end_ - at_ < 4)
            throw OutOfRoom();
        std::memcpy(at_ + apart_, &code, 4);
        at_ += 4;
    }

    // ---- flags
    void forget_flags() {
        later_ = Later::Nothing;
        known_ = floats_ = false;
        carry_ = Carry::Unknown;
    }
    void set_flags(Carry c) {
        later_ = Later::Nothing;
        known_ = true;
        floats_ = false;
        overflow_ = true;
        carry_ = c;
    }
    void later(Later what, unsigned of, bool carry) {
        later_ = what;
        of_ = static_cast<std::uint8_t>(of);
        later_carry_ = carry;
    }
    void change(Reg r) {  // which is no longer what the flags may be about
        if ((later_ == Later::Result || later_ == Later::Result64) && of_ == h(r))
            settle();
    }
    void settle_small() {
        insn((small_ == 7 ? 0x3A00080D : 0x3A00480D) | kSmall << 5);
        insn(0xBA000400 | small_ << 15 | kSmall << 5 | 2);
    }
    void settle() {
        switch (later_) {
        case Later::Nothing: return;
        case Later::Result:
        case Later::Result64:
            insn((later_ == Later::Result64 ? 0xF100001F : 0x7100001F) | static_cast<unsigned>(of_) << 5);
            set_flags(later_carry_ ? Carry::Opposite : Carry::Unknown);
            return;
        case Later::Small:
            settle_small();
            set_flags(Carry::Same);
            overflow_ = false;
            return;
        }
    }
    void want(Carry c) {
        settle();
        if (floats_) {
            insn(0xD500405F);
            floats_ = false;
            carry_ = Carry::Opposite;
        }  // axflag
        if (carry_ == Carry::Unknown)
            throw std::logic_error("Emitter: nobody knows the carry here");
        if (carry_ != c) {
            insn(0xD500401F);
            carry_ = c;
        }
    }
    unsigned condition(If c) {
        settle();
        const auto must = [](bool known) {
            if (!known)
                throw std::logic_error("Emitter: nobody knows the flags here");
        };
        if (floats_) {
            if (c == If::Parity || c == If::NoParity)
                return c == If::Parity ? 6 : 7;
            want(Carry::Opposite);
        }
        switch (c) {
        case If::Equal: must(known_); return 0;
        case If::NotEqual: must(known_); return 1;
        case If::Sign: must(known_); return 4;
        case If::NoSign: must(known_); return 5;
        case If::Overflow: must(known_ && overflow_); return 6;
        case If::NoOverflow: must(known_ && overflow_); return 7;
        case If::NotLess: must(known_ && overflow_); return 10;
        case If::Less: must(known_ && overflow_); return 11;
        case If::Greater: must(known_ && overflow_); return 12;
        case If::NotGreater: must(known_ && overflow_); return 13;
        case If::Below: must(carry_ != Carry::Unknown); return carry_ == Carry::Same ? 2 : 3;
        case If::NotBelow: must(carry_ != Carry::Unknown); return carry_ == Carry::Same ? 3 : 2;
        case If::Above: must(known_), want(Carry::Opposite); return 8;
        case If::NotAbove: must(known_), want(Carry::Opposite); return 9;
        default: must(false); return 0;
        }
    }

    // ---- numbers and places
    // Whether ARM64's logical instructions can have a number in them: repeated ones in a row, turned.
    static bool pattern(bool wide, std::uint64_t n, std::uint32_t& bits) {
        if (!wide)
            n = (n & 0xFFFFFFFF) | n << 32;
        if (n == 0 || ~n == 0)
            return false;
        unsigned size = 64;
        while (size > 2 && (n & ((1ull << size / 2) - 1)) == (n >> size / 2 & ((1ull << size / 2) - 1)))
            size /= 2;
        const std::uint64_t mask = size == 64 ? ~0ull : (1ull << size) - 1;
        const std::uint64_t one = n & mask;
        const unsigned ones = static_cast<unsigned>(std::popcount(one));
        const unsigned turned = one & 1 ? static_cast<unsigned>(std::countl_one(one << (64 - size))) % size
                                        : size - static_cast<unsigned>(std::countr_zero(one));
        const std::uint64_t row = (1ull << ones) - 1;
        if ((turned ? (row >> turned | row << (size - turned)) & mask : row) != one)
            return false;
        bits = (size == 64 ? 1u << 22 : 0u) | turned << 16 | (((0u - 2 * size) & 0x3F) | (ones - 1)) << 10;
        return true;
    }
    void number(bool wide, unsigned to, std::uint64_t n) {
        const unsigned halves = wide ? 4 : 2;
        if (!wide)
            n &= 0xFFFFFFFF;
        unsigned zeros = 0;
        unsigned ones = 0;
        for (unsigned i = 0; i < halves; i++) {
            zeros += (n >> 16 * i & 0xFFFF) == 0;
            ones += (n >> 16 * i & 0xFFFF) == 0xFFFF;
        }
        std::uint32_t bits;
        const std::uint32_t w = wide ? 1u << 31 : 0;
        if (zeros + 1 < halves && ones + 1 < halves && pattern(wide, n, bits)) {
            insn(w | 0x32000000 | bits | kZero << 5 | to);
            return;
        }
        const bool inverted = ones > zeros;
        const std::uint64_t most = inverted ? 0xFFFF : 0;
        bool begun = false;
        for (unsigned i = 0; i < halves; i++) {
            const std::uint64_t half = n >> 16 * i & 0xFFFF;
            if (half == most && (begun || i + 1 < halves))
                continue;
            insn(w |
                 (begun      ? 0x72800000
                  : inverted ? 0x12800000
                             : 0x52800000) |
                 i << 21 | static_cast<std::uint32_t>(begun || !inverted ? half : half ^ 0xFFFF) << 5 | to);
            begun = true;
        }
    }
    void add(bool wide, unsigned to, unsigned from, std::int32_t n) {
        const std::uint32_t w = wide ? 1u << 31 : 0;
        const std::uint32_t by = n < 0 ? 0u - static_cast<std::uint32_t>(n) : static_cast<std::uint32_t>(n);
        const std::uint32_t code = w | (n < 0 ? 0x51000000 : 0x11000000);
        if (by >> 24) {
            number(wide, kNumber, static_cast<std::uint64_t>(std::int64_t{n}));
            insn(w | 0x0B000000 | kNumber << 16 | from << 5 | to);
            return;
        }
        if (by >> 12) {
            insn(code | 1u << 22 | by >> 12 << 10 | from << 5 | to);
            from = to;
        }
        if (by & 0xFFF) {
            insn(code | (by & 0xFFF) << 10 | from << 5 | to);
        } else if (!by && (to != from || !wide)) {
            insn(w | 0x2A0003E0 | from << 16 | to);
        }
    }
    void sum(bool wide, unsigned to, Mem m) {
        unsigned base = h(m.base);
        if (m.index != none) {
            insn((wide ? 1u << 31 : 0) | 0x0B000000 | h(m.index) << 16 | static_cast<unsigned>(m.scale) << 10 |
                 base << 5 | to);
            base = to;
            if (!m.disp)
                return;
        }
        add(wide, to, base, m.disp);
    }
    // A load or a store, by its form with a distance in elements of 1 << size bytes.
    void access(std::uint32_t code, unsigned r, Mem m, unsigned size) {
        unsigned base = h(m.base);
        if (m.index != none) {
            if (!m.disp && (m.scale == 0 || m.scale == size)) {
                insn((code - 0x01000000) | 0x00206800 | h(m.index) << 16 | (m.scale ? 1u << 12 : 0) | base << 5 | r);
                return;
            }
            insn(0x8B000000 | h(m.index) << 16 | static_cast<unsigned>(m.scale) << 10 | base << 5 | kPlace);
            base = kPlace;
        }
        const std::uint32_t d = static_cast<std::uint32_t>(m.disp);
        if (m.disp >= 0 && !(d & ((1u << size) - 1)) && d >> size < 4096) {
            insn(code | d >> size << 10 | base << 5 | r);
        } else if (m.disp >= -256 && m.disp < 256) {
            insn((code - 0x01000000) | (d & 0x1FF) << 12 | base << 5 | r);
        } else {
            add(true, kPlace, base, m.disp);
            insn(code | kPlace << 5 | r);
        }
    }

    // ---- arithmetic
    void alu_registers(bool wide, Alu op, unsigned to, unsigned from) {
        const std::uint32_t w = wide ? 1u << 31 : 0;
        const std::uint32_t rest = from << 16 | to << 5 | to;
        switch (op) {
        case Alu::Add: insn(w | 0x2B000000 | rest), set_flags(Carry::Same); return;
        case Alu::Sub: insn(w | 0x6B000000 | rest), set_flags(Carry::Opposite); return;
        case Alu::Cmp: insn(w | 0x6B000000 | from << 16 | to << 5 | kZero), set_flags(Carry::Opposite); return;
        case Alu::Adc: want(Carry::Same), insn(w | 0x3A000000 | rest), set_flags(Carry::Same); return;
        case Alu::Sbb: want(Carry::Opposite), insn(w | 0x7A000000 | rest), set_flags(Carry::Opposite); return;
        case Alu::And: insn(w | 0x0A000000 | rest); break;
        case Alu::Or: insn(w | 0x2A000000 | rest); break;
        case Alu::Xor: insn(w | 0x4A000000 | rest); break;
        }
        later(wide ? Later::Result64 : Later::Result, to, true);
    }
    void alu_number(bool wide, Alu op, unsigned to, std::uint64_t n) {
        const std::uint32_t w = wide ? 1u << 31 : 0;
        const std::uint64_t mask = wide ? ~0ull : 0xFFFFFFFF;
        const std::uint64_t minus = (0 - n) & mask;
        n &= mask;
        std::uint32_t bits;
        switch (op) {
        case Alu::Add:
        case Alu::Sub:
        case Alu::Cmp: {
            // A number the other way round leaves the same flags, but for 0.
            const bool other =
                n > 0xFFF && (n & 0xFFF || n >> 24) && (minus <= 0xFFF || (!(minus & 0xFFF) && !(minus >> 24)));
            const std::uint64_t by = other ? minus : n;
            if (by > 0xFFF && (by & 0xFFF || by >> 24))
                break;
            insn(w | ((op == Alu::Add) != other ? 0x31000000 : 0x71000000) |
                 (by > 0xFFF ? 1u << 22 | static_cast<std::uint32_t>(by >> 12) << 10
                             : static_cast<std::uint32_t>(by) << 10) |
                 to << 5 | (op == Alu::Cmp ? kZero : to));
            set_flags(op == Alu::Add ? Carry::Same : Carry::Opposite);
            return;
        }
        case Alu::And:
        case Alu::Or:
        case Alu::Xor:
            if (!pattern(wide, n, bits))
                break;
            insn(w | (op == Alu::And ? 0x12000000 : op == Alu::Or ? 0x32000000 : 0x52000000) | bits | to << 5 | to);
            later(wide ? Later::Result64 : Later::Result, to, true);
            return;
        default: break;
        }
        if (n)
            number(wide, kNumber, n);
        alu_registers(wide, op, to, n ? kNumber : kZero);
    }
    template <class F>
    void in_memory(Alu op, Mem m, F&& f) {
        if (op == Alu::Adc || op == Alu::Sbb)
            settle();  // which may be about kResult
        access(0xB9400000, kResult, m, 2);
        f();
        if (op != Alu::Cmp)
            access(0xB9000000, kResult, m, 2);
    }
    void alu_small(Alu op, unsigned to, unsigned highest) {  // the other operand is kNumber
        if (op == Alu::Adc || op == Alu::Sbb)
            want(op == Alu::Adc ? Carry::Same : Carry::Opposite);
        insn(0x53000000 | highest << 10 | to << 5 | kOperand);
        static constexpr std::uint32_t kCode[] = {0x0B000000, 0x2A000000, 0x1A000000, 0x5A000000,
                                                  0x0A000000, 0x4B000000, 0x4A000000, 0x4B000000};
        insn(kCode[static_cast<unsigned>(op)] | kNumber << 16 | kOperand << 5 | kSmall);
        insn(0x4A000000 | kNumber << 16 | kOperand << 5 | kUnlike);
        if (op != Alu::Cmp)
            insn(0x2A0003E0 | kSmall << 16 | to);
        forget_flags();
        later_ = Later::Small;
        small_ = static_cast<std::uint8_t>(highest);
    }
    void test_registers(bool wide, Reg a, Reg b) {
        if (a == b) {
            forget_flags();
            return later(wide ? Later::Result64 : Later::Result, h(a), true);
        }
        insn((wide ? 1u << 31 : 0) | 0x6A00001F | h(b) << 16 | h(a) << 5);
        set_flags(Carry::Same);
    }
    void test_number(unsigned r, std::uint32_t n) {
        std::uint32_t bits;
        if (pattern(false, n, bits)) {
            insn(0x7200001F | bits | r << 5);
        } else {
            number(false, kNumber, n);
            insn(0x6A00001F | kNumber << 16 | r << 5);
        }
        set_flags(Carry::Same);
    }
    void divide(std::uint32_t how) {  // edx:eax by kPlace
        const unsigned eax = h(rax);
        const unsigned edx = h(rdx);
        insn(0x2A0003E0 | eax << 16 | kValue);
        insn(0xAA000000 | edx << 16 | 32u << 10 | kValue << 5 | kValue);
        insn(how | kPlace << 16 | kValue << 5 | kNumber);
        insn(0x1B008000 | kPlace << 16 | kValue << 10 | kNumber << 5 | edx);
        insn(0x2A0003E0 | kNumber << 16 | eax);
        forget_flags();
    }
    void shift_by(bool wide, Shift op, unsigned r, unsigned by) {
        const unsigned top = wide ? 63 : 31;
        by &= top;
        if (by == 0)
            return;
        const std::uint32_t w = wide ? 0x80400000 : 0;
        switch (op) {
        case Shift::Shl: insn(w | 0x53000000 | (top + 1 - by) << 16 | (top - by) << 10 | r << 5 | r); break;
        case Shift::Shr: insn(w | 0x53000000 | by << 16 | top << 10 | r << 5 | r); break;
        case Shift::Sar: insn(w | 0x13000000 | by << 16 | top << 10 | r << 5 | r); break;
        case Shift::Ror: insn(w | 0x13800000 | r << 16 | by << 10 | r << 5 | r); break;
        case Shift::Rol: insn(w | 0x13800000 | r << 16 | (top + 1 - by) << 10 | r << 5 | r); break;
        }
        forget_flags();
        later(wide ? Later::Result64 : Later::Result, r, false);
    }
    void shift_by_cl(bool wide, Shift op, unsigned r) {
        const std::uint32_t w = wide ? 1u << 31 : 0;
        unsigned by = h(rcx);
        if (op == Shift::Rol) {
            insn(0x4B0003E0 | by << 16 | kNumber);
            by = kNumber;
        }
        const std::uint32_t code = op == Shift::Shl   ? 0x1AC02000
                                   : op == Shift::Shr ? 0x1AC02400
                                   : op == Shift::Sar ? 0x1AC02800
                                                      : 0x1AC02C00;
        insn(w | code | by << 16 | r << 5 | r);
        forget_flags();
        later(wide ? Later::Result64 : Later::Result, r, false);
    }

    // ---- control
    std::uint32_t conditional(If c) {
        if ((later_ == Later::Result || later_ == Later::Result64) && (c == If::Equal || c == If::NotEqual))
            return (later_ == Later::Result64 ? 0xB4000000 : 0x34000000) | (c == If::Equal ? 0 : 1u << 24) | of_;
        return 0x54000000 | condition(c);
    }
    void save_way_back() {
        insn(0x10000000 | 3u << 5 | 30);  // where bl comes back to
        insn(0xF81F8C00 | kStack << 5 | 30);
    }
    std::uint8_t* called(std::uint8_t* jump) {  // ret() leaves the flags so
        set_flags(Carry::Opposite);
        return jump;
    }
    static void put_jump(std::uint8_t* jump, const std::uint8_t* to, std::ptrdiff_t apart) {
        std::uint32_t code;
        std::memcpy(&code, jump + apart, 4);
        const std::ptrdiff_t d = (to - jump) >> 2;
        const bool far = (code & 0x7C000000) == 0x14000000;
        const unsigned bits = far ? 26 : 19;
        const unsigned at = far ? 0 : 5;
        if (d >= std::ptrdiff_t{1} << (bits - 1) || d < -(std::ptrdiff_t{1} << (bits - 1)))
            throw std::logic_error("Emitter: a jump too far");
        const std::uint32_t mask = ((1u << bits) - 1) << at;
        code = (code & ~mask) | (static_cast<std::uint32_t>(d) << at & mask);
        std::memcpy(jump + apart, &code, 4);
    }
    std::uint8_t* distance(std::uint32_t code, Label& l) {
        std::uint8_t* const n = at_;
        insn(code);
        l.at ? put_jump(n, l.at, apart_) : l.waiting.push_back(n);
        return n;
    }
    std::uint8_t* distance(std::uint32_t code, const std::uint8_t* to) {
        std::uint8_t* const n = at_;
        insn(code);
        put_jump(n, to, apart_);
        return n;
    }

    // ---- vectors
    void vector_copy(unsigned to, unsigned from) { insn(0x4EA01C00 | from << 16 | from << 5 | to); }
    // All elements by the number in the lower half of `from`, which may be more than they have bits.
    void shift_by_vector(std::uint32_t code, unsigned size, bool right, Xmm to, Xmm from) {
        insn(0x2EA14800 | v(from) << 5 | 16);  // uqxtn
        insn(0x0F020400 | 17);                 // 64
        insn(0x2EA06C00 | 17u << 16 | 16u << 5 | 16);
        if (right)
            insn(0x6EA0B800 | 16u << 5 | 16);
        insn(0x4E000400 | (1u << size) << 16 | 16u << 5 | 16);  // its lowest byte counts
        insn(code | size << 22 | 16u << 16 | v(to) << 5 | v(to));
    }
    // Numbers with a point. After an operation on one of them nobody asks what is above it. False: it is none of these.
    bool points(std::uint8_t prefix, std::uint32_t op, Xmm to, Xmm from) {
        const auto two = [&](std::uint32_t code) {
            insn(code | v(from) << 16 | v(to) << 5 | v(to));
            return true;
        };
        const auto one = [&](std::uint32_t code) {
            insn(code | v(from) << 5 | v(to));
            return true;
        };
        // The four that calculate, and the root: of two singles, one double, four singles or two doubles.
        const unsigned kind = op == 0x0F58   ? 0
                              : op == 0x0F5C ? 1
                              : op == 0x0F59 ? 2
                              : op == 0x0F5E ? 3
                              : op == 0x0F51 ? 4
                                             : 5;
        if (kind < 5) {
            static constexpr std::uint32_t kAlone[] = {0x1E202800, 0x1E203800, 0x1E200800, 0x1E201800, 0x1E21C000};
            static constexpr std::uint32_t kFour[] = {0x4E20D400, 0x4EA0D400, 0x6E20DC00, 0x6E20FC00, 0x6EA1F800};
            const bool alone = prefix == 0xF2 || prefix == 0xF3;
            const std::uint32_t code =
                (alone ? kAlone : kFour)[kind] | (prefix == 0xF2 || prefix == 0x66 ? 1u << 22 : 0);
            return kind == 4 ? one(code) : two(code);
        }
        switch (static_cast<unsigned>(prefix) << 16 | op) {
        case 0x0F28: return vector_copy(v(to), v(from)), true;
        case 0x0F12: return one(0x6E084400);  // the upper half to the lower one
        case 0x0F16: return one(0x6E180400);  // and the other way round
        case 0x0F14: return two(0x4E803800);
        case 0x0F54: return two(0x4E201C00);
        case 0x0F55: return insn(0x4E601C00 | v(to) << 16 | v(from) << 5 | v(to)), true;
        case 0x0F56: return two(0x4EA01C00);
        case 0x0F57: return two(0x6E201C00);
        case 0x0F5D:
        case 0x0F5F: {  // the second one unless the first is less, or more
            const unsigned less = op == 0x0F5D ? v(to) : v(from);
            const unsigned more = op == 0x0F5D ? v(from) : v(to);
            insn(0x6EA0E400 | less << 16 | more << 5 | 16);
            insn(0x6E601C00 | v(from) << 16 | v(to) << 5 | 16);
            vector_copy(v(to), 16);
            return true;
        }
        case 0x0F5B: return one(0x4E21D800);
        case 0x0F5A: return one(0x0E617800);
        case 0x66'0F5A: return one(0x0E616800);
        case 0xF3'0F5A: return one(0x1E22C000);
        case 0xF2'0F5A: return one(0x1E624000);
        case 0x66'0F5B:
        case 0xF3'0F5B:             // 0x80000000 where it does not fit
            insn(0x4F0265E0 | 16);  // 2^31
            insn(0x6EA0E400 | v(from) << 16 | 16u << 5 | 16);
            insn((prefix == 0x66 ? 0x4E21A800 : 0x4EA1B800) | v(from) << 5 | 17);
            insn(0x4F046400 | 18);
            insn(0x6E601C00 | 18u << 16 | 17u << 5 | 16);
            vector_copy(v(to), 16);
            return true;
        case 0x0F2E:
            insn(0x1E202000 | v(from) << 16 | v(to) << 5);
            set_flags(Carry::Unknown);
            floats_ = true;
            return true;
        case 0xF3'0F10: return vector_copy(v(to), v(from)), true;
        case 0xF3'0F2A: return one(0x5E21D800);  // from a word that came from memory
        case 0xF3'0F2C:
        case 0xF3'0F2D: {  // to a register; 0x80000000 if it does not fit
            const unsigned r = h(static_cast<Reg>(to));
            change(static_cast<Reg>(to));
            insn((op == 0x0F2C ? 0x9E380000 : 0x9E200000) | v(from) << 5 | kValue);
            number(false, kNumber, 0x80000000);
            insn(0xEB20C01F | kValue << 16 | kValue << 5);    // is it the same in 32 bits
            insn(0x1E200401 | v(from) << 16 | v(from) << 5);  // and is it a number
            insn(0x1A800000 | kNumber << 16 | 7u << 12 | kValue << 5 | r);
            forget_flags();
            return true;
        }
        default: return false;
        }
    }
    void compare(Xmm to, Xmm from, unsigned how) {
        const unsigned a = v(to);
        const unsigned b = v(from);
        switch (how & 3) {
        case 0: insn(0x4E20E400 | b << 16 | a << 5 | a); break;
        case 1: insn(0x6EA0E400 | a << 16 | b << 5 | a); break;
        case 2: insn(0x6E20E400 | a << 16 | b << 5 | a); break;
        case 3:  // whether one is no number
            insn(0x4E20E400 | b << 16 | b << 5 | 16);
            insn(0x4E20E400 | a << 16 | a << 5 | a);
            insn(0x4E201C00 | 16u << 16 | a << 5 | a);
            break;
        }
        if ((how >= 4) != ((how & 3) == 3))
            insn(0x6E205800 | a << 5 | a);
    }

    std::uint8_t *at_, *end_, *first_;
    std::ptrdiff_t apart_;
    Later later_ = Later::Nothing;
    Carry carry_ = Carry::Unknown;
    std::uint8_t of_ = 0, small_ = 7;
    bool later_carry_ = false, known_ = false, overflow_ = false, floats_ = false;
};

}  // namespace vitaemu::x64
