#include "hw/display/picture.h"

#include "common/bytes.h"

namespace vitaemu {

namespace {

constexpr unsigned kLargest = 4096;  // of a side

struct Packed {
    std::uint32_t format;
    unsigned bytes;
    unsigned shift[3], bits[3], alpha_shift, alpha_bits;
};
constexpr Packed kPacked[] = {
    {0x0001, 2, {0, 5, 11}, {5, 6, 5}, 0, 0},      {0x0002, 2, {11, 5, 0}, {5, 6, 5}, 0, 0},
    {0x0004, 2, {0, 5, 10}, {5, 5, 5}, 15, 1},     {0x0008, 2, {10, 5, 0}, {5, 5, 5}, 15, 1},
    {0x0010, 4, {0, 8, 16}, {8, 8, 8}, 24, 8},     {0x0020, 4, {16, 8, 0}, {8, 8, 8}, 24, 8},
    {0x0040, 4, {0, 10, 20}, {10, 10, 10}, 30, 2}, {0x0080, 4, {20, 10, 0}, {10, 10, 10}, 30, 2},
    {0x1000, 4, {16, 8, 0}, {8, 8, 8}, 24, 8},     {0x2000, 4, {0, 8, 16}, {8, 8, 8}, 24, 8},
    {0x4000, 4, {20, 10, 0}, {10, 10, 10}, 30, 2}, {0x8000, 4, {0, 10, 20}, {10, 10, 10}, 30, 2},
};
constexpr std::uint32_t kPlanes = 0x100, kNv12 = 0x10000, k420 = 0x20000, kMacroblocks = 0x80020000, k422 = 0x200000;

const Packed* packed(std::uint32_t format) {
    for (const Packed& p : kPacked)
        if (p.format == format)
            return &p;
    return nullptr;
}

// n bits to `to` bits: the top ones again below, so that all ones stay all ones.
std::uint32_t widen(std::uint32_t v, unsigned bits, unsigned to) {
    if (bits == 0)
        return (1u << to) - 1;
    std::uint32_t out = 0;
    int shift = static_cast<int>(to) - static_cast<int>(bits);
    for (; shift > 0; shift -= static_cast<int>(bits))
        out |= v << shift;
    return out | v >> -shift;
}

// Of the planes behind the first: how many pixels one of theirs stands for.
struct Chroma {
    unsigned across = 0, down = 0, planes = 0;
};
bool chroma_of(std::uint32_t format, Chroma& c) {
    switch (format) {
    case kPlanes: c = {1, 1, 2}; return true;
    case kNv12: c = {2, 2, 1}; return true;
    case k420: c = {2, 2, 2}; return true;
    case k422: c = {2, 1, 2}; return true;
    default: return false;
    }
}

// Lines of 8 KB. A macroblock is 32 bytes wide and 12 lines high: the left and right half of its
// even lines are at 0 and 16, those of the odd ones at 8 and 24, and a line of colours stands
// between two of brightness. Of 8 bytes the first pixel is the last (docs/hardware/vip.md).
bool load_vip_picture(Bus& bus, const Surface& from, std::vector<Pixel>& to) {
    const std::uint32_t at = static_cast<std::uint32_t>(from.at[0]);
    const unsigned line = (at >> 3 & 0xFFF) | (at >> 25 & 0xF) << 12, column = at >> 15 & 0x3FF;
    const bool all = from.lines == Lines::All;
    const unsigned height = all ? from.height : from.height / 2;
    if ((at & 7) || (!all && from.height % 2) || from.width % 16 || from.padding || from.chroma_padding || column + from.width / 4 > 1024)
        return false;
    Bytes row(std::size_t{from.width} * 2);
    for (unsigned n = 0; n < (from.height + 15) / 16 * 12; n++) {
        if (!bus.read_block(from.at[1] + ((Addr{line} + n) << 13 | column * 8), row))
            return false;
        const bool colours = n % 3 == 1;
        const unsigned of_field = colours ? n / 3 : n / 3 * 2 + n % 3 / 2;
        for (unsigned odd = 0; odd < 2; odd++) {
            if (!all && odd != (from.lines == Lines::Lower ? 1u : 0u))
                continue;
            const unsigned y = all ? of_field * 2 + odd : of_field;  // a field has colours of its own
            for (unsigned x = 0; x < from.width; x++) {
                const std::uint16_t v = static_cast<std::uint16_t>(widen(row[x / 8 * 16 + odd * 8 + 7 - x % 8], 8, 10));
                if (!colours) {
                    if (y < height) {
                        to[std::size_t{y} * from.width + x].c[0] = v;
                        to[std::size_t{y} * from.width + x].alpha = 255;
                    }
                    continue;
                }
                for (unsigned k = 0; k < 4; k++)  // one for two by two pixels
                    if (2 * y + k / 2 < height)
                        to[(std::size_t{2} * y + k / 2) * from.width + x / 2 * 2 + k % 2].c[1 + x % 2] = v;
            }
        }
    }
    return true;
}

// A picture macroblock by macroblock, as the codecs of Venezia have it: 256 bytes of luma for
// each, and in the second plane 64 of Cb and then 64 of Cr. The padding is of whole macroblocks.
bool macroblocks_fit(const Surface& s) { return !(s.width % 16 || s.height % 16 || s.padding % 16 || s.chroma_padding % 16); }
Addr luma_row(const Surface& s, unsigned row) { return s.at[0] + Addr{row} * (s.width + s.padding) * 16; }
Addr chroma_row(const Surface& s, unsigned row) { return s.at[1] + Addr{row} * (s.width + s.chroma_padding) * 8; }
std::size_t luma_at(unsigned x, unsigned y) { return x / 16 * 256 + y % 16 * 16 + x % 16; }
std::size_t chroma_at(unsigned x, unsigned y, unsigned which) { return x / 16 * 128 + which * 64 + y % 16 / 2 * 8 + x % 16 / 2; }

bool load_macroblocks(Bus& bus, const Surface& from, std::vector<Pixel>& to) {
    if (!macroblocks_fit(from))
        return false;
    Bytes luma(std::size_t{from.width} * 16), chroma(std::size_t{from.width} * 8);
    for (unsigned y = 0; y < from.height; y++) {
        if (y % 16 == 0 && !(bus.read_block(luma_row(from, y / 16), luma) && bus.read_block(chroma_row(from, y / 16), chroma)))
            return false;
        for (unsigned x = 0; x < from.width; x++) {
            Pixel& p = to[std::size_t{y} * from.width + x];
            p.c[0] = static_cast<std::uint16_t>(widen(luma[luma_at(x, y)], 8, 10));
            for (unsigned i = 0; i < 2; i++)
                p.c[1 + i] = static_cast<std::uint16_t>(widen(chroma[chroma_at(x, y, i)], 8, 10));
            p.alpha = 255;
        }
    }
    return true;
}

bool store_macroblocks(Bus& bus, const Surface& to, const std::vector<Pixel>& from) {
    if (!macroblocks_fit(to))
        return false;
    Bytes luma(std::size_t{to.width} * 16), chroma(std::size_t{to.width} * 8);
    for (unsigned y = 0; y < to.height; y += 2) {
        const Pixel* const row[2] = {&from[std::size_t{y} * to.width], &from[std::size_t{y + 1} * to.width]};
        for (unsigned x = 0; x < to.width; x++) {
            for (unsigned odd = 0; odd < 2; odd++)
                luma[luma_at(x, y + odd)] = static_cast<std::uint8_t>(row[odd][x].c[0] >> 2);
            for (unsigned i = 1; i < 3 && x % 2 == 0; i++)
                chroma[chroma_at(x, y, i - 1)] = static_cast<std::uint8_t>((row[0][x].c[i] + row[0][x + 1].c[i] + row[1][x].c[i] + row[1][x + 1].c[i]) / 4 >> 2);
        }
        if (y % 16 == 14 && !(bus.write_block(luma_row(to, y / 16), luma) && bus.write_block(chroma_row(to, y / 16), chroma)))
            return false;
    }
    return true;
}

bool fits(const Surface& s) { return s.width && s.height && s.width <= kLargest && s.height <= kLargest; }

}  // namespace

PixelKind kind_of(std::uint32_t format) {
    Chroma c;
    if (format == kVipPicture || format == kMacroblocks)
        return PixelKind::Converted;
    if (packed(format))
        return format < 0x1000 ? PixelKind::Plain : PixelKind::Converted;
    return format == kPlanes ? PixelKind::Plain : chroma_of(format, c) ? PixelKind::Converted : PixelKind::Unknown;
}

bool load_surface(Bus& bus, const Surface& from, std::vector<Pixel>& to) {
    if (!fits(from))
        return false;
    const std::size_t width = from.width;
    to.resize(width * (from.lines == Lines::All ? from.height : from.height / 2));
    if (from.format == kVipPicture)
        return load_vip_picture(bus, from, to);
    if (from.lines != Lines::All)
        return false;
    if (from.format == kMacroblocks)
        return load_macroblocks(bus, from, to);
    Bytes row;
    if (const Packed* p = packed(from.format)) {
        row.resize(width * p->bytes);
        for (unsigned y = 0; y < from.height; y++) {
            if (!bus.read_block(from.at[0] + static_cast<Addr>(y * (row.size() + from.padding)), row))
                return false;
            for (std::size_t x = 0; x < width; x++) {
                const std::uint32_t v = p->bytes == 4 ? rd32(row, 4 * x) : row[2 * x] | std::uint32_t{row[2 * x + 1]} << 8;
                Pixel& out = to[y * width + x];
                for (unsigned i = 0; i < 3; i++)
                    out.c[i] = static_cast<std::uint16_t>(widen(v >> p->shift[i] & ((1u << p->bits[i]) - 1), p->bits[i], 10));
                out.alpha = static_cast<std::uint16_t>(widen(v >> p->alpha_shift & ((1u << p->alpha_bits) - 1), p->alpha_bits, 8));
            }
        }
        return true;
    }
    Chroma c;
    if (!chroma_of(from.format, c))
        return false;
    row.resize(width);
    for (unsigned y = 0; y < from.height; y++) {
        if (!bus.read_block(from.at[0] + static_cast<Addr>(y * (width + from.padding)), row))
            return false;
        for (std::size_t x = 0; x < width; x++) {
            to[y * width + x].c[0] = static_cast<std::uint16_t>(widen(row[x], 8, 10));
            to[y * width + x].alpha = 255;
        }
    }
    const bool together = c.planes == 1;  // both in one plane, in turn
    row.resize(width / c.across * (together ? 2 : 1));
    for (unsigned i = 0; i < 2; i++)
        for (unsigned y = 0; y < from.height; y++) {
            const Addr at = from.at[together ? 1 : 1 + i] + static_cast<Addr>(y / c.down * (row.size() + from.chroma_padding));
            if (y % c.down == 0 && !bus.read_block(at, row))
                return false;
            for (std::size_t x = 0; x < width; x++) {
                const std::size_t n = std::min(x / c.across, width / c.across - 1);
                to[y * width + x].c[1 + i] = static_cast<std::uint16_t>(widen(row[together ? 2 * n + i : n], 8, 10));
            }
        }
    return true;
}

bool store_surface(Bus& bus, const Surface& to, const std::vector<Pixel>& from) {
    if (!fits(to) || from.size() != std::size_t{to.width} * to.height)
        return false;
    if (to.format == kMacroblocks)
        return store_macroblocks(bus, to, from);
    const std::size_t width = to.width;
    Bytes row;
    if (const Packed* p = packed(to.format)) {
        row.resize(width * p->bytes);
        for (unsigned y = 0; y < to.height; y++) {
            for (std::size_t x = 0; x < width; x++) {
                const Pixel& in = from[y * width + x];
                std::uint32_t v = p->alpha_bits ? std::uint32_t{in.alpha} >> (8 - p->alpha_bits) << p->alpha_shift : 0;
                for (unsigned i = 0; i < 3; i++)
                    v |= std::uint32_t{in.c[i]} >> (10 - p->bits[i]) << p->shift[i];
                for (unsigned b = 0; b < p->bytes; b++)
                    row[p->bytes * x + b] = static_cast<std::uint8_t>(v >> 8 * b);
            }
            if (!bus.write_block(to.at[0] + static_cast<Addr>(y * (row.size() + to.padding)), row))
                return false;
        }
        return true;
    }
    Chroma c;
    if (!chroma_of(to.format, c))
        return false;
    row.resize(width);
    for (unsigned y = 0; y < to.height; y++) {
        for (std::size_t x = 0; x < width; x++)
            row[x] = static_cast<std::uint8_t>(from[y * width + x].c[0] >> 2);
        if (!bus.write_block(to.at[0] + static_cast<Addr>(y * (width + to.padding)), row))
            return false;
    }
    const bool together = c.planes == 1;
    const std::size_t across = width / c.across;
    row.resize(across * (together ? 2 : 1));
    for (unsigned plane = 0; plane < c.planes; plane++)
        for (unsigned y = 0; y < to.height / c.down; y++) {
            for (std::size_t n = 0; n < row.size(); n++) {
                const unsigned i = together ? static_cast<unsigned>(n & 1) : plane;
                const std::size_t x = (together ? n / 2 : n) * c.across;
                unsigned sum = 0;
                for (unsigned dy = 0; dy < c.down; dy++)
                    for (unsigned dx = 0; dx < c.across; dx++)
                        sum += from[(y * c.down + dy) * width + x + dx].c[1 + i];
                row[n] = static_cast<std::uint8_t>(sum / (c.across * c.down) >> 2);
            }
            if (!bus.write_block(to.at[1 + plane] + static_cast<Addr>(y * (row.size() + to.chroma_padding)), row))
                return false;
        }
    return true;
}

}  // namespace vitaemu
