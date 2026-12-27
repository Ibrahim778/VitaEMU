// Intra prediction (ITU-T H.264, 8.3). A macroblock is built in a small buffer with the samples
// around it, so that where they come from in the picture is one place's matter.
#include <algorithm>

#include "video/h264/internal.h"

namespace vitaemu::h264 {
namespace {

constexpr int kRow = 32;

void set_block(std::uint8_t* d, int w, int h, int value) {
    for (int y = 0; y < h; y++)
        std::fill_n(d + y * kRow, w, static_cast<std::uint8_t>(value));
}
void copy_above(std::uint8_t* d, int size) {
    for (int y = 0; y < size; y++)
        std::memcpy(d + y * kRow, d - kRow, static_cast<std::size_t>(size));
}
void copy_left(std::uint8_t* d, int size) {
    for (int y = 0; y < size; y++)
        std::fill_n(d + y * kRow, size, d[y * kRow - 1]);
}
int sum_above(const std::uint8_t* d, int from, int count) {
    int sum = 0;
    for (int i = from; i < from + count; i++)
        sum += d[i - kRow];
    return sum;
}
int sum_left(const std::uint8_t* d, int from, int count) {
    int sum = 0;
    for (int i = from; i < from + count; i++)
        sum += d[i * kRow - 1];
    return sum;
}

// The nine modes of 4x4 and 8x8 blocks over `e`: the left samples from the bottom (e[-size] to
// e[-1]), the corner at e[0], then 2 `size` above.
void predict_block(std::uint8_t* d, int size, int mode, const std::uint8_t* e, bool left, bool top) {
    const auto above = [e](int x) { return static_cast<int>(e[x + 1]); };
    const auto beside = [e](int y) { return static_cast<int>(e[-y - 1]); };
    const auto two = [](int a, int b) { return (a + b + 1) >> 1; };
    const auto three = [](int a, int b, int c) { return (a + 2 * b + c + 2) >> 2; };
    int dc = 128;
    if (mode == 2 && (left || top)) {
        const int shift = size == 4 ? 2 : 3;
        int a = 0;
        int l = 0;
        for (int i = 0; i < size; i++) {
            a += above(i);
            l += beside(i);
        }
        dc = left && top ? (a + l + size) >> (shift + 1) : ((left ? l : a) + size / 2) >> shift;
    }
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++) {
            int v = dc;
            switch (mode) {
            case 0: v = above(x); break;
            case 1: v = beside(y); break;
            case 3:
                v = x == size - 1 && y == size - 1
                        ? three(above(2 * size - 2), above(2 * size - 1), above(2 * size - 1))
                        : three(above(x + y), above(x + y + 1), above(x + y + 2));
                break;
            case 4: v = three(e[x - y - 1], e[x - y], e[x - y + 1]); break;
            case 5: {
                const int z = 2 * x - y;
                const int i = x - (y >> 1);
                if (z >= 0) {
                    v = z & 1 ? three(e[i - 1], e[i], e[i + 1]) : two(e[i], e[i + 1]);
                } else if (z == -1) {
                    v = three(e[-1], e[0], e[1]);
                } else {
                    v = three(e[z], e[z + 1], e[z + 2]);
                }
                break;
            }
            case 6: {
                const int z = 2 * y - x;
                const int i = y - (x >> 1);
                if (z >= 0) {
                    v = z & 1 ? three(e[-i + 1], e[-i], e[-i - 1]) : two(e[-i], e[-i - 1]);
                } else if (z == -1) {
                    v = three(e[-1], e[0], e[1]);
                } else {
                    v = three(e[-z], e[-z - 1], e[-z - 2]);
                }
                break;
            }
            case 7: {
                const int i = x + (y >> 1);
                v = y & 1 ? three(above(i), above(i + 1), above(i + 2)) : two(above(i), above(i + 1));
                break;
            }
            case 8: {
                const int z = x + 2 * y;
                const int i = y + (x >> 1);
                if (z > 2 * size - 3) {
                    v = beside(size - 1);
                } else if (z == 2 * size - 3) {
                    v = three(beside(size - 2), beside(size - 1), beside(size - 1));
                } else {
                    v = z & 1 ? three(beside(i), beside(i + 1), beside(i + 2)) : two(beside(i), beside(i + 1));
                }
                break;
            }
            default: break;
            }
            d[y * kRow + x] = static_cast<std::uint8_t>(v);
        }
    }
}

struct Around {
    bool left, top, corner, top_right;
};

// The neighbours of a block in the buffer as one line; what is not there is not read by a mode
// that the stream may use.
void gather(const std::uint8_t* d, int size, const Around& have, std::uint8_t* e) {
    for (int y = 0; y < size; y++)
        e[-y - 1] = have.left ? d[y * kRow - 1] : 128;
    e[0] = have.corner ? d[-kRow - 1] : 128;
    for (int x = 0; x < 2 * size; x++) {
        // Without the samples above and to the right, the last one above stands for them.
        const int from = x < size || have.top_right ? x : size - 1;
        e[x + 1] = have.top ? d[from - kRow] : 128;
    }
}

// 8.3.2.2.1: the samples around an 8x8 block are smoothed first.
void smooth(std::uint8_t* e, const Around& have) {
    std::uint8_t r[25];
    const std::uint8_t* p = e;
    std::uint8_t* out = r + 8;
    const auto three = [](int a, int b, int c) { return static_cast<std::uint8_t>((a + 2 * b + c + 2) >> 2); };
    out[1] = three(have.corner ? p[0] : p[1], p[1], p[2]);
    for (int i = 2; i < 16; i++)
        out[i] = three(p[i - 1], p[i], p[i + 1]);
    out[16] = three(p[15], p[16], p[16]);
    out[-1] = three(have.corner ? p[0] : p[-1], p[-1], p[-2]);
    for (int i = 2; i < 8; i++)
        out[-i] = three(p[-i + 1], p[-i], p[-i - 1]);
    out[-8] = three(p[-7], p[-8], p[-8]);
    // The corner: with what of its two sides is there.
    if (have.top && have.left) {
        out[0] = three(p[1], p[0], p[-1]);
    } else if (have.top) {
        out[0] = three(p[0], p[0], p[1]);
    } else if (have.left) {
        out[0] = three(p[0], p[0], p[-1]);
    } else {
        out[0] = p[0];
    }
    std::memcpy(e - 8, r, 25);
}

void plane(std::uint8_t* d, int size) {
    const int middle = size / 2;
    int h = 0;
    int v = 0;
    for (int i = 0; i < middle; i++) {
        h += (i + 1) * (d[middle + i - kRow] - d[middle - 2 - i - kRow]);
        v += (i + 1) * (d[(middle + i) * kRow - 1] - d[(middle - 2 - i) * kRow - 1]);
    }
    const int a = 16 * (d[(size - 1) * kRow - 1] + d[size - 1 - kRow]);
    const int scale = size == 16 ? 5 : 34;
    const int b = (scale * h + 32) >> 6;
    const int c = (scale * v + 32) >> 6;
    for (int y = 0; y < size; y++) {
        for (int x = 0; x < size; x++)
            d[y * kRow + x] = clip1((a + b * (x - middle + 1) + c * (y - middle + 1) + 16) >> 5);
    }
}

void predict16(std::uint8_t* d, int mode, bool left, bool top) {
    if (mode == 0) {
        copy_above(d, 16);
    } else if (mode == 1) {
        copy_left(d, 16);
    } else if (mode == 3) {
        plane(d, 16);
    } else {
        int value = 128;
        if (left && top) {
            value = (sum_above(d, 0, 16) + sum_left(d, 0, 16) + 16) >> 5;
        } else if (left) {
            value = (sum_left(d, 0, 16) + 8) >> 4;
        } else if (top) {
            value = (sum_above(d, 0, 16) + 8) >> 4;
        }
        set_block(d, 16, 16, value);
    }
}

void predict_chroma(std::uint8_t* d, int mode, const bool (&half)[2], bool top) {
    if (mode == 1) {
        copy_left(d, 8);
    } else if (mode == 2) {
        copy_above(d, 8);
    } else if (mode == 3) {
        plane(d, 8);
    } else {
        for (int q = 0; q < 4; q++) {
            const int x = q % 2 * 4;
            const int y = q / 2 * 4;
            const bool left = half[q / 2];
            const int a = top ? sum_above(d, x, 4) : 0;
            const int l = left ? sum_left(d, y, 4) : 0;
            const bool first = (q == 1 && top) || (q == 2 && !left);  // one side alone, by preference
            int value = 128;
            if ((q == 0 || q == 3) && left && top) {
                value = (a + l + 4) >> 3;
            } else if (top && (first || !left)) {
                value = (a + 2) >> 2;
            } else if (left) {
                value = (l + 2) >> 2;
            }
            set_block(d + y * kRow + x, 4, 4, value);
        }
    }
}

// The macroblock's surroundings into the buffer whose macroblock starts at `d`. Left of a
// line is always the same row of the frame's pair.
void surround(std::uint8_t* d, const std::uint8_t* from, int stride, int size, const State& s) {
    if (s.use_top)
        std::memcpy(d - kRow, from - stride, static_cast<std::size_t>(size));
    if (s.use_top_right && size == 16)
        std::memcpy(d - kRow + 16, from - stride + 16, 8);
    if (s.use_top_left)
        d[-kRow - 1] = from[-stride - 1];
    for (int y = 0; y < size; y++) {
        if (s.use_left[y >= size / 2])
            d[y * kRow - 1] = from[static_cast<std::ptrdiff_t>(y) * stride - 1];
    }
}
void put(std::uint8_t* to, int stride, const std::uint8_t* d, int size) {
    for (int y = 0; y < size; y++)
        std::memcpy(to + static_cast<std::ptrdiff_t>(y) * stride, d + y * kRow, static_cast<std::size_t>(size));
}

void luma(State& s, std::uint8_t* d) {
    const Macroblock& mb = s.mb;
    const std::int32_t(*scale)[16] = s.scales.four[0];
    if (mb.kind == Macroblock::kI16x16) {
        predict16(d, mb.pred16, s.use_left[0] && s.use_left[1], s.use_top);
        int dc[16] = {};
        if (mb.dc_coded >> 24 & 1)
            luma_dc(dc, mb.luma_dc, scale[s.qp % 6], s.qp);
        for (int i = 0; i < 16; i++) {
            const int raster = kBlockAt[i];
            const int x = raster & 3;
            const int y = raster >> 2;
            const bool ac = s.cache.nz[0][at(x, y)] != 0;
            if (ac || dc[raster]) {
                add_residual4(d + y * 4 * kRow + x * 4, kRow, ac ? mb.luma + i * 16 : nullptr, scale[s.qp % 6], s.qp,
                              &dc[raster]);
            }
        }
        return;
    }
    const bool big = mb.kind == Macroblock::kI8x8;
    const int size = big ? 8 : 4;
    const int step = big ? 4 : 1;
    for (int i = 0; i < 16; i += step) {
        const int raster = kBlockAt[i];
        const int x = raster & 3;
        const int y = raster >> 2;
        Around have{};
        have.left = x || s.use_left[y / 2];
        have.top = y || s.use_top;
        have.corner = has_corner(s, x, y);
        if (big) {
            if (i == 0) {
                have.top_right = s.use_top;
            } else if (i == 4) {
                have.top_right = s.use_top_right;
            } else {
                have.top_right = i == 8;
            }
        } else if (y == 0) {
            have.top_right = x < 3 ? s.use_top : s.use_top_right;
        } else {
            // In the macroblock, a block above and to the right counts if it came first.
            have.top_right = x < 3 && kBlockAt[(y - 1) * 4 + x + 1] < i;  // kBlockAt is its own inverse
        }
        std::uint8_t* b = d + y * 4 * kRow + x * 4;
        std::uint8_t edge[25 + 8];
        std::uint8_t* e = edge + 8;
        gather(b, size, have, e);
        if (big)
            smooth(e, have);
        predict_block(b, size, mb.modes[raster], e, have.left, have.top);
        if (big) {
            if (mb.cbp >> (i / 4) & 1)
                add_residual8(b, kRow, mb.luma + i * 16, s.scales.eight[0][s.qp % 6], s.qp);
        } else if (s.cache.nz[0][at(x, y)]) {
            add_residual4(b, kRow, mb.luma + i * 16, scale[s.qp % 6], s.qp, nullptr);
        }
    }
}

}  // namespace

void reconstruct_intra(State& s) {
    std::uint8_t buffer[kRow * 17];
    std::uint8_t* d = buffer + kRow + 8;
    std::uint8_t* to = s.y.data + static_cast<std::ptrdiff_t>(s.mby) * 16 * s.y.stride + s.mbx * 16;
    surround(d, to, s.y.stride, 16, s);
    luma(s, d);
    put(to, s.y.stride, d, 16);
    for (int c = 0; c < 2; c++) {
        const Plane& p = c ? s.cr : s.cb;
        to = p.data + static_cast<std::ptrdiff_t>(s.mby) * 8 * p.stride + s.mbx * 8;
        surround(d, to, p.stride, 8, s);
        predict_chroma(d, s.mb.chroma_mode, s.use_left, s.use_top);
        put(to, p.stride, d, 8);
    }
    add_chroma_residual(s);
}

}  // namespace vitaemu::h264
