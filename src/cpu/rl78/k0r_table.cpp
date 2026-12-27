// The table built from k0r_insn.inc.
#include "cpu/rl78/k0r_table.h"

#include <array>
#include <deque>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

#include "cpu/rl78/k0r.h"

namespace vitaemu {
namespace {

using Names = const char* const*;
constexpr Names kNone = nullptr;
constexpr const char* kR[] = {"X", "A", "C", "B", "E", "D", "L", "H"};
constexpr Names kRfromC = kR + 2;
constexpr Names kXACB = kR;
constexpr const char* kXBC[] = {"X", "B", "C"};
constexpr const char* kRp[] = {"AX", "BC", "DE", "HL"};
constexpr Names kRpFromBc = kRp + 1;
constexpr const char* kAlu[] = {"ADD", "ADDC", "SUB", "SUBC"};
constexpr const char* kAluLogic[] = {"AND", "OR", "XOR"};
constexpr const char* kBit[] = {"0", "1", "2", "3", "4", "5", "6", "7"};
constexpr const char* kCount[] = {"1", "2", "3", "4", "5", "6", "7", "8", "9", "10", "11", "12", "13", "14", "15"};
constexpr const char* kEven[] = {"0", "2", "4", "6", "8", "A", "C", "E"};

constexpr std::uint8_t kXbcReg[] = {0, 3, 2};  // of kXBC
constexpr std::uint8_t kCy = 0x01, kAc = 0x10, kZ = 0x40, kIe = 0x80;

struct Family {
    K0rMap map;
    unsigned first = 0, step = 0, count = 0;
    const char* text = nullptr;
    Names names{};
    K0rInsn insn;
};

}  // namespace

#define A r(c, 1)
#define X r(c, 0)
#define B r(c, 3)
#define C r(c, 2)
#define AX rp(c, 0)
// Which register, pair or bit the opcode names, by where its number is.
#define LOW (c.op_ & 7u)
#define PAIR (c.op_ >> 1 & 3u)
#define ROW (c.op_ >> 4 & 3u)
#define BIT (c.op_ >> 4 & 7u)
#define COUNT (c.op_ >> 4)
#define MASK (static_cast<u8>(1u << BIT))
#define CY (c.psw_ & kCy)
#define ZERO (c.psw_ & kZ)

// What the bodies in k0r_insn.inc use. `c` is the processor.
struct K0rOps {
    using u8 = std::uint8_t;
    using u16 = std::uint16_t;
    using u32 = std::uint32_t;

    static u8& r(K0rCpu& c, unsigned n) { return c.ram_[c.bank_ + n]; }
    static u16 rp(K0rCpu& c, unsigned n) { return static_cast<u16>(r(c, 2 * n) | r(c, 2 * n + 1) << 8); }
    static void set_rp(K0rCpu& c, unsigned n, unsigned value) {
        r(c, 2 * n) = static_cast<u8>(value);
        r(c, 2 * n + 1) = static_cast<u8>(value >> 8);
    }
    static u8 imm8(K0rCpu& c) { return c.fetch(); }
    static u16 imm16(K0rCpu& c) {
        const u8 low = c.fetch();
        return static_cast<u16>(low | c.fetch() << 8);
    }
    static void flag(K0rCpu& c, u8 mask, bool on) { c.psw_ = static_cast<u8>(on ? c.psw_ | mask : c.psw_ & ~mask); }

    // Where the operand is. Each takes the bytes of its own from the code.
    static u32 sfr(K0rCpu& c) { return 0xFFF00 + imm8(c); }
    static u32 saddr(K0rCpu& c) {
        const u8 low = imm8(c);
        return (low < 0x20 ? 0xFFF00 : 0xFFE00) + low;
    }
    static u32 addr16(K0rCpu& c) { return c.data_address(imm16(c), 0); }
    static u32 de(K0rCpu& c) { return c.data_address(rp(c, 2), 0); }
    static u32 de_byte(K0rCpu& c) { return c.data_address(rp(c, 2), imm8(c)); }
    static u32 hl(K0rCpu& c) { return c.data_address(rp(c, 3), 0); }
    static u32 hl_byte(K0rCpu& c) { return c.data_address(rp(c, 3), imm8(c)); }
    static u32 hl_b(K0rCpu& c) { return c.data_address(rp(c, 3), r(c, 3)); }
    static u32 hl_c(K0rCpu& c) { return c.data_address(rp(c, 3), r(c, 2)); }
    static u32 word_b(K0rCpu& c) { return c.data_address(imm16(c), r(c, 3)); }
    static u32 word_c(K0rCpu& c) { return c.data_address(imm16(c), r(c, 2)); }
    static u32 word_bc(K0rCpu& c) { return c.data_address(imm16(c), rp(c, 1)); }
    static u32 sp_byte(K0rCpu& c) { return c.data_address(c.sp_, imm8(c)); }

    static void store_imm8(K0rCpu& c, u32 addr) { c.write8(addr, imm8(c)); }
    static void store_imm16(K0rCpu& c, u32 addr) { c.write16(addr, imm16(c)); }
    static void exchange(K0rCpu& c, u32 addr) {
        const u8 a = A;
        A = c.read8(addr);
        c.write8(addr, a);  // last: into PSW, it changes the bank
    }

    static u8 add(K0rCpu& c, unsigned a, unsigned b, unsigned carry) {
        const unsigned sum = a + b + carry;
        flag(c, kZ, (sum & 0xFF) == 0);
        flag(c, kAc, (a ^ b ^ sum) & 0x10);
        flag(c, kCy, sum > 0xFF);
        return static_cast<u8>(sum);
    }
    static u8 subtract(K0rCpu& c, unsigned a, unsigned b, unsigned borrow) {
        const unsigned difference = a - b - borrow;
        flag(c, kZ, (difference & 0xFF) == 0);
        flag(c, kAc, (a ^ b ^ difference) & 0x10);
        flag(c, kCy, difference > 0xFF);
        return static_cast<u8>(difference);
    }
    // ADD to XOR, by bits 4 to 6 of the opcode. Gives what goes into the first operand:
    // for CMP, what is there.
    static u8 alu(K0rCpu& c, u8 a, u8 b) {
        switch (c.op_ >> 4 & 7) {
        case 0: return add(c, a, b, 0);
        case 1: return add(c, a, b, c.psw_ & kCy);
        case 2: return subtract(c, a, b, 0);
        case 3: return subtract(c, a, b, c.psw_ & kCy);
        case 4: subtract(c, a, b, 0); return a;
        case 5: a &= b; break;
        case 6: a |= b; break;
        default: a ^= b; break;
        }
        flag(c, kZ, a == 0);
        return a;
    }
    static void alu_memory(K0rCpu& c, u32 addr) {  // with a byte from the code
        const u8 old = c.read8(addr);
        c.write8(addr, alu(c, old, imm8(c)));
    }
    static void compare0(K0rCpu& c, u8 value) {
        flag(c, kZ, value == 0);
        flag(c, kAc | kCy, false);
    }
    // ADDW, SUBW and CMPW on AX, by bits 5 and 6 of the opcode. The manual leaves AC
    // undefined.
    static void aluw(K0rCpu& c, unsigned b) {
        const unsigned op = c.op_ >> 5 & 3;
        const unsigned a = rp(c, 0);
        const unsigned result = op ? a - b : a + b;
        flag(c, kZ, (result & 0xFFFF) == 0);
        flag(c, kAc, false);
        flag(c, kCy, result > 0xFFFF);
        if (op != 2)
            set_rp(c, 0, result);
    }
    // INC and DEC: CY stays.
    static u8 add1(K0rCpu& c, u8 value, int by) {
        const u8 result = static_cast<u8>(value + by);
        flag(c, kZ, result == 0);
        flag(c, kAc, (value & 0x0F) == (by > 0 ? 0x0F : 0x00));
        return result;
    }
    static void add1_memory(K0rCpu& c, u32 addr, int by) {
        const u8 old = c.read8(addr);
        c.write8(addr, add1(c, old, by));
    }
    static void add1w_memory(K0rCpu& c, u32 addr, int by) { c.write16(addr, static_cast<u16>(c.read16(addr) + by)); }
    // By 1 or more. CY gets the last bit that goes out.
    template <class T>
    static T shift_right(K0rCpu& c, T value, unsigned count) {
        flag(c, kCy, value >> (count - 1) & 1);
        return static_cast<T>(value >> count);
    }
    template <class T>
    static T shift_left(K0rCpu& c, T value, unsigned count) {
        const u32 result = static_cast<u32>(value) << count;
        flag(c, kCy, result >> 8 * sizeof(T) & 1);
        return static_cast<T>(result);
    }

    static u8 with_bit(u8 value, u8 mask, bool on) { return static_cast<u8>(on ? value | mask : value & ~mask); }
    static void store_bit(K0rCpu& c, u32 addr, u8 mask, bool on) {
        const u8 old = c.read8(addr);
        c.write8(addr, with_bit(old, mask, on));
    }

    static u32 imm20(K0rCpu& c) {  // three bytes, of which four bits are not used
        const u32 low = imm16(c);
        return low | static_cast<u32>(imm8(c) & 0x0F) << 16;
    }
    static u32 near(K0rCpu& c) {  // relative, by 16 bits
        const auto by = static_cast<std::int16_t>(imm16(c));
        return (c.next_ + static_cast<u32>(static_cast<std::int32_t>(by))) & 0xFFFFF;
    }
    static void jump_by(K0rCpu& c, std::int8_t by) {
        c.next_ = (c.next_ + static_cast<u32>(static_cast<std::int32_t>(by))) & 0xFFFFF;
    }
    // Relative by a byte from the code. Taken, it costs two clocks more, or one if the
    // bit it looked at came from flash.
    static void branch(K0rCpu& c, bool taken) {
        const auto by = static_cast<std::int8_t>(imm8(c));
        if (!taken)
            return;
        jump_by(c, by);
        c.extra_clocks_ += c.from_flash_ ? 1 : 2;
    }
    static void branch_and_clear(K0rCpu& c, u32 addr, u8 mask) {  // BTCLR
        const u8 old = c.read8(addr);
        if (old & mask)
            c.write8(addr, with_bit(old, mask, false));
        c.extra_clocks_ = 0;  // PSW has no clocks of its own here
        branch(c, old & mask);
    }
    static void call(K0rCpu& c, u32 to) {
        c.push_pc(0);
        c.next_ = to;
    }
    static void return_from_interrupt(K0rCpu& c) {
        u8 psw = 0;
        c.next_ = c.pop_pc(&psw);
        if (c.failed_)
            return;
        c.set_psw(psw);
        c.hold_ = true;
    }

    static const auto& families() {
#define K0R(map, first, step, count, text, names, length, clocks, flash_clocks, es, ...) \
    {K0rMap::map,                                                                        \
     first,                                                                              \
     step,                                                                               \
     count,                                                                              \
     text,                                                                               \
     names,                                                                              \
     {nullptr, length, clocks, flash_clocks, es,                                         \
      sizeof(#__VA_ARGS__) > 1 ? +[]([[maybe_unused]] K0rCpu& c) { __VA_ARGS__ } : nullptr}},
        static const Family table[] = {
#include "cpu/rl78/k0r_insn.inc"
        };
#undef K0R
        return table;
    }
};

#undef A
#undef X
#undef B
#undef C
#undef AX
#undef LOW
#undef PAIR
#undef ROW
#undef BIT
#undef COUNT
#undef MASK
#undef CY
#undef ZERO

namespace {

constexpr std::uint16_t kSp = 0x100, kCs = 0x200, kAllRegisters = 0xFF;

std::uint16_t registers(std::string_view name) {
    for (unsigned n = 0; n < 8; ++n) {
        if (name == kR[n])
            return static_cast<std::uint16_t>(1u << n);
    }
    for (unsigned n = 0; n < 4; ++n) {
        if (name == kRp[n])
            return static_cast<std::uint16_t>(3u << 2 * n);
    }
    return name == "SP" ? kSp : 0;
}

// By the text, which has every operand in it but the values.
std::uint16_t written(std::string_view text) {
    const std::size_t space = text.find(' ');
    const std::string_view name = text.substr(0, space);
    if (space == std::string_view::npos || name.starts_with("CMP") || name.starts_with("B") || name == "PUSH" ||
        name == "CALL")
        return 0;
    if (name == "SEL")
        return kAllRegisters;
    if (name == "MULU")
        return registers("AX");
    std::string_view first = text.substr(space + 1);
    std::string_view second;
    if (const std::size_t comma = first.find(", "); comma != std::string_view::npos) {
        second = first.substr(comma + 2);
        first = first.substr(0, comma);
    }
    if (first.starts_with("A."))  // a bit of it
        first = "A";
    return static_cast<std::uint16_t>(registers(first) | (name.starts_with("XCH") ? registers(second) : 0));
}

std::uint16_t addressed_with(std::string_view text) {
    std::uint16_t with = 0;
    const auto if_in = [&](std::string_view part, std::uint16_t what) {
        if (text.find(part) != std::string_view::npos)
            with |= what;
    };
    if_in("[DE", registers("DE"));
    if_in("[HL", registers("HL"));
    if_in("[SP", kSp);
    if_in("[B]", registers("B"));
    if_in("+ B]", registers("B"));
    if_in("[C]", registers("C"));
    if_in("+ C]", registers("C"));
    if_in("[BC]", registers("BC"));
    for (const std::string_view name : {"CALL", "BRK", "RET", "PUSH", "POP"}) {
        if (text.starts_with(name))
            with |= kSp;
    }
    if (text == "BR AX")
        with |= kCs | registers("AX");
    if (text.starts_with("CALL ")) {
        if (const std::uint16_t to = registers(text.substr(5)))
            with |= kCs | to;
    }
    return with;
}

struct Table {
    std::array<std::array<K0rInsn, 256>, 4> maps{};
    std::deque<std::string> texts;

    Table() {
        for (const Family& family : K0rOps::families()) {
            for (unsigned i = 0; i < family.count; ++i) {
                K0rInsn& insn = maps[static_cast<unsigned>(family.map)].at(family.first + i * family.step);
                std::string text = family.text;
                if (family.names)
                    text.replace(text.find('%'), 1, family.names[i]);
                if (insn.text)
                    throw std::logic_error("two 78K0R instructions with one opcode: " + text + ", " + insn.text);
                insn = family.insn;
                insn.writes = written(text);
                insn.addresses = addressed_with(text);
                insn.text = texts.emplace_back(std::move(text)).c_str();
            }
        }
    }
};

const Table kTable;

}  // namespace

const K0rInsn* k0r_decode(K0rMap map, std::uint8_t opcode) {
    const K0rInsn& insn = kTable.maps[static_cast<unsigned>(map)][opcode];
    return insn.text ? &insn : nullptr;
}

bool k0r_waits(ByteSpan flash, std::uint32_t pc) {
    std::uint8_t opcode = 0;
    std::uint8_t operand = 0;
    const auto next = [&]() -> const K0rInsn* {  // the one at pc, and pc is behind it
        if (pc + 6 > flash.size())
            return nullptr;
        pc += flash[pc] == 0x11;
        opcode = flash[pc];
        const bool map = opcode == 0x61 || opcode == 0x71 || opcode == 0x31;
        const K0rInsn* const insn = map ? k0r_decode(opcode == 0x61   ? K0rMap::After61
                                                     : opcode == 0x71 ? K0rMap::After71
                                                                      : K0rMap::After31,
                                                     flash[pc + 1])
                                        : k0r_decode(K0rMap::First, opcode);
        operand = flash[pc + 1];
        if (insn)
            pc += insn->length;
        return insn;
    };
    const K0rInsn* const first = next();
    if (!first)
        return false;
    std::uint16_t writes = first->writes;
    if ((opcode == 0xCB || opcode == 0xBE) && operand == 0xF8) {  // MOVW sfrp, which is SP
        writes = kSp;
    } else if ((opcode == 0xCE || opcode == 0x9E) && operand == 0xFC) {  // MOV sfr, which is CS
        writes = kCs;
    }
    if (!writes)
        return false;
    const K0rInsn* const second = next();
    return second && second->addresses & writes;
}

}  // namespace vitaemu
