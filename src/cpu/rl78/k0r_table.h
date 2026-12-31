// The instructions of the 78K0R, as the table of the manual lists them (Renesas
// R01US0029EJ0600, tables 5-5 and 5-7 to 5-10). docs/hardware/k0r.md has the rules.
#pragma once

#include <cstdint>

#include "common/bytes.h"

namespace vitaemu {

class K0rCpu;

// One-byte opcodes are in the first map; 61, 71 and 31 lead to the other three.
enum class K0rMap { First, After61, After71, After31 };

struct K0rInsn {
    const char* text = nullptr;     // as the manual writes it: "MOV A, [DE + byte]", "SHL A, 3", "SEL RB2"
    std::uint8_t length = 0;        // bytes, without the ES: prefix
    std::uint8_t clocks = 0;        // a branch: when not taken
    std::uint8_t flash_clocks = 0;  // when its data was read from flash; 0 if the manual gives none
    bool es = false;                // may follow the ES: prefix
    void (*exec)(K0rCpu&) = nullptr;
    // Registers, bit n the one of K0rCpu::reg(n), bit 8 SP and bit 9 CS.
    std::uint16_t writes = 0, addresses = 0;  // what it finds an address with
};

// The map that a first byte of 61, 71 or 31 opens; First for every other byte.
constexpr K0rMap k0r_map_after(std::uint8_t byte) {
    switch (byte) {
    case 0x61: return K0rMap::After61;
    case 0x71: return K0rMap::After71;
    case 0x31: return K0rMap::After31;
    default: return K0rMap::First;
    }
}

// nullptr: no such instruction. 11 (the ES: prefix), 21, 31, 61, 71 and FF are not rows.
const K0rInsn* k0r_decode(K0rMap map, std::uint8_t opcode);

// Whether the instruction at `pc` writes a register that the next one finds an address with, which
// costs a clock (manual 7.2.5). Not for one that goes elsewhere: that comes after its own clocks.
bool k0r_waits(ByteSpan flash, std::uint32_t pc);

}  // namespace vitaemu
