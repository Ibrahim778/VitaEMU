// The textures of the GPU: every format and every way of laying one out, read from bytes made
// here. docs/hardware/gpu.md.
#include <array>
#include <bit>
#include <cmath>
#include <memory>
#include <vector>

#include "hw/gpu/gpu_memory.h"
#include "hw/gpu/texture.h"
#include "test_util.h"

using namespace vitaemu;

namespace {
using Words = std::vector<std::uint32_t>;
using Raw = std::vector<std::uint8_t>;
using Rgba = std::array<float, 4>;

constexpr Addr kDram = 0x4000'0000;
constexpr std::uint32_t kGpu = 0x6000'0000;  // where the GPU sees the memory from kData on
constexpr Addr kData = kDram + 0x10'0000, kDirectory = kDram, kTable = kDram + 0x1000;

// Memory as the GPU sees it, and textures in it.
struct Memory {
    Bus bus;
    std::shared_ptr<Ram> ram = std::make_shared<Ram>(0x50'0000);
    std::uint32_t free = kGpu;
    TextureCache cache;

    Memory() {
        bus.map_ram(kDram, ram, 0, 0x50'0000, "dram");
        bus.write(kDirectory + 4 * (kGpu >> 22), 4, kTable | 1);  // pages of 4 KiB
        for (Addr n = 0; n < 1024; n++)
            bus.write(kTable + 4 * n, 4, (kData + n * 0x1000) | 1);
    }
    std::uint32_t put(const void* data, std::size_t size) {
        free = (free + 15) & ~15u;
        const std::uint32_t at = free;
        GpuMemory(bus, kDirectory).write(at, data, size);
        free += static_cast<std::uint32_t>(size);
        return at;
    }
    std::uint32_t put(const Raw& bytes) { return put(bytes.data(), bytes.size()); }
    const Texture& get(const TextureWords& words) {
        GpuView view(bus, kDirectory);
        return cache.get(view, words);
    }
};

// Bytes from words, the lowest first
Raw bytes_of(const Words& words) {
    Raw out;
    for (const std::uint32_t w : words)
        for (unsigned n = 0; n < 4; n++)
            out.push_back(static_cast<std::uint8_t>(w >> (8 * n)));
    return out;
}

enum : std::uint32_t { kSwizzled = 0, kCube = 2, kLinear = 3, kTiled = 4, kArbitrary = 5, kStrided = 6, kCubeArbitrary = 7 };

// The four words. Types 0 and 2 take powers of 2. normalize: the top bit of the last word.
TextureWords words_of(std::uint32_t type, std::uint32_t format, unsigned width, unsigned height, std::uint32_t at, std::uint32_t swizzle = 0) {
    const bool logs = type == kSwizzled || type == kCube;
    const std::uint32_t size = logs ? static_cast<std::uint32_t>(std::countr_zero(width)) << 16 | static_cast<std::uint32_t>(std::countr_zero(height))
                                    : (width - 1) << 12 | (height - 1);
    const std::uint32_t clamp = type == kCube || type == kCubeArbitrary ? 2u << 6 | 2u << 3 : 0;
    return {(format & 0x80 ? 0x8000'0000u : 0) | clamp, type << 29 | (format & 0x1F) << 24 | size, at, 0x8000'0000u | swizzle << 28};
}

bool near(float a, float b) { return std::fabs(a - b) < 1e-5f; }
bool near(const Rgba& a, const Rgba& b) {
    for (unsigned c = 0; c < 4; c++)
        if (!near(a[c], b[c]))
            return false;
    return true;
}
Rgba pixel(const Texture& t, unsigned x, unsigned y = 0) {
    float out[4][64];
    t.pixel(x, y, 0, out);
    return {out[0][0], out[1][0], out[2][0], out[3][0]};
}
std::uint32_t bits_at(const Texture& t, unsigned channel) { return std::bit_cast<std::uint32_t>(pixel(t, 0)[channel]); }

// The first pixel of a linear 8 x 1 texture whose first bytes are these
const Texture& one(Memory& m, std::uint32_t format, std::uint32_t swizzle, const Words& data, bool normalize = true, std::uint32_t gamma = 0) {
    Words all = data;
    all.resize(16);
    TextureWords words = words_of(kLinear, format, 8, 1, m.put(bytes_of(all)), swizzle);
    if (!normalize)
        words[3] &= 0x7FFF'FFFF;
    words[0] |= gamma << 27;
    return m.get(words);
}

// The first pixel is this; and reading it stops.
bool is(Memory& m, std::uint32_t format, std::uint32_t swizzle, const Words& data, const Rgba& want) {
    return near(pixel(one(m, format, swizzle, data), 0), want);
}
bool stops(Memory& m, const TextureWords& words) {
    return throws<GpuUnknown>([&] { m.get(words); });
}
bool stops(Memory& m, std::uint32_t format, std::uint32_t swizzle, std::uint32_t gamma = 0) {
    return throws<GpuUnknown>([&] { one(m, format, swizzle, {}, true, gamma); });
}

void gpu_texture_numbers() {
    Memory m;
    // Signed: the least number of all is -1 as well
    CHECK(is(m, 0x01, 0, {0x81}, {-1, 0, 0, 0}) && is(m, 0x01, 0, {0x80}, {-1, 0, 0, 0}) && is(m, 0x01, 3, {0x40}, {64 / 127.0f, 64 / 127.0f, 64 / 127.0f, 64 / 127.0f}));
    CHECK(is(m, 0x08, 0, {0x817F}, {1, -1, 0, 0}) && is(m, 0x08, 2, {0x817F}, {1, 1, 1, -1}) && is(m, 0x08, 5, {0x817F}, {-1, 1, 0, 0}));
    CHECK(is(m, 0x0D, 0, {0x7F81'4000}, {0, 64 / 127.0f, -1, 1}) && is(m, 0x0D, 4, {0x0081'4000}, {0, 64 / 127.0f, -1, 1}));
    CHECK(is(m, 0x99, 0, {0x00'817F}, {1, -1, 0, 1}) && is(m, 0x99, 1, {0x00'817F}, {0, -1, 1, 1}));
    CHECK(is(m, 0x09, 0, {0x8000}, {32768 / 65535.0f, 0, 0, 0}) && is(m, 0x09, 5, {0xFFFF}, {1, 1, 1, 1}));
    CHECK(is(m, 0x0A, 0, {0x8000}, {-1, 0, 0, 0}) && is(m, 0x0A, 0, {0x4000}, {16384 / 32767.0f, 0, 0, 0}));
    // 8-3-3-2: alpha, red, green, blue from the top
    CHECK(is(m, 0x03, 0, {0x33E3}, {1, 0, 1, 0x33 / 255.0f}));
    // 5-5-6: two signed and one unsigned, which one by the order
    CHECK(is(m, 0x06, 0, {15u | 17u << 5 | 63u << 10}, {1, -1, 1, 1}) && is(m, 0x06, 1, {21u | 17u << 6 | 15u << 11}, {1, -1, 21 / 63.0f, 1}));
    // 8-8-8 of which two are signed
    CHECK(is(m, 0x14, 0, {0x0081'7FFF}, {1, 1, -1, 1}) && is(m, 0x14, 1, {0x00FF'817F}, {1, -1, 1, 1}));
    // 2-10-10-10, the two bits at the top or at the bottom
    CHECK(is(m, 0x0E, 0, {2u << 30 | 1023u << 20 | 341}, {341 / 1023.0f, 0, 1, 2 / 3.0f}));
    CHECK(is(m, 0x0E, 2, {1023u << 22 | 341u << 12 | 1}, {1, 341 / 1023.0f, 0, 1 / 3.0f}));
    CHECK(is(m, 0x0E, 6, {1023u << 22 | 341u << 12 | 1}, {1, 341 / 1023.0f, 0, 1}));
    CHECK(is(m, 0x9A, 0, {3u << 30 | 448u << 20 | 512u << 10 | 480}, {1, 2, 0.5f, 1}));
    CHECK(is(m, 0x9A, 1, {3u << 30 | 448u << 20 | 512u << 10 | 480}, {0.5f, 2, 1, 1}));
    CHECK(is(m, 0x0F, 0, {0x0000'FFFF}, {1, 0, 0, 0}) && is(m, 0x10, 0, {0x8001'7FFF}, {1, -1, 0, 0}) && is(m, 0x11, 0, {0xC000'3C00}, {1, -2, 0, 0}));
    CHECK(is(m, 0x12, 0, {0xBFC0'0000}, {-1.5f, 0, 0, 0}) && is(m, 0x13, 0, {0xBFC0'0000}, {1.5f, 0, 0, 0}));
    CHECK(is(m, 0x1E, 0, {0x3F80'0000, 0xC040'0000}, {1, -3, 0, 0}));
    // Three mantissas and one exponent
    CHECK(is(m, 0x19, 0, {24u << 27 | 1u << 18 | 511u << 9 | 5}, {5, 511, 1, 1}) && is(m, 0x19, 1, {24u << 27 | 1u << 18 | 511u << 9 | 5}, {1, 511, 5, 1}));
    // Three small floats, red at the bottom or at the top
    CHECK(is(m, 0x1A, 0, {960u | 1040u << 11 | 448u << 22}, {1, 2.5f, 0.5f, 1}) && is(m, 0x1A, 1, {448u | 1040u << 10 | 960u << 21}, {1, 2.5f, 0.5f, 1}));
    CHECK(pixel(one(m, 0x1A, 0, {1}), 0)[0] == 0x1p-20f && std::isinf(pixel(one(m, 0x1A, 0, {31u << 6}), 0)[0]));
    CHECK(is(m, 0x1C, 0, {0x0000'FFFF, 0xFFFF'8000}, {1, 0, 32768 / 65535.0f, 1}) && is(m, 0x1D, 1, {0x8001'7FFF, 0x7FFF'0000}, {0, -1, 1, 1}));
    CHECK(is(m, 0x1D, 6, {0x8001'7FFF, 0x7FFF'0000}, {1, 0, -1, 1}));
    // Depth with 8 bits that are not read: as it is (SD), or as 0 to 1 (DS)
    CHECK(bits_at(one(m, 0x15, 0, {0xAB12'3456}), 0) == 0x12'3456);
    CHECK(is(m, 0x15, 1, {0x8000'00AB}, {0x80'0000 / 16777215.0f, 0, 0, 0}));
    // 32-bit integers: the bits as they are, and 1 is the integer
    CHECK(bits_at(one(m, 0x17, 0, {0xDEAD'BEEF}), 0) == 0xDEAD'BEEF && bits_at(one(m, 0x18, 3, {0x8000'0000}), 3) == 0x8000'0000);
    CHECK(bits_at(one(m, 0x17, 2, {7}), 1) == 1 && bits_at(one(m, 0x1F, 0, {7, 0xFFFF'FFFF}), 1) == 0xFFFF'FFFF);
    // Orders that a format does not have, and formats that there are not
    CHECK(stops(m, 0x08, 6) && stops(m, 0x99, 2) && stops(m, 0x03, 1) && stops(m, 0x15, 2) && stops(m, 0x85, 1));
    CHECK(stops(m, 0x84, 0) && stops(m, 0x16, 0) && stops(m, 0x93, 0));
    // 32-bit values cannot be mixed
    for (const std::uint32_t format : {0x12u, 0x17u, 0x15u}) {
        TextureWords words = words_of(kLinear, format, 8, 1, m.put(Raw(32)));
        float u = 0.5f, v = 0.5f, out[4][64];
        m.get(words).sample(&u, &v, nullptr, out, 1);
        words[0] |= 0x1000;  // smooth
        const Texture& t = m.get(words);
        CHECK(throws<GpuUnknown>([&] { t.sample(&u, &v, nullptr, out, 1); }));
    }
}

void gpu_texture_as_they_are() {
    Memory m;
    const auto raw = [&](std::uint32_t format, std::uint32_t swizzle, const Words& data) { return pixel(one(m, format, swizzle, data, false), 0); };
    CHECK(near(raw(0x00, 0, {200}), {200, 0, 0, 0}) && near(raw(0x01, 0, {0x81}), {-127, 0, 0, 0}) && near(raw(0x09, 0, {50000}), {50000, 0, 0, 0}));
    CHECK(near(raw(0x05, 0, {31u | 63u << 5 | 1u << 11}), {31, 63, 1, 1}) && near(raw(0x02, 0, {0x4321}), {1, 2, 3, 4}));
    CHECK(near(raw(0x0C, 1, {0x0403'0201}), {3, 2, 1, 4}));
    CHECK(near(raw(0x0E, 0, {1023}), {1, 0, 0, 0}));  // this one is 0 to 1 all the same
}

float linear_of(float v) { return std::pow((v + 0.055f) / 1.055f, 2.4f); }

void gpu_texture_gamma() {
    Memory m;
    const float half = linear_of(128 / 255.0f);
    CHECK(std::fabs(half - 0.21586f) < 1e-4f);
    const auto turned = [&](std::uint32_t format, std::uint32_t swizzle, const Words& data, std::uint32_t gamma, bool normalize = true) {
        return pixel(one(m, format, swizzle, data, normalize, gamma), 0);
    };
    // Red, green and blue; alpha stays, wherever the order puts it. Always 0 to 1.
    CHECK(near(turned(0x0C, 0, {0x8000'FF80}, 1), {half, 1, 0, 128 / 255.0f}) && near(turned(0x0C, 2, {0x80FF'0080}, 1), {half, 1, 0, 128 / 255.0f}));
    CHECK(near(turned(0x0C, 0, {0x8000'FF80}, 1, false), {half, 1, 0, 128 / 255.0f}));
    // One or two channels, by the mode; the swizzle comes afterwards
    CHECK(near(turned(0x07, 0, {0x8080}, 1), {half, 128 / 255.0f, 0, 0}) && near(turned(0x07, 0, {0x8080}, 3), {half, half, 0, 0}));
    CHECK(near(turned(0x00, 6, {0x80}, 1), {0, 0, 0, half}));
    Raw palette(1024);
    palette[4] = palette[5] = palette[6] = palette[7] = 128;
    m.free = (m.free + 63) & ~63u;  // a palette starts on 64 bytes
    const std::uint32_t at = m.put(palette);
    TextureWords words = words_of(kLinear, 0x95, 8, 1, m.put(Raw(8, 1)));
    words[3] |= at >> 6;
    words[0] |= 1u << 27;
    CHECK(near(pixel(m.get(words), 0), {half, half, half, 128 / 255.0f}));
    CHECK(stops(m, 0x00, 0, 2) && stops(m, 0x01, 0, 1) && stops(m, 0x0C, 0, 3) && stops(m, 0x89, 0, 1));
}
}  // namespace

void register_gpu_texture_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["gpu_texture_numbers"] = gpu_texture_numbers;
    tests["gpu_texture_as_they_are"] = gpu_texture_as_they_are;
    tests["gpu_texture_gamma"] = gpu_texture_gamma;
}
