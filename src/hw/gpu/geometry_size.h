// How much geometry memory the shapes of a scene take, which decides when the tiler needs another page of
// it. A rule of our own that gives what was measured on a dev kit: docs/hardware/gpu.md (Geometry memory),
// STANDINS row 387.
#pragma once

#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

#include "common/simd.h"

namespace vitaemu {

class GeometrySize {
public:
    static constexpr unsigned kPage = 4096, kCores = 4, kPortion = 1024;  // shapes that a core has at a time
    static constexpr unsigned kPlace = 12;                                // bytes of a corner's place, depth and 1/w
    // A picture is divided into 4 x 4 parts, or 2 x 2 if it is small, and the memory for the shapes of each is
    // apart. The two registers have where the second to the fourth of them start, across and down, in tiles of
    // 32 x 32 pixels; the uppermost bit of the first says that there are so many. Samples: for each pixel.
    void divide(std::uint32_t across, std::uint32_t down, int samples_across = 1, int samples_down = 1) {
        const bool many = across >> 31;
        const auto starts = [&](std::uint32_t v, int samples) {
            const int second = static_cast<int>(v >> 22 & 0x1FF) * samples;
            const int third = static_cast<int>(v >> 12 & 0x3FF) * samples;
            const int fourth = static_cast<int>(v & 0xFFF) * samples;
            return many ? std::array<int, 3>{second, third, fourth} : std::array<int, 3>{third, 0, 0};
        };
        across_ = starts(across, samples_across);
        down_ = starts(down, samples_down);
        parts_down_ = many ? 4 : 2;
        for (unsigned tile = 0; tile < kTiles; tile++) {
            column_[tile] = static_cast<std::uint8_t>(part_of(across_, static_cast<int>(tile)) * parts_down_);
            line_[tile] = static_cast<std::uint8_t>(part_of(down_, static_cast<int>(tile)));
        }
    }
    // Bytes that each of the vertices has beside its place, and how many vertices there are
    void draw(unsigned bytes, std::size_t vertices) {
        vertex_ = kPlace + bytes;
        draws_++;
        if (in_block_.size() < vertices)
            in_block_.resize(vertices);
    }
    struct Shape {
        int left = 0, top = 0, right = 0, bottom = 0;             // the tiles that it may be in, the last ones included
        std::span<const std::uint32_t> corners;                   // the numbers of its vertices
        const std::array<std::array<float, 2>, 3>* at = nullptr;  // where they are, in tiles, if it is a triangle
    };
    // more(core, part) is called for each page that it needs.
    template <typename More>
    void shape(const Shape& s, const More& more) {
        const unsigned core = core_of(0);
        shapes_++;
        // Gives the block its corners, and says how many it did not have yet
        const auto add = [&] {
            unsigned count = 0;
            for (const std::uint32_t corner : s.corners)
                count += std::exchange(in_block_[corner], block_) != block_;
            return count;
        };
        bool first = open_ != draws_ || core != core_;
        unsigned count = first ? 0 : add();
        if (first || corners_in_ + count > kMost) {
            first = true;
            open_ = draws_;
            core_ = core;
            corners_in_ = 0;
            parts_in_ = 0;
            all_ = 0;
            block_++;
            std::fill_n(rows_.begin() + top_, bottom_ + 1 - top_, Row{});
            top_ = all_top_ = s.top;
            bottom_ = all_bottom_ = s.bottom;
            count = add();
        }
        corners_in_ += count;
        const auto use = [&](unsigned& left, unsigned part, unsigned bytes) {
            for (; left < bytes; left += kPage)
                more(core, part);
            left -= bytes;
        };
        unsigned shared =
            (first ? kHead : 0) + kShape + count * vertex_;  // what is there once, whatever parts it is in
        const auto put = [&](unsigned number, unsigned tiles) {
            Part& part = parts_[core][number];
            use(part.data, number, std::exchange(shared, 0u) + (tiles && !(parts_in_ >> number & 1) ? kInPart : 0));
            parts_in_ |= unsigned{tiles != 0} << number;
            use(part.tiles, number, tiles * (first ? kInTile : kInTile + kSome));
        };
        const unsigned part = part_at(s.left, s.top);
        const bool there = !first && has(s);  // most are only in tiles that the block has already
        if (there)
            put(part, 0);
        if (there && !all_)
            return;
        const Lines lines(s);
        // How many tiles between two columns of a line the shape brings to the block
        const auto brought = [&](int y, int left, int right) {
            const auto [from, to] = lines.reach(y);
            Row& row = rows_[static_cast<std::size_t>(y)];
            unsigned tiles = 0;
            for (int word = left / 64; word <= right / 64; word++) {
                const std::uint64_t bits = bits_of(std::max(from, left), std::min(to, right), word);
                tiles += static_cast<unsigned>(std::popcount(bits & ~row.any[static_cast<std::size_t>(word)]));
                row.any[static_cast<std::size_t>(word)] |= bits;
                if (first) {
                    row.all[static_cast<std::size_t>(word)] |= bits;
                    all_ += static_cast<unsigned>(std::popcount(bits));
                }
            }
            return tiles;
        };
        if (!there && part == part_at(s.right, s.bottom)) {
            unsigned tiles = 0;
            for (int y = s.top; y <= s.bottom; y++)
                tiles += brought(y, s.left, s.right);
            put(part, tiles);
        } else if (!there) {
            for (int across = part_of(across_, s.left); across <= part_of(across_, s.right); across++) {
                for (int down = part_of(down_, s.top); down <= part_of(down_, s.bottom); down++) {
                    const int left = std::max(s.left, start_of(across_, across));
                    const int right = std::min(s.right, end_of(across_, across));
                    unsigned tiles = 0;
                    for (int y = std::max(s.top, start_of(down_, down)); y <= std::min(s.bottom, end_of(down_, down));
                         y++)
                        tiles += brought(y, left, right);
                    put(static_cast<unsigned>(across * parts_down_ + down), tiles);  // as the driver numbers them
                }
            }
        }
        top_ = std::min(top_, s.top);
        bottom_ = std::max(bottom_, s.bottom);
        if (first)
            return;
        // Tiles that all of the block's shapes were in so far, and this one is not
        for (int y = all_top_; y <= all_bottom_ && all_; y++) {
            std::array<std::uint64_t, 4>& all = rows_[static_cast<std::size_t>(y)].all;
            if (!(all[0] | all[1] | all[2] | all[3]))
                continue;
            const auto [from, to] = y < s.top || y > s.bottom ? std::pair{1, 0} : lines.reach(y);
            for (int word = 0; word < 4; word++) {
                std::uint64_t& of = all[static_cast<std::size_t>(word)];
                if (!of)
                    continue;
                const std::uint64_t in = bits_of(from, to, word);
                for (std::uint64_t gone = of & ~in; gone; gone &= gone - 1) {
                    const unsigned number = part_at(word * 64 + std::countr_zero(gone), y);
                    use(parts_[core][number].tiles, number, kSome);
                    all_--;
                }
                of &= in;
            }
        }
    }
    // Which core has the shape that is so many after the last one
    unsigned core_of(std::uint32_t after) const { return core_of(shapes_, after); }
    static unsigned core_of(std::uint32_t shapes, std::uint32_t after) { return (shapes + after) / kPortion % kCores; }
    std::uint32_t shapes() const { return shapes_; }  // so far
    // All is drawn: whatever comes starts pages of its own.
    void forget() {
        parts_ = {};
        open_ = 0;
    }

private:
    // A block of shapes has up to so many corners. Bytes: what a block has once,
    // and for each part of the picture that it is in; a shape's corners in it; and what a tile has for each
    // block, with or without a word that says which of the shapes are in it.
    static constexpr unsigned kTiles = 256, kMost = 16, kHead = 12, kInPart = 20, kShape = 2, kInTile = 8, kSome = 4;
    struct Part {
        unsigned data = 0, tiles = 0;  // what is left of the last page of each
    };
    struct Row {                                    // a bit for each tile across
        std::array<std::uint64_t, 4> any{}, all{};  // that some, or all, of the block's shapes are in
    };

    // Whether the open block has all tiles of a shape's box
    bool has(const Shape& s) const {
        const int word = s.left / 64;
        if (word != s.right / 64 || s.top < top_ || s.bottom > bottom_)
            return false;
        const std::uint64_t bits = bits_of(s.left, s.right, word);
        std::uint64_t lacks = 0;
        for (int y = s.top; y <= s.bottom; y++)
            lacks |= bits & ~rows_[static_cast<std::size_t>(y)].any[static_cast<std::size_t>(word)];
        return !lacks;
    }
    // Which tiles of a line a shape is in, from the first to the last one. All sides at once and without a
    // branch: which way it would go is another one for each shape, and there are many.
    class Lines {
    public:
        explicit Lines(const Shape& s) : shape_(s), slanted_(s.at && s.left != s.right && s.top != s.bottom) {
            if (!slanted_)
                return;
            const __m128 two = _mm_loadu_ps((*s.at)[0].data());
            const __m128 third = _mm_castsi128_ps(_mm_loadl_epi64(reinterpret_cast<const __m128i*>((*s.at)[2].data())));
            const __m128 x = _mm_shuffle_ps(two, third, _MM_SHUFFLE(0, 0, 2, 0));
            const __m128 y = _mm_shuffle_ps(two, third, _MM_SHUFFLE(1, 1, 3, 1));  // the last one twice
            const __m128 next_x = _mm_shuffle_ps(x, x, _MM_SHUFFLE(0, 0, 2, 1));
            const __m128 next_y = _mm_shuffle_ps(y, y, _MM_SHUFFLE(0, 0, 2, 1));
            const __m128 turned = _mm_cmpgt_ps(y, next_y);
            upper_x_ = either(turned, next_x, x);
            upper_y_ = either(turned, next_y, y);
            lower_x_ = either(turned, x, next_x);
            lower_y_ = either(turned, y, next_y);
        }
        std::pair<int, int> reach(int y) const {
            if (!slanted_)
                return {shape_.left, shape_.right};
            const __m128 upper = _mm_set1_ps(static_cast<float>(y));
            const __m128 lower = _mm_add_ps(upper, _mm_set1_ps(1));
            const __m128 apart = _mm_or_ps(_mm_cmpgt_ps(upper_y_, lower), _mm_cmplt_ps(lower_y_, upper));
            // Where a side meets the line's upper and lower edge, or ends before
            const auto across = [&](__m128 down) {
                return _mm_add_ps(upper_x_,
                                  _mm_mul_ps(_mm_sub_ps(lower_x_, upper_x_),
                                             _mm_div_ps(_mm_sub_ps(down, upper_y_), _mm_sub_ps(lower_y_, upper_y_))));
            };
            const __m128 first = either(_mm_cmplt_ps(upper_y_, upper), across(upper), upper_x_);
            const __m128 last = either(_mm_cmpgt_ps(lower_y_, lower), across(lower), lower_x_);
            const __m128 away = _mm_set1_ps(1e9f);
            __m128 from = either(apart, away, _mm_min_ps(first, last));
            __m128 to = either(apart, _mm_sub_ps(_mm_setzero_ps(), away), _mm_max_ps(first, last));
            from = _mm_min_ps(from, _mm_movehl_ps(from, from));
            to = _mm_max_ps(to, _mm_movehl_ps(to, to));
            from = _mm_min_ss(from, _mm_shuffle_ps(from, from, 1));
            to = _mm_max_ss(to, _mm_shuffle_ps(to, to, 1));
            if (_mm_comigt_ss(from, to))
                return {shape_.left, shape_.right};
            const auto tile = [&](__m128 at) {
                return std::clamp(_mm_cvttss_si32(_mm_max_ss(_mm_min_ss(at, _mm_set_ss(255)), _mm_setzero_ps())),
                                  shape_.left, shape_.right);
            };
            return {tile(from), tile(to)};
        }

    private:
        static __m128 either(__m128 which, __m128 one, __m128 other) {
            return _mm_or_ps(_mm_and_ps(which, one), _mm_andnot_ps(which, other));
        }
        const Shape& shape_;
        const std::size_t slanted_;
        __m128 upper_x_, upper_y_, lower_x_, lower_y_;  // the two ends of each side
    };
    static std::uint64_t bits_of(int from, int to, int word) {
        from = std::max(from - word * 64, 0);
        to = std::min(to - word * 64, 63);
        return from > to ? 0 : ~std::uint64_t{0} >> (63 - (to - from)) << from;
    }

    unsigned part_at(int across, int down) const {
        return unsigned{column_[static_cast<std::size_t>(across)]} + line_[static_cast<std::size_t>(down)];
    }
    static int part_of(const std::array<int, 3>& starts, int tile) {
        int part = 0;
        for (const int start : starts)
            part += start && tile >= start;
        return part;
    }
    static int start_of(const std::array<int, 3>& starts, int part) {
        return part ? starts[static_cast<unsigned>(part) - 1] : 0;
    }
    static int end_of(const std::array<int, 3>& starts, int part) {
        return part < 3 && starts[static_cast<unsigned>(part)] ? starts[static_cast<unsigned>(part)] - 1 : 4096;
    }

    std::array<int, 3> across_{}, down_{};
    int parts_down_ = 4;
    std::array<std::array<Part, 16>, kCores> parts_{};
    std::uint32_t draws_ = 0, shapes_ = 0;
    unsigned vertex_ = 0;
    // The block that is open: of which draw and core it is, its corners, the parts of the picture and the lines
    // of tiles that it is in, and the lines where all of its shapes may be
    std::uint32_t open_ = 0, parts_in_ = 0;
    unsigned core_ = 0, corners_in_ = 0;
    std::uint32_t block_ = 1;  // its number, which each of its corners has here
    std::vector<std::uint32_t> in_block_;
    unsigned all_ = 0;  // tiles that all of its shapes are in
    std::array<std::uint8_t, kTiles> column_{},
        line_{};  // the part that a tile is in: the first one down there, and how many further
    int top_ = 0, bottom_ = -1, all_top_ = 0, all_bottom_ = -1;
    std::array<Row, kTiles> rows_{};
};

}  // namespace vitaemu
