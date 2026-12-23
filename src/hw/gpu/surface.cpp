#include "hw/gpu/surface.h"

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstring>

#include "hw/gpu/texture.h"

namespace vitaemu {

namespace {
// The control word.
constexpr std::uint32_t kLoadForced = 0x2, kStoreForced = 0x4, kLoadTiled = 0x1000, kStoreTiled = 0x1'0000, kEnabled = 0x10'0000;
constexpr std::uint32_t kKnown = 0x07FF'F7FE;
}  // namespace

void DepthSurface::set_up(GpuView& memory, std::uint32_t control, const std::array<std::uint32_t, 4>& at, unsigned width, unsigned height) {
    load_ = {};
    store_ = {};
    step_ = 1.0f / (1 << 24);
    if (control & ~kKnown)
        throw GpuUnknown("a depth surface with control " + std::to_string(control));
    const unsigned format = control >> 24 & 7;
    if (format == 2)
        step_ = 1.0f / 65535;
    const bool loads = control & kLoadForced, stores = control & kStoreForced;
    if (!loads && !stores)
        return;
    stride_ = ((control >> 3 & 0xFF) + 1) * kTile;
    if (!(control & kEnabled) || stride_ < width)
        throw GpuUnknown("a depth surface that is kept, with control " + std::to_string(control));
    if (loads)
        side(memory, load_, control >> 13 & 7, control >> 21 & 7, control & kLoadTiled, at[0], at[2], height);
    if (stores)
        side(memory, store_, control >> 17 & 7, format, control & kStoreTiled, at[1], at[3], height);
}

void DepthSurface::side(GpuView& memory, Side& s, unsigned planes, unsigned format, bool tiled, std::uint32_t depth, std::uint32_t stencil, unsigned height) {
    if (format > 2 || (format && !(planes & kDepth)) || ((planes & kMask) && (format || !(planes & kDepth))))
        throw GpuUnknown("a depth surface of format " + std::to_string(format) + " with planes " + std::to_string(planes));
    s.planes = planes;
    s.tiled = tiled;
    s.format = static_cast<Format>(format);
    const unsigned rows = (height + kTile - 1) / kTile * kTile;
    const auto map = [&](Plane& plane, std::uint32_t at, unsigned bytes) {
        plane.at = at & ~15u;  // the low bits say something else
        plane.bytes = bytes;
        for (std::uint32_t page = plane.at / GpuView::kPage; page <= (plane.at + stride_ * rows * bytes - 1) / GpuView::kPage; page++)
            plane.pages.push_back(memory.page(page * GpuView::kPage));
    };
    if (planes & kDepth)
        map(s.depth, depth, s.format == Format::Short ? 2 : 4);
    if ((planes & kStencil) && s.format != Format::Packed)
        map(s.stencil, stencil, 1);
}

std::uint8_t* DepthSurface::sample_at(const Plane& plane, bool tiled, unsigned x, unsigned y) const {
    const std::uint32_t n = tiled ? (y / kTile * (stride_ / kTile) + x / kTile) * kTile * kTile + y % kTile * kTile + x % kTile : y * stride_ + x;
    const std::uint32_t at = plane.at % GpuView::kPage + n * plane.bytes;
    return plane.pages[at / GpuView::kPage] + at % GpuView::kPage;
}

void DepthSurface::load(unsigned x, unsigned y, Sample& sample) const {
    if (load_.planes & kDepth) {
        std::uint32_t v = 0;
        std::memcpy(&v, sample_at(load_.depth, load_.tiled, x, y), load_.depth.bytes);
        if (load_.format == Format::Short) {
            sample.depth = static_cast<float>(v) / 65535.0f;
        } else if (load_.format == Format::Packed) {
            sample.depth = static_cast<float>(v & 0xFF'FFFF) / 16777215.0f;
            if (load_.planes & kStencil)
                sample.stencil = static_cast<std::uint8_t>(v >> 24);
        } else {
            // A depth is not below zero: the sign is free for the mask.
            sample.depth = std::bit_cast<float>(v & 0x7FFF'FFFF);
            if (load_.planes & kMask)
                sample.mask = static_cast<std::uint8_t>(v >> 31);
        }
    }
    if ((load_.planes & kStencil) && load_.format != Format::Packed)
        sample.stencil = *sample_at(load_.stencil, load_.tiled, x, y);
}

void DepthSurface::store(unsigned x, unsigned y, const Sample& sample) const {
    if (store_.planes & kDepth) {
        std::uint32_t v;
        if (store_.format == Format::Short) {
            v = static_cast<std::uint32_t>(std::lround(std::clamp(sample.depth, 0.0f, 1.0f) * 65535.0f));
        } else if (store_.format == Format::Packed) {
            v = static_cast<std::uint32_t>(std::llround(std::clamp(sample.depth, 0.0f, 1.0f) * 16777215.0));
            v |= static_cast<std::uint32_t>(sample.stencil) << 24;
        } else {
            v = std::bit_cast<std::uint32_t>(sample.depth) & 0x7FFF'FFFF;
            if (store_.planes & kMask)
                v |= static_cast<std::uint32_t>(sample.mask) << 31;
        }
        std::memcpy(sample_at(store_.depth, store_.tiled, x, y), &v, store_.depth.bytes);
    }
    if ((store_.planes & kStencil) && store_.format != Format::Packed)
        *sample_at(store_.stencil, store_.tiled, x, y) = sample.stencil;
}

}  // namespace vitaemu
