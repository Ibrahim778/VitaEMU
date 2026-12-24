// The way of a picture to the panel: docs/hardware/display.md.
#include <array>
#include <cstdlib>
#include <memory>
#include <vector>

#include "common/png.h"
#include "hw/display/dsi.h"
#include "hw/display/iftu.h"
#include "hw/display/picture.h"
#include "test_util.h"

using namespace vitaemu;

namespace {
constexpr Addr kRam = 0x4000'0000;

struct Screen {
    Bus bus;
    Diagnostics diag;
    std::shared_ptr<Ram> ram = std::make_shared<Ram>(0x20000);
    Screen() { bus.map_ram(kRam, ram, 0, 0x20000, "ram"); }
    std::uint32_t word(Addr at) {
        std::uint32_t v = 0;
        CHECK(bus.read(at, 4, v));
        return v;
    }
};

void png_layout() {
    const std::vector<std::uint32_t> pixels{0xFF03'0201, 0x0006'0504};
    const Bytes file = png_file(2, 1, pixels);
    CHECK(Bytes(file.begin(), file.begin() + 8) == hex("89504e470d0a1a0a"));
    CHECK(Bytes(file.begin() + 8, file.begin() + 33) == hex("0000000d49484452000000020000000108020000007b40e8dd"));
    // One stored block of a row: no filter, then red, green and blue of each pixel
    CHECK(Bytes(file.begin() + 41, file.begin() + 55) == hex("7801010700f8ff00010203040506"));
    CHECK(Bytes(file.end() - 12, file.end()) == hex("0000000049454e44ae426082"));
    CHECK(throws<std::invalid_argument>([&] { png_file(2, 2, pixels); }));
}

void picture_formats() {
    Screen s;
    // Every format gives back what it was given, as far as its bits go.
    for (const std::uint32_t format : {0x1u, 0x2u, 0x4u, 0x8u, 0x10u, 0x20u, 0x40u, 0x80u, 0x1000u, 0x2000u, 0x4000u, 0x8000u, 0x100u, 0x10000u, 0x20000u, 0x200000u}) {
        CHECK(kind_of(format) != PixelKind::Unknown);
        const Surface at{format, 4, 2, {kRam, kRam + 0x1000, kRam + 0x2000}, 8, 4};
        std::vector<Pixel> in(8, Pixel{{0x3FF, 0, 0x3FF}, 255}), out;
        CHECK(store_surface(s.bus, at, in) && load_surface(s.bus, at, out) && out.size() == 8);
        for (const Pixel& p : out)
            CHECK(p.c[0] == 0x3FF && p.c[1] == 0 && p.c[2] == 0x3FF && p.alpha == 255);
    }
    CHECK(kind_of(0x3) == PixelKind::Unknown);
    s.bus.write(kRam, 4, 0x8040'20FF);
    std::vector<Pixel> out;
    CHECK(load_surface(s.bus, {0x10, 1, 1, {kRam, 0, 0}, 0, 0}, out) && out[0].c[0] == 0x3FF && out[0].c[1] == (0x20 << 2) && out[0].c[2] == (0x40 << 2 | 1) && out[0].alpha == 0x80);
    CHECK(!load_surface(s.bus, {0x10, 1, 1, {0x100, 0, 0}, 0, 0}, out) && !load_surface(s.bus, {0x10, 0, 1, {kRam, 0, 0}, 0, 0}, out));
}

// As the codecs of Venezia have pictures: a macroblock's 256 bytes together, and apart from them its 64 of Cb and 64 of Cr.
void picture_by_macroblocks() {
    Screen s;
    constexpr std::uint32_t kFormat = 0x8002'0000;
    const Surface at{kFormat, 32, 32, {kRam, kRam + 0x1000}, 16, 16};  // room for a third macroblock in each row
    std::vector<Pixel> in, out;
    for (unsigned y = 0; y < 32; y++)
        for (unsigned x = 0; x < 32; x++)
            in.push_back({{static_cast<std::uint16_t>((y * 7 + x) << 2), static_cast<std::uint16_t>((y / 2 * 16 + x / 2) << 2), static_cast<std::uint16_t>((255 - y / 2 * 16 - x / 2) << 2)}, 255});
    s.ram->bytes()[0x250] = 0x5A;
    CHECK(store_surface(s.bus, at, in));
    const auto byte = [&](Addr offset) { return s.ram->bytes()[offset]; };
    CHECK(byte(1) == 1 && byte(16) == 7 && byte(256) == 16 && byte(3 * 256 + 17) == 17 * 7 + 1);
    CHECK(byte(0x1000 + 9) == 17 && byte(0x1000 + 64 + 9) == 255 - 17 && byte(0x1000 + 128) == 8 && byte(0x1000 + 3 * 128) == 128);
    CHECK(byte(0x250) == 0x5A);  // what is between the rows stays
    CHECK(load_surface(s.bus, at, out) && out.size() == in.size());
    for (std::size_t n = 0; n < in.size(); n++)
        CHECK(out[n].c[0] >> 2 == in[n].c[0] >> 2 && out[n].c[1] >> 2 == in[n].c[1] >> 2 && out[n].c[2] >> 2 == in[n].c[2] >> 2 && out[n].alpha == 255);
    CHECK(kind_of(kFormat) == PixelKind::Converted && kind_of(0x8001'0000) == PixelKind::Unknown);
    CHECK(!load_surface(s.bus, {kFormat, 24, 32, {kRam, kRam + 0x1000}, 0, 0}, out) && !load_surface(s.bus, {kFormat, 32, 24, {kRam, kRam + 0x1000}, 0, 0}, out));
    CHECK(!store_surface(s.bus, {kFormat, 32, 32, {kRam, kRam + 0x1000}, 8, 16}, in));
}

// As the VIP leaves a picture: lines of 8 KB, a macroblock 32 bytes wide and 12 lines high; the
// even lines on the left of each half, and three of its lines are two of the picture's with
// their colours in between. The first pixel is at the last byte of eight.
void picture_from_the_vip() {
    Screen s;
    const auto put = [&](unsigned x, unsigned y, bool colour, std::uint32_t value) {
        const unsigned column = 8 + x / 16 * 4 + x % 16 / 8 * 2 + y % 2, field = y / 2;
        const unsigned line = 2 + (colour ? field * 3 + 1 : field / 2 * 3 + field % 2 * 2);
        CHECK(s.bus.write(kRam + line * 0x2000 + column * 8 + 7 - x % 8, 1, value));
    };
    for (unsigned y = 0; y < 16; y++)
        for (unsigned x = 0; x < 32; x++)
            put(x, y, false, (y * 32 + x) & 0xFF);
    for (unsigned y = 0; y < 8; y++)
        for (unsigned x = 0; x < 32; x++)
            put(x, y, true, (x % 2 ? 0x80 : 0) + y * 16 + x / 2);
    CHECK(kind_of(kVipPicture) == PixelKind::Converted);
    const auto right = [&](const Surface& from) {
        std::vector<Pixel> out;
        if (!load_surface(s.bus, from, out) || out.size() != std::size_t{32} * from.height)
            return false;
        for (unsigned y = 0; y < from.height; y++)
            for (unsigned x = 0; x < 32; x++) {
                const Pixel& p = out[y * 32 + x];
                const int blue = static_cast<int>(y / 2 * 16 + x / 2), bright = static_cast<int>((y * 32 + x) & 0xFF);
                if (p.c[0] >> 2 != bright || p.c[1] >> 2 != blue || p.c[2] >> 2 != 0x80 + blue || p.alpha != 255)
                    return false;
            }
        return true;
    };
    // The line's low twelve bits, the column, the line's high four; where line 0 is, is apart.
    const Surface at{kVipPicture, 32, 16, {8 << 15 | 2 << 3, kRam}, 0, 0};
    CHECK(right(at));
    CHECK(right({kVipPicture, 32, 14, {0x2000'0000 | 8 << 15 | 2 << 3, kRam}, 0, 0}));
    CHECK(right({kVipPicture, 32, 16, {0x0200'0000 | 8 << 15 | 2 << 3, kRam - 0x200'0000}, 0, 0}));
    std::vector<Pixel> out;
    CHECK(!load_surface(s.bus, {kVipPicture, 32, 16, {8 << 15 | 5 << 3, kRam}, 0, 0}, out));     // past the memory
    CHECK(!load_surface(s.bus, {kVipPicture, 32, 16, {8 << 15 | 2 << 3 | 4, kRam}, 0, 0}, out));  // not at a whole column
    CHECK(!load_surface(s.bus, {kVipPicture, 24, 16, {8 << 15 | 2 << 3, kRam}, 0, 0}, out));     // not whole macroblocks
    CHECK(!load_surface(s.bus, {kVipPicture, 32, 16, {1020 << 15 | 2 << 3, kRam}, 0, 0}, out));    // past the line's end

    // The engine asks where the memory begins.
    IftuConverter engine(s.bus, s.diag);
    unsigned asked = 9;
    engine.vip_memory = [&](unsigned space) { asked = space; return kRam; };
    const std::pair<Addr, std::uint32_t> all[] = {{0x200, 0x2000'0000 | 8 << 15 | 2 << 3}, {0x240, kVipPicture}, {0x244, 32}, {0x248, 16},
        {0x280, kRam + 0x1'E000}, {0x284, kRam + 0x1'E400}, {0x2A0, 0x10000}, {0x2A4, 32}, {0x2A8, 16}, {0x2C0, 0x10000}, {0x2C4, 0x10000}};
    for (const auto& [offset, value] : all)
        engine.write(offset, 4, value);
    engine.write(0, 4, 1);
    CHECK(!s.diag.stopped() && asked == 1);
    CHECK(s.word(kRam + 0x1'E000) == 0x0302'0100 && s.word(kRam + 0x1'E400) == 0x8101'8000);
}

// One bank of a plane: a source of 32 bits a pixel on a target of the same size.
template <typename D>
void set_bank(D& iftu, Addr bank, std::uint32_t at, unsigned width, unsigned height) {
    const std::pair<Addr, std::uint32_t> all[] = {{0x00, at}, {0x40, 0x10}, {0x44, width}, {0x48, height}, {0xA0, 0x10}, {0xA4, width}, {0xA8, height}, {0xC0, 0x10000}, {0xC4, 0x10000}};
    for (const auto& [offset, value] : all)
        iftu.write(bank + offset, 4, value);
}

// Matrices that change nothing, as the driver sets them for a panel.
void set_ones(IftuHead& head) {
    for (const Addr plane : {0x0000u, 0x1000u}) {
        for (const Addr one : {0x10Cu, 0x11Cu, 0x12Cu, 0x138u, 0x148u, 0x158u})
            head.write(plane + one, 4, 0x200);
        head.write(plane + 0x15C, 4, 0x3FF);
        head.write(plane + 0x164, 4, 0x3FF);
    }
}

void iftu_planes() {
    Screen s;
    IftuHead head(0, s.bus, s.diag);
    set_ones(head);
    std::vector<std::pair<unsigned, bool>> line;
    head.on_interrupt = [&](unsigned plane, bool level) { line.emplace_back(plane, level); };
    s.bus.write(kRam, 4, 0xFF00'00FF);
    s.bus.write(kRam + 4, 4, 0xFF00'FF00);
    s.bus.write(kRam + 0x100, 4, 0x80FF'0000);  // for the plane above
    s.bus.write(kRam + 0x104, 4, 0x00FF'FFFF);
    s.bus.write(kRam + 0x200, 4, 0xFF12'3456);
    Picture p;
    CHECK(!head.picture(p));
    set_bank(head, 0x200, kRam, 2, 1);
    set_bank(head, 0x300, kRam + 0x200, 1, 1);
    head.write(0x50, 4, 1);
    head.write(0x2000, 4, 1);
    head.fetch();
    CHECK(head.picture(p) && p.width == 2 && p.height == 1 && (p.pixels == std::vector<std::uint32_t>{0xFF00'00FF, 0xFF00'FF00}));
    CHECK((line == std::vector<std::pair<unsigned, bool>>{{0, true}}) && head.read(0x40, 4) == 1);
    head.write(0x40, 4, 0);
    CHECK(line.size() == 2);
    // The other bank is shown from the next picture on.
    head.write(0x2010, 4, 1);
    CHECK(head.picture(p) && p.width == 2);
    head.fetch();
    CHECK(head.picture(p) && p.width == 1 && p.pixels[0] == 0xFF12'3456);
    head.write(0x2010, 4, 0);
    head.fetch();
    // The second plane over the first, by its own alpha, or whole
    set_bank(head, 0x1200, kRam + 0x100, 2, 1);
    CHECK(head.picture(p) && (p.pixels == std::vector<std::uint32_t>{0xFFFF'0000, 0xFFFF'FFFF}));
    head.write(0x2004, 4, 1);
    head.write(0x2020, 4, 4);
    head.write(0x10A0, 4, 1);
    CHECK(head.picture(p) && (p.pixels[0] & 0xFF) == 0x7F && (p.pixels[0] >> 16 & 0xFF) == 0x80 && p.pixels[1] == 0xFF00'FF00);
    // ... by one alpha for all of it
    head.write(0x10A0, 4, 0);
    head.write(0x108C, 4, 0x80);
    CHECK(head.picture(p) && (p.pixels[1] & 0xFF) == 0x80 && (p.pixels[1] >> 8 & 0xFF) == 0xFF && (p.pixels[1] >> 16 & 0xFF) == 0x80);
    // ... already multiplied by it: what is under it is added
    head.write(0x10A0, 4, 1);
    head.write(0x2020, 4, 2);
    CHECK(head.picture(p) && (p.pixels[0] & 0xFF) == 0x7F && (p.pixels[0] >> 16 & 0xFF) == 0xFF && p.pixels[1] == 0xFFFF'FFFF);
    head.write(0x2020, 4, 1);
    CHECK(!s.diag.stopped() && !head.picture(p) && s.diag.stopped());
    head.write(0x2020, 4, 2);
    head.write(0x1240, 4, 0x3);
    CHECK(!head.picture(p));
}

// "Invert Colors": the display driver turns every colour round in the matrix of both planes, and the
// shell has them put together in way 0, where it has 2 before.
void iftu_inverted() {
    Screen s;
    IftuHead head(0, s.bus, s.diag);
    for (const Addr plane : {0x0000u, 0x1000u}) {
        for (const Addr one : {0x138u, 0x148u, 0x158u})
            head.write(plane + one, 4, 0xFFFF'FE00);  // less 1, as the driver writes it
        for (const Addr most : {0x130u, 0x134u, 0x15Cu, 0x164u})
            head.write(plane + most, 4, 0x3FF);
        head.write(plane + 0x180, 4, 1);
    }
    const std::uint32_t under[4] = {0xFF00'00FF, 0xFFFF'FFFF, 0xFF00'0000, 0xFF20'4060}, over[4] = {0x0000'0000, 0xFF10'2030, 0x8000'0000, 0x8000'0000};
    for (unsigned i = 0; i < 4; i++) {
        s.bus.write(kRam + 4 * i, 4, under[i]);
        s.bus.write(kRam + 0x100 + 4 * i, 4, over[i]);
    }
    set_bank(head, 0x200, kRam, 4, 1);
    set_bank(head, 0x1200, kRam + 0x100, 4, 1);
    for (const Addr bank : {0x200u, 0x1200u})
        head.write(bank + 0xA0, 4, 0x2000);
    head.write(0x2000, 4, 1);
    head.write(0x2004, 4, 1);
    head.write(0x2020, 4, 0);
    head.write(0x10A0, 4, 1);
    Picture p;
    CHECK(head.picture(p) && !s.diag.stopped());
    CHECK(p.pixels[0] == 0xFFFF'FF00);  // what is under it, turned round
    CHECK(p.pixels[1] == 0xFFEF'DFCF);  // what covers it, turned round
    CHECK(p.pixels[2] == 0xFFFF'FFFF);  // half a shadow on black
    CHECK(p.pixels[3] == 0xFFEF'DFCF);  // half a shadow: half as dark, then turned round
    // Only the panel's own plane: the other is off
    head.write(0x24C, 4, 1);
    CHECK(head.picture(p) && p.pixels[1] == 0xFFEF'DFCF && !s.diag.stopped());
    // The lower two bits are the way (docs/STANDINS.md, 99, 343); not all are known
    for (const std::uint32_t way : {1u, 3u, 5u, 6u, 8u}) {
        Screen other;
        IftuHead one(0, other.bus, other.diag);
        set_ones(one);
        set_bank(one, 0x200, kRam, 1, 1);
        set_bank(one, 0x1200, kRam, 1, 1);
        one.write(0x2000, 4, 1);
        one.write(0x2004, 4, 1);
        one.write(0x2020, 4, way);
        CHECK(!one.picture(p) && other.diag.stopped() && other.diag.report().detail.find("way " + std::to_string(way)) != std::string::npos);
    }
}

// Pictures that are shown as they are take a shorter way. The same with a line more in
// memory, cut off again, takes the long one.
void iftu_quick_planes() {
    Screen s;
    IftuHead head(0, s.bus, s.diag);
    std::uint32_t v = 12345;
    for (unsigned i = 0; i < 2048; i++)
        s.bus.write(kRam + 4 * i, 4, i % 7 == 0 ? i << 8 : i % 7 == 1 ? 0xFF000000 | i : v = v * 1664525 + 1013904223);
    head.write(0x2000, 4, 1);
    set_ones(head);
    constexpr std::uint32_t kFormats[][2] = {{0x10, 0x10}, {0x20, 0x10}, {0x10, 0x2000}, {0x20, 0x2000}, {0x1000, 0x2000}, {0x2000, 0x10}};
    for (const auto& [format, target] : kFormats)
        for (const std::uint32_t way : {0u, 2u, 4u, 0x80u})  // 0x80: not blended
            for (const std::uint32_t own : {0u, 1u})
                for (const unsigned both : {1u, 2u, 3u}) {  // which planes show
                    Picture pictures[2];
                    for (const std::uint32_t cut : {0u, 1u}) {
                        set_bank(head, 0x200, kRam, 32, 15);
                        set_bank(head, 0x1200, kRam + 0x1000, 32, 15);
                        for (const Addr plane : {0x0000u, 0x1000u}) {
                            head.write(plane + 0x240, 4, format);
                            head.write(plane + 0x2A0, 4, target);
                            head.write(plane + 0x248, 4, 15 + cut);
                            head.write(plane + 0x264, 4, cut);
                            head.write(plane + 0x254, 4, 8);
                        }
                        head.write(0x024C, 4, !(both & 1));
                        head.write(0x124C, 4, !(both & 2));
                        head.write(0x2004, 4, way != 0x80);
                        head.write(0x2020, 4, way);
                        head.write(0x10A0, 4, own);
                        head.write(0x108C, 4, 0x55);
                        CHECK(head.picture(pictures[cut]));
                    }
                    CHECK(pictures[0].width == 32 && pictures[0].height == 15 && pictures[0].pixels.size() == 480);
                    CHECK(pictures[0].pixels == pictures[1].pixels);
                }
}

void iftu_converts() {
    Screen s;
    IftuConverter iftu(s.bus, s.diag);
    bool line = false;
    iftu.on_interrupt = [&](bool level) { line = level; };
    for (std::uint32_t n = 0; n < 4; n++)
        s.bus.write(kRam + 4 * n, 4, n * 0x40);
    set_bank(iftu, 0x200, kRam, 2, 2);
    iftu.write(0x280, 4, kRam + 0x100);
    iftu.write(0x2A4, 4, 4);  // twice as large
    iftu.write(0x2A8, 4, 4);
    iftu.write(0x2C0, 4, 0x8000);
    iftu.write(0x2C4, 4, 0x8000);
    iftu.write(0x8C, 4, 0x7F);
    iftu.write(0x50, 4, 1);
    iftu.write(0x00, 4, 1);
    CHECK(line && iftu.read(0x00, 4) == 0 && !s.diag.stopped());
    for (unsigned y = 0; y < 4; y++)
        for (unsigned x = 0; x < 4; x++)
            CHECK(s.word(kRam + 0x100 + 16 * y + 4 * x) == (0x7F00'0000 | (y / 2 * 2 + x / 2) * 0x40));
    iftu.write(0x40, 4, 0);
    CHECK(!line);
    iftu.write(0x280, 4, 0x100);
    iftu.write(0x00, 4, 1);
    CHECK(s.diag.stopped());
}

// The two matrices: at 0x104 the one for a source of Y, Cb and Cr, whose first two words are
// taken off what comes in; at 0x130 the one for a source of red, green and blue, whose two are
// added to what goes out, within its limits. The numbers are those of BT.601.
void iftu_matrices() {
    Screen s;
    IftuConverter iftu(s.bus, s.diag);
    const auto reg = [&](Addr offset, std::uint32_t value) { iftu.write(offset, 4, value); };
    const auto matrix = [&](Addr at, const std::array<int, 9>& m) {
        reg(at, 64);
        reg(at + 4, 514);
        for (unsigned i = 0; i < 9; i++)
            reg(at + 8 + 4 * i, static_cast<std::uint32_t>(m[i]) & 0xFFF);  // as the driver writes them
    };
    constexpr Addr kPacked = kRam + 0x400, kBack = kRam + 0x800;
    // White, red, blue and green, each two pixels wide, in three planes
    const std::uint8_t luma[8] = {235, 235, 81, 81, 41, 41, 145, 145}, blue[4] = {128, 90, 240, 54}, red[4] = {128, 240, 110, 34};
    for (unsigned i = 0; i < 8; i++)
        s.ram->bytes()[i] = luma[i];
    for (unsigned i = 0; i < 4; i++)
        s.ram->bytes()[0x100 + i] = blue[i], s.ram->bytes()[0x200 + i] = red[i];
    const auto job = [&](const Surface& from, const Surface& to) {
        for (const auto& [bank, of] : {std::pair{0x200u, from}, {0x280u, to}}) {
            for (unsigned i = 0; i < 3; i++)
                reg(bank + 4 * i, static_cast<std::uint32_t>(of.at[i]));
            const Addr kind = bank == 0x200 ? 0x240 : 0x2A0;
            reg(kind, of.format);
            reg(kind + 4, of.width);
            reg(kind + 8, of.height);
        }
        reg(0x2C0, 0x10000);
        reg(0x2C4, 0x10000);
        reg(0x00, 1);
    };
    const Surface planes{0x200000, 8, 1, {kRam, kRam + 0x100, kRam + 0x200}, 0, 0};
    const Surface packed{0x10, 8, 1, {kPacked, 0, 0}, 0, 0};
    reg(0x8C, 0xFF);
    reg(0x15C, 943), reg(0x160, 64);  // of Y
    reg(0x164, 963), reg(0x168, 64);  // of Cb and Cr
    matrix(0x130, {132, 258, 50, -76, -149, 225, 225, -188, -36});
    matrix(0x104, {596, 0, 817, 596, -200, -416, 596, 1033, 0});
    job(planes, packed);
    CHECK(!s.diag.stopped());
    for (unsigned i = 0; i < 8; i++)
        CHECK(s.word(kPacked + 4 * i) == (i < 2 ? 0xFFFF'FFFF : i < 4 ? 0xFF00'00FF : i < 6 ? 0xFFFF'0000 : 0xFF00'FF00));
    // What the picture leaves of the target is the background, a colour of the source's kind:
    // the JPEG driver has black as 64, 514, 514
    for (const auto& [y, colour, wanted] : {std::array{64u, 514u, 0xFF00'0000u}, std::array{943u, 514u, 0xFFFF'FFFFu}, std::array{0u, 0u, 0xFF00'8700u}}) {
        reg(0x80, y), reg(0x84, colour), reg(0x88, colour);
        job(planes, {0x10, 10, 1, {kPacked, 0, 0}, 0, 0});
        CHECK(!s.diag.stopped() && s.word(kPacked) == 0xFFFF'FFFF && s.word(kPacked + 32) == wanted && s.word(kPacked + 36) == wanted);
    }
    // And back
    job(packed, {0x200000, 8, 1, {kBack, kBack + 0x100, kBack + 0x200}, 0, 0});
    CHECK(!s.diag.stopped());
    const auto near = [&](Addr at, int wanted) { return std::abs(s.ram->bytes()[at - kRam] - wanted) <= 1; };
    for (unsigned i = 0; i < 8; i++)
        CHECK(near(kBack + i, luma[i]));
    for (unsigned i = 0; i < 4; i++)
        CHECK(near(kBack + 0x100 + i, blue[i]) && near(kBack + 0x200 + i, red[i]));
    // A matrix of nothing makes black, as was measured on a console
    matrix(0x104, {});
    job(planes, packed);
    CHECK(!s.diag.stopped() && s.word(kPacked) == 0xFF00'0000 && s.word(kPacked + 28) == 0xFF00'0000);
}

// Which matrix, if any: by the kinds of the two formats. 0x1000-0x8000 are packed, but of the
// kind of Y, Cb and Cr. Halving at 0x104, a quarter at 0x130.
void iftu_kinds() {
    Screen s;
    IftuConverter iftu(s.bus, s.diag);
    for (unsigned i = 0; i < 9; i += 4)
        iftu.write(0x10C + 4 * i, 4, 0x100), iftu.write(0x138 + 4 * i, 4, 0x80);
    iftu.write(0x15C, 4, 0x3FF);
    iftu.write(0x164, 4, 0x3FF);
    iftu.write(0x8C, 4, 0xFF);
    const auto converted = [&](std::uint32_t from, std::uint32_t to) {
        for (const Addr at : {0x800u, 0x840u, 0x880u})
            s.bus.write(kRam + at, 4, 0);
        set_bank(iftu, 0x200, kRam, 2, 2);
        for (unsigned i = 0; i < 3; i++)
            iftu.write(0x200 + 4 * i, 4, kRam + 0x40 * i), iftu.write(0x280 + 4 * i, 4, kRam + 0x800 + 0x40 * i);
        iftu.write(0x240, 4, from);
        iftu.write(0x2A0, 4, to);
        iftu.write(0x00, 4, 1);
        CHECK(!s.diag.stopped());
        return s.ram->bytes()[0x800];
    };
    for (const std::uint32_t on : {0u, 1u}) {  // the bit that is said to turn the matrices on
        iftu.write(0x100, 4, on);
        for (unsigned i = 0; i < 0x100; i += 4)
            s.bus.write(kRam + i, 4, 0x8080'8080);
        for (const std::uint32_t packed : {0x10u, 0x20u, 0x100u}) {
            for (const std::uint32_t other : {0x1000u, 0x2000u, 0x10000u, 0x20000u, 0x200000u})
                CHECK(converted(packed, other) == 0x20 && converted(other, packed) == 0x40);
            CHECK(converted(packed, 0x10) == 0x80);
        }
        for (const std::uint32_t a : {0x1000u, 0x2000u, 0x10000u, 0x20000u, 0x200000u})
            for (const std::uint32_t b : {0x1000u, 0x2000u, 0x10000u, 0x20000u, 0x200000u})
                CHECK(converted(a, b) == 0x80);
    }
    // For a panel the driver has a matrix ready for two of one kind, which the converter does not use: that stops
    for (const auto& [from, block] : {std::pair{0x2000u, 0x10Cu}, {0x10u, 0x138u}}) {
        Diagnostics diag;
        IftuHead head(0, s.bus, diag);
        set_ones(head);
        head.write(0x2000, 4, 1);
        set_bank(head, 0x200, kRam, 2, 2);
        head.write(0x240, 4, from);
        head.write(0x2A0, 4, from);
        Picture p;
        CHECK(head.picture(p) && p.pixels[0] == 0xFF80'8080 && !diag.stopped());
        head.write(block, 4, 0x1FF);
        CHECK(!head.picture(p) && diag.stopped());
    }
    // The quick way for a panel takes the matrix of the source's kind too
    {
        Diagnostics diag;
        IftuHead head(0, s.bus, diag);
        set_ones(head);
        head.write(0x2000, 4, 1);
        set_bank(head, 0x200, kRam, 2, 2);
        head.write(0x240, 4, 0x2000);
        Picture p;
        CHECK(head.picture(p) && p.pixels[0] == 0xFF80'8080);
        for (const Addr one : {0x10Cu, 0x11Cu, 0x12Cu})
            head.write(one, 4, 0x100);
        CHECK(head.picture(p) && p.pixels[0] == 0xFF40'4040 && !diag.stopped());
    }
    // Nor does a panel take red and blue in each other's places
    for (const std::uint32_t to : {0x10u, 0x2000u, 0x40u, 0x8000u, 0x20u, 0x80u, 0x1000u, 0x4000u, 0x1u, 0x10000u}) {
        Diagnostics diag;
        IftuHead head(0, s.bus, diag);
        set_ones(head);
        head.write(0x2000, 4, 1);
        set_bank(head, 0x200, kRam, 2, 2);
        head.write(0x2A0, 4, to);
        Picture p;
        const bool fine = to == 0x10 || to == 0x2000 || to == 0x40 || to == 0x8000;
        CHECK(head.picture(p) == fine && diag.stopped() == !fine);
    }
}

// Commands 5 and 13: only the upper or the lower field of a picture of the VIP, whose lines come
// out one after another, though the registers have the height of both together.
void iftu_fields() {
    Screen s;
    const auto put = [&](unsigned x, unsigned y, bool colour, std::uint32_t value) {
        const unsigned column = x / 16 * 4 + x % 16 / 8 * 2 + y % 2, field = y / 2;
        CHECK(s.bus.write(kRam + (colour ? field * 3 + 1 : field / 2 * 3 + field % 2 * 2) * 0x2000 + column * 8 + 7 - x % 8, 1, value));
    };
    for (unsigned y = 0; y < 16; y++)
        for (unsigned x = 0; x < 16; x++)
            put(x, y, false, y * 16 + x);
    for (unsigned y = 0; y < 8; y++)
        for (unsigned x = 0; x < 16; x++)
            put(x, y, true, (x % 2 ? 0x80 : 0) + y * 8 + x / 2);
    constexpr Addr kY = kRam + 0x1'E000, kC = kRam + 0x1'E400;
    const auto run = [&](std::uint32_t command, std::initializer_list<std::pair<Addr, std::uint32_t>> more) {
        Diagnostics diag;
        IftuConverter iftu(s.bus, diag);
        iftu.vip_memory = [](unsigned) { return kRam; };
        const std::pair<Addr, std::uint32_t> all[] = {{0x240, kVipPicture}, {0x244, 16}, {0x248, 16}, {0x280, kY}, {0x284, kC}, {0x288, kC + 0x200},
            {0x2A0, 0x10000}, {0x2A4, 16}, {0x2A8, 16}, {0x2C0, 0x10000}, {0x2C4, 0x10000}};
        for (const auto& [offset, value] : all)
            iftu.write(offset, 4, value);
        for (const auto& [offset, value] : more)
            iftu.write(offset, 4, value);
        iftu.write(0, 4, command);
        CHECK((iftu.read(0x40, 4) != 0) == !diag.stopped());
        return !diag.stopped();
    };
    const auto byte = [&](Addr at) { return s.ram->bytes()[at - kRam]; };
    for (const unsigned odd : {0u, 1u}) {
        for (Addr at = kY; at < kY + 0x800; at += 4)
            s.bus.write(at, 4, 0xEEEE'EEEE);
        CHECK(run(odd ? 13 : 5, {}));
        for (unsigned y = 0; y < 8; y++)
            for (unsigned x = 0; x < 16; x++)
                CHECK(byte(kY + y * 16 + x) == (2 * y + odd) * 16 + x);
        for (unsigned y = 0; y < 4; y++)
            for (unsigned x = 0; x < 16; x++)
                CHECK(byte(kC + y * 16 + x) == (x % 2 ? 0x80 : 0) + (2 * y + odd) * 8 + x / 2);
        CHECK(byte(kY + 8 * 16) == 0xEE && byte(kC + 4 * 16) == 0xEE);
    }
    // Half as high: of the field's lines two become one, none of the other field's
    CHECK(run(5, {{0x2A8, 8}, {0x2C4, 0x20000}, {0x180, 1}}));
    for (unsigned y = 0; y < 4; y++)
        CHECK(byte(kY + y * 16) == 4 * y * 16 + 16 && byte(kY + y * 16 + 15) == 4 * y * 16 + 31);
    // A target higher than the field has the background below, black, and nothing of what is behind it
    CHECK(run(5, {{0x2A8, 32}, {0x180, 1}, {0x2C0, 0x10001}}) && byte(kY + 7 * 16 + 1) != 0);
    for (unsigned x = 0; x < 16; x++)
        CHECK(byte(kY + 8 * 16 + x) == 0 && byte(kY + 15 * 16 + x) == 0);
    CHECK(run(1, {}) && byte(kY + 16) == 16);
    for (const std::uint32_t command : {2u, 4u, 9u, 15u})
        CHECK(!run(command, {}));
    CHECK(!run(1, {{0x90, 1}}) && !run(5, {{0x90, 1}}));
    // With no other source, and with nothing cut off or moved
    CHECK(!run(5, {{0x240, 0x20000}, {0x200, kRam}, {0x204, kRam}, {0x208, kRam}}));
    CHECK(!run(5, {{0x260, 2}}) && !run(5, {{0x2CC, 2}}) && !run(5, {{0x2D4, 1}}) && !run(5, {{0x2A8, 15}}));
}

// What is cut off, how large it becomes and where it goes.
void iftu_places() {
    Screen s;
    const auto run = [&](std::initializer_list<std::pair<Addr, std::uint32_t>> more) {
        Diagnostics diag;
        IftuConverter iftu(s.bus, diag);
        set_bank(iftu, 0x200, kRam, 4, 1);
        iftu.write(0x280, 4, kRam + 0x100);
        iftu.write(0x80, 4, 0x3FF);  // around it: red
        for (const auto& [offset, value] : more)
            iftu.write(offset, 4, value);
        for (unsigned i = 0; i < 8; i++)
            s.bus.write(kRam + 0x100 + 4 * i, 4, 0xEE);
        iftu.write(0, 4, 1);
        CHECK((iftu.read(0x40, 4) != 0) == !diag.stopped());
        return !diag.stopped();
    };
    const auto shows = [&](std::initializer_list<std::uint32_t> wanted) {
        unsigned i = 0;
        for (const std::uint32_t w : wanted)
            if (s.word(kRam + 0x100 + 4 * i++) != w)
                return false;
        return true;
    };
    for (unsigned i = 0; i < 4; i++) {
        s.bus.write(kRam + 4 * i, 4, 0x40 * i);
        s.bus.write(kRam + 0x80 + 4 * i, 4, 0x11);
    }
    CHECK(run({}) && shows({0, 0x40, 0x80, 0xC0}));
    CHECK(run({{0x268, 1}, {0x26C, 1}, {0x2C8, 1}}) && shows({0xFF, 0x40, 0x80, 0xFF}));
    CHECK(run({{0x2C8, 3}}) && shows({0xFF, 0xFF, 0xFF, 0}));
    CHECK(!run({{0x2C8, 4}}) && !run({{0x2CC, 1}}) && !run({{0x2C8, 0xFFFF'FFF0}}));
    // Smooth between the middles; from a place further in, in parts of 256 of a pixel
    CHECK(run({{0x2A4, 8}, {0x2C0, 0x8000}, {0x180, 1}}) && shows({0, 0x10, 0x30, 0x50, 0x70, 0x90, 0xB0, 0xC0}));
    CHECK(run({{0x2A4, 8}, {0x2C0, 0x8000}, {0x180, 1}, {0x2D0, 0x80}}) && shows({0x10, 0x30, 0x50, 0x70, 0x90, 0xB0, 0xC0, 0xFF}));
    CHECK(run({{0x180, 1}, {0x2D0, 0x80}}) && shows({0x20, 0x60, 0xA0, 0xC0}));
    CHECK(run({{0x2D0, 0x80}}) && shows({0, 0x40, 0x80, 0xC0}));
    CHECK(run({{0x2D0, 0x100}}) && shows({0x40, 0x80, 0xC0, 0xFF}));
    CHECK(run({{0x248, 2}, {0x2D4, 0x100}, {0x254, 0x70}}) && shows({0x11, 0x11, 0x11, 0x11}));  // the second row
    CHECK(run({{0x2D4, 0x100}}) && shows({0xFF, 0xFF, 0xFF, 0xFF}));  // past the only row
    CHECK(!run({{0x2D0, 0x10000}}) && !run({{0x2D4, 0x10000}}));
    // Four times is the most, both ways; no scale at all writes nothing, but is done
    CHECK(run({{0x2C0, 0x4000}, {0x2C4, 0x40000}}) && shows({0, 0, 0, 0}));
    CHECK(!run({{0x2C0, 0x3FFF}}) && !run({{0x2C4, 0x3FFF}}) && !run({{0x2C0, 0x40001}}) && !run({{0x2C4, 0x40001}}));
    CHECK(run({{0x2C0, 0}, {0x2C4, 0}}) && shows({0xEE, 0xEE, 0xEE, 0xEE}));
    CHECK(!run({{0x2C0, 0}}) && !run({{0x2C4, 0}}));
}

// A value that no driver writes is not kept without a word; words that a driver leaves unset are.
void iftu_values() {
    Bus bus;
    constexpr std::pair<Addr, std::uint32_t> kGood[] = {{0x50, 3}, {0x58, 0x108}, {0x80, 0x3FF}, {0x88, 0x3FF}, {0x8C, 0xFF}, {0xA0, 0}, {0x100, 1}, {0x180, 1}, {0x24C, 1},
        {0x220, 0xFFFF'FFFF}, {0x224, 0xFFFF'FFFF}, {0x228, 0xFFFF'FFFF}, {0x208, 0xFFFF'FFFF}, {0x10C, 0xFFFF'FE00}};
    constexpr std::pair<Addr, std::uint32_t> kBad[] = {{0x50, 4}, {0x58, 0x109}, {0x80, 0x400}, {0x84, 0x400}, {0x88, 0x400}, {0x8C, 0x100}, {0x90, 2}, {0xA0, 2}, {0x100, 2}, {0x180, 2}, {0x24C, 2}};
    constexpr std::pair<Addr, std::uint32_t> kGoodHead[] = {{0x2000, 1}, {0x2004, 0x15}, {0x2010, 1}, {0x2014, 0}, {0x2018, 1}, {0x201C, 0}, {0x2020, 0x80}, {0x134C, 1}, {0x8C, 0}, {0x108C, 0x7F}, {0x10A0, 1}};
    constexpr std::pair<Addr, std::uint32_t> kBadHead[] = {{0x90, 1}, {0x1090, 1}, {0x2000, 2}, {0x2004, 2}, {0x2004, 8}, {0x2010, 2}, {0x2014, 1}, {0x2018, 2}, {0x201C, 1}, {0x134C, 2}, {0x8C, 0x7F}, {0xA0, 1}};  // the driver makes only plane B transparent
    const auto stops = [&](bool head, const std::pair<Addr, std::uint32_t>& what) {
        Diagnostics diag;
        IftuHead planes(1, bus, diag);
        IftuConverter converter(bus, diag);
        Device& device = head ? static_cast<Device&>(planes) : converter;
        device.write(what.first, 4, what.second);
        CHECK(diag.stopped() || device.read(what.first, 4) == what.second);
        return diag.stopped();
    };
    for (const auto& one : kGood)
        CHECK(!stops(false, one) && !stops(true, one) && !stops(true, {one.first + 0x1000, one.second}));
    for (const auto& one : kBad)
        CHECK(stops(false, one) && stops(true, one) && stops(true, {one.first + 0x1000, one.second}));
    for (const auto& one : kGoodHead)
        CHECK(!stops(true, one));
    for (const auto& one : kBadHead)
        CHECK(stops(true, one));
    CHECK(!stops(false, {0x8C, 0x7F}) && stops(false, {0xA0, 1}));  // one alpha for all the converter writes
    CHECK(!stops(false, {0x90, 1}));  // the converter keeps it, and stops when it is started
}

void dsi_timing() {
    Diagnostics diag;
    Scheduler scheduler;
    Dsi dsi(0, 100, diag, scheduler, [&] { return scheduler.now(); });
    std::vector<std::pair<Picoseconds, bool>> line;
    std::vector<Picoseconds> fetched;
    dsi.on_interrupt = [&](bool level) { line.emplace_back(scheduler.now(), level); };
    dsi.on_fetch = [&] { fetched.push_back(scheduler.now()); };
    dsi.write(0x08, 4, 20);              // counts of a line
    dsi.write(0x0C, 4, 10);              // lines
    dsi.write(0x1C, 4, 2u << 16 | 9);    // the ones that show are between these
    dsi.write(0x40, 4, 2);               // where the picture is fetched
    dsi.write(0x5C, 4, 1u << 16 | 1);    // where the field starts
    dsi.write(0x54, 4, 2);
    dsi.write(0x00, 4, 1);
    CHECK(dsi.running() && !dsi.scanning());
    scheduler.advance(2'500);
    CHECK((line == std::vector<std::pair<Picoseconds, bool>>{{0, true}}) && fetched == std::vector<Picoseconds>{2'000} && dsi.scanning());
    CHECK(dsi.read(0x50, 4) == 2 && (dsi.read(0x4C, 4) & 0x7FFF'FFFF) == (2u << 16 | 6));
    dsi.write(0x50, 4, 2);
    CHECK(line.size() == 2);
    scheduler.advance(20'000);
    CHECK(line.size() == 3 && line[2].first == 20'000 && fetched.back() == 22'000);
    dsi.write(0x00, 4, 0);
    scheduler.advance(100'000);
    CHECK(!dsi.running() && fetched.size() == 2 && dsi.read(0x4C, 4) == 0 && !diag.stopped());
    // The program that blanks the link, as it says when it is done
    dsi.write(0x500, 4, 0x1800'0001);
    dsi.write(0x508, 4, 1);
    CHECK(dsi.read(0x414, 4) == 1u << 24);
    dsi.write(0x50C, 4, 1u << 24);
    CHECK(dsi.read(0x414, 4) == 0 && !diag.stopped());
    Dsi nothing(1, 0, diag, scheduler, [&] { return scheduler.now(); });
    nothing.write(0x00, 4, 1);
    CHECK(diag.stopped());
}

}  // namespace

void register_display_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["png_layout"] = png_layout;
    tests["picture_formats"] = picture_formats;
    tests["picture_from_the_vip"] = picture_from_the_vip;
    tests["picture_by_macroblocks"] = picture_by_macroblocks;
    tests["iftu_planes"] = iftu_planes;
    tests["iftu_quick_planes"] = iftu_quick_planes;
    tests["iftu_inverted"] = iftu_inverted;
    tests["iftu_converts"] = iftu_converts;
    tests["iftu_matrices"] = iftu_matrices;
    tests["iftu_kinds"] = iftu_kinds;
    tests["iftu_fields"] = iftu_fields;
    tests["iftu_places"] = iftu_places;
    tests["iftu_values"] = iftu_values;
    tests["dsi_timing"] = dsi_timing;
}
