// Pictures that the GPU draws. docs/hardware/gpu.md.
#include <future>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <random>
#include <thread>
#include <tuple>

#include "core/ram_gate.h"
#include "gpu_world.h"
#include "hw/gpu/lanes.h"
#include "hw/gpu/renderer.h"
#include "hw/gpu/texture.h"
#include "hw/gpu/usse.h"
#include "test_util.h"

using namespace vitaemu;
using namespace gpu_test;

namespace {
void gpu_picture() {
    Scene s;
    s.draw(sheet(-1, -1, 0, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);  // the left half red, as a strip
    s.draw(sheet(0, 0, 1, 1, 0, 0, 0, 1, 0.5f), {0, 1, 2, 2, 1, 3});  // the upper right quarter blue, by half
    s.render();
    for (unsigned y = 0; y < s.kHeight; y++)
        for (unsigned x = 0; x < s.kWidth; x++) {
            const std::uint32_t p = s.at(x, y);
            CHECK(p == (x < 40 ? 0xFF00'00FF : y < 24 ? 0xFF80'0000 : 0xFF00'0000));  // each pixel once, up to its edge
        }
    CHECK(s.memory().word(s.picture + 4 * s.kWidth * s.kHeight) != 0xFF00'0000);
    // Nothing is left of it for the next scene
    s.render();
    CHECK(s.at(0, 0) == 0xFF00'0000);
}

// Drawn on another thread, a picture is the same for whoever looks at it, however soon.
void gpu_picture_apart() {
    const auto scenes = [](bool apart) {
        Scene s;
        s.renderer.apart(apart);
        const std::uint32_t first = s.picture;
        std::vector<std::uint32_t> pictures, seen;
        for (unsigned n = 0; n < 40; n++) {  // more than may wait
            s.picture = n % 3 ? first : s.put(Words(Scene::kWidth * Scene::kHeight, 0), 4096);
            pictures.push_back(s.picture);
            const float edge = static_cast<float>(n) / 20.0f - 1.0f;
            s.draw(sheet(-1, -1, edge, 1, 0, 1, static_cast<float>(n % 5) / 4.0f, 0, 1), {0, 1, 2, 3}, 3);
            s.render();
            if (n % 4 == 0)
                seen.push_back(s.at(n, n));  // at once
            if (n % 8 == 1)
                CHECK(s.memory().word(s.picture + 4 * Scene::kWidth) >> 24 == 0xFF);
        }
        for (const std::uint32_t at : pictures)
            for (std::uint32_t n = 0; n < Scene::kWidth * Scene::kHeight; n++)
                seen.push_back(s.memory().word(at + 4 * n));
        return seen;
    };
    CHECK(scenes(false) == scenes(true));
}

// A texture that is still being drawn does not hold up whoever asks for the next picture.
void gpu_picture_apart_textures() {
    Scene s;
    s.renderer.apart(true);
    // The first picture's last page is not closed with the others, nor is anything else: where the
    // host's pages are larger, it begins one of them.
    const std::uint32_t grain = static_cast<std::uint32_t>(ram_gate::grain()), before = (grain - 3 * 4096 % grain) % grain;
    if (before)
        s.put(Words(before / 4, 0), grain);
    const std::uint32_t first = s.put(Words(Scene::kWidth * Scene::kHeight, 0), before ? 4096 : grain);
    const std::uint32_t second = s.put(Words(Scene::kWidth * Scene::kHeight, 0), grain);
    s.put(Words(4, 0), grain);  // what follows is in other pages
    std::vector<std::uint8_t*> pages;
    for (std::uint32_t at = first; at < first + 4 * Scene::kWidth * Scene::kHeight; at += ram_gate::kPage)
        pages.push_back(s.ram->bytes().data() + (kData - kDram) + (at - kGpu));
    if (!ram_gate::inside(pages[0]))
        return;  // a host without gates
    pages.pop_back();
    for (const bool red : {true, false}) {  // the second time the texture is known, and has changed
        s.picture = first;
        s.texture.clear();
        s.iterator = 0, s.iterate = 0x0700'0052, s.outputs = 8u << 24 | 0x1800, s.coordinates = 0;
        s.pixels = Scene().pixels;
        s.draw(sheet(-1, -1, 0, 1, 0, red ? 1.0f : 0.0f, red ? 0.0f : 1.0f, 0, 1), {0, 1, 2, 3}, 3);
        s.render();
        s.picture = second;
        s.texture = {2u << 6 | 2u << 3, 3u << 29 | 0x0Cu << 24 | (Scene::kWidth - 1) << 12 | (Scene::kHeight - 1), first, 0x8000'0000u};
        s.iterator = 0xF100, s.iterate = 0x0700'0002, s.outputs = 8u << 24 | 0x1000, s.coordinates = 7;
        s.pixels = {kStart, show(0, 0), kEnd};
        s.draw(corners({corner(-1, -1, 0, 1, 0, 1, 0, 1), corner(1, -1, 0, 1, 1, 1, 0, 1), corner(-1, 1, 0, 1, 0, 0, 0, 1), corner(1, 1, 0, 1, 1, 0, 0, 1)}), {0, 1, 2, 3}, 3);
        const Renderer::Command c = s.command();
        s.renderer.finish();
        ram_gate::close(pages);  // as if the first picture took for ever
        auto asked = std::async(std::launch::async, [&] {
            s.renderer.geometry(kDirectory, c, s.bases);
            s.renderer.scene(kDirectory, c, s.bases);
        });
        const bool at_once = asked.wait_for(std::chrono::seconds(5)) == std::future_status::ready;
        if (at_once)  // what the texture has in open pages is taken as it was
            s.memory().set_word(first + 4 * (47 * Scene::kWidth + 70), 0xFFFF'FFFF);
        ram_gate::open(pages);
        asked.get();
        CHECK(at_once);
        CHECK(s.at(70, 47) == 0xFF00'0000);
        CHECK(s.at(5, 5) == (red ? 0xFF00'00FF : 0xFF00'FF00) && s.at(60, 5) == 0xFF00'0000);
        s.renderer.finish();
    }
}

// More vertices than one thread takes: 960 squares of 2 x 2 pixels, each with its own colour.
void gpu_picture_many_vertices() {
    Scene s;
    Words vertices, indices;
    const auto shade = [](unsigned n) { return std::pair{n % 256, n / 256 * 60}; };
    for (unsigned n = 0; n < 960; n++) {
        const float x = static_cast<float>(n % 40) / 20.0f - 1.0f, y = 1.0f - static_cast<float>(n / 40) / 12.0f;
        const auto [red, green] = shade(n);
        const Words one = sheet(x, y - 1.0f / 12, x + 1.0f / 20, y, 0, static_cast<float>(red) / 255.0f, static_cast<float>(green) / 255.0f, 0, 1);
        vertices.insert(vertices.end(), one.begin(), one.end());
        for (const unsigned corner : {0u, 1u, 2u, 2u, 1u, 3u})
            indices.push_back(4 * n + corner);
    }
    Words pairs;  // two to a word
    for (std::size_t n = 0; n < indices.size(); n += 2)
        pairs.push_back(indices[n] | indices[n + 1] << 16);
    s.draw(vertices, indices);
    s.stream[s.stream.size() - 5] = s.put(pairs);
    s.stream[s.stream.size() - 4] = 0;
    s.render();
    for (unsigned n = 0; n < 960; n++) {
        const auto [red, green] = shade(n);
        CHECK(s.at(n % 40 * 2 + 1, n / 40 * 2) == (0xFF00'0000 | green << 8 | red));
    }
    // The first group that fails says how: here all from the 700th vertex on are in no memory.
    Scene other;
    other.draw(vertices, indices);
    const std::uint32_t fetch = (other.stream[other.stream.size() - 2] & 0x0FFF'FFFF) << 4, end = kGpu + 0x40'0000;
    other.memory().set_word(fetch, end - 700 * 32);
    CHECK(throws<GpuFault>([&] { other.render(); }));
}

// A texture that the vertices read, which changes from one picture to the next
void gpu_picture_vertex_texture() {
    Scene s;
    const std::uint32_t texel = s.put({0}, 4096);
    const std::uint32_t words = s.put({2u << 6 | 2u << 3, 3u << 29 | 0x0Cu << 24, texel, 0x8000'0000u});
    // pa4 to pa7: the texture at sa0, where pa4 and pa5 say
    s.corners_program.insert(s.corners_program.begin() + 1, op(0x1C, {{46, 3}, {42, 1}, {39, 1}, {34, 1}, {30, kSecondary}, {28, kPrimary}, {21, 4}, {14, 2}}));
    const auto draw = [&](std::uint32_t colour) {
        s.memory().set_word(texel, colour);
        const auto load = s.small({words, 3, 0, 0}, {0x0700'0103});
        s.stream = {0x4000'0000 | load.at >> 4, load.size << 27 | 0xE000};
        s.draw(sheet(-1, -1, 1, 1, 0, 0, 0, 0, 1), {0, 1, 2, 3}, 3);
    };
    for (const std::uint32_t colour : {0xFF00'00FFu, 0xFF00'FF00u}) {
        draw(colour);
        s.render();
        CHECK(s.at(9, 9) == colour);
    }
    // Also when the vertices of another picture come between
    draw(0xFFFF'0000);
    s.command_words = {{19, 2}};
    s.renderer.geometry(kDirectory, s.command(), s.bases);
    s.command_words.clear();
    draw(0xFF00'FFFF);
    s.render();
    CHECK(s.at(9, 9) == 0xFF00'FFFF);
}

// A register of a vertex that nothing is loaded into is 0, not what another program left there.
void gpu_picture_vertex_registers() {
    Scene s;
    const auto usual = s.corners_program;
    s.corners_program.insert(s.corners_program.begin() + 1, op(0x07, {{40, 5}, {35, 4}, {32, kPrimary}, {30, kPrimary}, {24, 15}, {18, 4}, {6, 2}}));  // pa8 to pa11 = pa4 to pa7
    s.draw(sheet(-1, -1, 1, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
    s.corners_program = usual;
    s.corners_program[2] = op(0x07, {{40, 5}, {35, 4}, {32, 1}, {30, kPrimary}, {24, 15}, {18, 2}, {6, 4}});  // the colour is pa8 to pa11
    s.pixels = {kStart, {0x40A4'0C3D, 0xA01D'8002}};
    s.draw(sheet(0, -1, 1, 1, 0, 0, 1, 0, 1), {0, 1, 2, 3}, 3);
    s.render();
    CHECK(s.at(5, 5) == 0xFF00'00FF && s.at(60, 5) == 0);
}

// A program of one colour does not run at all: its triangle has the same pixels as that of a program that does.
void gpu_picture_one_colour() {
    for (const bool samples : {false, true}) {
        const auto drawn = [&](bool one) {
            Scene s;
            if (samples)
                s.samples = 0xC000'0000, s.places = 0xEAA6'2E62, s.mean = 0x40'0000;
            s.draw(sheet(-1, -1, 1, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
            Words vertices;
            for (const auto& [x, y] : {std::pair{-0.9f, -0.8f}, std::pair{0.7f, -0.3f}, std::pair{-0.2f, 0.9f}}) {
                const Words c = corner(x, y, 0, 1, 0, 0, 0, 1);
                vertices.insert(vertices.end(), c.begin(), c.end());
            }
            if (one)  // 0 or 0xFF turned left by 24, and nothing comes in
                s.iterate = 0, s.pixels = {kStart, {0x5007'0609, 1u << 30 | 2u << 28 | 1u << 14 | 0x7F}};
            else  // the corners' colour
                s.iterator = 0x0ED0'A00F, s.iterate = 0x0700'0032, s.pixels = {kStart, {0x40A4'0C3D, 0xA01D'8002}};
            s.draw(vertices, {0, 1, 2});
            s.render();
            Words out;
            for (std::uint32_t n = 0; n < Scene::kWidth * Scene::kHeight; n++)
                out.push_back(s.memory().word(s.picture + 4 * n));
            return out;
        };
        const Words one = drawn(true);
        CHECK(one == drawn(false));
        const auto black = std::count(one.begin(), one.end(), 0xFF00'0000u), red = std::count(one.begin(), one.end(), 0xFF00'00FFu);
        CHECK(black > 500 && red > 500);
    }
}

// What a draw would need does not matter if none of its triangles is seen.
void gpu_picture_unseen_texture() {
    const auto draw = [](std::uint32_t cull) {
        Scene s;
        s.cull = cull;
        s.texture = {0x2000, 3u << 29 | 0x0Cu << 24, s.put({0}, 4096), 0x8000'0000u};  // no such filter
        s.iterator = 0xF100, s.iterate = 0x0700'0002, s.pixels = {kStart, show(0, 0), kEnd};
        s.outputs = 8u << 24 | 0x1000, s.coordinates = 7;
        s.draw(sheet(-1, -1, 1, 1, 0, 0, 0, 0, 1), {0, 1, 2});
        return throws<GpuUnknown>([&] { s.render(); });
    };
    CHECK(draw(0) && draw(1) != draw(2));
}

void gpu_picture_apart_fails() {
    // A counter of what is visible where there is no memory: only the drawing finds out.
    Scene s;
    const std::uint32_t front = s.front;
    const auto one = [&](bool good) {
        s.front = good ? front : front | 0x4000;
        s.detail_words[0] = good ? 0 : 0x10;
        s.draw(sheet(-1, -1, 1, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
        s.render();
    };
    CHECK(throws<GpuFault>([&] { one(false); }));
    s.renderer.apart(true);
    one(true);
    s.renderer.frame();
    one(false);
    one(true);
    s.renderer.frame();  // not yet: not even if it is known already
    CHECK(s.at(3, 3) == 0xFF00'00FF);
    CHECK(throws<GpuFault>([&] { s.renderer.frame(); }));
    s.renderer.frame();
    one(false);
    CHECK(throws<GpuFault>([&] { s.renderer.finish(); }));
    one(false);
    s.renderer.reset();
    s.renderer.finish();
}

// A closed page makes others wait, a page that is closed twice is opened twice.
void ram_gate_waits() {
    const std::size_t page = ram_gate::grain();
    const auto ram = std::make_shared<Ram>(8 * page, Ram::Kind::Gated), plain = std::make_shared<Ram>(8 * page);
    std::uint8_t* const at = ram->bytes().data();
    CHECK(!ram_gate::inside(plain->bytes().data()));
    if (!ram_gate::inside(at))
        return;  // a host without gates
    at[page + 0x234] = 5;
    CHECK(ram_gate::inside(at) != at && ram_gate::inside(at + page + 0x234)[0] == 5);
    std::uint8_t* const three[] = {at + page, at + 2 * page, at + 4 * page};
    std::uint8_t* const one[] = {at + page};
    ram_gate::close(three);
    ram_gate::close(one);
    at[3 * page] = 7;  // between them
    std::thread other([&] {
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        ram_gate::open(three);
        std::this_thread::sleep_for(std::chrono::milliseconds(30));
        ram_gate::inside(at + page + 0x234)[0] = 9;
        ram_gate::open(one);
    });
    at[2 * page] = 1;
    at[5 * page - 1] = 1;
    CHECK(at[page + 0x234] == 9);
    at[page + 0x234] = 11;
    CHECK(ram_gate::inside(at + page + 0x234)[0] == 11 && ram_gate::inside(at + 3 * page)[0] == 7);
    other.join();
}

// Triangles of all sizes and kinds, over and through each other: the same bits however many
// threads draw them, with and without AVX2, and as they were when each two lines of each
// triangle were still shaded on their own.
constexpr std::uint64_t kSameAsEver = 0x4ECF'265A'62C4'20F7;
void gpu_picture_same_every_way() {
    const auto drawn = [](unsigned seed, unsigned workers, bool allowed) {
        allow_eights(allowed);
        std::mt19937 random(seed);
        const auto below = [&](unsigned n) { return static_cast<unsigned>(random() % n); };
        const auto between = [&](float least, float most) { return least + (most - least) * static_cast<float>(random() % 10007) / 10006.0f; };
        Scene s(workers);
        const auto usual = s.pixels;
        const std::uint32_t outputs = s.outputs, iterate = s.iterate, depth_stays = 0x10'0000;
        if (seed % 3 == 1)
            s.samples = 0xC000'0000, s.places = 0xEAA6'2E62, s.mean = 0x40'0000;
        if (seed % 3 == 2)
            s.samples = 0x4000'0000, s.places = 0xC448, s.mean = 0x40'0000;
        Words texels(64 * 32);
        for (std::uint32_t& t : texels)
            t = random();
        const bool more = seed >= 60;  // programs whose pixels look at their neighbours
        for (unsigned n = 0; n < 64 * 32 && more; n++)  // the smaller copies
            texels.push_back(random());
        const std::uint32_t picture = s.put(texels, 4096), counts = s.put(Words(32, 5), 16);
        for (unsigned n = 0; n < 24; n++) {
            // One number at a time: the order of a call's arguments is the compiler's own
            const float size = std::array{0.05f, 0.2f, 1.0f, 3.0f}[below(4)], x = between(-1.1f, 1.1f), y = between(-1.1f, 1.1f);
            const bool leads_away = below(3) == 0;
            Words vertices, indices;
            for (unsigned c = 0; c < 6; c++) {
                const float w = leads_away ? between(0.5f, 2.0f) : 1.0f;
                const float to_x = between(-size, size), to_y = between(-size, size), z = between(-1, 1);
                const float a = between(-0.5f, 1.5f), b = between(-0.5f, 1), c0 = between(0, 1), c1 = between(0, 1);
                const Words one = corner((x + to_x) * w, (y + to_y) * w, z * w, w, a, b, c0, c1);
                vertices.insert(vertices.end(), one.begin(), one.end());
                indices.push_back(c);
            }
            s.pixels = usual;
            s.texture.clear();
            s.outputs = outputs, s.iterate = iterate, s.coordinates = 0, s.iterator = 0;
            s.state_words.clear();
            s.front = (1u + below(7)) << 22;
            s.front |= below(2) ? depth_stays : 0;
            const auto textured = [&](std::uint32_t filter) {
                s.texture = {filter, 3u << 29 | 0x0Cu << 24 | 63u << 12 | 31u, picture, 0x8000'0000u};
                s.iterator = 0xF100, s.iterate = 0x0700'0002, s.outputs = 8u << 24 | 0x1000, s.coordinates = 7;
            };
            switch (below(more ? 11 : 8)) {
            case 0:  // laid over what is there: the usual
                break;
            case 1:  // two of the 16-bit floats taken for one of 32
                s.pixels = {kStart, {0x40A4'0C3D, 0xA01D'8002}};
                break;
            case 2:  // one colour, whatever comes in: 0 or 0xFF turned left by 24
                s.pixels = {kStart, {0x5007'0609, 1u << 30 | 2u << 28 | 1u << 14 | 0x7F}};
                if (below(2))
                    s.iterate = 0;
                break;
            case 3:  // that, and what is there laid over by it
                s.pixels = {kStart, {0x40A0'0A3E, 0xA01D'8000}, {0x8084'8ADD, 0x9000'0000}, {0x8084'8ADD, 0x9000'0000}};
                break;
            case 4:  // some of the pixels go
                s.pixels = {kStart, {0x4888'8505, 0xB003'8000}, {0xF930'0406, 0xF000'0102}, usual[1], usual[2]};
                s.front |= 2u << 25;
                break;
            case 5:
                textured(2u << 6 | 2u << 3);  // the nearest pixel
                s.pixels = {kStart, show(0, 0), kEnd};
                break;
            case 6:
                textured(below(2) ? 1u << 12 | 1u << 10 : 2u << 6 | 2u << 3 | 1u << 12 | 1u << 10);  // the mean of four
                s.pixels = {kStart, show(0, 0), kEnd};
                break;
            case 8:  // from a copy that fits its size on the screen
                textured(2u << 6 | 2u << 3 | 3u << 17 | 31u << 21 | std::array{0u, 1u << 9, 2u << 9, 3u << 9, 1u << 12, 1u << 12 | 1u << 9, 1u << 12 | 2u << 9, 1u << 12 | 3u << 9}[below(8)]);
                s.pixels = {kStart, show(0, 0), kEnd};
                break;
            case 9:  // how a value changes across or down
                s.pixels = {kStart, {0x0800'0000 | 4u << 12 | 1u << 7 | 1u, 2u << 30 | 2u << 28 | (below(2) ? 3u : 4u) << 12}, kEnd};
                break;
            default:  // counted
                s.front |= 0x4000;
                s.state_words = {{1, 7}};
                break;
            }
            s.draw(vertices, indices);
        }
        s.detail_words = {{0, counts}};
        s.render();
        Words out;
        for (std::uint32_t n = 0; n < Scene::kWidth * Scene::kHeight; n++)
            out.push_back(s.memory().word(s.picture + 4 * n));
        out.push_back(s.memory().word(counts + 4 * 7));
        allow_eights(true);
        return out;
    };
    unsigned colours = 0;
    std::uint64_t all = 0;
    for (unsigned seed = 0; seed < 90; seed++) {
        const Words once = drawn(seed, 1, false);
        for (const std::uint32_t word : once)
            all = (all ^ word) * 0x100'0000'01B3;
        for (std::size_t n = 1; n < once.size(); n++)
            colours += once[n] != once[n - 1];
        CHECK(drawn(seed, 1, true) == once && drawn(seed, 16, true) == once && drawn(seed, 16, false) == once);
    }
    CHECK(colours > 90 * 400);  // there is something to be seen
    if (all != kSameAsEver)
        std::printf("the pictures' sum is 0x%016llx\n", static_cast<unsigned long long>(all));
    CHECK(all == kSameAsEver);
}

// All that a picture is made of, to draw it again with one thing changed.
struct Recipe {
    std::uint32_t samples = 0, front = 0x00C0'0000, stencil = 0, depth = bits(1.0f), start = 0x300, filter = 2u << 6 | 2u << 3;
    std::uint32_t format = 0x1'0000, texel = 0xFF20'4060, under = 0x1234'5678;
    std::array<std::uint32_t, 2> clip{0, 0};
    float x = -0.7f, z = 0.25f, w = 1, red = 0.5f;
    bool solid = false, turned = false, other_texture = false, keeps = true, tests = false;
};
Words drawn_from(Scene& s, const Recipe& r, const std::uint32_t (&textures)[2]) {
    const Scene usual;
    s.samples = r.samples ? 0xC000'0000 : 0, s.places = r.samples ? r.samples : 0x88, s.mean = r.samples ? 0x40'0000 : 0;
    s.format = r.format;
    s.clip = r.clip;
    s.detail_words = {{32, r.depth}, {33, r.start}};
    s.background = r.keeps ? s.held(s.picture) : Words{};
    s.renderer.finish();
    for (std::uint32_t n = 0; n < Scene::kWidth * Scene::kHeight; n++)
        s.memory().set_word(s.picture + 4 * n, r.under + (n % 7 << 8));
    s.memory().set_word(textures[0] + 4 * 9, r.texel);
    const auto sheets = [&](bool textured) {
        s.texture.clear();
        s.front = r.front, s.outputs = usual.outputs, s.iterate = usual.iterate, s.coordinates = 0, s.iterator = 0, s.pixels = usual.pixels;
        s.state_words.clear();
        if (r.tests)
            s.front |= 0x100, s.state_words = {{2, r.stencil}};
        if (textured) {
            s.texture = {r.filter, 3u << 29 | 0x0Cu << 24 | 15u << 12 | 15u, textures[r.other_texture], 0x8000'0000u};
            s.iterator = 0xF100, s.iterate = 0x0700'0002, s.outputs = 8u << 24 | 0x1000, s.coordinates = 7;
            s.pixels = {kStart, show(0, 0), kEnd};
        } else if (r.solid) {
            s.pixels = {kStart, {0x40A4'0C3D, 0xA01D'8002}};
        }
        if (textured)
            s.draw(corners({corner(-0.5f, -0.9f, 0, 1, 0, 1, 0, 1), corner(0.9f, -0.9f, 0, 1, 1, 1, 0, 1), corner(-0.5f, 0.5f, 0, 1, 0, 0, 0, 1), corner(0.9f, 0.5f, 0, 1, 1, 0, 0, 1)}),
                   {0, 1, 2, 2, 1, 3});
        else
            s.draw(corners({corner(r.x, -0.8f, r.z, 1, r.red, 0, 1, 0.5f), corner(0.8f * r.w, -0.6f * r.w, 0.3f * r.w, r.w, 0, 1, 0, 1), corner(0, 0.9f, 0.1f, 1, 1, 1, 0, 0.25f)}), {0, 1, 2});
    };
    sheets(r.turned);
    sheets(!r.turned);
    s.render();
    s.renderer.finish();
    Words out;
    for (std::uint32_t n = 0; n < Scene::kWidth * Scene::kHeight; n++)
        out.push_back(s.memory().word(s.picture + 4 * n));
    return out;
}

// The same picture again and again is copied instead of drawn. Whatever changes about it is seen.
void gpu_picture_again() {
    const std::vector<std::function<void(Recipe&)>> changes{
        [](Recipe& r) { r.texel ^= 1; },
        [](Recipe& r) { r.under ^= 0x0100'0000; },
        [](Recipe& r) { r.red = 0.625f; },
        [](Recipe& r) { r.x = -0.65f; },
        [](Recipe& r) { r.z = -0.25f; },
        [](Recipe& r) { r.w = 2; },
        [](Recipe& r) { r.solid = true; },
        [](Recipe& r) { r.turned = true, r.front = 0x01C0'0000; },  // the order alone, where every depth passes
        [](Recipe& r) { r.other_texture = true; },
        [](Recipe& r) { r.filter |= 1u << 12 | 1u << 10; },
        [](Recipe& r) { r.keeps = false; },
        [](Recipe& r) { r.front = 0x0100'0000; },
        [](Recipe& r) { r.turned = true, r.front |= 0x10'0000; },
        [](Recipe& r) { r.depth = bits(0.2f); },
        [](Recipe& r) { r.clip = {2u << 30 | 1u << 16 | 1, 1}; },
        [](Recipe& r) { r.start = 0x200; },
        [](Recipe& r) { r.samples = 0xEAA2'6E26; },
        [](Recipe& r) { r.samples = 0xEAA6'2E62; },
        [](Recipe& r) { r.tests = true, r.stencil = 1u << 25 | 0xFF00; },
        [](Recipe& r) { r.tests = true, r.stencil = 2u << 25 | 0xFF00, r.start = 0x301; },
    };
    const auto places = [](Scene& s, std::uint32_t (&textures)[2]) {
        for (unsigned n = 0; n < 2; n++) {
            Words texels(16 * 16);
            for (std::uint32_t t = 0; t < 256; t++)
                texels[t] = 0xFF00'0000 | t * 0x0001'0305 * (n + 1);
            textures[n] = s.put(texels, 4096);
        }
        s.put(Words(4, 0), 4096);
    };
    for (const bool apart : {false, true})
        for (const std::uint32_t samples : {0u, 0xEAA2'6E26u}) {
            Scene s(apart ? 4 : 1);
            s.renderer.apart(apart);
            std::uint32_t textures[2];
            places(s, textures);
            const std::uint32_t free = s.free, code = s.code;
            const auto fresh = [&](const Recipe& r) {
                Scene other(1);
                std::uint32_t its[2];
                places(other, its);
                return drawn_from(other, r, its);
            };
            Recipe usual;
            usual.samples = samples;
            const Words expected = fresh(usual);
            unsigned seen = 0;
            for (const auto& change : changes) {
                // Other places for the lists and the programs than the last time, now and then
                s.free = free + seen % 3 * 0x400, s.code = code + seen % 5 * 8;
                for (unsigned n = 0; n < 4; n++) {
                    const std::uint64_t before = s.renderer.tiles_copied();
                    CHECK(drawn_from(s, usual, textures) == expected);
                    CHECK(n < 2 || s.renderer.tiles_copied() == before + 6);  // 80 x 48 pixels: all of them
                }
                Recipe changed = usual;
                change(changed);
                const Words other = fresh(changed);
                seen += other != expected;
                for (unsigned n = 0; n < 3; n++)
                    CHECK(drawn_from(s, changed, textures) == other);
            }
            CHECK(seen + (samples ? 1 : 0) == changes.size());  // one of them sets the places that there are
            s.renderer.reset();
            const std::uint64_t before = s.renderer.tiles_copied();
            CHECK(drawn_from(s, usual, textures) == expected && s.renderer.tiles_copied() == before);
        }
}

// What is kept for that does not grow without end: past the limit it is forgotten, and comes again.
void gpu_kept_tiles_limit() {
    Scene s(1);
    std::uint32_t textures[2];
    for (std::uint32_t& t : textures)
        t = s.put(Words(16 * 16, 0xFF20'4060), 4096);
    const Recipe usual;
    Words first;
    for (unsigned n = 0; n < 4; n++)
        first = drawn_from(s, usual, textures);
    const std::size_t all = s.renderer.kept_bytes();
    CHECK(all >= 6 * 2 * 32 * 32 * 4 && all < 1u << 20);  // six tiles, each with its background and its colours
    CHECK(drawn_from(s, usual, textures) == first && s.renderer.kept_bytes() == all);
    s.renderer.keep_at_most(all - 1);
    const std::uint64_t copied = s.renderer.tiles_copied();
    CHECK(drawn_from(s, usual, textures) == first && s.renderer.tiles_copied() == copied && s.renderer.kept_bytes() == 0);
    s.renderer.keep_at_most(all);
    for (unsigned n = 0; n < 2; n++)
        CHECK(drawn_from(s, usual, textures) == first);
    CHECK(s.renderer.kept_bytes() == all && s.renderer.tiles_copied() == copied + 6);
}

// Corners that give their place and nothing else, more than once: such a triangle has no values at all.
void gpu_picture_only_places() {
    Scene s(4);
    s.outputs = 4u << 24;
    s.iterate = 0, s.pixels = {kStart, {0x5007'0609, 1u << 30 | 2u << 28 | 1u << 14 | 0x7F}};  // 0xFF turned left by 24
    s.corners_program = {kStart, {0x3800'0521, 0x8F00'0000}, kEmitVertex};
    s.background = s.held(s.picture);
    const Words under(Scene::kWidth * Scene::kHeight, 0x1122'3344);
    Words first;
    for (unsigned n = 0; n < 4; n++) {
        s.memory().write(s.picture, under.data(), under.size() * 4);
        const std::uint64_t before = s.renderer.tiles_copied();
        s.draw(sheet(-0.5f, -0.5f, 0.5f, 0.5f, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
        s.render();
        s.renderer.finish();
        Words out;
        for (std::uint32_t at = 0; at < Scene::kWidth * Scene::kHeight; at++)
            out.push_back(s.memory().word(s.picture + 4 * at));
        CHECK(std::count(out.begin(), out.end(), 0xFF00'0000u) == Scene::kWidth * Scene::kHeight / 4);
        CHECK(!n || out == first);
        CHECK(n < 2 || s.renderer.tiles_copied() > before);
        first = out;
    }
}

// The background that is what the target held: read from there as from any texture that holds the same.
void gpu_picture_over_itself() {
    const auto drawn = [](bool itself, unsigned kind) {
        Scene s(4);
        std::mt19937 random(kind);
        Words pixels(2 * Scene::kWidth * Scene::kHeight);
        for (std::uint32_t& p : pixels)
            p = random();
        s.picture = s.put(pixels, 4096) + (kind == 1 ? 0x40 : 0);  // lines that cross pages in their middle
        s.memory().write(s.picture, pixels.data(), pixels.size() * 4);
        s.free += 64;
        const std::uint32_t elsewhere = s.put(pixels, 4096);
        s.background = s.held(itself ? s.picture : elsewhere);
        if (kind == 2)  // only a part of it is written
            s.greatest = 60 | 40u << 12;
        if (kind == 3)  // and from a corner on
            s.least = 5 | 3u << 12;
        if (kind == 4)  // blended with itself, so that it does not stay as it was
            s.behind = {kStart, {0x8084'8ADD, 0x9000'0000}};
        if (kind == 8)  // not even looked at
            s.behind = {kStart, {0x5005'0609, 2u << 28 | 1u << 14 | 0x7F}};
        if (kind == 5)
            s.samples = 0xC000'0000, s.places = 0xEAA6'2E62, s.mean = 0x40'0000;
        if (kind == 6)
            s.format = 0x1'0000 | 1u << 20;  // memory has the channels in another order
        if (kind == 7)
            s.stride = 128;  // not how the lines of the texture lie
        s.draw(sheet(-0.5f, -0.5f, 0.3f, 0.7f, 0, 1, 0, 0, 0.5f), {0, 1, 2, 3}, 3);
        s.render();
        Words out;
        for (std::uint32_t n = 0; n < pixels.size(); n++)
            out.push_back(s.memory().word(s.picture + 4 * n));
        CHECK(kind > 1 || (out[0] == pixels[0] && out.back() == pixels.back()));  // where nothing is drawn
        return out;
    };
    for (unsigned kind = 0; kind < 9; kind++)
        CHECK(drawn(true, kind) == drawn(false, kind));
}

void gpu_picture_copies() {
    // The same six indices three times, blended by half: each copy has its own colour, and the last is on top
    Scene s;
    const Words left = sheet(-1, -1, 0, 1, 0, 0, 0, 0, 0);
    s.draw(left, {0, 1, 2, 2, 1, 3});
    s.repeat(left, {bits(1.0f), 0, 0, bits(1.0f), 0, bits(1.0f), 0, bits(1.0f), 0, 0, bits(1.0f), bits(0.5f)}, 6);
    s.render();
    CHECK(s.at(5, 5) == 0xFF80'7F00 && s.at(60, 5) == 0xFF00'0000);
    s.draw(left, {0, 1, 2, 3}, 3);
    s.repeat(left, Words(8, bits(1.0f)), 4);  // copies of a strip, each a strip of its own
    s.render();
    CHECK(s.at(5, 5) == 0xFFFF'FFFF && s.at(35, 40) == 0xFFFF'FFFF && s.at(60, 5) == 0xFF00'0000);
}

void gpu_picture_samples() {
    const auto four = [](Scene& s) { s.samples = 0xC000'0000, s.places = 0xEAA2'6E26, s.mean = 0x40'0000; };  // at x = 6, 14, 2 and 10 sixteenths
    const auto across = [](float pixels) { return pixels / 40.0f - 1.0f; };
    for (const auto [edge, red] : {std::pair{10.25f, 0x40u}, {10.5f, 0x80u}, {10.75f, 0xBFu}, {11.0f, 0xFFu}}) {
        Scene s;
        four(s);
        s.draw(sheet(-1, -1, across(edge), 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
        s.render();
        CHECK(s.at(9, 20) == 0xFF00'00FF && s.at(10, 20) == (0xFF00'0000 | red) && s.at(11, 20) == 0xFF00'0000);
    }
    {
        // Each sample has its own depth, and its own colour under what is laid over it
        Scene s;
        four(s);
        s.front = 0x00C0'0000;  // the depth is kept
        s.draw(sheet(-1, -1, across(10.5f), 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
        s.draw(sheet(-1, -1, 1, 0, 0.5f, 0, 1, 0, 1), {0, 1, 2, 3}, 3);         // behind it, in the lower half
        s.draw(sheet(-1, -1, 1, 1, -0.5f, 0, 0, 1, 0.5f), {0, 1, 2, 3}, 3);     // before all, by half
        s.render();
        CHECK(s.at(10, 10) == 0xFF80'0040 && s.at(9, 10) == 0xFF80'007F && s.at(11, 10) == 0xFF80'0000);
        CHECK(s.at(10, 40) == 0xFF80'4040 && s.at(9, 40) == 0xFF80'007F && s.at(11, 40) == 0xFF80'7F00);
    }
    const auto stops = [&](std::uint32_t samples, std::uint32_t places, std::uint32_t mean) {
        Scene s;
        s.samples = samples, s.places = places, s.mean = mean;
        return throws<GpuUnknown>([&] { s.render(); });
    };
    CHECK(stops(0x8000'0000, 0xEAA2'6E26, 0x40'0000) && stops(0xC000'0000, 0xEAA2'6E26, 0) && stops(0, 0x88, 0x40'0000) && stops(0, 0x84, 0) && !stops(0, 0x88, 0));
}

void gpu_picture_interpolates() {
    // Red grows from left to right: evenly on a flat sheet, and not on one that leads away
    for (const float far : {1.0f, 3.0f}) {
        Scene s;
        s.draw(corners({corner(-1, -1, 0, 1, 0, 0, 0, 1), corner(far, -far, 0, far, 1, 0, 0, 1), corner(-1, 1, 0, 1, 0, 0, 0, 1), corner(far, far, 0, far, 1, 0, 0, 1)}), {0, 1, 2, 2, 1, 3});
        s.render();
        for (unsigned x = 0; x < s.kWidth; x += 7) {
            const float across = (static_cast<float>(x) + 0.5f) / s.kWidth, value = across / far / ((1 - across) + across / far);
            const int red = static_cast<int>(s.at(x, 20) & 0xFF);
            CHECK(std::abs(red - static_cast<int>(std::lround(value * 255))) <= 1);
        }
    }
}

void gpu_picture_coordinates() {
    // The same vertices, with their last values as texture coordinates of other kinds
    struct {
        std::uint32_t outputs, coordinates, colour, picture;
    } const cases[] = {{8u << 24 | 0x1000, 7, 0, 0xFF66'3300},       // four values
                       {7u << 24 | 0x1000, 3 << 6, 0, 0xFFFF'8000},  // three, and the fourth is one
                       {8u << 24 | 0x1000, 1 | 1 << 3, 1, 0xFF00'66FF},   // twice two, and the pixels take the second
                       {9u << 24 | 0x1900, 0, 0xA, 0xFF66'3300}};    // a size for points, which these are not
    for (const auto& c : cases) {
        Scene s;
        s.outputs = c.outputs, s.coordinates = c.coordinates, s.colour = c.colour;
        s.draw(sheet(-1, -1, 1, 1, 0, 0, 0.5f, 1, 0.4f), {0, 1, 2, 3}, 3);
        s.render();
        if (s.at(40, 20) != c.picture)
            std::printf("  %x %x: %08x\n", c.outputs, c.coordinates, s.at(40, 20));
        CHECK(s.at(40, 20) == c.picture);
    }
    // Coordinates kept as 16-bit floats: a little less than a half becomes one
    for (const std::uint32_t halves : {0u, 1u, 2u}) {
        Scene s;
        s.outputs = 8u << 24 | 0x1000, s.coordinates = 7 << 3, s.halves = halves;
        s.iterator = 0x0EC0'000F, s.iterate = 0x0700'0032, s.pixels = {kStart, {0x40A4'0C3D, 0xA01D'8002}};
        s.draw(sheet(-1, -1, 1, 1, 0, 0.49999f, 0.49999f, 0.49999f, 0.49999f), {0, 1, 2, 3}, 3);
        s.render();
        CHECK(s.at(40, 20) == (halves == 2 ? 0x8080'8080 : 0x7F7F'7F7F));
    }
    {
        Scene s;
        s.halves = 1u << 10;
        s.draw(sheet(-1, -1, 1, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
        CHECK(throws<GpuUnknown>([&] { s.render(); }));
    }
    Scene s;
    s.outputs = 8u << 24 | 0x1000, s.coordinates = 2, s.colour = 0;
    s.draw(sheet(-1, -1, 1, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
    CHECK(throws<GpuUnknown>([&] { s.render(); }));
}

void gpu_picture_formats() {
    // The same colour as 32-bit floats and as bytes; and where on the screen the pixel is
    const struct {
        std::uint32_t iterator, iterate;
        std::array<std::uint32_t, 2> shade;
        std::uint32_t picture;
    } cases[] = {{0x0ED0'A00F, 0x0700'0032, {0x40A4'0C3D, 0xA01D'8002}, 0x80FF'6633},
                 {0x0EC0'A00F, 0x0700'0002, {0x5004'0001, 0xA000'0000}, 0x80FF'6633},
                 {0x0E40'D00F, 0x0700'0012, {0x40A4'0C3D, 0xA009'0002}, 0x1529'1529}};
    for (const auto& c : cases) {
        Scene s;
        s.iterator = c.iterator, s.iterate = c.iterate, s.pixels = {kStart, c.shade};
        s.draw(sheet(-1, -1, 1, 1, 0, 0.2f, 0.4f, 1, 0.5f), {0, 1, 2, 3}, 3);
        s.render();
        if (s.at(40, 20) != c.picture)
            std::printf("  %x: %08x\n", c.iterator, s.at(40, 20));
        CHECK(s.at(40, 20) == c.picture);
    }
    // A picture of 16-bit floats, eight bytes a pixel: the same colour in the four orders
    const std::uint32_t orders[4][2] = {{0x3400'0000, 0x3800'3C00}, {0x3400'3C00, 0x3800'0000}, {0x3C00'3800, 0x0000'3400}, {0x0000'3800, 0x3C00'3400}};
    for (std::uint32_t n = 0; n < 4; n++) {
        Scene s;
        s.format = 0x0101'0000 | n << 20;
        s.picture = s.put(Words(Scene::kWidth * Scene::kHeight * 2, 0), 4096);
        s.pixels = {kStart, {0x5000'0001, 0xA000'0000}, {0x5004'0001, 0xA020'0081}};
        s.draw(sheet(-1, -1, 1, 1, 0, 0, 0.25f, 1, 0.5f), {0, 1, 2, 3}, 3);
        s.render();
        const std::uint32_t at = s.picture + 8 * (20 * Scene::kWidth + 40);
        if (s.memory().word(at) != orders[n][0] || s.memory().word(at + 4) != orders[n][1])
            std::printf("  %u: %08x %08x\n", n, s.memory().word(at), s.memory().word(at + 4));
        CHECK(s.memory().word(at) == orders[n][0] && s.memory().word(at + 4) == orders[n][1]);
    }
    // Too few registers, a fixed-point value, a depth
    for (const auto& [iterator, iterate] : {std::pair{0x0ED0'A00Fu, 0x0700'0012u}, {0x1EC0'A00Fu, 0x0700'0032u}, {0x0E80'D00Fu, 0x0700'0022u}}) {
        Scene s;
        s.iterator = iterator, s.iterate = iterate;
        s.draw(sheet(-1, -1, 1, 1, 0, 0, 0, 1, 1), {0, 1, 2, 3}, 3);
        CHECK(throws<GpuUnknown>([&] { s.render(); }));
    }
}

void gpu_picture_depth_and_clip() {
    Scene s;
    s.front = 0x0040'0000;  // nearer passes, and is kept
    s.draw(sheet(-1, -1, 1, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
    s.draw(sheet(-1, -1, 1, 1, 0.5f, 0, 1, 0, 1), {0, 1, 2, 3}, 3);   // behind it
    s.draw(sheet(-1, -1, 0, 1, -0.5f, 0, 0, 1, 1), {0, 1, 2, 3}, 3);  // before it, on the left
    s.clip = {0x8000'0000 | 2u << 16 | 2, 1u << 16 | 1};              // only the third tile of the second row
    s.front = 0x01C0'0000 | 0x10'0000;
    s.draw(sheet(-1, -1, 1, 1, 0, 1, 1, 1, 1), {0, 1, 2, 3}, 3);
    s.cull = 1;
    s.clip = {0, 0};
    s.draw(sheet(-1, -1, 1, 1, 0, 1, 1, 1, 1), {0, 1, 2}, 0);  // turns away or not, by the order of its corners
    s.cull = 2;
    s.draw(sheet(-1, -1, 1, 1, 0, 1, 1, 1, 1), {0, 2, 1}, 0);
    s.render();
    CHECK(s.at(10, 47) == s.at(10, 40));
    CHECK(s.at(70, 40) == 0xFFFF'FFFF && s.at(39, 0) == 0xFFFF'0000 && s.at(40, 0) == 0xFF00'00FF && s.at(63, 10) == 0xFF00'00FF);
}

void gpu_picture_behind_the_eye() {
    // One corner is behind the eye: from the two others the triangle widens downwards without end.
    Scene s;
    s.draw(corners({corner(-1, 0, 0, 1, 1, 0, 0, 1), corner(1, 0, 0, 1, 1, 0, 0, 1), corner(0, -1, 0, -0.5f, 1, 0, 0, 1)}), {0, 1, 2});
    s.render();
    for (unsigned y = 0; y < s.kHeight; y++)
        for (unsigned x = 0; x < s.kWidth; x++)
            CHECK(s.at(x, y) == (y < s.kHeight / 2 ? 0xFF00'0000 : 0xFF00'00FF));
}

// Whatever is read and not known stops, each by itself.
void gpu_picture_unknown_words() {
    using Words1 = std::map<unsigned, std::uint32_t>;
    const auto stops = [](const Words1& state, const Words1& command, const Words1& details, std::uint32_t least = 0, std::uint32_t front = 0x00D0'0000) {
        Scene s;
        s.state_words = state, s.command_words = command, s.detail_words = details, s.least = least, s.front = front;
        s.draw(sheet(-1, -1, 1, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
        return throws<GpuUnknown>([&] { s.render(); });
    };
    CHECK(!stops({}, {}, {}));
    CHECK(!stops({{1, 0xFFF}, {9, 0}, {13, 0}}, {}, {}));  // the index of visibility alone is no bias
    CHECK(stops({{1, 0x0400'0000}}, {}, {}));  // above the depth bias
    CHECK(stops({{9, 1}}, {}, {}) && stops({{13, 1}}, {}, {}));
    CHECK(stops({{7, 0}}, {}, {}));  // one word in place of the two of the region
    CHECK(stops({}, {}, {}, 0, 0x00D0'0400));  // a bit of the front word that nothing sets
    CHECK(stops({{10, 8u << 24 | 0x3800}}, {}, {}) && stops({{12, 4}}, {}, {}) && stops({{12, 0x4000}}, {}, {}) && stops({{14, 0x4000'0000}}, {}, {}));
    for (const auto& [at, value] : {std::pair{7u, 0u}, {147u, 0x1u}, {149u, 0x22u}, {158u, 0u}, {159u, 0u}, {161u, 1u}, {162u, 1u}})
        CHECK(stops({}, {{at, value}}, {}));
    CHECK(!stops({}, {{147, 0x0240'0000}}, {{7, 0x100}}));
    for (const auto& [at, value] : {std::pair{6u, 0u}, {7u, 2u}, {8u, 2u}, {9u, 0u}, {21u, 0u}, {22u, 0u}, {35u, 0u}, {36u, 0u}, {38u, 0u}})
        CHECK(stops({}, {}, {{at, value}}));
}

void gpu_picture_unknown() {
    for (const std::uint32_t front : {0x00C0'8000u, 0x00C0'0400u, 0x08C0'0000u, 0x0CC0'0000u}) {  // lines, passes 4 and 6
        Scene s;
        s.front = front;
        s.draw(sheet(-1, -1, 1, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
        CHECK(throws<GpuUnknown>([&] { s.render(); }));
    }
    Scene s;
    s.draw(sheet(-1, -1, 1, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 1);  // lines
    CHECK(throws<GpuUnknown>([&] { s.render(); }));
    Scene other;
    Renderer::Command c = other.command();
    c[142] = 2;
    other.renderer.geometry(kDirectory, c, other.bases);
    CHECK(throws<GpuUnknown>([&] { other.renderer.scene(kDirectory, c, other.bases); }));
    c[19] = 9;
    CHECK(throws<GpuUnknown>([&] { other.renderer.scene(kDirectory, c, other.bases); }));
}

// What a pixel program says: pa0.x is the pixel's colour 0, red first.
void gpu_picture_discard_and_depth_replace() {
    // Kill: the pixels are not drawn and their depth stays as it was.
    Scene s;
    s.front = 0x00C0'0000 | 2u << 25;  // nearer or as near; the depth is written
    const auto plain = s.pixels;
    s.pixels = {kStart, {0xF930'0006, 0xF000'0000}};  // kill
    s.draw(sheet(-1, -1, 1, 1, 0.0f, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
    s.render();
    CHECK(s.at(5, 5) == 0xFF00'0000);
    s.pixels = {kStart, {0xF930'0006, 0xF000'0000}};
    s.draw(sheet(-1, -1, 1, 1, -0.5f, 1, 0, 0, 1), {0, 1, 2, 3}, 3);  // all killed: hides nothing
    s.pixels = plain;
    s.front = 0x00C0'0000;
    s.draw(sheet(-1, -1, 1, 1, 0.5f, 0, 0, 1, 1), {0, 1, 2, 3}, 3);
    s.render();
    CHECK(s.at(5, 5) == 0xFFFF'0000);
    // Depth replace: a sheet in the middle says that it is at three quarters, so a later one
    // behind the middle is still before it.
    Scene d;
    const auto usual = d.pixels;
    d.front = 0x00C0'0000 | 5u << 25;
    d.pixels.insert(d.pixels.begin() + 1, {{0xFCA0'F1A0, 0}, {0xFB30'0000, 0xF000'0000}});  // r0 = 0.75, depthf r0
    d.draw(sheet(-1, -1, 1, 1, 0.0f, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
    d.pixels = usual;
    d.front = 0x00C0'0000;
    d.draw(sheet(-1, -1, 1, 1, 0.2f, 0, 0, 1, 1), {0, 1, 2, 3}, 3);
    d.render();
    CHECK(d.at(5, 5) == 0xFFFF'0000);
}

// A scene cut in two by the depth that is stored after the first and loaded before the second
// shows what the whole does.
void gpu_picture_depth_in_memory() {
    struct Case {
        std::uint32_t format, planes, tiled;  // of the control word: its type, what is kept, its layout
        std::uint32_t samples;
    };
    const Case cases[] = {{0, 2, 0, 0}, {0, 2, 1, 0}, {0, 3, 0, 0}, {1, 3, 1, 0}, {2, 2, 0, 0}, {0, 6, 1, 0}, {0, 2, 1, 0xC000'0000}};
    for (const Case& c : cases) {
        Scene s;
        const std::uint32_t depth = s.put(Words(96 * 64 * 4, 0), 4096), stencil = s.put(Words(96 * 64, 0), 4096);
        const std::uint32_t stride = (c.samples ? 160 : 96) / 32 - 1;
        const std::uint32_t kept = 0x10'0000 | stride << 3 | c.tiled << 12 | c.tiled << 16 | c.planes << 13 | c.planes << 17 | c.format << 21 | c.format << 24;
        if (c.samples) {
            s.samples = c.samples;
            s.places = 0xEAA6'2E62;
            s.mean = 0x40'0000;
        }
        s.front = 0x00C0'0000;  // the depth is written
        const Words first = sheet(-1, -1, 0.5f, 1, 0.25f, 1, 0, 0, 1), second = sheet(-0.5f, -1, 1, 1, 0.5f, 0, 0, 1, 1);
        s.draw(first, {0, 1, 2, 3}, 3);
        s.detail_words = {{27, kept | 4}, {28, depth}, {29, depth}, {30, stencil}, {31, stencil}};
        s.render();
        s.draw(second, {0, 1, 2, 3}, 3);
        s.detail_words[27] = kept | 2;
        s.render();
        CHECK(s.at(30, 10) == 0xFF00'0000);  // the red of the first scene is not kept, its depth is
        CHECK(s.at(70, 10) == 0xFFFF'0000);
        CHECK(s.at(30, 40) == 0xFF00'0000 && s.at(65, 40) == 0xFFFF'0000);
    }
}

void gpu_picture_mask_and_visibility() {
    Scene s;
    // Mask: cleared everywhere, set in the left half, then a sheet over all.
    s.state_words = {{2, 0}};
    s.front = 0x00C0'0000 | 0x10'0000 | 3u << 25;
    s.draw(sheet(-1, -1, 1, 1, 0, 0, 0, 0, 1), {0, 1, 2, 3}, 3);
    s.state_words = {{2, 1u << 25}};
    s.draw(sheet(-1, -1, 0, 1, 0, 0, 0, 0, 1), {0, 1, 2, 3}, 3);
    const std::uint32_t counts = s.put(Words(32, 5), 16);
    s.state_words = {{1, 7}};
    s.front = 0x00C0'0000 | 0x10'0000 | 0x4000;  // counted into counter 7
    s.detail_words = {{0, counts}};
    s.draw(sheet(-1, -1, 1, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
    s.render();
    CHECK(s.at(5, 5) == 0xFF00'00FF && s.at(60, 5) == 0xFF00'0000);
    CHECK(s.memory().word(counts + 4 * 7) == 5 + 40 * 48 && s.memory().word(counts) == 5);
}

// Two samples, one above the other: an edge between their places.
void gpu_picture_two_samples() {
    Scene s;
    s.samples = 0x4000'0000, s.places = 0xC448, s.mean = 0x40'0000;  // at (8, 4) and (8, 12) sixteenths
    s.draw(sheet(-1, -1, 1, 1.0f - 10.5f / 24.0f, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);  // from the middle of line 10 down
    s.render();
    CHECK(s.at(20, 9) == 0xFF00'0000 && s.at(20, 10) == 0xFF00'0080 && s.at(20, 11) == 0xFF00'00FF);
}

// Positions that are on the screen already.
void gpu_picture_no_viewport() {
    Scene s;
    s.cull = 0x1'0000;
    s.draw(sheet(10, 8, 30, 20, 0, 0, 1, 0, 1), {0, 1, 2, 3}, 3);
    s.render();
    CHECK(s.at(10, 8) == 0xFF00'FF00 && s.at(29, 19) == 0xFF00'FF00);
    CHECK(s.at(9, 8) == 0xFF00'0000 && s.at(10, 7) == 0xFF00'0000 && s.at(30, 19) == 0xFF00'0000 && s.at(29, 20) == 0xFF00'0000);
    Scene far;
    far.cull = 0x1'0000;
    far.draw(sheet(10, 8, 8000, 20, 0, 0, 1, 0, 1), {0, 1, 2, 3}, 3);
    CHECK(throws<GpuUnknown>([&] { far.render(); }));
}

// A pixel program that reads memory; a counter that is set, not added to; and a list that the
// stream goes to and that goes back.
void gpu_picture_memory_set_and_link() {
    Scene s;
    const std::uint32_t colour = s.put({0, 0xFF33'2211});
    const std::uint32_t counts = s.put(Words(32, 5), 16);
    // r0 = the address; pa4 and pa5 = the words there; o0 and o1 = pa4 and pa5
    s.pixels = {kStart,
                {0xFCA0'0000 | (colour >> 21 & 31) << 4 | (colour >> 26) << 12, colour & 0x1F'FFFF},
                op(0x1D, {{53, 1}, {49, 1}, {48, 1}, {39, 1}, {30, kImmediate}, {28, kImmediate}, {21, 4}, {7, 1}}),
                show(0, 4), kEnd};
    s.outputs = 8u << 24 | 0x1800;
    s.state_words = {{1, 7}};
    s.front = 0x00C0'0000 | 0x10'0000 | 0x4000 | 0x4'0000;
    s.detail_words = {{0, counts}};
    s.draw(sheet(-1, -1, 1, 1, 0, 0, 0, 0, 1), {0, 1, 2, 3}, 3);
    // The drawing is in a list of its own, which the stream goes to and which goes back
    const std::uint32_t main = s.put({0, 0xC000'0000});
    Words list = s.stream;
    list.push_back((main + 4) >> 2);
    s.memory().write(main, std::array<std::uint32_t, 1>{s.put(list) >> 2}.data(), 4);
    s.command_words = {{148, main}};
    s.render();
    CHECK(s.at(40, 20) == 0xFF33'2211);
    CHECK(s.memory().word(counts + 4 * 7) == 1 && s.memory().word(counts) == 5);
}

// What is drawn to a surface is what the texture of the same format reads: every format that is
// known, in every order and every layout.
void gpu_picture_surfaces() {
    // A surface's format and its texture's; how many channels of how many bytes
    enum class Kind { Byte, SignedByte, Half, Short, SignedShort, Float };
    constexpr struct {
        std::uint32_t surface, texture;
        unsigned count, bytes;
        Kind kind;
    } formats[] = {{0x0000'0000, 0x0C, 4, 1, Kind::Byte},        {0x1000'0000, 0x98, 3, 1, Kind::Byte},       {0x8080'0000, 0x00, 1, 1, Kind::Byte},
                   {0x9080'0000, 0x01, 1, 1, Kind::SignedByte},  {0xB080'0000, 0x07, 2, 1, Kind::Byte},       {0xC080'0000, 0x08, 2, 1, Kind::SignedByte},
                   {0xE080'0000, 0x0D, 4, 1, Kind::SignedByte},  {0xF000'0000, 0x0B, 1, 2, Kind::Half},       {0x0080'0000, 0x11, 2, 2, Kind::Half},
                   {0x0100'0000, 0x1B, 4, 2, Kind::Half},        {0x2080'0000, 0x0A, 1, 2, Kind::SignedShort}, {0x3080'0000, 0x10, 2, 2, Kind::SignedShort},
                   {0x4080'0000, 0x09, 1, 2, Kind::Short},       {0x5080'0000, 0x0F, 2, 2, Kind::Short},      {0x1080'0000, 0x12, 1, 4, Kind::Float},
                   {0x1100'0000, 0x1E, 2, 4, Kind::Float}};
    // The two registers for a set of four values, and what the texture makes of them
    const auto registers = [](Kind kind, unsigned which, std::array<std::uint32_t, 2>& out, std::array<float, 4>& read) {
        const float halves[2][4] = {{0.25f, 0.5f, 1, 2}, {-1, 4, 0.125f, 8}};
        const int numbers[2][4] = {{0x20, 0x60, 0x50, 0x70}, {0x7F, 0x01, 0x30, 0x11}};
        out = {};
        for (unsigned c = 0; c < 4; c++) {
            const int n = numbers[which][c];
            switch (kind) {
            case Kind::Byte:
                out[0] |= static_cast<std::uint32_t>(n) << (8 * c), read[c] = static_cast<float>(n) / 255;
                break;
            case Kind::SignedByte:
                out[0] |= static_cast<std::uint32_t>(n) << (8 * c), read[c] = static_cast<float>(n) / 127;
                break;
            case Kind::Half:
                out[c / 2] |= to_half(halves[which][c]) << (16 * (c % 2)), read[c] = halves[which][c];
                break;
            case Kind::Short:
            case Kind::SignedShort:
                out[c / 2] |= static_cast<std::uint32_t>(n * 256) << (16 * (c % 2));
                read[c] = static_cast<float>(n * 256) / (kind == Kind::Short ? 65535 : 32767);
                break;
            case Kind::Float:
                if (c < 2)
                    out[c] = bits(halves[which][c]), read[c] = halves[which][c];
                break;
            }
        }
    };
    for (const auto& f : formats)
        for (std::uint32_t swizzle = 0; swizzle < (f.count == 4 ? 4u : f.count == 1 ? 1u : 2u); swizzle++)
            for (const unsigned layout : {0u, 1u, 2u}) {
                Scene s;
                const unsigned width = layout == 2 ? 64 : Scene::kWidth, height = layout == 2 ? 32 : Scene::kHeight;
                s.picture = s.put(Words(128 * 64 * 2, 0), 4096);
                s.format = f.surface | 0x1'0000 | swizzle << 20 | layout << 26;
                s.stride = layout == 1 ? 96 : Scene::kWidth;
                s.greatest = (width - 1) | (height - 1) << 12;
                s.least = layout == 2 ? 2u << 24 | 1u << 28 : 0;
                // All of it one set of values, a small part the other
                std::array<std::uint32_t, 2> out{};
                std::array<float, 4> read[2]{};
                for (unsigned which = 0; which < 2; which++) {
                    registers(f.kind, which, out, read[which]);
                    s.pixels = {kStart};
                    for (std::uint32_t n = 0; n < 2; n++)
                        s.pixels.push_back({0xFCA0'0001 | (out[n] >> 21 & 31) << 4 | (out[n] >> 26) << 12, n << 21 | (out[n] & 0x1F'FFFF)});
                    s.pixels.push_back(kEnd);
                    if (which == 0)
                        s.draw(sheet(-1, -1, 1, 1, 0, 0, 0, 0, 1), {0, 1, 2, 3}, 3);
                    else
                        s.draw(sheet(0, 1 - 12 / 24.0f, 8 / 40.0f, 1 - 10 / 24.0f, 0, 0, 0, 0, 1), {0, 1, 2, 3}, 3);
                }
                s.render();
                const std::uint32_t type = layout == 0 ? 3 : layout == 1 ? 4 : 0;
                const std::uint32_t order = f.count == 1 ? 1 : f.count == 2 ? (swizzle ? 5 : 1) : swizzle;
                const std::uint32_t size = layout == 2 ? 6u << 16 | 5u : (width - 1) << 12 | (height - 1);
                TextureCache cache;
                GpuView view = s.view();
                const Texture& t = cache.get(view, {f.texture & 0x80 ? 0x8000'0000u : 0, type << 29 | (f.texture & 0x1F) << 24 | size, s.picture, 0x8000'0000u | order << 28});
                for (const auto& [x, y, which] : {std::tuple{0u, 0u, 0u}, {39u, 10u, 0u}, {40u, 9u, 0u}, {40u, 10u, 1u}, {47u, 11u, 1u}, {48u, 11u, 0u}, {63u, 31u, 0u}}) {
                    float got[4][64];
                    t.pixel(x, y, 0, got);
                    for (unsigned c = 0; c < 4; c++) {
                        const float wanted = c < f.count ? read[which][c] : f.count == 3 ? 1.0f : 0.0f;
                        if (std::fabs(got[c][0] - wanted) > 1e-4f) {
                            std::printf("  %08x swizzle %u layout %u at %u,%u channel %u: %f, not %f\n", f.surface, swizzle, layout, x, y, c, got[c][0], wanted);
                            CHECK(false);
                        }
                    }
                }
            }
    // The greatest x and y that are written, and the least
    Scene s;
    s.least = 8 | 4 << 12, s.greatest = 30 | 20 << 12;
    s.draw(sheet(-1, -1, 1, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
    s.render();
    CHECK(s.at(8, 4) == 0xFF00'00FF && s.at(30, 20) == 0xFF00'00FF);
    CHECK(s.at(7, 4) == 0x1234'5678 && s.at(8, 3) == 0x1234'5678 && s.at(31, 20) == 0x1234'5678 && s.at(30, 21) == 0x1234'5678);
    // Converted, gamma, and a swizzle whose channels are not known
    for (const std::uint32_t format : {0x3001'0000u, 0x0201'0000u, 0x0001'1000u, 0x8091'0000u, 0x0C01'0000u}) {
        Scene other;
        other.format = format;
        other.draw(sheet(-1, -1, 1, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
        CHECK(throws<GpuUnknown>([&] { other.render(); }));
    }
}

// Textures that the program which fetches for the pixels reads: the coordinates as they are,
// divided by the fourth, or as a direction; and what of the texel it gives.
void gpu_picture_texture_fetch() {
    // Draws with the texture in the pixels' first registers, which go to the picture as they are.
    // taken: of the iterator's word. registers: that the texel has. a to d: the coordinates.
    const auto draw = [](std::uint32_t type, std::uint32_t format, unsigned width, unsigned height, const Words& texels, std::uint32_t taken, unsigned registers,
                         std::uint32_t fetch, float a, float b, float c, float d, bool normalize = true) {
        Scene s;
        const std::uint32_t at = s.put(texels, 4096);
        // Clamps, takes the nearest pixel
        s.texture = {2u << 6 | 2u << 3, type << 29 | format << 24 | (width - 1) << 12 | (height - 1), at, normalize ? 0x8000'0000u : 0u};
        s.sampling = fetch;
        s.iterator = 0xF000 | taken << 8;
        s.iterate = 0x0700'0002 | (registers - 1) << 6;
        s.pixels = {kStart, show(0, 0), kEnd};
        s.outputs = 8u << 24 | 0x1000, s.coordinates = 7;
        s.draw(sheet(-1, -1, 1, 1, 0, a, b, c, d), {0, 1, 2, 3}, 3);
        s.render();
        return s.at(40, 20);
    };
    constexpr std::uint32_t kLinearType = 3, kCubeArbitrary = 7, kBytes = 0x0C, kShorts = 0x10, kFloat = 0x12;
    // Red on the left, green on the right
    const Words two{0xFF00'00FF, 0xFF00'FF00};
    CHECK(draw(kLinearType, kBytes, 2, 1, two, 1, 1, 0, 0.2f, 0, 0, 4) == 0xFF00'00FF);
    CHECK(draw(kLinearType, kBytes, 2, 1, two, 1, 1, 0, 1, 0, 0, 4) == 0xFF00'FF00);
    CHECK(draw(kLinearType, kBytes, 2, 1, two, 2, 1, 0, 1, 0, 0, 4) == 0xFF00'00FF);  // divided: a quarter
    CHECK(draw(kLinearType, kBytes, 2, 1, two, 2, 1, 0, 3, 0, 0, 4) == 0xFF00'FF00);
    // A cube map of 8 x 8 (each face 256 bytes apart): the face n is all n + 1
    Words faces(6 * 64);
    for (std::uint32_t n = 0; n < 6 * 64; n++)
        faces[n] = n / 64 + 1;
    for (const auto& [x, y, z, face] : {std::tuple{1.0f, 0.1f, 0.2f, 1u}, {-1.0f, 0.1f, 0.2f, 2u}, {0.1f, 1.0f, 0.2f, 3u}, {0.1f, -1.0f, 0.2f, 4u},
                                        {0.1f, 0.2f, 1.0f, 5u}, {0.1f, 0.2f, -1.0f, 6u}}) {
        Scene s;
        s.texture = {2u << 6 | 2u << 3 | 15u << 17, kCubeArbitrary << 29 | kBytes << 24 | 7u << 12 | 7u, s.put(faces, 4096), 0x8000'0000u};
        s.iterator = 0xF300, s.iterate = 0x0700'0002, s.pixels = {kStart, show(0, 0), kEnd};
        s.outputs = 8u << 24 | 0x1000, s.coordinates = 7;
        s.draw(sheet(-1, -1, 1, 1, 0, x, y, z, 1), {0, 1, 2, 3}, 3);
        s.render();
        CHECK(s.at(40, 20) == face);
    }
    // Two shorts as stored: one register
    CHECK(draw(kLinearType, kShorts, 1, 1, {0x8001'7FFF}, 1, 1, 0, 0, 0, 0, 1) == 0x8001'7FFF);
    // Bytes that are whole numbers, as stored
    CHECK(draw(kLinearType, kBytes, 1, 1, {0x0403'0201}, 1, 1, 0, 0, 0, 0, 1, false) == 0x0403'0201);
    // A float of 32 bits as itself, the only channel: minus zero stays
    CHECK(draw(kLinearType, kFloat, 1, 1, {0x8000'0000}, 1, 1, 3u << 4 | 1u << 6, 0, 0, 0, 1) == 0x8000'0000);
    // One channel as a 16-bit float, and two shorts made into halves (of 1 and -1)
    CHECK((draw(kLinearType, kFloat, 1, 1, {0x3F80'0000}, 1, 1, 2u << 4 | 1u << 6, 0, 0, 0, 1) & 0xFFFF) == 0x3C00);
    CHECK(draw(kLinearType, kShorts, 1, 1, {0x8001'7FFF}, 1, 1, 2u << 4 | 1u << 6, 0, 0, 0, 1) == 0xBC00'3C00);
    // What a target held, for the pixel of the same place: as many values as it has, here two floats
    // of 32 bits, though the program does not say that it wants fewer than four.
    Words held(2 * Scene::kWidth * Scene::kHeight);
    for (std::uint32_t n = 0; n < held.size(); n++)
        held[n] = 0x3F80'0000 + n;
    for (const unsigned value : {0u, 1u}) {
        const auto same = [&](std::uint32_t registers, std::uint32_t fetch) {
            Scene s;
            s.texture = {2u << 6 | 2u << 3, kLinearType << 29 | 0x1Eu << 24 | (Scene::kWidth - 1) << 12 | (Scene::kHeight - 1), s.put(held, 4096), 0x8000'0000u};
            s.sampling = fetch, s.iterator = 0xF800, s.iterate = 0x0700'0002 | (registers - 1) << 6;
            // The first or the second of the two registers
            s.pixels = {kStart, op(0x07, {{40, 5}, {35, value}, {32, 1}, {30, kPrimary}, {24, 1}}), kEnd};
            s.draw(sheet(-1, -1, 1, 1, 0, 0, 0, 0, 1), {0, 1, 2, 3}, 3);
            s.render();
            CHECK(s.at(0, 0) == held[value] && s.at(41, 20) == held[2 * (20 * Scene::kWidth + 41) + value]);
        };
        same(2, 3u << 4);
        same(2, 0);
        CHECK(throws<GpuUnknown>([&] { same(1, 0); }));
        CHECK(throws<GpuUnknown>([&] { same(2, 1u << 4); }));
    }
    // Too few registers, and coordinates that are not there
    CHECK(throws<GpuUnknown>([&] { draw(kLinearType, kFloat, 1, 1, {0}, 1, 1, 3u << 4, 0, 0, 0, 1); }));
    CHECK(throws<GpuUnknown>([&] { draw(kLinearType, kBytes, 2, 1, two, 0, 1, 0, 0, 0, 0, 1); }));
}

void gpu_picture_two_sides_and_bias() {
    // Two-sided: the two windings go by their own words.
    Scene s;
    s.front = 0x00C0'0000 | 0x10'0000 | 0x800;
    s.state_words = {{3, 0x0000'0000 | 0x10'0000}};  // back faces never pass
    s.draw(sheet(-1, -1, 0, 1, 0, 1, 0, 0, 1), {0, 1, 2}, 0);
    s.draw(sheet(0, -1, 1, 1, 0, 1, 0, 0, 1), {0, 2, 1}, 0);
    s.render();
    CHECK((s.at(5, 40) == 0xFF00'00FF) != (s.at(45, 40) == 0xFF00'00FF));
    // Only the back faces have a program.
    Scene o;
    o.front = 0x00C0'0000 | 0x10'0000 | 0x800 | 0x20'0000;
    o.state_words = {{3, 0x00C0'0000 | 0x10'0000}};
    o.draw(sheet(-1, -1, 0, 1, 0, 1, 0, 0, 1), {0, 1, 2}, 0);
    o.draw(sheet(0, -1, 1, 1, 0, 1, 0, 0, 1), {0, 2, 1}, 0);
    o.render();
    CHECK((o.at(5, 40) == 0xFF00'00FF) != (o.at(45, 40) == 0xFF00'00FF));
    // Bias: at the same depth a later sheet that must be nearer passes only with units below zero.
    for (const std::uint32_t bias : {0u, 31u << 16}) {
        Scene b;
        b.front = 0x00C0'0000;
        b.draw(sheet(-1, -1, 1, 1, 0.5f, 1, 0, 0, 1), {0, 1, 2, 3}, 3);
        b.front = 0x0040'0000;  // nearer passes
        b.state_words = {{1, bias}};
        b.draw(sheet(-1, -1, 1, 1, 0.5f, 0, 0, 1, 1), {0, 1, 2, 3}, 3);
        b.render();
        CHECK(b.at(5, 5) == (bias ? 0xFFFF'0000 : 0xFF00'00FF));
    }
}

// A vertex of a line, where on the screen it is
Words dot(float x, float y, float r, float g, float b, float a = 1, float z = 0) {
    return corner((x - Scene::kWidth / 2) / (Scene::kWidth / 2), (Scene::kHeight / 2 - y) / (Scene::kHeight / 2), z, 1, r, g, b, a);
}
// The front word of a line list: polygon mode Line, and a width
std::uint32_t line_front(unsigned width = 1) { return 0x00C0'0000 | 0x10'0000 | 0x8000 | (width - 1) << 28; }

// Draws red lines between pairs of places, and gives which pixels they made
std::vector<bool> lit(std::initializer_list<std::pair<float, float>> ends, unsigned width = 1, std::uint32_t cull = 0) {
    Scene s;
    s.front = line_front(width), s.cull = cull;
    Words vertices, indices;
    for (const auto& [x, y] : ends) {
        indices.push_back(static_cast<std::uint32_t>(indices.size()));
        const Words one = dot(x, y, 1, 0, 0);
        vertices.insert(vertices.end(), one.begin(), one.end());
    }
    s.draw(vertices, indices, 1);
    s.render();
    std::vector<bool> out;
    for (unsigned y = 0; y < s.kHeight; y++)
        for (unsigned x = 0; x < s.kWidth; x++)
            out.push_back(s.at(x, y) == 0xFF00'00FF);
    return out;
}
// Whether exactly these are lit
bool only(const std::vector<bool>& got, const std::function<bool(int, int)>& wanted) {
    for (int y = 0; y < static_cast<int>(Scene::kHeight); y++)
        for (int x = 0; x < static_cast<int>(Scene::kWidth); x++)
            if (got[static_cast<std::size_t>(y) * Scene::kWidth + static_cast<std::size_t>(x)] != wanted(x, y)) {
                std::printf("  pixel %d, %d\n", x, y);
                return false;
            }
    return true;
}

void gpu_picture_lines() {
    // From the first end's pixel up to the second's, which is left out, whichever way it runs
    CHECK(only(lit({{10.5f, 5.5f}, {60.5f, 5.5f}}), [](int x, int y) { return y == 5 && x >= 10 && x < 60; }));
    CHECK(only(lit({{60.5f, 5.5f}, {10.5f, 5.5f}}), [](int x, int y) { return y == 5 && x > 10 && x <= 60; }));
    CHECK(only(lit({{7.5f, 3.5f}, {7.5f, 40.5f}}), [](int x, int y) { return x == 7 && y >= 3 && y < 40; }));
    CHECK(only(lit({{7.5f, 40.5f}, {7.5f, 3.5f}}), [](int x, int y) { return x == 7 && y > 3 && y <= 40; }));
    CHECK(only(lit({{10.0f, 10.0f}, {40.0f, 40.0f}}), [](int x, int y) { return x == y && x >= 10 && x < 40; }));
    CHECK(only(lit({{40.0f, 10.0f}, {10.0f, 40.0f}}), [](int x, int y) { return x + y == 49 && x >= 10 && x < 40; }));
    // Across its longer way a line has as many pixels as it is wide (of pixels right on a side,
    // those of the lower one where the line falls)
    for (const unsigned width : {2u, 3u, 16u}) {
        const int w = static_cast<int>(width), low = 20 - w / 2;
        CHECK(only(lit({{10.0f, 20.25f}, {60.0f, 20.25f}}, width), [&](int x, int y) { return x >= 10 && x < 60 && y >= low && y < low + w; }));
        CHECK(only(lit({{20.25f, 8.0f}, {20.25f, 44.0f}}, width), [&](int x, int y) { return y >= 8 && y < 44 && x >= low && x < low + w; }));
        CHECK(only(lit({{20.0f, 20.0f}, {40.0f, 40.0f}}, width), [&](int x, int y) { return x >= 20 && x < 40 && y >= x - (w - 1) / 2 && y < x - (w - 1) / 2 + w; }));
    }
    // No side of a line is culled
    for (const std::uint32_t cull : {1u, 2u})
        for (const bool turned : {false, true})
            CHECK(only(lit({{turned ? 30.0f : 10.0f, 5.5f}, {turned ? 10.0f : 30.0f, 5.5f}}, 1, cull), [](int x, int y) { return y == 5 && x >= 10 && x < 30; }));
    // Two lines, and an index that is left over
    CHECK(only(lit({{10.0f, 5.5f}, {20.0f, 5.5f}, {30.0f, 9.5f}, {40.0f, 9.5f}, {50.0f, 20.0f}}),
               [](int x, int y) { return (y == 5 && x >= 10 && x < 20) || (y == 9 && x >= 30 && x < 40); }));
    // Cut off at the screen's edges
    CHECK(only(lit({{-100.0f, 5.5f}, {500.0f, 5.5f}}), [](int, int y) { return y == 5; }));
    CHECK(only(lit({{4.5f, 100.0f}, {4.5f, -100.0f}}), [](int x, int) { return x == 4; }));
    CHECK(only(lit({{-100.0f, -50.0f}, {-20.0f, -50.0f}}), [](int, int) { return false; }));
    CHECK(only(lit({{10.0f, 10.0f}, {10.0f, 10.0f}}), [](int, int) { return false; }));
}

void gpu_picture_lines_values() {
    // Red grows along the line, evenly where w is the same and not where the line leads away
    for (const float far : {1.0f, 3.0f}) {
        Scene s;
        s.front = line_front(3);
        s.draw(corners({corner(-1, 0, 0, 1, 0, 0, 0, 1), corner(far, 0, 0, far, 1, 0, 0, 1)}), {0, 1}, 1);
        s.render();
        for (unsigned x = 0; x < s.kWidth; x += 7)
            for (unsigned y = 22; y < 25; y++) {
                const float across = (static_cast<float>(x) + 0.5f) / s.kWidth, value = across / far / ((1 - across) + across / far);
                CHECK(std::abs(static_cast<int>(s.at(x, y) & 0xFF) - static_cast<int>(std::lround(value * 255))) <= 1);
            }
    }
    // Behind the eye: what is left runs from the first end downwards without end
    Scene s;
    s.front = line_front();
    s.draw(corners({corner(0, 0, 0, 1, 1, 0, 0, 1), corner(0, -1, 0, -0.5f, 1, 0, 0, 1)}), {0, 1}, 1);
    s.render();
    for (unsigned y = 0; y < s.kHeight; y++)
        for (unsigned x = 0; x < s.kWidth; x++)
            CHECK(s.at(x, y) == (x == 39 && y >= s.kHeight / 2 ? 0xFF00'00FF : 0xFF00'0000));
    // With the first end cut off the line still runs to the second, whose pixel is left out
    Scene back;
    back.front = line_front();
    back.draw(corners({corner(0, -1, 0, -0.5f, 1, 0, 0, 1), dot(40, 20.5f, 1, 0, 0)}), {0, 1}, 1);
    back.render();
    CHECK(back.at(39, 20) == 0xFF00'0000 && back.at(39, 21) == 0xFF00'00FF && back.at(39, 47) == 0xFF00'00FF);
    // Depth hides it, and a wide slanted one is blended once
    s.front = 0x00C0'0000;
    s.draw(sheet(-1, -1, 0, 1, -0.5f, 0, 0, 0, 1), {0, 1, 2, 3}, 3);  // black over the left half
    s.front = line_front(5);
    s.draw(corners({dot(10, 10, 0, 1, 0, 0.5f), dot(70, 40, 0, 1, 0, 0.5f)}), {0, 1}, 1);
    s.render();
    unsigned made = 0;
    for (unsigned y = 0; y < s.kHeight; y++)
        for (unsigned x = 0; x < s.kWidth; x++) {
            const std::uint32_t p = s.at(x, y);
            CHECK(p == 0xFF00'0000 || (x >= 40 && p == 0xFF00'8000));
            made += p != 0xFF00'0000;
        }
    CHECK(made == 30 * 5);
}

// What of a line is not known stops
void gpu_picture_lines_unknown() {
    const auto stops = [](std::uint32_t front, std::uint32_t shape = 1, std::uint32_t bias = 0, std::uint32_t back = 0) {
        Scene s;
        s.front = front, s.state_words = {{1, bias}, {3, back}};
        s.draw(sheet(-1, -1, 1, 1, 0, 1, 0, 0, 1), {0, 1, 2, 3}, shape);
        return throws<GpuUnknown>([&] { s.render(); });
    };
    CHECK(!stops(line_front()) && !stops(line_front(16), 1, 0xFFF));
    for (const std::uint32_t mode : {0u, 0x1'0000u, 0x1'8000u, 0x2'0000u, 0x2'8000u, 0x3'0000u, 0x3'8000u})
        CHECK(stops((line_front() & ~0x3'8000u) | mode));
    for (const std::uint32_t shape : {0u, 3u, 4u})
        CHECK(stops(line_front(), shape));  // triangles drawn as lines
    CHECK(stops(line_front() | 0x8'0000));  // the last pixel filled
    CHECK(stops(line_front() | 0x800));     // two sides
    CHECK(stops(line_front(), 1, 1u << 16) && stops(line_front(), 1, 1u << 21));  // a depth bias
    CHECK(stops(line_front(), 2) && stops(line_front(), 5));
}

}  // namespace

void register_gpu_draw_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["gpu_picture"] = gpu_picture;
    tests["gpu_picture_same_every_way"] = gpu_picture_same_every_way;
    tests["gpu_picture_again"] = gpu_picture_again;
    tests["gpu_kept_tiles_limit"] = gpu_kept_tiles_limit;
    tests["gpu_picture_over_itself"] = gpu_picture_over_itself;
    tests["gpu_picture_only_places"] = gpu_picture_only_places;
    tests["gpu_picture_copies"] = gpu_picture_copies;
    tests["gpu_picture_apart"] = gpu_picture_apart;
    tests["gpu_picture_apart_textures"] = gpu_picture_apart_textures;
    tests["gpu_picture_many_vertices"] = gpu_picture_many_vertices;
    tests["gpu_picture_vertex_texture"] = gpu_picture_vertex_texture;
    tests["gpu_picture_vertex_registers"] = gpu_picture_vertex_registers;
    tests["gpu_picture_one_colour"] = gpu_picture_one_colour;
    tests["gpu_picture_unseen_texture"] = gpu_picture_unseen_texture;
    tests["gpu_picture_apart_fails"] = gpu_picture_apart_fails;
    tests["ram_gate_waits"] = ram_gate_waits;
    tests["gpu_picture_samples"] = gpu_picture_samples;
    tests["gpu_picture_interpolates"] = gpu_picture_interpolates;
    tests["gpu_picture_coordinates"] = gpu_picture_coordinates;
    tests["gpu_picture_formats"] = gpu_picture_formats;
    tests["gpu_picture_depth_and_clip"] = gpu_picture_depth_and_clip;
    tests["gpu_picture_behind_the_eye"] = gpu_picture_behind_the_eye;
    tests["gpu_picture_unknown"] = gpu_picture_unknown;
    tests["gpu_picture_unknown_words"] = gpu_picture_unknown_words;
    tests["gpu_picture_discard_and_depth_replace"] = gpu_picture_discard_and_depth_replace;
    tests["gpu_picture_depth_in_memory"] = gpu_picture_depth_in_memory;
    tests["gpu_picture_mask_and_visibility"] = gpu_picture_mask_and_visibility;
    tests["gpu_picture_texture_fetch"] = gpu_picture_texture_fetch;
    tests["gpu_picture_surfaces"] = gpu_picture_surfaces;
    tests["gpu_picture_two_samples"] = gpu_picture_two_samples;
    tests["gpu_picture_no_viewport"] = gpu_picture_no_viewport;
    tests["gpu_picture_memory_set_and_link"] = gpu_picture_memory_set_and_link;
    tests["gpu_picture_two_sides_and_bias"] = gpu_picture_two_sides_and_bias;
    tests["gpu_picture_lines"] = gpu_picture_lines;
    tests["gpu_picture_lines_values"] = gpu_picture_lines_values;
    tests["gpu_picture_lines_unknown"] = gpu_picture_lines_unknown;
}
