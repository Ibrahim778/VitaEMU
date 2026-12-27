// The Thumb instructions the motion chip's programs are made of, taken apart. Encodings and
// their restrictions are those of the ARMv7-M Architecture Reference Manual, chapters A5 and A7;
// what it calls undefined or unpredictable comes out as Op::Unknown, as does what is not here.
#pragma once

#include <cstdint>

namespace vitaemu::cm3 {

enum class Op : std::uint8_t {
    None,     // not decoded yet
    Unknown,  // not an instruction we run
    // Data processing: rd = rn op (imm, or rm shifted by type and amount).
    And,
    Bic,
    Orr,
    Orn,
    Eor,
    Add,
    Adc,
    Sbc,
    Sub,
    Rsb,
    Mov,
    Mvn,
    Tst,
    Teq,
    Cmp,
    Cmn,
    ShiftReg,  // rd = rn shifted by rm
    Adr,       // rd = the word-aligned PC plus or minus imm
    Movt,
    Bfi,  // BFC is BFI with rn 15; lsb in amount, msb in imm
    Mul,
    Mla,
    Mls,
    Sdiv,
    Udiv,
    Sxtb,
    Sxth,
    Uxtb,
    Uxth,  // of rm rotated by amount
    Load,
    Store,  // rd; type is the width in bytes; offset imm, or rm shifted left by amount
    Ldrd,
    Strd,  // rd and ra
    Ldm,
    Stm,  // imm is the register list; kAdd: increment after, else decrement before
    B,
    Bcond,
    Bl,
    Blx,
    Bx,
    Cbz,
    Cbnz,  // imm: signed offset from the PC (the address + 4)
    It,    // imm: the new ITSTATE
    Cps,   // imm: the new PRIMASK
    Bkpt,
    Nop,
    Wfi,
    Wfe,
};

enum : std::uint8_t {
    kImm = 1,        // the second operand or the offset is imm
    kIndex = 2,      // the offset is applied before the access
    kAdd = 4,        // and upwards
    kWback = 8,      // the base takes the offset address
    kSign = 16,      // a load extends the sign
    kNotInIt = 32,   // unpredictable inside an IT block
    kCarrySet = 64,  // a modified immediate that leaves this in the carry
    kCarryClear = 128,
};

enum : std::uint8_t { kNoFlags, kFlags, kFlagsOutsideIt };
enum : std::uint8_t { kLsl, kLsr, kAsr, kRor, kRrx };

struct Insn {
    Op op = Op::None;
    std::uint8_t size = 2;  // bytes
    std::uint8_t rd = 0, rn = 0, rm = 0, ra = 0;
    std::uint8_t s = kNoFlags;
    std::uint8_t type = 0, amount = 0;
    std::uint8_t flags = 0;
    std::uint32_t imm = 0;
};

// Whether an instruction that starts with this halfword has a second one.
constexpr bool is_wide(std::uint16_t first) { return first >= 0xE800; }

// `second` is looked at only if the instruction is wide.
Insn decode(std::uint16_t first, std::uint16_t second);

}  // namespace vitaemu::cm3
