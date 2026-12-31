// Textures: the eleven formats, swizzled memory and palettes, decoded into RGBA.
#include <algorithm>
#include <cstring>

#include "hw/psp/ge.h"
#include "hw/psp/ge_exact.h"

namespace vitaemu {

namespace cmd = ge::cmd;
using ge::Image;
using ge::kVideoRam;
using ge::kVideoRamSize;

namespace {

enum : unsigned { k5650, k5551, k4444, k8888, kIndex4, kIndex8, kIndex16, kIndex32, kDxt1, kDxt3, kDxt5 };

// A 16-bit colour of the three kinds, red in the low bits.
std::uint32_t widen(unsigned format, std::uint32_t v) {
    std::uint32_t r;
    std::uint32_t g;
    std::uint32_t b;
    std::uint32_t a = 255;
    if (format == k5650) {
        r = v & 31;
        g = v >> 5 & 63;
        b = v >> 11 & 31;
        r = r << 3 | r >> 2;
        g = g << 2 | g >> 4;
        b = b << 3 | b >> 2;
    } else if (format == k5551) {
        r = v & 31;
        g = v >> 5 & 31;
        b = v >> 10 & 31;
        r = r << 3 | r >> 2;
        g = g << 3 | g >> 2;
        b = b << 3 | b >> 2;
        a = v >> 15 ? 255 : 0;
    } else {
        r = (v & 15) * 17;
        g = (v >> 4 & 15) * 17;
        b = (v >> 8 & 15) * 17;
        a = (v >> 12 & 15) * 17;
    }
    return r | g << 8 | b << 16 | a << 24;
}

// A block of 4 by 4 as the PSP keeps it: the indices first, then the two colours, and what there
// is of alpha after them.
// `exact`: 5 bits of colour and 4 of alpha are only moved up, and the formats with alpha have the
// three colours too, as PPSSPP has it (TextureDecoder.cpp).
void dxt_block(unsigned format, const std::uint8_t* p, bool exact, std::uint32_t* out) {
    const std::uint32_t c0 = p[4] | p[5] << 8;
    const std::uint32_t c1 = p[6] | p[7] << 8;
    std::uint32_t r[4];
    std::uint32_t g[4];
    std::uint32_t b[4];
    std::uint32_t alpha[4] = {255, 255, 255, 255};
    const std::uint32_t c[2] = {c0, c1};
    for (int i = 0; i < 2; i++) {
        r[i] = c[i] >> 11 & 31;
        g[i] = c[i] >> 5 & 63;
        b[i] = c[i] & 31;
        r[i] <<= 3;
        g[i] <<= 2;
        b[i] <<= 3;
        if (!exact) {
            r[i] |= r[i] >> 5;
            g[i] |= g[i] >> 6;
            b[i] |= b[i] >> 5;
        }
    }
    if ((format != kDxt1 && !exact) || c0 > c1) {
        r[2] = (2 * r[0] + r[1]) / 3;
        g[2] = (2 * g[0] + g[1]) / 3;
        b[2] = (2 * b[0] + b[1]) / 3;
        r[3] = (r[0] + 2 * r[1]) / 3;
        g[3] = (g[0] + 2 * g[1]) / 3;
        b[3] = (b[0] + 2 * b[1]) / 3;
    } else {
        r[2] = (r[0] + r[1]) / 2;
        g[2] = (g[0] + g[1]) / 2;
        b[2] = (b[0] + b[1]) / 2;
        r[3] = g[3] = b[3] = alpha[3] = 0;
    }
    for (int n = 0; n < 16; n++) {
        const unsigned k = p[n / 4] >> (2 * (n % 4)) & 3;
        out[n] = r[k] | g[k] << 8 | b[k] << 16 | alpha[k] << 24;
    }
    if (format == kDxt3) {
        for (int n = 0; n < 16; n++) {
            const std::uint32_t a = (p[8 + n / 2] >> (4 * (n % 2)) & 15) * (exact ? 16 : 17);
            out[n] = (out[n] & 0xFFFFFF) | a << 24;
        }
    } else if (format == kDxt5) {
        std::uint64_t indices = 0;
        for (int i = 0; i < 6; i++)
            indices |= std::uint64_t{p[8 + i]} << (8 * i);
        std::uint32_t a[8] = {p[14], p[15]};
        const auto between = [&](std::uint32_t i, std::uint32_t of) {
            if (exact)
                return ((a[0] * ((of - i) << 8)) / of + (a[1] * (i << 8)) / of + 31) >> 8;
            return ((of - i) * a[0] + i * a[1]) / of;
        };
        if (a[0] > a[1]) {
            for (std::uint32_t i = 1; i < 7; i++)
                a[i + 1] = between(i, 7);
        } else {
            for (std::uint32_t i = 1; i < 5; i++)
                a[i + 1] = between(i, 5);
            a[6] = 0;
            a[7] = 255;
        }
        for (int n = 0; n < 16; n++)
            out[n] = (out[n] & 0xFFFFFF) | a[indices >> (3 * n) & 7] << 24;
    }
}

}  // namespace

// The palette is taken into the engine in blocks of 32 bytes; later changes of the memory it came
// from do not count.
void Ge::load_clut(std::uint32_t a) {
    const unsigned bytes = (a & 0x3F) * 32;
    if (bytes > clut_.size())
        throw GeUnknown("a palette of " + std::to_string(bytes) + " bytes");
    const Addr from = (arg(cmd::cbp) & ~15u) | (regs_[cmd::cbw] << 8 & 0xFF000000);
    read_memory(from, clut_.data(), bytes);
    clut_version_++;
}

void Ge::forget_textures(std::uint32_t from, std::uint32_t to) {
    std::erase_if(textures_, [&](const auto& kept) { return kept.second.from < to && from < kept.second.to; });
}

Ge::Kept Ge::texture_level(unsigned level) {
    const unsigned format = arg(cmd::tpf) & 0xF;
    if (format > kDxt5)
        throw GeUnknown("texture format " + std::to_string(format));
    const std::uint32_t size = arg(cmd::tsize0 + level);
    const unsigned wide = size & 15;
    const unsigned high = size >> 8 & 15;
    const unsigned width = std::min(1u << wide, 512u);
    const unsigned height = std::min(1u << high, 512u);
    const unsigned stride = arg(cmd::tbw0 + level) & 0x7FF;
    const Addr from = (arg(cmd::tbp0 + level) & ~15u) | (regs_[cmd::tbw0 + level] << 8 & 0xFF000000);
    const bool swizzled = arg(cmd::tmode) & 1;
    static constexpr unsigned kBits[] = {16, 16, 16, 32, 4, 8, 16, 32, 4, 8, 8};
    const bool blocks = format >= kDxt1;
    const bool indexed = format >= kIndex4 && format <= kIndex32;
    if (swizzled && blocks)
        throw GeUnknown("a swizzled texture of compressed blocks");
    if (!stride)
        throw GeUnknown("a texture with a row of no pixels");

    // With the palette goes how it is read.
    const std::uint32_t version = indexed ? clut_version_ : 0;
    // Each level may have a part of the palette for itself.
    const unsigned part = indexed && arg(cmd::tmode) >> 8 & 1 ? level * (format == kIndex4 ? 16 : 256) : 0;
    const std::uint32_t reading = indexed ? arg(cmd::clut) | (part ? level << 24 : 0) : 0;
    const Key key{from, stride, wide << 16 | high, format, reading, swizzled, version};

    // How much memory the level covers, and where that is in video RAM.
    unsigned row_bytes = stride * kBits[format] / 8;
    std::size_t total;
    if (blocks) {
        total = std::size_t{(height + 3) / 4} * ((stride + 3) / 4) * (format == kDxt1 ? 8 : 16);
    } else if (swizzled) {
        total = std::size_t{(height + 7) / 8} * 8 * ((row_bytes + 15) / 16) * 16;
    } else {
        total = std::size_t{height - 1} * row_bytes + (std::min(width, stride) * kBits[format] + 7) / 8;
    }
    const Addr physical = from & 0x1FFFFFFF;
    std::uint32_t low = 0;
    std::uint32_t up = 0;
    const bool video = physical >= kVideoRam && physical < kVideoRam + 4 * kVideoRamSize;
    const std::uint32_t mirror = video ? (physical - kVideoRam) / kVideoRamSize : 0;
    if (video) {
        if (mirror && !exact_)
            throw GeUnknown("a texture in a mirror of the video RAM: its order is not known");
        low = (physical - kVideoRam) % kVideoRamSize;
        up = static_cast<std::uint32_t>(std::min<std::size_t>(low + total, kVideoRamSize));
        if (low + total > kVideoRamSize) {
            low = 0;
            up = kVideoRamSize;
        }  // it goes round to the start
        if (mirror & 1) {  // from anywhere in the same blocks
            const std::uint32_t block = ge_exact::depth_block(depth_order());
            low = low / block * block;
            up = (up + block - 1) / block * block;
        }
        // What is still to be drawn there is drawn first.
        if (pending_overlaps(low, up))
            flush();
    }
    if (const auto kept = textures_.find(key); kept != textures_.end())
        return kept->second;

    std::vector<std::uint8_t> bytes(total);
    if (video) {
        // Rows past the end of the video RAM come from its start.
        std::size_t done = 0;
        while (done < total) {
            const auto at = static_cast<std::uint32_t>((physical - kVideoRam + done) % kVideoRamSize);
            const std::size_t n = std::min<std::size_t>(total - done, kVideoRamSize - at);
            read_memory(kVideoRam + mirror * kVideoRamSize + at, bytes.data() + done, n);
            done += n;
        }
    } else {
        read_memory(from, bytes.data(), total);
    }

    auto image = std::make_shared<Image>();
    image->width = width;
    image->height = height;
    image->full_width = 1u << wide;
    image->full_height = 1u << high;
    image->texels.resize(std::size_t{width} * height);

    const unsigned shift = reading >> 2 & 31;
    const unsigned mask = reading >> 8 & 0xFF;
    const unsigned start = (reading >> 16 & 31) << 4;
    const unsigned entry = reading & 3;
    const auto look = [&](std::uint32_t index) {
        index = ((index >> shift & mask) | start) + part;
        if (entry == k8888) {
            std::uint32_t v;
            std::memcpy(&v, &clut_[(index & 0xFF) * 4], 4);
            return v;
        }
        std::uint16_t v;
        std::memcpy(&v, &clut_[(index & 0x1FF) * 2], 2);
        return widen(entry, v);
    };

    if (blocks) {
        const unsigned block = format == kDxt1 ? 8 : 16;
        const unsigned across = (stride + 3) / 4;
        for (unsigned by = 0; by < (height + 3) / 4; by++) {
            for (unsigned bx = 0; bx < (width + 3) / 4 && bx < across; bx++) {
                std::uint32_t out[16];
                dxt_block(format, &bytes[std::size_t{by * across + bx} * block], exact_, out);
                for (unsigned y = 0; y < 4 && by * 4 + y < height; y++) {
                    for (unsigned x = 0; x < 4 && bx * 4 + x < width; x++)
                        image->texels[std::size_t{by * 4 + y} * width + bx * 4 + x] = out[4 * y + x];
                }
            }
        }
    } else {
        // Swizzled memory: blocks of 16 bytes across and 8 rows down, one after the other.
        const unsigned blocks_across = (row_bytes + 15) / 16;
        const auto byte = [&](unsigned x, unsigned y) -> std::size_t {
            if (!swizzled)
                return std::size_t{y} * row_bytes + x;
            return (std::size_t{y / 8} * blocks_across + x / 16) * 128 + (y % 8) * 16 + x % 16;
        };
        const unsigned visible = std::min(width, stride);
        for (unsigned y = 0; y < height; y++) {
            for (unsigned x = 0; x < visible; x++) {
                std::uint32_t texel;
                if (format == kIndex4) {
                    texel = look(bytes[byte(x / 2, y)] >> (4 * (x & 1)) & 15);
                } else {
                    const unsigned n = kBits[format] / 8;
                    std::uint32_t v = 0;
                    for (unsigned i = 0; i < n; i++)
                        v |= std::uint32_t{bytes[byte(x * n + i, y)]} << (8 * i);
                    if (format <= k4444) {
                        texel = widen(format, v);
                    } else if (format == k8888) {
                        texel = v;
                    } else {
                        texel = look(v);
                    }
                }
                image->texels[std::size_t{y} * width + x] = texel;
            }
        }
    }
    return textures_[key] = Kept{image, low, up};
}

}  // namespace vitaemu
