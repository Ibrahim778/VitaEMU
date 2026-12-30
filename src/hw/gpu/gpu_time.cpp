#include "hw/gpu/gpu_time.h"

#include <algorithm>
#include <bit>
#include <cmath>

namespace vitaemu {

namespace {
constexpr unsigned kTile = 32, kPortion = 1024, kFew = 32;  // draws of fewer shapes are not counted for a portion
constexpr double kPipes = 15.6;                             // instructions a clock that the four cores' sixteen reach
constexpr double kLoaded = 0.16;  // clocks for each word that programs read from memory themselves
constexpr double kTexel = 0.39;   // nanoseconds for each byte of a texture
constexpr double kPixel = 0.69;   // the same for each pixel that goes to memory
constexpr double kVertex = 18.5;  // for each vertex, of 20 bytes
constexpr double kShape = 47;     // for each shape of a picture, once there are more than the chip has room for
constexpr double kRoom = 1000;

double in_clocks(double nanoseconds, double mhz) { return nanoseconds * mhz / 1000; }

unsigned tiles(unsigned size) { return (size + kTile - 1) / kTile; }
}  // namespace

std::uint32_t vertices_fetched(std::span<const std::uint32_t> corners, std::span<std::uint32_t> when) {
    // The one that goes is the one that came first, so one is there until so many others have come. The count begins
    // where those that never came are not.
    constexpr std::uint32_t kKept = 12;
    std::uint32_t fetched = kKept;
    for (const std::uint32_t corner : corners) {
        const std::uint32_t came = when[corner];
        const bool there = fetched - came < kKept;
        fetched += !there;
        when[corner] = there ? came : fetched;
    }
    return fetched - kKept;
}

void GeometryTime::draw(const Draw& draw) {
    tiles_ += std::max(0.0, draw.tiles - draw.shapes);  // the first of each shape costs nothing more
    vertices_ += draw.vertices;
    const double work =
        std::max({95.0, 6.9 * draw.shapes, 2.9 * draw.shapes + draw.vertices * std::max(7.0, draw.instructions / 4.0)});
    cores_[core_] += draw.changed ? 75 : 0;
    if (draw.shapes < kFew) {
        cores_[core_] += work;
        return;
    }
    for (std::uint32_t left = draw.shapes; left;) {
        if (portion_ == kPortion) {
            portion_ = 0;
            core_ = (core_ + 1) % cores_.size();
        }
        const std::uint32_t now = std::min(left, kPortion - portion_);
        cores_[core_] += work * now / draw.shapes;
        portion_ += now;
        left -= now;
    }
}

void GeometryTime::fence(std::uint64_t clocks) {
    cores_.fill(*std::ranges::max_element(cores_) + static_cast<double>(clocks));
}

std::uint64_t GeometryTime::clocks(unsigned width, unsigned height, unsigned samples, double mhz) const {
    // The tiler has a place for each tile of the next larger power of two.
    const auto places = [](unsigned size) { return std::max(std::bit_ceil(size), kTile) / kTile; };
    const double across = places(width * (samples == 4 ? 2 : 1));
    const double down = places(height * (samples > 1 ? 2 : 1));
    const double all = (samples > 1 ? 0.8 : 1) * across * down;
    return static_cast<std::uint64_t>(22'000 + 9.6 * all + in_clocks(100'000 + std::max(0.0, 129 * all - 10'000), mhz) +
                                      11.5 * tiles_ +
                                      std::max(*std::ranges::max_element(cores_), in_clocks(kVertex * vertices_, mhz)));
}

void PictureTime::draw(const Draw& draw) {
    // While some pixels wait for memory the cores go on with others, so the slower of the two counts.
    const double each = std::max(
        {1.5,
         draw.instructions + (draw.asked ? 0.7 * draw.textures : 0) + (draw.late ? 1.7 : 0) + (draw.opaque ? 0 : 0.1),
         1.8 * draw.textures, kLoaded * kPipes * draw.loads});
    work_.push_back({draw.pixels, draw.pixels * each / kPipes, kTexel * draw.texels, draw.opaque});
    shapes_ += draw.shapes;
    far_ += draw.pixels > 0 ? draw.shapes : 0;
    tiles_ += draw.tiles;
}

std::uint64_t PictureTime::clocks(const Picture& p, double mhz) const {
    const double pixels = double{1} * p.width * p.height;
    const double touched = std::min(pixels, tiles_ * kTile * kTile);
    double opaque = 0;
    double opaque_clocks = 0;
    double shading = 0;
    for (const Work& w : work_) {
        const double took = std::hypot(w.clocks, in_clocks(w.memory, mhz));
        (w.opaque ? opaque_clocks : shading) += took;
        opaque += w.opaque ? w.pixels : 0;
    }
    if (opaque > 0)
        shading += opaque_clocks * std::min(1.0, pixels / opaque);
    shading += std::max(0.0, touched - opaque) * 0.096;  // the background; tiles without a shape cost nothing
    double all = 27'500 + 27.0 * tiles(p.width) * tiles(p.height) * p.samples + in_clocks(115'000, mhz);
    all += std::max(shading, in_clocks(kPixel * touched, mhz));
    all += 3.0 * shapes_ + in_clocks(kShape * std::max(0.0, far_ - kRoom), mhz);
    all += pixels * ((p.stores ? 0.21 : 0) + (p.loads ? 0.165 : 0) + (p.wide ? 0.105 : 0));
    return static_cast<std::uint64_t>(all);
}

std::uint64_t transfer_clocks(std::uint64_t pixels, unsigned bytes, bool fills, bool halves) {
    const auto each = [&] {
        if (halves)
            return 0.5;
        return fills ? 0.0625 * bytes : 0.03 + 0.063 * bytes;
    };
    return 8'000 + static_cast<std::uint64_t>(static_cast<double>(pixels) * each());
}

}  // namespace vitaemu
