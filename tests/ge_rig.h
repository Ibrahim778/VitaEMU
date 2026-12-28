// What the tests of the PSP's graphics engine draw with: a list that is built command by command, the
// memory it needs, and what is in the picture afterwards.
#pragma once

#include <bit>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "core/bus.h"
#include "core/scheduler.h"
#include "hw/psp/ge.h"
#include "test_util.h"

namespace vitaemu::ge_test {

namespace c = vitaemu::ge::cmd;

inline constexpr Addr kVram = 0x04000000, kRam = 0x08000000;
inline constexpr std::size_t kRamSize = 8 << 20;
inline constexpr Addr kList = kRam + 0x10000, kData = kRam + 0x100000;
inline constexpr std::uint32_t kDepth = 0x100000;  // in video RAM

// Vertex types.
inline constexpr std::uint32_t kThrough = 1u << 23, kPosF = 3u << 7, kPosS8 = 1u << 7, kPosS16 = 2u << 7,
                               kColor = 7u << 2, kTexF = 3u, kNormalF = 3u << 5;
inline constexpr unsigned kPoints = 0, kLines = 1, kLineStrip = 2, kTriangles = 3, kStrip = 4, kFan = 5, kSprites = 6;
inline constexpr std::uint32_t kWhite = 0xFFFFFFFF, kRed = 0xFF0000FF, kGreen = 0xFF00FF00, kBlue = 0xFFFF0000;

// The z of light n's position.
constexpr unsigned lz(unsigned n) { return c::lx0 + 3 * n + 2; }

struct Flat {  // colour and position
    std::uint32_t color;
    float x, y, z;
};
struct Textured {
    float u, v;
    std::uint32_t color;
    float x, y, z;
};
struct Lit {
    float nx, ny, nz, x, y, z;
};
struct Place {
    float x, y, z;
};

struct Rig {
    Bus bus;
    Scheduler scheduler;
    std::shared_ptr<Ram> vram = std::make_shared<Ram>(ge::kVideoRamSize), ram = std::make_shared<Ram>(kRamSize);
    std::unique_ptr<Ge> ge;
    std::vector<std::uint32_t> list;
    Addr data = kData;

    explicit Rig(unsigned workers = 2, bool exact = false) {
        bus.map_ram(kVram, vram, 0, ge::kVideoRamSize, "video RAM");
        bus.map_ram(kRam, ram, 0, kRamSize, "memory");
        ge = std::make_unique<Ge>(bus, scheduler, [this] { return scheduler.now(); }, workers);
        if (exact)
            ge->be_exact();
        setup();
    }

    void cmd(unsigned command, std::uint32_t arg = 0) { list.push_back(command << 24 | (arg & 0xFFFFFF)); }
    void f(unsigned command, float v) { cmd(command, std::bit_cast<std::uint32_t>(v) >> 8); }

    // A frame buffer of 512 across in 8888 with depth behind it, a screen of 480 by 272.
    void setup() {
        cmd(c::fbp, 0);
        cmd(c::fbw, 512);
        cmd(c::fpf, 3);
        cmd(c::zbp, kDepth);
        cmd(c::zbw, 512);
        cmd(c::scissor1, 0);
        cmd(c::scissor2, 479 | 271 << 10);
        cmd(c::region1, 0);
        cmd(c::region2, 479 | 271 << 10);
        cmd(c::maxz, 0xFFFF);
        cmd(c::shade, 1);
        f(c::su, 1);
        f(c::sv, 1);
    }

    // The screen as clip space sees it: x and y from -1 to 1, y up, the nearer the larger z.
    void camera() {
        f(c::sx, 240);
        f(c::sy, -136);
        f(c::sz, -32767);
        f(c::tx, 2048);
        f(c::ty, 2048);
        f(c::tz, 32767);
        cmd(c::offsetx, (2048 - 240) * 16);
        cmd(c::offsety, (2048 - 136) * 16);
        identity(c::worldn, c::worldd);
        identity(c::viewn, c::viewd);
        cmd(c::projn, 0);
        for (int i = 0; i < 16; i++)
            f(c::projd, i % 5 ? 0.0f : 1.0f);
    }
    // Three columns that keep, and no move.
    void identity(unsigned number, unsigned data_command) {
        cmd(number, 0);
        for (int i = 0; i < 12; i++)
            f(data_command, i == 0 || i == 4 || i == 8 ? 1.0f : 0.0f);
    }
    void matrix(unsigned number, unsigned data_command, unsigned first, const std::vector<float>& values) {
        cmd(number, first);
        for (const float v : values)
            f(data_command, v);
    }

    Addr store(const void* bytes, std::size_t size) {
        data = (data + 15) & ~15u;
        const Addr at = data;
        CHECK(bus.write_block(at, ByteSpan(static_cast<const std::uint8_t*>(bytes), size)));
        data += static_cast<Addr>(size);
        return at;
    }
    template <typename T>
    Addr store(const std::vector<T>& v) {
        return store(v.data(), v.size() * sizeof(T));
    }
    void pointer(unsigned command, Addr at) {
        cmd(c::base, at >> 24 << 16);
        cmd(command, at);
    }
    template <typename T>
    void draw(std::uint32_t vtype, unsigned type, const std::vector<T>& vertices) {
        cmd(c::vtype, vtype);
        pointer(c::vadr, store(vertices));
        cmd(c::prim, type << 16 | static_cast<std::uint32_t>(vertices.size()));
    }
    // Through mode, one colour each.
    void flat(unsigned type, const std::vector<Flat>& v) { draw(kColor | kPosF | kThrough, type, v); }
    void textured(unsigned type, const std::vector<Textured>& v) { draw(kTexF | kColor | kPosF | kThrough, type, v); }
    void rect(float x0, float y0, float x1, float y1, std::uint32_t color, float z = 0) {
        flat(kSprites, {{color, x0, y0, z}, {color, x1, y1, z}});
    }
    void clear(std::uint32_t color, unsigned bits = 7, float z = 0) {
        cmd(c::cmode, 1 | bits << 8);
        rect(0, 0, 480, 272, color, z);
        cmd(c::cmode, 0);
    }
    void texture(Addr at, unsigned log_w, unsigned log_h, unsigned stride, unsigned format = 3) {
        cmd(c::tbp0, at);
        cmd(c::tbw0, (at >> 24 << 16) | stride);
        cmd(c::tsize0, log_w | log_h << 8);
        cmd(c::tpf, format);
        cmd(c::tme, 1);
        cmd(c::tfunc, 3 | 1 << 8);  // replace, with the texture's alpha
    }

    void start(Addr stall = 0) {
        CHECK(bus.write_block(kList, ByteSpan(reinterpret_cast<const std::uint8_t*>(list.data()), list.size() * 4)));
        ge->write(0x108, 4, kList);
        ge->write(0x10C, 4, stall);
        ge->write(0x100, 4, 1);
    }
    void wait() {
        while (scheduler.until_next_event() != UINT64_MAX)
            scheduler.advance(scheduler.until_next_event());
    }
    void run() {
        cmd(c::finish);
        cmd(c::end);
        start();
        wait();
        list.clear();
    }

    std::uint32_t at(int x, int y) const {
        std::uint32_t v;
        std::memcpy(&v, vram->bytes().data() + (y * 512 + x) * 4, 4);
        return v;
    }
    std::uint16_t at16(std::uint32_t offset) const {
        std::uint16_t v;
        std::memcpy(&v, vram->bytes().data() + offset, 2);
        return v;
    }
    std::uint16_t depth(int x, int y) const { return at16(kDepth + (y * 512 + x) * 2); }
    std::uint32_t rgb(int x, int y) const { return at(x, y) & 0xFFFFFF; }
    // How many pixels of the screen are this colour.
    int count(std::uint32_t color) const {
        int n = 0;
        for (int y = 0; y < 272; y++) {
            for (int x = 0; x < 480; x++)
                n += rgb(x, y) == (color & 0xFFFFFF);
        }
        return n;
    }
    static char letter(std::uint32_t color) {
        switch (color) {
        case 0: return '.';
        case 0xFFFFFF: return '#';
        case 0x0000FF: return 'r';
        case 0x00FF00: return 'g';
        case 0xFF0000: return 'b';
        default: return '?';
        }
    }
    // The picture of the top left corner: a letter for each pixel.
    std::string shown(int width, int height) const {
        std::string s;
        for (int y = 0; y < height; y++) {
            for (int x = 0; x < width; x++) {
                s += letter(rgb(x, y));
            }
            s += '\n';
        }
        return s;
    }
};

// What the engine says when it stops; empty if it does not.
template <typename F>
std::string stop_of(const F& build, bool exact = false) {
    Rig rig(2, exact);
    try {
        build(rig);
        rig.run();
    } catch (const GeUnknown& e) {
        return e.what();
    }
    return {};
}

}  // namespace vitaemu::ge_test
