// The small programs that fetch what a shader needs: which memory goes to which registers,
// what is interpolated, which textures are read, and which shader then runs.
// docs/hardware/gpu.md.
#pragma once

#include <cstdint>
#include <vector>

#include "hw/gpu/gpu_memory.h"
#include "hw/gpu/texture.h"

namespace vitaemu {

// Words of memory that go into a shader's registers.
struct PdsLoad {
    std::uint32_t at = 0;
    unsigned words = 0, reg = 0;
    std::uint32_t stride = 0;  // for a vertex: how far its number moves at
    bool by_copy = false;      // or how far the number of the copy that it belongs to does
};

// Something interpolated or read for every pixel; it goes to the next free registers.
struct PdsInput {
    std::uint32_t iterator = 0;
    unsigned value_registers = 0, texture_registers = 0;  // how many each gives, if there is one
    bool textured = false;
    unsigned format = 0;   // of what the texture gives: as it is stored, -, 16-bit floats, 32-bit ones
    bool partial = false;  // only as many channels as the registers hold
    TextureWords texture{};
};

// The number of the vertex itself, or of the copy that it belongs to, in a register.
struct PdsNumber {
    unsigned reg;
    bool by_copy;
    bool operator==(const PdsNumber&) const = default;
};

struct PdsProgram {
    std::vector<PdsLoad> loads;
    std::vector<PdsNumber> numbers;
    std::vector<PdsInput> inputs;
    std::uint32_t shader = 0;  // as the program names it: a code base and an offset
    bool has_shader = false;
};

// data is how many 16 bytes of data stand in front of the program.
PdsProgram read_pds(GpuView& memory, std::uint32_t at, unsigned data);

}  // namespace vitaemu
