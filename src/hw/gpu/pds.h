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
    std::uint32_t at;
    unsigned words, reg;
    std::uint32_t stride = 0;  // for a vertex: how far its number moves at
};

// Something interpolated or read for every pixel; it goes to the next free registers.
struct PdsInput {
    std::uint32_t iterator;
    bool wide, iterated;       // two registers for a result as it is stored; the value itself is wanted
    bool textured, halves;     // a texture is read there, and gives four 16-bit floats
    TextureWords texture;
};

struct PdsProgram {
    std::vector<PdsLoad> loads;
    std::vector<PdsInput> inputs;
    std::uint32_t shader = 0;  // as the program names it: a code base and an offset
    bool has_shader = false;
};

// data is how many 16 bytes of data stand in front of the program.
PdsProgram read_pds(GpuView& memory, std::uint32_t at, unsigned data);

}  // namespace vitaemu
