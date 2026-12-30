// How long the GPU takes: the formula against what a kit needed, and the parts that work together.
#include <algorithm>
#include <cmath>
#include <map>
#include <string>
#include <vector>

#include "gpu_world.h"
#include "hw/gpu/gpu_parts.h"
#include "hw/gpu/gpu_queues.h"
#include "hw/gpu/gpu_time.h"
#include "hw/gpu/sgx.h"
#include "test_util.h"

namespace vitaemu {

using namespace gpu_test;

namespace {
constexpr double kMhz = 111, kDriver = 50;  // the kit's GPU; microseconds before the GPU has its work

bool near_to(double clocks, double microseconds, double part) {
    return std::abs(clocks / kMhz - microseconds) <= part * microseconds;
}

// Microseconds of an own program on the kit, from the end of the scene's commands to the word that
// the GPU writes after its geometry, and from there to the one after its picture.
TEST(gpu_time_as_measured) {
    constexpr unsigned kWidth = 960;
    constexpr unsigned kHeight = 544;
    constexpr double kAll = kWidth * kHeight;
    constexpr double kCovered = 557;  // tiles of the two triangles of a sheet
    struct Bare {
        unsigned width, height, samples;
        double geometry, picture;
    };
    for (const Bare& b : {Bare{32, 32, 1, 321, 342},
                          {256, 256, 1, 318, 354},
                          {512, 512, 1, 360, 398},
                          {960, 544, 1, 539, 499},
                          {1024, 1024, 1, 540, 574},
                          {2048, 1024, 1, 802, 808},
                          {960, 544, 2, 678, 613},
                          {960, 544, 4, 1026, 877}}) {
        CHECK(near_to(static_cast<double>(GeometryTime{}.clocks(b.width, b.height, b.samples, kMhz)),
                      b.geometry - kDriver, 0.15));
        CHECK(
            near_to(static_cast<double>(PictureTime{}.clocks({b.width, b.height, b.samples}, kMhz)), b.picture, 0.10));
    }

    struct Vertices {
        std::uint32_t draws, shapes, vertices;
        double instructions, took;
    };
    for (const Vertices& v :
         std::vector<Vertices>{{1, 100, 300, 4, 563},
                               {1, 1000, 3000, 4, 755},
                               {1, 5000, 15000, 4, 984},
                               {1, 20000, 60000, 4, 1705},
                               {1, 20000, 60000, 37, 1950},
                               {1, 1000, 3000, 101, 1238},
                               {1, 5000, 15000, 101, 1946},
                               {1, 20000, 60000, 101, 4077},
                               {1, 4096, 12288, 101, 1319},
                               {1, 8192, 24576, 101, 2087},  // four cores with a portion each, then two
                               {1, 20000, 20002, 37, 1137},
                               {1, 20000, 3, 37, 856},  // vertices that are used again
                               {100, 100, 300, 101, 2681},
                               {10, 1000, 3000, 101, 2658},
                               {4, 5000, 15000, 101, 4073},
                               {1000, 1, 3, 4, 1375},
                               {3000, 1, 3, 4, 3140},
                               {1000, 10, 30, 101, 7225}}) {
        GeometryTime time;
        for (std::uint32_t n = 0; n < v.draws; n++)
            time.draw({.shapes = v.shapes, .vertices = v.vertices, .instructions = v.instructions});
        CHECK(near_to(static_cast<double>(time.clocks(kWidth, kHeight, 1, kMhz)), v.took - kDriver, 0.15));
    }

    struct Sheets {
        unsigned count;
        PictureTime::Draw each;
        double picture;
    };
    const auto sheet = [](double instructions, bool opaque = true) {
        return PictureTime::Draw{
            .pixels = kAll, .shapes = 2, .instructions = instructions, .tiles = kCovered, .opaque = opaque};
    };
    auto kills = sheet(2, false);
    auto one = sheet(0);
    auto four = sheet(3);
    auto asked = sheet(13);
    kills.late = true;
    one.textures = 1;
    one.texels = 4 * kAll;
    four.textures = asked.textures = 4;
    asked.asked = true;
    for (const Sheets& s : std::vector<Sheets>{{1, sheet(0), 951},
                                               {4, sheet(0), 958},
                                               {1, sheet(6), 2463},
                                               {1, sheet(18), 6050},
                                               {1, sheet(66), 21115},
                                               {1, sheet(17), 5731},
                                               {1, sheet(33), 10655},
                                               {4, sheet(2, false), 3512},
                                               {16, sheet(2, false), 11702},
                                               {4, sheet(18, false), 24028},
                                               {8, kills, 10408},
                                               {1, one, 1469},
                                               {1, four, 2750},
                                               {1, asked, 5359}}) {
        PictureTime time;
        for (unsigned n = 0; n < s.count; n++)
            time.draw(s.each);
        CHECK(near_to(static_cast<double>(time.clocks({kWidth, kHeight, 1}, kMhz)), s.picture, 0.15));
    }
    PictureTime stored;
    PictureTime small;
    stored.draw(sheet(0));
    CHECK(near_to(static_cast<double>(stored.clocks({kWidth, kHeight, 1, false, false, true}, kMhz)), 1937, 0.05) &&
          near_to(static_cast<double>(stored.clocks({kWidth, kHeight, 1, false, true, true}, kMhz)), 2709, 0.05));
    small.draw({.shapes = 20000});  // too small for a pixel
    CHECK(near_to(static_cast<double>(small.clocks({kWidth, kHeight, 1}, kMhz)), 1009, 0.05));
    GeometryTime sheets;
    for (unsigned n = 0; n < 16; n++)
        sheets.draw({.shapes = 2, .vertices = 4, .instructions = 4, .tiles = kCovered});
    CHECK(near_to(static_cast<double>(sheets.clocks(kWidth, kHeight, 1, kMhz)), 1479 - kDriver, 0.05));

    // Of 960 x 544: a fill, copies of 32 and 16 bits, a halving
    constexpr std::uint64_t kPixels = kWidth * kHeight;
    CHECK(near_to(static_cast<double>(transfer_clocks(kPixels, 4, true, false)), 1297 - kDriver, 0.05) &&
          near_to(static_cast<double>(transfer_clocks(kPixels, 4, false, false)), 1460 - kDriver, 0.05));
    CHECK(near_to(static_cast<double>(transfer_clocks(kPixels, 2, false, false)), 865 - kDriver, 0.05) &&
          near_to(static_cast<double>(transfer_clocks(kPixels, 0, false, true)), 2456 - kDriver, 0.05));
}

// Microseconds of an own program on a Vita of the shops, until GXM's notification of a scene's geometry and of its
// picture, with the GPU at 111, 166 and 222 MHz: what waits for memory takes as long at each of them.
TEST(gpu_time_at_every_clock) {
    constexpr double kAll = 960 * 544;
    constexpr double kCovered = 557;
    constexpr double kBefore = 45;  // microseconds before the GPU has its work
    constexpr std::array kClocks{111.0, 166.0, 222.0};
    struct Sheets {
        unsigned count;
        PictureTime::Draw each;
        std::array<double, 3> picture;
    };
    const auto sheet = [](double instructions, double loads = 0, unsigned textures = 0) {
        return PictureTime::Draw{.pixels = kAll,
                                 .shapes = 2,
                                 .instructions = instructions,
                                 .loads = loads,
                                 .tiles = kCovered,
                                 .textures = textures,
                                 .texels = 4 * kAll * textures,
                                 .opaque = false};
    };
    auto opaque = sheet(2);
    opaque.opaque = true;
    for (const Sheets& s : std::vector<Sheets>{{0, {}, {517, 391, 329}},
                                               {1, opaque, {1089, 770, 689}},
                                               {8, sheet(3), {8047, 5414, 4122}},
                                               {2, sheet(50), {30439, 20327, 15284}},
                                               {2, sheet(26, 4), {16452, 11003, 8282}},
                                               {2, sheet(35, 16), {24420, 16647, 12766}},
                                               {2, sheet(47, 32), {46658, 31506, 24213}},
                                               {2, sheet(71, 64), {98936, 67067, 51336}},
                                               {2, sheet(33, 4), {20712, 13866, 10446}},
                                               {2, sheet(41, 8), {26303, 17722, 13477}},
                                               {8, sheet(2, 0, 1), {9890, 8142, 7545}},
                                               {8, sheet(14, 0, 1), {34170, 22845, 17209}}}) {
        PictureTime time;
        for (unsigned n = 0; n < s.count; n++)
            time.draw(s.each);
        for (std::size_t n = 0; n < kClocks.size(); n++) {
            const double took = static_cast<double>(time.clocks({960, 544, 1}, kClocks[n])) / kClocks[n];
            CHECK(std::abs(took - s.picture[n]) <= 0.15 * s.picture[n]);
        }
    }
    struct Shapes {
        std::uint32_t shapes;
        std::array<double, 3> geometry, picture;
    };
    // Triangles of 4 x 4 pixels side by side, in lines from the top
    for (const Shapes& s : std::vector<Shapes>{{0, {559, 465, 418}, {517, 391, 329}},
                                               {300, {629, 512, 457}, {545, 425, 372}},
                                               {1000, {787, 615, 534}, {562, 438, 381}},
                                               {4000, {810, 689, 633}, {860, 691, 627}},
                                               {10000, {1254, 1048, 968}, {1433, 1192, 1099}},
                                               {19000, {1754, 1534, 1474}, {2339, 1937, 1817}}}) {
        GeometryTime geometry;
        PictureTime picture;
        if (s.shapes) {
            const double tiles = 1.15 * s.shapes;
            geometry.draw({.shapes = s.shapes, .vertices = 3 * s.shapes, .instructions = 4, .tiles = tiles});
            // They touch the tiles down to their last line, each many times
            picture.draw({.pixels = 7.8 * s.shapes,
                          .shapes = s.shapes,
                          .instructions = 2,
                          .tiles = std::min(tiles, s.shapes / 20'000.0 * kAll / 1024)});
        }
        for (std::size_t n = 0; n < kClocks.size(); n++) {
            const double first = static_cast<double>(geometry.clocks(960, 544, 1, kClocks[n])) / kClocks[n] + kBefore;
            const double then = static_cast<double>(picture.clocks({960, 544, 1}, kClocks[n])) / kClocks[n];
            CHECK(std::abs(first - s.geometry[n]) <= 0.2 * s.geometry[n]);
            CHECK(std::abs(then - s.picture[n]) <= 0.2 * s.picture[n]);
        }
    }
}

TEST(gpu_time_vertices_fetched) {
    const auto fetched = [](const Words& corners) {
        Words when(64);
        return vertices_fetched(corners, when);
    };
    CHECK(fetched({}) == 0);
    CHECK(fetched({0, 1, 2, 0, 1, 2, 2, 1, 3}) == 4);
    Words order(13);
    for (std::uint32_t n = 0; n < 13; n++)
        order[n] = n;
    order.push_back(1);  // still there: twelve are kept
    order.push_back(0);  // not any more
    CHECK(fetched(order) == 14);

    // As with twelve places that are filled in turn
    std::uint32_t random = 1;
    for (unsigned numbers = 8; numbers <= 64; numbers += 7) {
        Words corners(2000);
        Words places(12, UINT32_MAX);
        std::uint32_t come = 0;
        for (std::uint32_t& corner : corners) {
            random = random * 1'103'515'245 + 12'345;
            corner = (random >> 16) % numbers;
            if (std::ranges::find(places, corner) == places.end())
                places[come++ % places.size()] = corner;
        }
        CHECK(fetched(corners) == come);
    }
}

TEST(gpu_parts_together) {
    Scheduler scheduler;
    GpuParts parts(scheduler, [&] { return scheduler.now(); });
    parts.set_clock(100'000'000);  // 10,000 ps
    constexpr Picoseconds kClock = 10'000;
    std::map<std::string, Picoseconds> ended;
    const auto begin = [&](GpuPart part, std::uint64_t clocks, const std::string& name) {
        parts.begin(part, clocks, [&, name] { ended[name] = scheduler.now(); });
    };
    const auto until = [&](std::uint64_t clocks) { scheduler.advance(clocks * kClock - scheduler.now()); };
    begin(GpuPart::Geometry, 1000, "geometry");
    begin(GpuPart::Transfers, 500, "transfer");
    CHECK(throws<std::logic_error>([&] { begin(GpuPart::Geometry, 1, "another"); }));
    until(1000);
    CHECK((ended == std::map<std::string, Picoseconds>{{"geometry", 1000 * kClock}, {"transfer", 500 * kClock}}));

    // Beside a picture a transfer takes twice as long, and geometry as long as alone
    ended.clear();
    begin(GpuPart::Pixels, 200'000, "pixels");
    begin(GpuPart::Transfers, 10'000, "transfer");
    begin(GpuPart::Geometry, 62'000, "geometry");
    until(200'999);
    CHECK((ended == std::map<std::string, Picoseconds>{{"transfer", 21'000 * kClock}, {"geometry", 63'000 * kClock}}));
    until(208'000);
    CHECK(ended["pixels"] == 201'000 * kClock);
    CHECK((parts.worked() == std::array{63'000 * kClock, 200'000 * kClock, 20'500 * kClock}));
    // Nor does a picture that begins later stop it
    ended.clear();
    begin(GpuPart::Geometry, 100'000, "geometry");
    until(208'000 + 70'000);
    begin(GpuPart::Pixels, 1'000, "pixels");
    until(400'000);
    CHECK(ended["pixels"] == 279'000 * kClock && ended["geometry"] == 308'000 * kClock);
    // Another clock in between, and an end that begins the next
    ended.clear();
    parts.begin(GpuPart::Pixels, 1'000, [&] { begin(GpuPart::Pixels, 10, "second"); });
    until(400'400);
    parts.set_clock(200'000'000);
    until(401'000);
    CHECK(ended["second"] == 400'705 * kClock);
    begin(GpuPart::Pixels, 1'000, "never");
    parts.reset();
    CHECK(scheduler.events() == 0);
    until(500'000);
    CHECK(!ended.contains("never"));
}

// What the renderer makes of a scene's shapes: a sheet over a part of the picture, and shapes that nobody sees.
TEST(gpu_time_of_pictures) {
    const auto sheet = [](float right, float bottom, float w = 1) {
        Words out;
        for (const auto& [x, y] : {std::pair{-1.0f, 1.0f}, {right, 1.0f}, {-1.0f, bottom}, {right, bottom}}) {
            for (const float v : {x * w, y * w, 0.0f, w, 1.0f, 0.0f, 0.0f, 1.0f})
                out.push_back(bits(v));
        }
        return out;
    };
    struct Time {
        std::uint64_t geometry, picture;
    };
    const auto time = [](const Words& vertices, std::uint32_t cull = 0, std::array<std::uint32_t, 2> clip = {}) {
        Scene s(1);
        s.cull = cull;
        s.clip = clip;
        s.draw(vertices, {0, 1, 2, 2, 1, 3});
        const auto c = s.command();
        const std::uint64_t geometry = s.renderer.geometry(kDirectory, c, s.bases);
        return Time{geometry, s.renderer.scene(kDirectory, c, s.bases)};
    };
    const Time all = time(sheet(1, -1));
    const Time half = time(sheet(0, -1));
    const Time over = time(sheet(3, -3));
    const Time away = time(sheet(-3, -1));
    const Time turned = time(sheet(1, -1), 1);
    const Time other = time(sheet(1, -1), 2);
    const Time behind = time(sheet(1, -1, -1));
    CHECK(all.picture > half.picture && half.picture > away.picture && all.geometry > half.geometry &&
          half.geometry > away.geometry);
    // Culled one way or the other, or behind the eye: as if they were nowhere
    CHECK((turned.picture == away.picture) != (other.picture == away.picture) &&
          (turned.picture == all.picture) != (other.picture == all.picture));
    CHECK(behind.picture == away.picture && behind.geometry == away.geometry);
    CHECK(over.picture <= all.picture && over.picture > half.picture);
    // The rectangle of tiles, here the first column, 32 of 80 pixels: what is in it counts, or what is not.
    const auto held = [&](std::uint32_t mode, float right) {
        return static_cast<double>(time(sheet(right, -1), 0, {mode << 30, 1}).picture);
    };
    const auto as_wide = [&](double took, float right) {
        return std::abs(took - static_cast<double>(time(sheet(right, -1)).picture)) <= 1;
    };
    CHECK(as_wide(held(0, 1), 1) && as_wide(held(2, 1), -0.2f) && as_wide(held(3, 1), 0.2f));
    CHECK(as_wide(held(2, -0.2f), -0.2f));
    CHECK(held(1, 1) < static_cast<double>(half.picture));  // not looked at
    CHECK(held(3, -0.2f) < held(3, 1) && held(3, -0.2f) < held(2, -0.2f));
}

// A program that branches takes what each pixel or vertex goes through and not what it has, however many threads draw.
TEST(gpu_time_of_branches) {
    const auto skip = [](unsigned when, unsigned by) { return op(0x1F, {{56, when}, {38, 1}, {0, by}}); };
    // p0: pa0, a whole number, is not above zero
    const auto none =
        op(0x09, {{48, 1}, {42, 1}, {40, 1}, {30, kPrimary}, {28, kImmediate}, {18, 1}, {14, 7}, {7, 0}, {0, 0}});
    constexpr unsigned kLong = 400;
    using Program = std::vector<std::array<std::uint32_t, 2>>;
    const auto with = [&](const Program& first, unsigned more, const Program& last) {
        Program out{kStart};
        out.insert(out.end(), first.begin(), first.end());
        out.insert(out.end(), more, show(0, 0));
        out.insert(out.end(), last.begin(), last.end());
        return out;
    };
    struct Time {
        double geometry, picture;
    };
    // The left part of the picture has a zero in pa0, the rest has not
    const auto time = [&](const Program& pixels, const Program& corners_program, float left, unsigned workers = 0,
                          unsigned layers = 1) {
        Scene s(workers);
        s.renderer.apart(workers != 0);
        s.plain_values();
        s.pixels = pixels;
        s.corners_program = corners_program;
        const float edge = 2 * left - 1;
        const auto part = [&](float from, float to, std::uint32_t number) {
            const float value = std::bit_cast<float>(number);
            s.draw(corners({corner(from, -1, 0, 1, value, 0, 0, 1), corner(to, -1, 0, 1, value, 0, 0, 1),
                            corner(from, 1, 0, 1, value, 0, 0, 1), corner(to, 1, 0, 1, value, 0, 0, 1)}),
                   {0, 1, 2, 3}, 3);
        };
        for (unsigned n = 0; n < layers; n++) {
            part(-1, edge, 0);
            part(edge, 1, bits(1.0f));
        }
        const auto c = s.command();
        const auto geometry = static_cast<double>(s.renderer.geometry(kDirectory, c, s.bases));
        const auto picture = static_cast<double>(s.renderer.scene(kDirectory, c, s.bases));
        s.renderer.finish();
        return Time{geometry, picture};
    };
    const Program usual = Scene().corners_program;
    const Program end{show(0, 0), kEnd};
    const auto picture = [&](const Program& program, float left = 0.5f, unsigned workers = 0) {
        return time(program, usual, left, workers).picture;
    };
    const auto close = [](double a, double b) { return std::abs(a - b) <= 0.01 * b; };
    const double brief = picture(with({none, show(0, 0)}, 0, end));
    const double all = picture(with({none, show(0, 0)}, kLong, end));
    CHECK(all > 2 * brief);
    const Program always = with({none, skip(0, kLong + 1)}, kLong, end);
    const Program some = with({none, skip(1, kLong + 1)}, kLong, end);  // those with a zero
    CHECK(close(picture(always), brief));
    CHECK(close(picture(some, 0.5f), (all + brief) / 2));
    CHECK(close(picture(some, 0.8f), all * 0.2 + brief * 0.8));
    for (const unsigned workers : {1u, 4u})
        CHECK(picture(some, 0.8f, workers) == picture(some, 0.8f));
    // What is opaque is only worked out where it is seen, here too
    CHECK(close(time(some, usual, 0.5f, 0, 5).picture, picture(some, 0.5f)));
}

// Commands of the driver's: what a transfer leaves behind is not there before its time, and to be
// forgotten waits until it is.
TEST(gpu_time_kick) {
    World w;
    Diagnostics diag;
    Scheduler scheduler;
    Sgx gpu(w.bus, diag, scheduler, [&] { return scheduler.now(); });
    std::vector<bool> lines{false};
    gpu.on_interrupt = [&](bool level) {
        if (lines.back() != level)
            lines.push_back(level);
    };
    GpuMemory memory = w.memory();
    const std::uint32_t host = w.put(Words(16));
    const std::uint32_t ring = w.put(Words(2));
    const std::uint32_t commands = w.put(Words(8 * 256));
    const std::uint32_t control = w.put(Words(64));
    const std::uint32_t program = w.put({0, 0, 0, 0, control});
    memory.set_word(control + 0x04, host);
    memory.set_word(control + 0x08, ring);
    memory.set_word(control + 0xB4, commands);
    gpu.write(0xC84, 4, kDirectory);
    gpu.write(0xA68, 4, program);
    gpu.write(0x130, 4, 0x4000);  // its event is an interrupt
    gpu.write(0x8AC0, 4, 1);
    // A fill of 4 x 4 pixels, twice, with a status word each
    const std::uint32_t to = w.put(Words(16));
    const std::uint32_t status = w.put(Words(2));
    const std::uint32_t pointers = w.put(Words(2));
    const std::uint32_t transfers = w.put(Words(2 * 64));
    const std::uint32_t context = w.put({0, 0, static_cast<std::uint32_t>(kDirectory), transfers, pointers});
    for (std::uint32_t n = 0; n < 2; n++) {
        Words c(64);
        c[0] = 256;
        const Words fill{0x4000'0000 | 6 << 16 | 16,
                         to,
                         0x5000'0000 | 6 << 16 | 16,
                         to,
                         0x6000'0010,
                         0x1111'1111 * (n + 1),
                         0,
                         4u << 13 | 4,
                         0x8000'0000};
        c[3] = static_cast<std::uint32_t>(fill.size());
        std::ranges::copy(fill, c.begin() + 4);
        c[55] = 1;
        c[56] = status + 4 * n;
        c[57] = 7;
        memory.write(transfers + 256 * n, c.data(), 256);
        memory.set_word(commands + 32 * n, 0x0C1);
        memory.set_word(commands + 32 * n + 12, context);
    }
    memory.set_word(commands + 64, 0x113);
    memory.set_word(ring, 3);
    gpu.write(0x8AC8, 4, 1);
    if (diag.stopped())
        throw std::runtime_error(diag.report().detail);
    // The command to forget comes to its turn while the first one is done: that ends first, and
    // the second begins only after the answer
    CHECK(memory.word(status) == 0 && memory.word(ring + 4) == 2 && memory.word(host + 8) == 0 && lines.size() == 1);
    const Picoseconds one = transfer_clocks(16, 4, true, false) * (1'000'000 / 111);
    scheduler.advance(one - 1);
    CHECK(memory.word(status) == 0 && lines.size() == 1);
    scheduler.advance(1);
    CHECK(memory.word(status) == 7 && memory.word(status + 4) == 0 && memory.word(ring + 4) == 3 &&
          memory.word(host + 8) == 1 && (lines == std::vector<bool>{false, true}));
    gpu.write(0x134, 4, 0x4000);
    scheduler.advance(one);
    CHECK(memory.word(status + 4) == 7 && (lines == std::vector<bool>{false, true, false, true}) &&
          scheduler.events() == 0 && memory.word(to) == 0x2222'2222);
    CHECK(!diag.stopped());
}

}  // namespace

}  // namespace vitaemu
