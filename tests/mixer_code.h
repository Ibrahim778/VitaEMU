// Programs for the processor of an audio mixer (docs/hardware/audio.md), instruction by
// instruction. All of them are the tests' own.
#pragma once

#include <cstdint>
#include <vector>

namespace vitaemu::mixer_code {

using Code = std::vector<std::uint16_t>;
constexpr int kOne = 0x400000;  // a half, as a fraction

// Registers, and the operands that go to memory.
enum : unsigned {
    r00 = 0,
    r01 = 1,
    r02 = 2,
    r03 = 3,
    r04 = 4,
    r05 = 5,
    r06 = 6,
    r07 = 7,
    r08 = 8,
    r09 = 9,
    r0a = 10,
    r0b = 11,
    r0c = 12,
    r0d = 13,
    r0e = 14,
    r0f = 15,
    r12 = 0x12,
    r13 = 19,
    r14 = 20,
    r15 = 21,
    r16 = 22,
    r17 = 23,
    r1a = 0x1a,
    r1b = 27,
    r1c = 28,
    r1d = 29,
    r1e = 30,
    r1f = 31,
    input0 = 0x40,
    input1 = 0x41,
    out = 0x42,
    enables = 0x58,
    target = 0x5b,
    times = 0x5c,
    mode = 0x60,
    command = 0x64,
    port = 0x65,
    flags = 0x66
};
constexpr unsigned kStay = 1, kUp = 2, kDown = 3, kBy = 4, kBack = 5, kBySecond = 6;
inline unsigned at(unsigned pointer, unsigned then = kStay) {
    return 0x20 | (pointer >= r1a ? 0x10 : 0) | (pointer & 1 ? 0x08 : 0) | then;
}

inline Code move(unsigned to, unsigned from) { return {static_cast<std::uint16_t>(0xa000 + (to << 7) + from)}; }
inline Code set(unsigned to, unsigned value) {
    return {static_cast<std::uint16_t>(0xf000 | to), static_cast<std::uint16_t>(value)};
}
// What set24 of r02, r03 or r08 begins with.
constexpr int set24_opcode(unsigned to) {
    switch (to) {
    case r02: return 0xf400;
    case r03: return 0xf500;
    default: return 0xf600;
    }
}
inline Code set24(unsigned to, int value) {  // r02, r03 or r08
    return {static_cast<std::uint16_t>(set24_opcode(to) | (value >> 16 & 0xFF)), static_cast<std::uint16_t>(value)};
}
inline Code load(unsigned to, unsigned from, bool y = false) {
    return {static_cast<std::uint16_t>(0xf200 | (y ? 0x80 : 0) | to), static_cast<std::uint16_t>(from)};
}
inline Code store(unsigned to, unsigned from, bool y = false) {
    return {static_cast<std::uint16_t>(0xf300 | (y ? 0x80 : 0) | from), static_cast<std::uint16_t>(to)};
}
inline Code branch(unsigned when, unsigned to) {
    return {static_cast<std::uint16_t>(0xe000 | when), static_cast<std::uint16_t>(to)};
}
inline Code branch_late(unsigned when, unsigned to) {
    return {static_cast<std::uint16_t>(0xe100 | when), static_cast<std::uint16_t>(to)};
}
inline Code repeat(unsigned count, unsigned last) {
    return {static_cast<std::uint16_t>(0xec00 | count), static_cast<std::uint16_t>(last)};
}
// What the multiplier does, what goes on between x memory and r02, and between y memory and r03.
inline Code mul(unsigned does, unsigned side = 0, unsigned x = 0, unsigned y = 0) {
    return {static_cast<std::uint16_t>(does << 10 | side << 7 | x << 4 | y)};
}
inline Code alu(unsigned what, unsigned a, unsigned b, unsigned beside = 0) {
    return {static_cast<std::uint16_t>(what << 10 | a << 8 | b << 6 | beside)};
}
constexpr unsigned kAdd = 0x18, kAddOther = 0x19, kTakeAway = 0x1a, kCompare = 0x1c, kAbsolute = 0x1e, kAnd = 0x22,
                   kOr = 0x24;                                    // the class and what it does
constexpr unsigned kZero = 0, kUnit = 0, kP = 1, kX = 2, kY = 3;  // an ALU's sides
constexpr unsigned kAlways = 0, kIfZero = 0x88, kIfNot = 0x08, kIfNegative = 0x90, kIfLimited = 0x98, kNoCommand = 0x30;

constexpr unsigned kBegin = 8;
inline Code operator+(Code a, const Code& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}
inline std::vector<std::uint32_t> words(Code code) {
    if (code.size() % 2)
        code.push_back(0);
    std::vector<std::uint32_t> all;
    for (std::size_t n = 0; n < code.size(); n += 2)
        all.push_back(code[n] | static_cast<std::uint32_t>(code[n + 1]) << 16);
    return all;
}

// A mixer of this file's own: it gives the sum of the last frame of both inputs, and beside it
// input 0 alone. What command 0x2010xx says is a mask for the sum; at first it lets everything through.
inline std::vector<std::uint32_t> sum() {
    const auto keeps = [](unsigned from, unsigned to) {
        return move(r04, from) + move(r05, from) + store(to, r04) + store(to + 1, r05) + Code{0xea00, 0};
    };
    const auto adds = [](unsigned side) {
        return load(r02, 0x10 + side) + load(r03, 0x12 + side) + alu(kAdd, kX, kY) + move(r02, r08) + load(r03, 0x20) +
               alu(kAnd, kX, kY) + move(out, r08);
    };
    const auto alone = [](unsigned side) { return load(r02, 0x10 + side) + move(out, r02); };
    const Code first = keeps(input0, 0x10);
    const Code second = keeps(input1, 0x12);
    const Code gives = adds(0) + adds(1) + alone(0) + alone(1) + Code{0xea00};
    const unsigned a = kBegin;
    const unsigned b = a + static_cast<unsigned>(first.size());
    const unsigned c = b + static_cast<unsigned>(second.size());
    const unsigned d = c + static_cast<unsigned>(gives.size());
    const Code begins = set24(r02, 0xFFFFFF) + store(0x20, r02) + set(enables, 0x77);
    const unsigned loop = d + static_cast<unsigned>(begins.size());
    return words(branch(kAlways, d) + branch(kAlways, a) + branch(kAlways, b) + branch(kAlways, c) + first + second +
                 gives + begins + branch(kNoCommand, loop) + move(r06, command) + move(r07, port) + store(0x20, r07) +
                 Code{0xf166, 0x40} + branch(kAlways, loop));
}

}  // namespace vitaemu::mixer_code
