// The textures of the GPU: four words that say where one is and how it is stored, and its
// pixels taken apart. docs/hardware/gpu.md.
#pragma once

#include <array>
#include <cstdint>
#include <list>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

#include "hw/gpu/gpu_memory.h"

namespace vitaemu {

// Thrown for whatever the renderer has not learnt to do; it says what.
class GpuUnknown : public std::runtime_error {
public:
    explicit GpuUnknown(const std::string& what) : std::runtime_error(what) {}
};

using TextureWords = std::array<std::uint32_t, 4>;

struct Texture {
    // How an address outside the texture is brought back into it.
    enum class Outside : std::uint8_t { Repeat, Mirror, Clamp, MirrorOnce };

    unsigned width = 0, height = 0;
    Outside u = Outside::Repeat, v = Outside::Repeat;
    bool smooth_small = false, smooth_large = false;  // shown smaller, larger than it is: the four nearest pixels are mixed
    std::vector<std::uint32_t> pixels;                // red in the lowest byte, then green, blue and alpha
    std::vector<std::array<float, 4>> floats;         // instead of these, for formats that hold more

    // One pixel of every place; small says whether each is shown smaller than it is.
    void sample(const float* at_u, const float* at_v, const bool* small, float (*out)[64], unsigned count) const;
    std::uint32_t pixel(unsigned x, unsigned y) const { return pixels[std::size_t{y} * width + x]; }
    void pixel(unsigned x, unsigned y, unsigned n, float (*out)[64]) const {
        const std::size_t at = std::size_t{y} * width + x;
        for (unsigned c = 0; c < 4; c++)
            out[c][n] = floats.empty() ? static_cast<float>(pixels[at] >> (8 * c) & 255) * (1.0f / 255.0f) : floats[at][c];
    }
};

// Textures that were taken apart before, for as long as the memory under them stays the same.
class TextureCache {
public:
    const Texture& get(GpuView& memory, const TextureWords& words);
    void next_scene();
    void clear() { kept_.clear(); }

private:
    struct Kept {
        TextureWords words;
        std::vector<std::uint8_t> stored, palette;
        Texture texture;
        unsigned unused = 0;
    };
    std::list<Kept> kept_;
};

}  // namespace vitaemu
