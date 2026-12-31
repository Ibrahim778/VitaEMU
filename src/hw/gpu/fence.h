// A program that a stream of geometry has every pipe of all cores run, and goes on only when it says so: the fence
// between vertices, after which all that earlier ones have written is there for later ones.
// docs/hardware/gpu.md (The fence).
#pragma once

#include <cstdint>

#include "hw/gpu/gpu_memory.h"
#include "hw/gpu/usse.h"

namespace vitaemu {

// at, rows: the PDS program that starts it, and how many rows of data that has. Gives how many clocks it took.
// Throws GpuUnknown for whatever is not known, and for a program after which the stream still waits.
std::uint64_t run_on_every_pipe(GpuView& memory, const CodeBases& bases, std::uint32_t at, unsigned rows);

}  // namespace vitaemu
