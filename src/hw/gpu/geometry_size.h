// How much geometry memory the shapes of a scene take, which decides when the tiler needs another page of
// it. A rule of our own that gives what was measured on a dev kit: docs/hardware/gpu.md (Geometry memory),
// STANDINS row 500.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <span>
#include <utility>

namespace vitaemu {

class GeometrySize {
public:
    static constexpr unsigned kPage = 4096, kCores = 4, kPortion = 1024;  // shapes that a core has at a time
    // A picture is divided into 4 x 4 parts, or 2 x 2 if it is small, and the memory for the shapes of each is
    // apart. The two registers have where the second to the fourth of them start, across and down, in tiles of
    // 32 x 32 pixels; the uppermost bit of the first says that there are so many. Samples: for each pixel.
    void divide(std::uint32_t across, std::uint32_t down, int samples_across = 1, int samples_down = 1) {
        const bool many = across >> 31;
        const auto starts = [&](std::uint32_t v, int samples) {
            const int second = static_cast<int>(v >> 22 & 0x1FF) * samples, third = static_cast<int>(v >> 12 & 0x3FF) * samples, fourth = static_cast<int>(v & 0xFFF) * samples;
            return many ? std::array<int, 3>{second, third, fourth} : std::array<int, 3>{third, 0, 0};
        };
        across_ = starts(across, samples_across);
        down_ = starts(down, samples_down);
        parts_down_ = many ? 4 : 2;
    }
    // Bytes that each of the vertices has beside its place
    void draw(unsigned bytes) {
        vertex_ = kPlace + bytes;
        draws_++;
    }
    struct Shape {
        int left, top, right, bottom;                      // the tiles that it may be in, the last ones included
        std::span<const std::uint32_t> corners;            // the numbers of its vertices
        const std::array<std::array<float, 2>, 3>* at = nullptr;  // where they are, in tiles, if it is a triangle
    };
    // more(core, part) is called for each page that it needs.
    template <typename More>
    void shape(const Shape& s, More&& more) {
        const unsigned core = core_of(0);
        shapes_++;
        std::array<std::uint32_t, 3> added{};
        unsigned count = 0;
        const auto find_added = [&] {
            count = 0;
            for (const std::uint32_t corner : s.corners)
                if (std::find(corners_.begin(), corners_.begin() + corners_in_, corner) == corners_.begin() + corners_in_ && std::find(added.begin(), added.begin() + count, corner) == added.begin() + count)
                    added[count++] = corner;
        };
        find_added();
        const bool first = open_ != draws_ || core != core_ || corners_in_ + count > kMost;
        if (first) {
            open_ = draws_, core_ = core, corners_in_ = 0, parts_in_ = 0;
            std::fill(rows_.begin() + top_, rows_.begin() + bottom_ + 1, Row{});
            top_ = all_top_ = s.top, bottom_ = all_bottom_ = s.bottom;
            find_added();
        }
        std::copy_n(added.begin(), count, corners_.begin() + corners_in_);
        corners_in_ += count;
        const auto use = [&](unsigned& left, unsigned part, unsigned bytes) {
            for (; left < bytes; left += kPage)
                more(core, part);
            left -= bytes;
        };
        unsigned shared = (first ? kHead : 0) + kShape + count * vertex_;  // what is there once, whatever parts it is in
        for (int across = part_of(across_, s.left); across <= part_of(across_, s.right); across++)
            for (int down = part_of(down_, s.top); down <= part_of(down_, s.bottom); down++) {
                const unsigned number = static_cast<unsigned>(across * parts_down_ + down);  // as the driver numbers them
                Part& part = parts_[core][number];
                const int left = std::max(s.left, start_of(across_, across)), right = std::min(s.right, end_of(across_, across));
                unsigned tiles = 0;
                for (int y = std::max(s.top, start_of(down_, down)); y <= std::min(s.bottom, end_of(down_, down)); y++) {
                    const auto [from, to] = reach(s, y);
                    for (int word = left / 64; word <= right / 64; word++) {
                        const std::uint64_t bits = bits_of(std::max(from, left), std::min(to, right), word);
                        Row& row = rows_[static_cast<std::size_t>(y)];
                        tiles += static_cast<unsigned>(std::popcount(bits & ~row.any[static_cast<std::size_t>(word)]));
                        row.any[static_cast<std::size_t>(word)] |= bits;
                        if (first)
                            row.all[static_cast<std::size_t>(word)] |= bits;
                    }
                }
                use(part.data, number, std::exchange(shared, 0u) + (tiles && !(parts_in_ >> number & 1) ? kInPart : 0));
                parts_in_ |= unsigned{tiles != 0} << number;
                use(part.tiles, number, tiles * (first ? kInTile : kInTile + kSome));
            }
        top_ = std::min(top_, s.top), bottom_ = std::max(bottom_, s.bottom);
        // Tiles that all of the block's shapes were in so far, and this one is not
        for (int y = all_top_; y <= all_bottom_ && !first; y++) {
            const auto [from, to] = y < s.top || y > s.bottom ? std::pair{1, 0} : reach(s, y);
            for (int word = 0; word < 4; word++) {
                std::uint64_t& all = rows_[static_cast<std::size_t>(y)].all[static_cast<std::size_t>(word)];
                for (std::uint64_t gone = all & ~bits_of(from, to, word); gone; gone &= gone - 1) {
                    const unsigned number = static_cast<unsigned>(part_of(across_, word * 64 + std::countr_zero(gone)) * parts_down_ + part_of(down_, y));
                    use(parts_[core][number].tiles, number, kSome);
                }
                all &= bits_of(from, to, word);
            }
        }
    }
    // Which core has the shape that is so many after the last one
    unsigned core_of(std::uint32_t after) const { return (shapes_ + after) / kPortion % kCores; }
    // All is drawn: whatever comes starts pages of its own.
    void forget() {
        parts_ = {};
        open_ = 0;
    }

private:
    // A block of shapes has up to so many corners. Bytes: a corner's place, depth and 1/w; what a block has once,
    // and for each part of the picture that it is in; a shape's corners in it; and what a tile has for each
    // block, with or without a word that says which of the shapes are in it.
    static constexpr unsigned kMost = 16, kPlace = 12, kHead = 12, kInPart = 20, kShape = 2, kInTile = 8, kSome = 4;
    struct Part {
        unsigned data = 0, tiles = 0;  // what is left of the last page of each
    };
    struct Row {  // a bit for each tile across
        std::array<std::uint64_t, 4> any{}, all{};  // that some, or all, of the block's shapes are in
    };

    // The first and the last tile of a line that a shape is in
    static std::pair<int, int> reach(const Shape& s, int y) {
        if (!s.at || s.left == s.right || s.top == s.bottom)
            return {s.left, s.right};
        float from = 1e9f, to = -1e9f;
        const float upper = static_cast<float>(y), lower = upper + 1;
        for (std::size_t k = 0; k < 3; k++) {
            std::array<float, 2> a = (*s.at)[k], b = (*s.at)[(k + 1) % 3];
            if (a[1] > b[1])
                std::swap(a, b);
            if (a[1] > lower || b[1] < upper)
                continue;
            const auto across = [&](float down) { return a[0] + (b[0] - a[0]) * ((down - a[1]) / (b[1] - a[1])); };
            const float first = a[1] < upper ? across(upper) : a[0], last = b[1] > lower ? across(lower) : b[0];
            from = std::min({from, first, last}), to = std::max({to, first, last});
        }
        const auto tile = [&](float at) { return std::clamp(static_cast<int>(std::clamp(at, 0.0f, 255.0f)), s.left, s.right); };
        return from > to ? std::pair{s.left, s.right} : std::pair{tile(from), tile(to)};
    }
    static std::uint64_t bits_of(int from, int to, int word) {
        from = std::max(from - word * 64, 0), to = std::min(to - word * 64, 63);
        return from > to ? 0 : ~std::uint64_t{0} >> (63 - (to - from)) << from;
    }

    static int part_of(const std::array<int, 3>& starts, int tile) {
        int part = 0;
        for (const int start : starts)
            part += start && tile >= start;
        return part;
    }
    static int start_of(const std::array<int, 3>& starts, int part) { return part ? starts[static_cast<unsigned>(part) - 1] : 0; }
    static int end_of(const std::array<int, 3>& starts, int part) { return part < 3 && starts[static_cast<unsigned>(part)] ? starts[static_cast<unsigned>(part)] - 1 : 4096; }

    std::array<int, 3> across_{}, down_{};
    int parts_down_ = 4;
    std::array<std::array<Part, 16>, kCores> parts_{};
    std::uint32_t draws_ = 0, shapes_ = 0;
    unsigned vertex_ = 0;
    // The block that is open: of which draw and core it is, its corners, the parts of the picture and the lines
    // of tiles that it is in, and the lines where all of its shapes may be
    std::uint32_t open_ = 0, parts_in_ = 0;
    unsigned core_ = 0, corners_in_ = 0;
    std::array<std::uint32_t, kMost> corners_{};
    int top_ = 0, bottom_ = -1, all_top_ = 0, all_bottom_ = -1;
    std::array<Row, 256> rows_{};
};

}  // namespace vitaemu
