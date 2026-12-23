// The way of a picture to the panel, and the media processor's model.
// docs/hardware/display.md, venezia.md.
#include <memory>
#include <vector>

#include "common/png.h"
#include "hw/display/dsi.h"
#include "hw/display/iftu.h"
#include "hw/display/picture.h"
#include "hw/venezia/venezia_model.h"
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

// One bank of a plane: a source of 32 bits a pixel on a target of the same size.
template <typename D>
void set_bank(D& iftu, Addr bank, std::uint32_t at, unsigned width, unsigned height) {
    const std::pair<Addr, std::uint32_t> all[] = {{0x00, at}, {0x40, 0x10}, {0x44, width}, {0x48, height}, {0xA0, 0x10}, {0xA4, width}, {0xA8, height}, {0xC0, 0x10000}, {0xC4, 0x10000}};
    for (const auto& [offset, value] : all)
        iftu.write(bank + offset, 4, value);
}

void iftu_planes() {
    Screen s;
    IftuHead head(0, s.bus, s.diag);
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

struct Media {
    static constexpr Addr kShared = kRam, kSlot = kRam + 0x400, kSystem = kRam + 0xC00;
    Screen s;
    VeneziaModel venezia{s.bus, kShared, s.diag};
    std::vector<std::pair<unsigned, bool>> line;
    Media() {
        venezia.on_interrupt = [this](unsigned slot, bool level) { line.emplace_back(slot, level); };
        s.bus.write(kShared, 4, 1);
        venezia.hold(false);
    }
    std::uint32_t call(unsigned function, std::uint32_t a = 0, std::uint32_t b = 0, std::uint32_t c = 0) {
        s.bus.write(kSlot, 4, function | 0x10000);
        s.bus.write(kSlot + 0x08, 4, a);
        s.bus.write(kSlot + 0x0C, 4, b);
        s.bus.write(kSlot + 0x10, 4, c);
        s.bus.write(kSlot + 0x1C, 4, 0);
        venezia.write(0x110, 4, 1);
        if (!s.diag.stopped()) {
            CHECK(s.word(kSlot + 0x1C) == 3 && line.back() == std::make_pair(0u, true) && venezia.read(0x10, 4) == 1);
            venezia.write(0x10, 4, 1);
            CHECK(!line.back().second);
        }
        return s.word(kSlot + 0x18);
    }
};

void venezia_calls() {
    Media m;
    CHECK(m.s.word(Media::kShared) == 8);
    // Its heap: what is let go is given out again, and joins what is next to it.
    const std::uint32_t a = m.call(496, 1, 0x180), b = m.call(496, 1, 0x100);
    CHECK(a && b == a + 0x200);
    CHECK(m.call(497, 1, a, 0x180) == 0 && m.call(497, 1, b, 0x100) == 0 && m.call(496, 1, 0x20'0000) == a && m.call(496, 1, 1) == 0);
    // How much memory a codec wants
    CHECK(m.call(176, kRam + 0x8000) == 0 && m.s.word(kRam + 0x8024) == 0x5BC0 && m.call(176, 0) == static_cast<std::uint32_t>(-1001));
    CHECK(!m.s.diag.stopped());
    m.call(1);  // a codec, which it does not have
    CHECK(m.s.diag.stopped());
    Media held;
    held.venezia.hold(true);
    held.venezia.write(0x110, 4, 1);
    CHECK(held.s.diag.stopped());
    Media twice;
    const std::uint32_t once = twice.call(496, 1, 0x100);
    twice.call(497, 1, once, 0x100);
    twice.call(497, 1, once, 0x100);
    CHECK(twice.s.diag.stopped());
}
}  // namespace

void register_display_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["png_layout"] = png_layout;
    tests["picture_formats"] = picture_formats;
    tests["iftu_planes"] = iftu_planes;
    tests["iftu_converts"] = iftu_converts;
    tests["dsi_timing"] = dsi_timing;
    tests["venezia_calls"] = venezia_calls;
}
