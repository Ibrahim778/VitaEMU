// The small programs that fetch what a shader needs, and their processor: which memory goes to which registers, what is
// interpolated, which textures are read, and which shader then runs.
// docs/hardware/gpu.md (PDS programs).
#pragma once

#include <array>
#include <cstdint>
#include <functional>
#include <optional>
#include <span>
#include <vector>

#include "hw/gpu/gpu_memory.h"
#include "hw/gpu/texture.h"

namespace vitaemu {

// The two numbers that a program is started with: of a vertex and of the copy that it belongs to, or what has happened.
using PdsNumbers = std::array<std::uint32_t, 2>;

// A word as it follows from the two numbers, which may still be open: a constant, and each half of them so many times.
// Whatever a program works out of a vertex's number is such a sum, so that one run does for all vertices.
class PdsWord {
public:
    PdsWord() = default;
    explicit PdsWord(std::uint32_t constant) : constant_(constant) {}
    static PdsWord number(unsigned which);  // which is open

    bool operator==(const PdsWord&) const = default;
    std::uint32_t with(const PdsNumbers& numbers) const {
        std::uint32_t sum = constant_;
        for (unsigned n = 0; n < times_.size(); n++)
            sum += times_[n] * (numbers[n / 2] >> 16 * (n % 2) & 0xFFFF);
        return sum;
    }
    std::uint32_t known() const;  // throws GpuUnknown if it is open

    PdsWord half(bool upper) const;  // the same for half of any but a number itself
    PdsWord operator+(const PdsWord& other) const;
    PdsWord operator*(std::uint32_t by) const;

private:
    std::uint32_t constant_ = 0;
    std::array<std::uint32_t, 4> times_{};  // lower and upper half of the first number, then of the second
};

// Words of memory that go into a shader's registers.
struct PdsLoad {
    PdsWord at;
    unsigned words = 0, reg = 0;
};

// A word that goes there by itself.
struct PdsGiven {
    PdsWord value;
    unsigned reg = 0;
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

// What a run of a program gives out.
struct PdsProgram {
    // Whether one run does for all vertices where that is possible, or each has its own.
    static inline bool together_by_default = true;

    std::vector<PdsLoad> loads;
    std::vector<PdsGiven> given;
    std::vector<PdsInput> inputs;
    std::uint32_t shader = 0;  // as the program names it: a code base and an offset
    bool has_shader = false;
};

// Each of these runs a program, and throws GpuUnknown for whatever is not known.
// One that is started with no numbers: at, with so many rows of four words of data in front of its code.
PdsProgram run_pds(GpuView& memory, std::uint32_t at, unsigned rows);
// For one vertex, or once for all of them. Nothing: what it does goes by their numbers, and not only what it gives out.
PdsProgram run_pds_for_vertex(GpuView& memory, std::uint32_t at, unsigned rows, const PdsNumbers& numbers);
std::optional<PdsProgram> run_pds_for_vertices(GpuView& memory, std::uint32_t at, unsigned rows);
// For what has happened. word: the memory
PdsProgram run_pds_for_event(const std::function<std::uint32_t(std::uint32_t at)>& word, std::uint32_t at,
                             unsigned rows, const PdsNumbers& events);

}  // namespace vitaemu
