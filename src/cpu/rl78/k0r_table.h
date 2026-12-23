// The instructions of the 78K0R, as the table of the manual lists them (Renesas
// R01US0029EJ0600, tables 5-5 and 5-7 to 5-10). docs/hardware/k0r.md has the rules.
#pragma once

#include <cstdint>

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
};

// nullptr: no such instruction. 11 (the ES: prefix), 21, 31, 61, 71 and FF are not rows.
const K0rInsn* k0r_decode(K0rMap map, std::uint8_t opcode);

}  // namespace vitaemu
