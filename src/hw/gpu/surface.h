// Depth, stencil and mask of a scene in memory: what is there before it is drawn, and what
// stays there after. docs/hardware/gpu.md.
#pragma once

#include <array>
#include <cstdint>
#include <vector>

#include "hw/gpu/gpu_memory.h"

namespace vitaemu {

class DepthSurface {
public:
    static constexpr unsigned kTile = 32;  // the surface is taken in squares of so many samples

    // What one sample has.
    struct Sample {
        float depth;
        std::uint8_t stencil, mask;
    };

    // control, and the four addresses: the depth before and after, the stencil before and
    // after. width and height are of the picture in samples. Throws GpuUnknown.
    void set_up(GpuView& memory, std::uint32_t control, const std::array<std::uint32_t, 4>& at, unsigned width, unsigned height);

    bool loads() const { return load_.planes != 0; }
    bool stores() const { return store_.planes != 0; }
    bool keeps_mask() const { return load_.planes & kMask; }
    float step() const { return step_; }  // the least by which two depths differ

    // Every page that it reads or writes, which work may replace by another place of the same.
    template <typename Work>
    void for_pages(Work&& work) {
        for (Plane* plane : {&load_.depth, &load_.stencil, &store_.depth, &store_.stencil})
            for (std::uint8_t*& page : plane->pages)
                work(page);
    }

    // One sample, which only changes what the surface has of it.
    void load(unsigned x, unsigned y, Sample& sample) const;
    void store(unsigned x, unsigned y, const Sample& sample) const;

private:
    static constexpr unsigned kStencil = 1, kDepth = 2, kMask = 4;
    enum class Format { Float, Packed, Short };  // of the depth; Packed has the stencil too
    struct Plane {
        std::uint32_t at = 0;
        unsigned bytes = 0;  // of one sample
        std::vector<std::uint8_t*> pages;
    };
    struct Side {
        unsigned planes = 0;
        bool tiled = false;
        Format format = Format::Float;
        Plane depth, stencil;
    };

    void side(GpuView& memory, Side& side, unsigned planes, unsigned format, bool tiled, std::uint32_t depth, std::uint32_t stencil, unsigned height);
    std::uint8_t* sample_at(const Plane& plane, bool tiled, unsigned x, unsigned y) const;

    Side load_, store_;
    unsigned stride_ = 0;  // samples
    float step_ = 1.0f / (1 << 24);
};

}  // namespace vitaemu
