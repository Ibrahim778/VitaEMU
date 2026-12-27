// The arithmetic of the PSP's vector unit to the last bit, as others measured it on PSPs: products, sums of
// products, the functions and the random numbers. All on the bits of singles, since its NaN is one that a PC changes.
//
// The rules are those that PPSSPP's authors found (https://github.com/hrydgard/ppsspp/issues/16946 and 21070) and
// use (Core/MIPS/MIPSVFPUUtils.cpp, Copyright (c) 2012- PPSSPP Project, GNU General Public License 2.0 or later),
// and the tables are theirs; the code is not.
//
// Used with --psp-exact (docs/hardware/psp.md, "Exactly").
#pragma once

#include <array>
#include <cstdint>

namespace vitaemu::vfpu_exact {

inline constexpr std::uint32_t kNan = 0x7F800001;

// Denormals are nothing on both sides, and results are to the nearest.
std::uint32_t times(std::uint32_t a, std::uint32_t b);
std::uint32_t over(std::uint32_t a, std::uint32_t b);
std::uint32_t plus(std::uint32_t a, std::uint32_t b);  // nobody has measured this one: taken to be as the others

using Four = std::array<std::uint32_t, 4>;
// a[0] b[0] + ... + a[3] b[3]
std::uint32_t dot(const Four& a, const Four& b);

std::uint32_t reciprocal(std::uint32_t x);
std::uint32_t root(std::uint32_t x);
std::uint32_t reciprocal_root(std::uint32_t x);
std::uint32_t power(std::uint32_t x);      // 2^x
std::uint32_t logarithm(std::uint32_t x);  // to the base of 2
std::uint32_t sine(std::uint32_t x);       // of quarter turns
std::uint32_t cosine(std::uint32_t x);
std::uint32_t arcsine(std::uint32_t x);  // in quarter turns

// The random generator lives in eight control registers: 16 bits of its state in each and four of what it carries.
using Random = std::uint32_t[8];
void start(Random& state);  // as the kernel gives it to a new thread
void seed(Random& state, std::uint32_t value);
std::uint32_t draw(Random& state);
inline std::uint32_t kept(std::uint32_t value) { return 0x3F800000 | (value & 0xFFFFF); }  // of what is written to one

}  // namespace vitaemu::vfpu_exact
