// How much geometry memory the shapes of a scene take, which decides when the tiler needs another page of
// it. An estimate of our own: docs/hardware/gpu.md (Geometry memory), STANDINS row 500.
#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace vitaemu {

class GeometrySize {
public:
    static constexpr unsigned kPage = 4096, kCores = 4, kPortion = 1024;  // shapes that a core has at a time
    // A picture is divided into up to 4 x 4 parts, and the memory for the shapes of each is apart. The two
    // registers have where the second to the fourth of them start, across and down, in tiles of 32 x 32 samples.
    void divide(std::uint32_t across, std::uint32_t down) {
        const auto starts = [](std::uint32_t v) { return std::array<int, 3>{static_cast<int>(v >> 22 & 0x1FF), static_cast<int>(v >> 12 & 0x3FF), static_cast<int>(v & 0xFFF)}; };
        across_ = starts(across);
        down_ = starts(down);
    }
    // values: 32-bit words that a vertex has beside its place; halves: how many values take half a word
    void draw(unsigned values, unsigned halves) {
        vertex_ = kPlace + 4 * values - 2 * halves;
        draws_++;
    }
    // A shape in these tiles, the last ones included, with so many corners, of which so many are not of the
    // shape before it. more(core, part) is called for each page that it needs.
    template <typename More>
    void shape(int left, int top, int right, int bottom, unsigned corners, unsigned added, More&& more) {
        const unsigned core = core_of(0);
        shapes_++;
        for (int down = part_of(down_, top); down <= part_of(down_, bottom); down++)
            for (int across = part_of(across_, left); across <= part_of(across_, right); across++) {
                const unsigned part = static_cast<unsigned>(down * 4 + across);
                add(parts_[core][part], {std::max(left, start_of(across_, across)), std::max(top, start_of(down_, down)), std::min(right, end_of(across_, across)), std::min(bottom, end_of(down_, down))},
                    corners, added, [&] { more(core, part); });
            }
    }
    // Which core has the shape that is so many after the last one
    unsigned core_of(std::uint32_t after) const { return (shapes_ + after) / kPortion % kCores; }
    // All is drawn: whatever comes starts pages of its own.
    void forget() { parts_ = {}; }

private:
    // Bytes: a vertex's place, depth and 1/w; the head of a block of shapes, and a shape's corners in it;
    // what a tile has for each block with something in it
    static constexpr unsigned kPlace = 12, kHead = 16, kShape = 4, kInTile = 8, kBlock = 32;
    struct Box {
        int left, top, right, bottom;
        unsigned tiles() const { return static_cast<unsigned>((right - left + 1) * (bottom - top + 1)); }
    };
    struct Part {
        std::uint32_t draw = 0, shapes = 0;  // of the block that is open
        Box box{};
        unsigned data = 0, tiles = 0;        // what is left of the last page of each
    };

    static int part_of(const std::array<int, 3>& starts, int tile) {
        int part = 0;
        for (const int start : starts)
            part += start && tile >= start;
        return part;
    }
    static int start_of(const std::array<int, 3>& starts, int part) { return part ? starts[static_cast<unsigned>(part) - 1] : 0; }
    static int end_of(const std::array<int, 3>& starts, int part) { return part < 3 && starts[static_cast<unsigned>(part)] ? starts[static_cast<unsigned>(part)] - 1 : 4096; }

    template <typename More>
    void add(Part& part, const Box& box, unsigned corners, unsigned added, More&& more) {
        const auto use = [&](unsigned& left, unsigned bytes) {
            for (; left < bytes; left += kPage)
                more();
            left -= bytes;
        };
        if (part.draw != draws_ || part.shapes == kBlock) {
            part.draw = draws_;
            part.shapes = 0;
            part.box = box;
            use(part.data, kHead);
            use(part.tiles, kInTile * box.tiles());
        } else {
            const unsigned before = part.box.tiles();
            part.box = {std::min(part.box.left, box.left), std::min(part.box.top, box.top), std::max(part.box.right, box.right), std::max(part.box.bottom, box.bottom)};
            use(part.tiles, kInTile * (part.box.tiles() - before));
        }
        use(part.data, kShape + (part.shapes++ ? added : corners) * vertex_);
    }

    std::array<int, 3> across_{}, down_{};
    std::array<std::array<Part, 16>, kCores> parts_{};
    std::uint32_t draws_ = 0, shapes_ = 0;
    unsigned vertex_ = 0;
};

}  // namespace vitaemu
