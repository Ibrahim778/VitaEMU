#include "cpu/cortexm/cortex_m3.h"

#include <algorithm>
#include <bit>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>

#include "cpu/cortexm/cortex_m3_state.h"
#include "cpu/cortexm/cortex_m3_translator.h"

namespace vitaemu {

// One line may not begin like another: clang-format takes them for the same and drops one.
using cm3::kFlags, cm3::kFlagsOutsideIt, cm3::kLsl, cm3::kLsr, cm3::kAsr, cm3::kRor;
using cm3::kImm, cm3::kIndex, cm3::kAdd, cm3::kWback, cm3::kSign, cm3::kNotInIt, cm3::kCarrySet, cm3::kCarryClear;
using cm3::Op, cm3::Insn, cm3::is_wide, cm3::decode, cm3::divide;

namespace {

constexpr std::uint64_t kWorthIt = 64;  // cycles; for fewer, going into translated code is not
constexpr unsigned kRefill = 2;         // the pipeline after a change of the PC (1 to 3)

constexpr std::uint32_t kSystem = 0xE000E000, kSystemSize = 0x1000;
constexpr std::uint32_t kRamAlias = 0x22000000, kPeripheralAlias = 0x42000000, kAliasSize = 0x02000000;
constexpr std::uint32_t kPeripherals = 0x40000000;

std::string hex8(std::uint32_t value) {
    char text[12];
    std::snprintf(text, sizeof text, "%08x", value);
    return text;
}

bool inside(const CortexM3::Memory& m, std::uint32_t address, unsigned size) {
    const std::size_t offset = address - m.base;
    return address >= m.base && offset < m.bytes.size() && size <= m.bytes.size() - offset;
}

// Shift_C.
std::uint32_t shift(std::uint32_t value, unsigned type, unsigned amount, bool& carry) {
    if (!amount)
        return value;
    switch (type) {
    case kLsl: carry = amount <= 32 && (value >> (32 - amount) & 1); return amount < 32 ? value << amount : 0;
    case kLsr: carry = amount <= 32 && (value >> (amount - 1) & 1); return amount < 32 ? value >> amount : 0;
    case kAsr: {
        const std::uint32_t signs = value >> 31 ? 0xFFFFFFFFu : 0;
        if (amount >= 32) {
            carry = signs != 0;
            return signs;
        }
        carry = value >> (amount - 1) & 1;
        return value >> amount | signs << (32 - amount);
    }
    case kRor: {
        const std::uint32_t result = std::rotr(value, static_cast<int>(amount & 31));
        carry = result >> 31;
        return result;
    }
    default: {  // RRX
        const std::uint32_t result = value >> 1 | (carry ? 0x80000000u : 0);
        carry = value & 1;
        return result;
    }
    }
}

bool condition(unsigned cond, bool n, bool z, bool c, bool v) {
    bool result = true;
    switch (cond >> 1) {
    case 0: result = z; break;
    case 1: result = c; break;
    case 2: result = n; break;
    case 3: result = v; break;
    case 4: result = c && !z; break;
    case 5: result = n == v; break;
    case 6: result = n == v && !z; break;
    default: return true;
    }
    return cond & 1 ? !result : result;
}

}  // namespace

std::uint32_t cm3::divide(std::uint32_t a, std::uint32_t b, bool with_sign, unsigned& cycles) {
    std::uint32_t result = 0;  // by zero: the trap for it is off and cannot be turned on
    if (b && !with_sign) {
        result = a / b;
    } else if (b) {
        result = static_cast<std::uint32_t>(std::int64_t{static_cast<std::int32_t>(a)} / static_cast<std::int32_t>(b));
    }
    // 2 to 12, more for a longer quotient.
    const std::uint32_t magnitude = with_sign && result >> 31 ? 0 - result : result;
    cycles = 2 + static_cast<unsigned>(std::bit_width(magnitude)) * 10 / 32;
    return result;
}

// ---------------------------------------------------------------- memory

bool CortexM3::State::read(std::uint32_t address, unsigned size, std::uint32_t& value) {
    value = 0;
    if (inside(ram, address, size)) {
        std::memcpy(&value, ram.bytes.data() + (address - ram.base), size);
        return true;
    }
    if (inside(flash, address, size)) {
        std::memcpy(&value, flash.bytes.data() + (address - flash.base), size);
        return true;
    }
    return read_slow(address, size, value);
}

// A write to the flash goes to the bus: that is how its controller programs a halfword.
bool CortexM3::State::write(std::uint32_t address, unsigned size, std::uint32_t value) {
    if (inside(ram, address, size)) {
        std::memcpy(ram.bytes.data() + (address - ram.base), &value, size);
        return true;
    }
    return write_slow(address, size, value);
}

bool CortexM3::State::read_slow(std::uint32_t address, unsigned size, std::uint32_t& value) {
    if (address - kRamAlias < kAliasSize) {
        stop("unmapped access", "read of the bit-band alias of the RAM at " + hex8(address));
        return false;
    }
    if (address & (size - 1)) {
        stop("guest failure", "unaligned read outside the memories at " + hex8(address));
        return false;
    }
    if (address - kSystem < kSystemSize)
        return system_read(address, size, value);
    const bool alias = address - kPeripheralAlias < kAliasSize;
    unsigned bit = 0;
    if (alias) {
        const std::uint32_t offset = address - kPeripheralAlias;
        address = kPeripherals + ((offset >> 5) & ~(size - 1));
        bit = offset >> 2 & (size * 8 - 1);
    }
    diag.set_pc(pc);
    bus.set_pc(pc);
    tell();
    BusFault fault;
    if (!bus.read(address, size, value, &fault)) {
        stop("unmapped access", "read of " + hex8(address) + ", size " + std::to_string(size));
        return false;
    }
    if (alias)
        value = value >> bit & 1;
    return !diag.stopped();
}

bool CortexM3::State::write_slow(std::uint32_t address, unsigned size, std::uint32_t value) {
    if (address - kRamAlias < kAliasSize) {
        stop("unmapped access", "write to the bit-band alias of the RAM at " + hex8(address));
        return false;
    }
    if (address & (size - 1)) {
        stop("guest failure", "unaligned write outside the RAM at " + hex8(address));
        return false;
    }
    if (address - kSystem < kSystemSize)
        return system_write(address, size, value);
    if (address - kPeripheralAlias < kAliasSize) {
        const std::uint32_t offset = address - kPeripheralAlias;
        const std::uint32_t target = kPeripherals + ((offset >> 5) & ~(size - 1));
        const unsigned bit = offset >> 2 & (size * 8 - 1);
        std::uint32_t word = 0;
        if (!read_slow(target, size, word))
            return false;
        return write_slow(target, size, (word & ~(1u << bit)) | (value & 1) << bit);
    }
    diag.set_pc(pc);
    bus.set_pc(pc);
    tell();
    BusFault fault;
    if (!bus.write(address, size, value, &fault)) {
        stop("unmapped access", "write to " + hex8(address) + ", size " + std::to_string(size));
        return false;
    }
    return !diag.stopped();
}

// ---------------------------------------------------------------- execution

void CortexM3::State::stop(const char* kind, const std::string& detail) {
    diag.set_pc(pc);
    diag.stop(kind, detail);
}

// Before every access to a device, and at the end of a run: so it does not matter how long the pieces are.
void CortexM3::State::tell() {
    if (instructions != reported)
        diag.note_instructions(instructions - reported);
    reported = instructions;
}

void CortexM3::State::unknown() { stop("unknown instruction", "not an instruction this processor runs here"); }

const Insn* CortexM3::State::fetch(Insn& spare) {
    const Memory* from = &flash;
    Insn* slot = &spare;
    if (inside(flash, pc, 2)) {
        if (cache.empty())
            cache.resize(flash.bytes.size() / 2);
        slot = &cache[(pc - flash.base) / 2];
        if (slot->op != Op::None)
            return slot;
    } else if (inside(ram, pc, 2)) {
        from = &ram;  // not kept: a program may change it at any time
    } else {
        stop("unmapped access", "execution of " + hex8(pc));
        return nullptr;
    }
    std::uint16_t first = 0;
    std::uint16_t second = 0;
    std::memcpy(&first, from->bytes.data() + (pc - from->base), 2);
    if (is_wide(first)) {
        if (!inside(*from, pc, 4)) {
            stop("unmapped access", "execution of " + hex8(pc + 2));
            return nullptr;
        }
        std::memcpy(&second, from->bytes.data() + (pc - from->base) + 2, 2);
    }
    *slot = decode(first, second);
    return slot;
}

void CortexM3::State::step() {
    cost = 0;
    Insn spare;
    const Insn* const found = fetch(spare);
    if (!found)
        return;
    const Insn i = *found;  // a store may drop the kept one under it
    it = itstate;
    if (it)
        itstate = it & 7 ? static_cast<std::uint8_t>((it & 0xE0) | (it << 1 & 0x1F)) : 0;
    next = pc + i.size;
    r[15] = pc + 4;
    cost = 1;
    instructions++;
    if (i.op == Op::Unknown || (it && i.flags & kNotInIt)) {
        unknown();
        return;
    }
    if (!it || i.op == Op::Bkpt || condition(it >> 4, n, z, c, v))  // BKPT takes no condition
        execute(i);
    if (!diag.stopped())
        pc = next;
}

bool CortexM3::State::may_branch() {
    if (!it || (it & 0xF) == 8)
        return true;
    unknown();  // only the last of an IT block may
    return false;
}

void CortexM3::State::branch(std::uint32_t target) {
    if (!may_branch())
        return;
    next = target & ~1u;
    cost += kRefill;
}

void CortexM3::State::jump(std::uint32_t target) {
    if (ipsr && target >> 28 == 0xF) {
        if (may_branch())
            exception_return(target);
    } else if (!(target & 1)) {
        stop("guest failure", "a jump to ARM code at " + hex8(target));
    } else {
        branch(target);
    }
}

void CortexM3::State::execute(const Insn& i) {
    const bool set = i.s == kFlags || (i.s == kFlagsOutsideIt && !it);
    const auto put = [this](unsigned rd, std::uint32_t value) { r[rd] = rd == 13 ? value & ~3u : value; };
    const auto set_nz = [this](std::uint32_t value) {
        n = value >> 31;
        z = !value;
    };

    switch (i.op) {
    case Op::And:
    case Op::Bic:
    case Op::Orr:
    case Op::Orn:
    case Op::Eor:
    case Op::Mov:
    case Op::Mvn:
    case Op::Tst:
    case Op::Teq:
    case Op::Add:
    case Op::Adc:
    case Op::Sbc:
    case Op::Sub:
    case Op::Rsb:
    case Op::Cmp:
    case Op::Cmn: {
        bool carry = c;
        std::uint32_t b;
        if (i.flags & kImm) {
            b = i.imm;
            if (i.flags & (kCarrySet | kCarryClear))
                carry = i.flags & kCarrySet;
        } else {
            b = shift(r[i.rm], i.type, i.amount, carry);
        }
        const std::uint32_t a = r[i.rn];
        std::uint32_t x = a;
        std::uint32_t y = b;
        std::uint32_t result = 0;
        unsigned carry_in = 0;
        bool arithmetic = true;
        switch (i.op) {
        case Op::Add:
        case Op::Cmn: break;
        case Op::Adc: carry_in = c; break;
        case Op::Sub:
        case Op::Cmp:
            y = ~b;
            carry_in = 1;
            break;
        case Op::Sbc:
            y = ~b;
            carry_in = c;
            break;
        case Op::Rsb:
            x = ~a;
            carry_in = 1;
            break;
        case Op::And:
        case Op::Tst:
            result = a & b;
            arithmetic = false;
            break;
        case Op::Bic:
            result = a & ~b;
            arithmetic = false;
            break;
        case Op::Orr:
            result = a | b;
            arithmetic = false;
            break;
        case Op::Orn:
            result = a | ~b;
            arithmetic = false;
            break;
        case Op::Eor:
        case Op::Teq:
            result = a ^ b;
            arithmetic = false;
            break;
        case Op::Mov:
            result = b;
            arithmetic = false;
            break;
        default:
            result = ~b;
            arithmetic = false;
            break;
        }
        if (arithmetic) {
            const std::uint64_t sum = std::uint64_t{x} + y + carry_in;
            result = static_cast<std::uint32_t>(sum);
            if (set) {
                c = sum >> 32;
                v = (~(x ^ y) & (x ^ result)) >> 31;
            }
        } else if (set) {
            c = carry;
        }
        if (set)
            set_nz(result);
        if (i.op != Op::Tst && i.op != Op::Teq && i.op != Op::Cmp && i.op != Op::Cmn) {
            if (i.rd == 15) {
                branch(result);
            } else {
                put(i.rd, result);
            }
        }
        return;
    }
    case Op::ShiftReg: {
        bool carry = c;
        const std::uint32_t result = shift(r[i.rn], i.type, r[i.rm] & 0xFF, carry);
        put(i.rd, result);
        if (set) {
            set_nz(result);
            c = carry;
        }
        return;
    }
    case Op::Adr: put(i.rd, i.flags & kAdd ? (r[15] & ~3u) + i.imm : (r[15] & ~3u) - i.imm); return;
    case Op::Movt: put(i.rd, (r[i.rd] & 0xFFFF) | i.imm << 16); return;
    case Op::Bfi: {
        const std::uint32_t mask = (0xFFFFFFFFu >> (31 - (i.imm - i.amount))) << i.amount;
        const std::uint32_t source = i.rn == 15 ? 0 : r[i.rn] << i.amount;
        put(i.rd, (r[i.rd] & ~mask) | (source & mask));
        return;
    }
    case Op::Mul: {
        const std::uint32_t result = r[i.rn] * r[i.rm];
        put(i.rd, result);
        if (set)
            set_nz(result);
        return;
    }
    case Op::Mla:
    case Op::Mls:
        put(i.rd, i.op == Op::Mla ? r[i.ra] + r[i.rn] * r[i.rm] : r[i.ra] - r[i.rn] * r[i.rm]);
        cost = 2;
        return;
    case Op::Sdiv:
    case Op::Udiv: {
        put(i.rd, divide(r[i.rn], r[i.rm], i.op == Op::Sdiv, cost));
        return;
    }
    case Op::Sxtb:
    case Op::Sxth:
    case Op::Uxtb:
    case Op::Uxth: {
        const std::uint32_t value = std::rotr(r[i.rm], i.amount);
        if (i.op == Op::Sxtb) {
            put(i.rd, static_cast<std::uint32_t>(static_cast<std::int8_t>(value)));
        } else if (i.op == Op::Sxth) {
            put(i.rd, static_cast<std::uint32_t>(static_cast<std::int16_t>(value)));
        } else {
            put(i.rd, value & (i.op == Op::Uxtb ? 0xFF : 0xFFFF));
        }
        return;
    }
    case Op::Load:
    case Op::Store: {
        const std::uint32_t base = i.rn == 15 ? r[15] & ~3u : r[i.rn];
        const std::uint32_t offset = i.flags & kImm ? i.imm : r[i.rm] << i.amount;
        const std::uint32_t moved = i.flags & kAdd ? base + offset : base - offset;
        const std::uint32_t address = i.flags & kIndex ? moved : base;
        if (i.op == Op::Store) {
            if (!write(address, i.type, r[i.rd] & 0xFFFFFFFFu >> (32 - i.type * 8)))
                return;
            if (i.flags & kWback)
                put(i.rn, moved);
            cost = i.flags & kImm ? 1 : 2;
            return;
        }
        if (i.rd == 15 && address & 3) {
            stop("guest failure", "unaligned load of the PC from " + hex8(address));
            return;
        }
        std::uint32_t value = 0;
        if (!read(address, i.type, value))
            return;
        if (i.flags & kSign) {
            value = i.type == 1 ? static_cast<std::uint32_t>(static_cast<std::int8_t>(value))
                                : static_cast<std::uint32_t>(static_cast<std::int16_t>(value));
        }
        if (i.flags & kWback)
            put(i.rn, moved);
        cost = 2;
        if (i.rd == 15) {
            jump(value);
        } else {
            put(i.rd, value);
        }
        return;
    }
    case Op::Ldrd:
    case Op::Strd: {
        const std::uint32_t base = i.rn == 15 ? r[15] & ~3u : r[i.rn];
        const std::uint32_t moved = i.flags & kAdd ? base + i.imm : base - i.imm;
        const std::uint32_t address = i.flags & kIndex ? moved : base;
        if (address & 3) {
            stop("guest failure", "unaligned LDRD or STRD at " + hex8(address));
            return;
        }
        std::uint32_t first = r[i.rd];
        std::uint32_t second = r[i.ra];
        if (i.op == Op::Strd) {
            if (!write(address, 4, first) || !write(address + 4, 4, second))
                return;
        } else {
            if (!read(address, 4, first) || !read(address + 4, 4, second))
                return;
            put(i.rd, first);
            put(i.ra, second);
        }
        if (i.flags & kWback)
            put(i.rn, moved);
        cost = 3;
        return;
    }
    case Op::Ldm:
    case Op::Stm: {
        const auto count = static_cast<unsigned>(std::popcount(i.imm));
        const std::uint32_t base = r[i.rn];
        std::uint32_t address = i.flags & kAdd ? base : base - 4 * count;
        const std::uint32_t after = i.flags & kAdd ? base + 4 * count : base - 4 * count;
        if (address & 3) {
            stop("guest failure", "unaligned load or store of several registers at " + hex8(address));
            return;
        }
        std::uint32_t target = 0;
        for (unsigned k = 0; k < 16; k++) {
            if (!(i.imm >> k & 1))
                continue;
            if (i.op == Op::Stm) {
                if (!write(address, 4, r[k]))
                    return;
            } else {
                std::uint32_t value = 0;
                if (!read(address, 4, value))
                    return;
                if (k == 15) {
                    target = value;
                } else {
                    put(k, value);
                }
            }
            address += 4;
        }
        if (i.flags & kWback)
            put(i.rn, after);
        cost = 1 + count;
        if (i.op == Op::Ldm && i.imm & 0x8000)
            jump(target);  // after the writeback: an exception return needs the final SP
        return;
    }
    case Op::B: branch(r[15] + i.imm); return;
    case Op::Bcond:
        if (condition(i.ra, n, z, c, v))
            branch(r[15] + i.imm);
        return;
    case Op::Cbz:
    case Op::Cbnz:
        if ((r[i.rn] == 0) == (i.op == Op::Cbz))
            branch(r[15] + i.imm);
        return;
    case Op::Bl:
        r[14] = next | 1;
        branch(r[15] + i.imm);
        return;
    case Op::Blx: {
        const std::uint32_t target = r[i.rm];
        if (!(target & 1)) {
            stop("guest failure", "a call of ARM code at " + hex8(target));
            return;
        }
        r[14] = next | 1;
        branch(target);
        return;
    }
    case Op::Bx: jump(r[i.rm]); return;
    case Op::It: itstate = static_cast<std::uint8_t>(i.imm); return;
    case Op::Cps:
        primask = i.imm != 0;
        attention = true;
        return;
    case Op::Bkpt: stop("guest failure", "BKPT"); return;
    case Op::Nop: return;
    case Op::Wfe:
        if (event) {
            event = false;
            return;
        }
        [[fallthrough]];
    case Op::Wfi:
        in_wfe = i.op == Op::Wfe;
        asleep = true;
        check_wake();
        return;
    case Op::None:
    case Op::Unknown: return;
    }
}

// ---------------------------------------------------------------- the interface

CortexM3::CortexM3(Memory flash, Memory ram, Bus& peripherals, Diagnostics& diagnostics)
    : s_(std::make_unique<State>(flash, ram, peripherals, diagnostics)) {}
CortexM3::~CortexM3() = default;
CortexM3::State::State(Memory flash_memory, Memory ram_memory, Bus& peripherals, Diagnostics& diagnostics)
    : flash(flash_memory), ram(ram_memory), bus(peripherals), diag(diagnostics) {
    reset();
}
CortexM3::State::~State() = default;

void CortexM3::translated(bool on) {
    s_->translate = on;
    s_->translator.reset();
}
CortexM3Translator* CortexM3::translator() const { return s_->translator.get(); }

void CortexM3::reset() { s_->reset(); }

void CortexM3::start(std::uint32_t vector_table) {
    State& s = *s_;
    s.reset();
    s.vtor = vector_table;
    std::uint32_t stack = 0;
    std::uint32_t entry = 0;
    if (!s.read(vector_table, 4, stack) || !s.read(vector_table + 4, 4, entry))
        return;
    s.r[13] = stack & ~3u;
    s.r[14] = 0xFFFFFFFF;
    s.pc = entry & ~1u;
    if (!(entry & 1))
        s.stop("guest failure", "a reset vector into ARM code");
}

RunResult CortexM3::run(std::uint64_t max_cycles) {
    State& s = *s_;
    std::uint64_t used = 0;
    s.exit = false;
    StopReason reason = StopReason::Budget;
    if (s.translate && !s.translator && max_cycles >= kWorthIt && CortexM3Translator::possible())
        s.translator = std::make_unique<CortexM3Translator>(s);
    std::uint64_t by_hand_until = s.translator && max_cycles >= kWorthIt ? 0 : UINT64_MAX;
    for (;;) {
        if (s.diag.stopped()) {
            reason = StopReason::Fault;
            break;
        }
        if (s.reset_request) {
            reason = StopReason::Requested;
            break;
        }
        if (s.attention) {
            s.cost = 0;
            s.service();
            used += s.cost;
            s.now += s.cost;
            if (s.diag.stopped())
                continue;
        }
        if (s.asleep) {
            reason = StopReason::Sleep;
            break;
        }
        // Nothing but the counter and the end of the run can come before the next access to a device.
        if (s.now >= by_hand_until && used < max_cycles && s.now < s.zero_at) {
            const std::uint64_t least = std::min(max_cycles - used, s.zero_at - s.now);
            auto left = static_cast<std::int64_t>(std::min<std::uint64_t>(least, INT64_MAX));
            const std::int64_t given = left;
            const CortexM3Translator::Then then = s.translator->run(left);
            used += static_cast<std::uint64_t>(given - left);
            s.now += static_cast<std::uint64_t>(given - left);
            if (s.now >= s.zero_at)
                s.tick_expire();
            if (used >= max_cycles)
                break;
            if (left <= 0)
                continue;
            if (then == CortexM3Translator::Then::Rest)
                by_hand_until = s.now + static_cast<std::uint64_t>(left);
        }
        s.step();
        used += s.cost;
        s.now += s.cost;
        if (s.now >= s.zero_at)
            s.tick_expire();
        if (s.diag.stopped())
            continue;
        if (s.exit) {
            reason = StopReason::Requested;
            break;
        }
        if (s.asleep) {
            reason = StopReason::Sleep;
            break;
        }
        if (used >= max_cycles)
            break;
    }
    s.tell();
    return {used, reason};
}

void CortexM3::set_irq(unsigned line, bool level) {
    if (line >= State::kLines)
        throw std::out_of_range("CortexM3::set_irq");
    State& s = *s_;
    const std::uint64_t bit = std::uint64_t{1} << (16 + line);
    const bool rising = level && !(s.level & bit);
    s.level = level ? s.level | bit : s.level & ~bit;
    if (rising) {
        s.pending |= bit;
        s.attention = true;
        s.check_wake();
    }
}

std::uint32_t CortexM3::pc() const { return s_->pc; }
std::uint32_t CortexM3::reg(unsigned n) const { return n == 15 ? s_->pc : s_->r[n & 15]; }
void CortexM3::set_reg(unsigned n, std::uint32_t value) {
    if (n == 15) {
        s_->pc = value & ~1u;
    } else {
        s_->r[n & 15] = n == 13 ? value & ~3u : value;
    }
}
std::uint32_t CortexM3::xpsr() const { return s_->xpsr(); }
void CortexM3::end_run() { s_->exit = true; }

void CortexM3::flash_changed(std::uint32_t address, std::uint32_t size) {
    State& s = *s_;
    if (s.translator)
        s.translator->flash_changed(address, size);
    if (s.cache.empty() || !size)
        return;
    const std::uint64_t base = s.flash.base;
    const std::uint64_t end = base + 2 * s.cache.size();
    // A wide instruction may begin a halfword before the change.
    const std::uint64_t from = std::max<std::uint64_t>(base, address >= 2 ? (address & ~1u) - 2 : 0);
    const std::uint64_t to = std::min<std::uint64_t>(end, std::uint64_t{address} + size);
    for (std::uint64_t at = from; at < to; at += 2)
        s.cache[(at - base) / 2] = Insn{};
}

bool CortexM3::sleeping() const { return s_->asleep; }
bool CortexM3::deep_sleep() const { return s_->asleep && s_->sleepdeep; }
void CortexM3::wake_event() {
    s_->event = true;
    s_->check_wake();
}
bool CortexM3::reset_requested() const { return s_->reset_request; }

void CortexM3::pass(std::uint64_t cycles) {
    if (deep_sleep())
        return;
    s_->now += cycles;
    if (s_->now >= s_->zero_at)
        s_->tick_expire();
}

std::uint64_t CortexM3::cycles_to_systick() const {
    const State& s = *s_;
    if (!s.tick_on || !s.tick_int || s.zero_at == State::kNever || deep_sleep())
        return UINT64_MAX;
    return s.zero_at - s.now;
}

std::uint64_t CortexM3::instructions() const { return s_->instructions; }

}  // namespace vitaemu
