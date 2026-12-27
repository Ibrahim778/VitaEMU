// The Allegrex's vector unit (coprocessor 2): 128 registers of 32 bits, seen as singles, as
// vectors of 2 to 4 and as square matrices, and the prefixes that alter an instruction's
// operands. The encodings and what the operations do are from general knowledge of the PSP.
#pragma once

#include <cstdint>
#include <span>

namespace vitaemu {

struct AllegrexInsn;

// Control registers, as mtvc numbers them (from 128).
namespace vfpuctrl {
inline constexpr unsigned spfx = 0, tpfx = 1, dpfx = 2, cc = 3, rcx0 = 8, count = 16;
}
inline constexpr std::uint32_t kVfpuSamePrefix = 0xE4;  // a source prefix that changes nothing

struct VfpuState {
    // By the number that names a single: bits 0-1 the column, 2-4 the matrix, 5-6 the row.
    std::uint32_t v[128] = {};
    std::uint32_t ctrl[vfpuctrl::count] = {};
    void reset(bool exact = false);  // exact: with the random generator ready, as Allegrex::exact_vectors has it
};

// The singles that the name of a vector of n (1 to 4) stands for.
void vfpu_vector(unsigned name, unsigned n, unsigned (&regs)[4]);
// Those of a matrix of side n (2 to 4), as regs[column][row].
void vfpu_matrix(unsigned name, unsigned n, unsigned (&regs)[4][4]);

// What vcst's constant of a number (below 20) and vfim's half are as a single.
std::uint32_t vfpu_constant(unsigned number);
std::uint32_t vfpu_from_half(std::uint32_t half);

std::span<const AllegrexInsn> vfpu_table();

}  // namespace vitaemu
