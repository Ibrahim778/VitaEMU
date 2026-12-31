// The GPU with a microkernel of our own, which does what a list in memory says each time that
// something happens. docs/hardware/gpu.md (The microkernel).
#include <algorithm>
#include <vector>

#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "event_code.h"
#include "gpu_world.h"
#include "hw/gpu/sgx.h"
#include "hw/gpu/transfer.h"
#include "test_util.h"

namespace vitaemu {

using namespace gpu_test;
using namespace event_code;

namespace {
constexpr Picoseconds kMillisecond = 1'000'000'000;
// A register that the task writes, or one that it reads and where to
struct Do {
    std::uint32_t what, offset, with;
};
Do put_in(Addr offset, std::uint32_t value) { return {1, static_cast<std::uint32_t>(offset), value}; }
Do read_to(Addr offset, std::uint32_t at) { return {2, static_cast<std::uint32_t>(offset), at}; }

Code get_by(Arg to, Arg place) { return join({{0xFE20'0000, to.n << 21}, third(place)}); }

struct Units : Scene {
    Diagnostics diag;
    Scheduler scheduler;
    Sgx gpu{bus, diag, scheduler, [this] { return scheduler.now(); }};
    bool line = false;
    std::uint32_t list = put(Words(1024)), log = put(Words(1024)), state = put({list, log}), found = put(Words(16));

    Units() {
        gpu.on_interrupt = [this](bool level) { line = level; };
        gpu.run_microkernel();
        const std::uint32_t name = shader({kSteps,
                                           number(r(10), state),
                                           load(r(0), r(10), 0, 1, kOne),
                                           load(r(1), r(10), 1, 1, kOne),
                                           store(r(1), 1, pa(0), 1, kOne | kNext),
                                           store(r(1), 1, pa(1), 1, kOne | kNext),
                                           load(r(2), r(0), 1, 1, kOne | kNext),  // 6: what to do next
                                           test(0, kTestAnd, r(2), num(3), kIsZero),
                                           jump(19, 1),
                                           load(r(3), r(0), 1, 1, kOne | kNext),
                                           load(r(4), r(0), 1, 1, kOne | kNext),
                                           kUntilThere,
                                           test(1, kTestAnd, r(2), num(1), kIsNot),
                                           jump(17, 2),
                                           get_by(r(5), r(3)),
                                           store(r(4), 0, r(5), 1, kOne),
                                           jump(6),
                                           set_by(r(3), r(4)),
                                           jump(6),  // 17
                                           store(r(10), 0, r(0), 1, kOne),
                                           store(r(10), 1, r(1), 1, kOne),
                                           kDone});  // 19
        const Small program = small({0, 0x100, name, 1}, {0x0702'0806, 0x0702'1906, 0x0700'0B85});
        gpu.write(0xC84, 4, kDirectory);
        for (Addr n = 0; n < 16; n++)
            gpu.write(0xA0C + 4 * n, 4, kCode >> 6);
        gpu.write(0x8A68, 4, program.at);
        gpu.write(0x8A6C, 4, program.size);
    }
    // What the next events set off, one list for each
    void next(const std::vector<std::vector<Do>>& lists) {
        Words words;
        for (const auto& each : lists) {
            for (const Do& d : each)
                words.insert(words.end(), {d.what, d.offset / 4, d.with});
            words.push_back(0);
        }
        words.push_back(0);
        memory().write(memory().word(state), words.data(), words.size() * 4);
    }
    // Until all tasks have ended, as the driver sees it
    bool works() { return !(gpu.read(0xB10, 4) & 0x1'0000); }
    void settle() {
        for (unsigned n = 0; n < 1000 && works() && !diag.stopped(); n++)
            scheduler.advance(1'000'000);
    }
    void start() {
        gpu.write(0x8AC0, 4, 1);
        settle();
    }
    void again() {  // the driver's event, with what was said to be next
        gpu.write(0x8AC8, 4, 1);
        settle();
    }
    void kick(const std::vector<Do>& what = {}) {
        next({what});
        again();
    }
    std::uint32_t read(Addr offset) {  // as the microkernel sees it
        kick({read_to(offset, found)});
        return memory().word(found);
    }
    // The events so far, each as its two words
    Words seen() {
        Words out((memory().word(state + 4) - log) / 4);
        memory().read(log, out.data(), out.size() * 4);
        return out;
    }
};
bool stops(const Do& what) {
    Units w;
    w.start();
    w.kick({what});
    return w.diag.stopped();
}

TEST(gpu_units_start) {
    Units w;
    CHECK(w.gpu.read(0xB10, 4) == 0x1'0000 && w.gpu.read(0x024, 4) == 0x20106);
    for (Addr core = 1; core < 6; core++)
        CHECK(w.gpu.read(core * 0x4000 + 8, 4) == 0);
    w.start();
    w.kick();
    CHECK((w.seen() == Words{0, 0, 0, 0x40}) && w.gpu.read(0xB10, 4) == 0x1'0002 && !w.diag.stopped() && !w.line);
    // What it tells the driver: only what is in the mask is an interrupt, and the driver takes it back
    w.kick({put_in(0x12C, 0x4000), put_in(0x118, 2)});
    CHECK(w.gpu.read(0x12C, 4) == 0x4000 && w.gpu.read(0x118, 4) == 2 && !w.line);
    w.gpu.write(0x130, 4, 0x4000);
    CHECK(w.line);
    w.kick({put_in(0x12C, 0x8000)});  // more, and the first stays
    CHECK(w.gpu.read(0x12C, 4) == 0xC000);
    w.gpu.write(0x134, 4, 0x4000);
    CHECK(!w.line && w.gpu.read(0x12C, 4) == 0x8000);
    w.gpu.write(0x110, 4, 2);
    CHECK(w.line);
    w.kick({put_in(0x114, 2), put_in(0x134, 0x8000)});  // or it does so itself
    CHECK(!w.line && w.gpu.read(0x118, 4) == 0 && w.gpu.read(0x12C, 4) == 0);
    CHECK(throws<UnmappedOffset>([&] { (void)w.gpu.read(0x018, 4); }) &&
          throws<UnmappedOffset>([&] { w.gpu.write(0xC84, 2, 0); }));
    // Nothing is left of it after a reset
    w.gpu.reset();
    CHECK(w.gpu.read(0xB10, 4) == 0x1'0000 && w.gpu.read(0xC84, 4) == 0 && w.gpu.read(0x024, 4) == 0x20106);
    w.gpu.write(0x8AC8, 4, 1);  // told something before its start
    CHECK(w.diag.stopped() && w.diag.report().kind == "gpu");
}

// What asks for a page that is not there waits for it for good, and so all of the GPU stands still. The driver finds
// it at work without getting anywhere, and starts it anew.
TEST(gpu_units_hang) {
    constexpr std::uint32_t kNowhere = 0x7000'0000;
    Units w;
    w.start();
    w.kick({read_to(0x024, kNowhere), put_in(0x12C, 0x4000)});
    CHECK(!w.diag.stopped() && w.works() && w.gpu.read(0x8008, 4) != 0);
    CHECK(w.gpu.read(0x12C, 4) == 0 && w.scheduler.until_next_event() == UINT64_MAX);
    const std::size_t before = w.seen().size();
    w.kick({put_in(0x12C, 0x4000)});
    CHECK(w.gpu.read(0x12C, 4) == 0 && w.seen().size() == before && w.works() && !w.diag.stopped());
    w.start();
    w.kick({put_in(0x12C, 0x4000)});
    CHECK(!w.works() && w.gpu.read(0x12C, 4) == 0x4000 && !w.diag.stopped());
    // The registers still tell of it, until the units are reset: who asked, that the directory has nothing, and where
    CHECK(w.gpu.read(0xC04, 4) == 0x5'0400 && w.gpu.read(0xC08, 4) == kNowhere && w.gpu.read(0x8C04, 4) == 0x5'0400 &&
          w.gpu.read(0xCC04, 4) == 0 && w.gpu.read(0x4C04, 4) == 0);
    w.gpu.write(0x4080, 4, 1);
    CHECK(w.gpu.read(0xC04, 4) == 0 && w.gpu.read(0x8C08, 4) == 0);
}

// Passes the time of a few answers
std::vector<Do> a_while() { return std::vector<Do>(8, put_in(0x410, 0)); }
std::vector<Do> operator+(std::vector<Do> a, const std::vector<Do>& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

// The driver's events are counted: the microkernel takes one command from its queue for each, so one that comes
// while it is still at work on another is not the same as none.
TEST(gpu_units_kicks) {
    Units w;
    w.start();
    w.next({{}, {}, {}, {}});
    for (unsigned n = 0; n < 4; n++)
        w.gpu.write(0x8AC8, 4, 1);
    w.scheduler.advance(1'000'000'000);
    CHECK((w.seen() == Words{0, 0, 0, 0x40, 0, 0x40, 0, 0x40, 0, 0x40}) && !w.works() && !w.diag.stopped());
    // None is left for later, nor after a reset
    w.kick();
    CHECK(w.seen().size() == 12);
}

// What it asks for is answered a little later, each with its bit
TEST(gpu_units_answers) {
    Units w;
    w.start();
    constexpr struct {
        Addr asked;
        std::uint32_t with;
        Addr status;
        std::uint32_t bit;
        Addr clear;
    } kAsked[] = {{0x380, 1, 0x118, 0x20, 0x114},      {0x694, 1, 0x12C, 0x10, 0x134},
                  {0x694, 4, 0x12C, 0x20, 0x134},      {0x698, 2, 0x12C, 0x200, 0x134},
                  {0x24C, 1, 0x12C, 0x10'0000, 0x134}, {0x224, 0x4000'0000, 0x12C, 0x400, 0x134},
                  {0x810, 1, 0x118, 0x80, 0x114},      {0xAD0, 1, 0x138, 2, 0x140},
                  {0x4D2C, 0x40, 0x4D10, 2, 0x4D14},   {0x4D28, 0x44, 0x4D10, 1, 0x4D14},
                  {0x4368, 1, 0x436C, 1, 0x4370},      {0x4368, 2, 0x436C, 2, 0x4370},
                  {0x4368, 4, 0x436C, 4, 0x4370}};
    for (const auto& a : kAsked) {
        w.kick(std::vector<Do>{put_in(a.asked, a.with), read_to(a.status, w.found)} + a_while() +
               std::vector<Do>{read_to(a.status, w.found + 4), put_in(a.clear, a.bit), read_to(a.status, w.found + 8)});
        CHECK(!w.diag.stopped() && w.memory().word(w.found) == 0 && w.memory().word(w.found + 4) == a.bit &&
              w.memory().word(w.found + 8) == 0);
    }
    // One that keeps what it is given, for each core too
    w.kick({put_in(0x410, 0x1234), put_in(0x844C0, 0)});
    CHECK(w.diag.stopped());
}

TEST(gpu_units_unknown) {
    Units w;
    w.start();
    w.kick({put_in(0x410, 0x1234), put_in(0x84C0, 1), put_in(0x144C0, 4)});
    CHECK(w.read(0x410) == 0x1234 && w.read(0x84C0) == 1 && w.read(0xC4C0) == 0 && w.read(0x144C0) == 4 &&
          !w.diag.stopped());
    CHECK(stops(put_in(0x018, 1)) && stops(read_to(0x018, w.found)) && stops(put_in(0x694, 8)) &&
          stops(put_in(0x1'FFFC, 1)) && !stops(put_in(0x410, 1)));
}

TEST(gpu_units_timer) {
    Units w;
    w.start();
    w.kick({put_in(0x8ACC, 1u << 24 | 111'000)});  // clocks of 111 MHz: a millisecond
    w.scheduler.advance(kMillisecond / 2);
    CHECK(w.seen().size() == 4);
    w.scheduler.advance(3 * kMillisecond);
    CHECK((w.seen() == Words{0, 0, 0, 0x40, 2, 0, 2, 0, 2, 0}));
    w.gpu.set_clock(222'000'000);
    w.kick({put_in(0x8ACC, 1u << 24 | 111'000)});  // from now on
    w.scheduler.advance(kMillisecond + kMillisecond / 4);
    CHECK(w.seen().size() == 12 + 2 * 2);
    w.kick({put_in(0x8ACC, 111'000)});  // it does not count
    const std::size_t so_far = w.seen().size();
    w.scheduler.advance(5 * kMillisecond);
    CHECK(w.seen().size() == so_far && !w.diag.stopped());
}

// The lists of geometry memory come back as they were given: one for what is made and one for what is drawn
TEST(gpu_units_page_lists) {
    Units w;
    w.start();
    w.kick(std::vector<Do>{put_in(0x664, 7), put_in(0x61C, 0x0012'0034), put_in(0x648, 0x0056'0000),
                           put_in(0x638, 0x0007'0009), put_in(0x684, 1), put_in(0x604, 0x0078'009A),
                           put_in(0x64C, 0x00BC'0000), put_in(0x660, 0x0003'0005), put_in(0x680, 1)} +
           a_while() + std::vector<Do>{read_to(0x118, w.found)});
    CHECK(w.memory().word(w.found) == 3);
    CHECK(w.read(0x700) == 0x0012'0034 && w.read(0x710) == 0x56 && w.read(0x724) == 0x0009'0000 &&
          w.read(0x72C) == 0x0007'0000);
    CHECK(w.read(0x70C) == 0x0078'009A && w.read(0x71C) == 0xBC && w.read(0x728) == 5 && w.read(0x730) == 3 &&
          w.read(0x4754) == 7);
    // One for both, which each of them may load
    w.kick({put_in(0x664, 5), put_in(0x61C, 0x0022'0011), put_in(0x638, 4), put_in(0x684, 1)});
    CHECK(w.read(0x700) == 0x0022'0011 && w.read(0x70C) == 0x0022'0011 && w.read(0x724) == 0x0004'0000 &&
          w.read(0x728) == 4);
    w.kick({put_in(0x604, 0x0044'0033), put_in(0x660, 6), put_in(0x680, 1)});
    CHECK(w.read(0x700) == 0x0044'0033 && w.read(0x70C) == 0x0044'0033 && w.read(0x724) == 0x0006'0000 &&
          w.read(0x728) == 6);
    // Apart again, the picture still has it
    w.kick({put_in(0x664, 3), put_in(0x61C, 0x0066'0055), put_in(0x638, 1), put_in(0x684, 1)});
    CHECK(w.read(0x700) == 0x0066'0055 && w.read(0x70C) == 0x0044'0033 && w.read(0x728) == 6 && !w.diag.stopped());
}

// The microkernel's instructions take their time: what it says to others comes when all before it is done
TEST(gpu_units_time_of_instructions) {
    Units w;
    w.start();
    std::vector<Do> what(100, put_in(0x410, 1));
    what.push_back(put_in(0x12C, 0x4000));
    what.push_back(put_in(0x410, 2));
    w.next({what, {read_to(0x410, w.found), put_in(0x12C, 0x8000)}});
    w.gpu.write(0x130, 4, 0xC000);
    const std::uint32_t before = w.gpu.read(0x144, 4);
    w.gpu.write(0x8AC8, 4, 1);
    // The first of a core's clocks is the pixels', and the microkernel waits for that one itself
    CHECK(w.works() && !w.line && w.gpu.read(0x8010, 4) != 0 && w.gpu.read(0x8008, 4) == 0xFFFF'FFFE &&
          w.gpu.read(0x4008, 4) != 0);
    w.scheduler.advance(5'000'000);
    w.gpu.write(0x8AC8, 4, 1);  // which it is told once it is done
    CHECK(w.works() && !w.line && w.seen().size() == 2);
    // About ten instructions for each of these, of 4 clocks each
    while (!w.line && w.scheduler.now() < kMillisecond)
        w.scheduler.advance(100'000);
    const double clocks = static_cast<double>(w.scheduler.now()) / (1e12 / 111e6);
    CHECK(clocks > 100 * 8 * 4 && clocks < 102 * 14 * 4 && w.gpu.read(0x12C, 4) == 0x4000);
    w.settle();
    CHECK(w.gpu.read(0x12C, 4) == 0xC000 && w.memory().word(w.found) == 2 && w.seen().size() == 6);
    CHECK(!w.works() && w.gpu.read(0x8010, 4) == 0 && w.gpu.read(0x8008, 4) == 0 && w.gpu.read(0x4008, 4) == 0 &&
          w.read(0x8008) == 0xFFFF'FFFE && w.gpu.read(0x144, 4) > before);
    // A reset ends whatever it is at
    w.next({what});
    w.gpu.write(0x8AC8, 4, 1);
    w.gpu.reset();
    w.scheduler.advance(kMillisecond);
    CHECK(!w.works() && w.gpu.read(0x12C, 4) == 0 && !w.diag.stopped());
}

// The unit that copies begins once the task has ended, with the memory of the directory that is chosen
TEST(gpu_units_copy) {
    Units w;
    w.start();
    const std::uint32_t to = w.put(Words(16));
    const Words fill{0x4000'0000 | 6 << 16 | 16,
                     to,
                     0x5000'0000 | 6 << 16 | 16,
                     to,
                     0x6000'0010,
                     0x8765'4321,
                     0,
                     4u << 13 | 4,
                     0x8000'0000};
    std::vector<Do> what{put_in(0xC38 + 4 * 2, kDirectory), put_in(0xC78, 3u << 16)};
    for (const std::uint32_t word : fill)
        what.push_back(put_in(0x4180, word));
    w.kick(what);
    CHECK(w.seen().size() == 4 && w.read(0x412C) == 0);
    w.next({{read_to(0x412C, w.found), put_in(0x4134, 0x800'0000), read_to(0x412C, w.found + 4)}});
    w.scheduler.advance(kMillisecond);
    const Words seen = w.seen();
    CHECK(seen.size() == 8 && seen[6] == 0x1000 && seen[7] == 0 && !w.diag.stopped());
    CHECK(w.memory().word(w.found) == 0x800'0000 && w.memory().word(w.found + 4) == 0);
    for (unsigned n = 0; n < 16; n++)
        CHECK(w.memory().word(to + 4 * n) == 0x8765'4321);
}

// Pages are remembered until it is said that the tables have changed
TEST(gpu_units_pages) {
    Units w;
    w.start();
    const std::uint32_t at = w.put(Words(1024), 4096);
    const std::uint32_t page = (at - kGpu) / 0x1000;
    w.memory().set_word(at, 5);
    const std::uint32_t name = w.shader(
        {number(r(1), at), load(r(1), r(1), 0, 1, kOne), number(r(2), w.found), store(r(2), 0, r(1), 1, kOne), kDone});
    const auto program = w.small({0, 0x100, name, 1}, {0x0702'0806, 0x0702'1906, 0x0700'0B85});
    const auto look = [&] {
        w.gpu.write(0x8A68, 4, program.at);
        w.again();
        return w.memory().word(w.found);
    };
    const Addr entry = kTable + 4 * page;
    const Addr other = kDram + 0x4F'F000;
    w.bus.write(other, 4, 6);
    const std::uint32_t old = w.gpu.read(0x8A68, 4);
    CHECK(look() == 5);
    w.bus.write(entry, 4, static_cast<std::uint32_t>(other) | 1);
    CHECK(look() == 5);
    w.gpu.write(0x8A68, 4, old);
    w.kick({put_in(0xC34, 4)});
    CHECK(look() == 6 && !w.diag.stopped());
}

// A page may be a device's: the driver of a kit in development mode maps the performance monitor
TEST(gpu_units_device_pages) {
    struct Marks : Device {
        std::vector<std::array<std::uint32_t, 2>> written;
        const char* name() const override { return "marks"; }
        std::uint32_t read(Addr offset, unsigned /*size*/) override { throw UnmappedOffset(name(), offset); }
        void write(Addr offset, unsigned size, std::uint32_t value) override {
            if (size != 4 || offset != 8)
                throw UnmappedOffset(name(), offset);
            written.push_back({static_cast<std::uint32_t>(offset), value});
        }
    };
    for (const std::uint32_t inside : {8u, 12u}) {
        Units w;
        const auto marks = std::make_shared<Marks>();
        w.bus.map_device(0xE50D'0000, 0x1000, marks);
        const std::uint32_t at = w.put(Words(1024), 4096);
        w.bus.write(kTable + 4 * ((at - kGpu) / 0x1000), 4, 0xE50D'0001);
        const std::uint32_t name =
            w.shader({number(r(1), at + inside), number(r(2), 0x3400'1234), store(r(1), 0, r(2), 1, kOne), kDone});
        w.gpu.write(0x8A68, 4, w.small({0, 0x100, name, 1}, {0x0702'0806, 0x0702'1906, 0x0700'0B85}).at);
        w.start();
        if (inside == 8) {
            CHECK(!w.diag.stopped() && marks->written.size() == 1 && marks->written[0][1] == 0x3400'1234);
        } else {  // a register that the device does not know
            CHECK(w.diag.stopped() && marks->written.empty());
        }
    }
}

// Geometry memory of so many pages, all free: the table of their lists as the driver makes it, and the
// registers for it. most: how many of them may be taken.
struct PageTable {
    std::uint32_t at, count, first = 0x40;
    PageTable(Units& w, std::uint32_t pages) : at(w.put(Words(0x40 + pages), 4096)), count(pages) {
        for (std::uint32_t n = 0; n < count; n++) {
            w.memory().set_word(at + 4 * (first + n),
                                (n + 1 < count ? first + n + 1 : 0xFFFF) | (n ? first + n - 1 : 0xFFFF) << 16);
        }
    }
    std::uint32_t last() const { return first + count - 1; }
    std::vector<Do> load(std::uint32_t most) const {
        return {put_in(0x618, at),
                put_in(0x600, at),
                put_in(0x61C, first | last() << 16),
                put_in(0x648, (last() - 1) << 16),
                put_in(0x638, 0),
                put_in(0x624, most),
                put_in(0x664, 0),
                put_in(0x684, 1)};
    }
};

// The registers for a scene from the words of a command and of its details, as the microkernel moves them
struct Drawing {
    std::vector<Do> geometry, picture;
};
Drawing drawing(Units& w) {
    const Renderer::Command c = w.command();
    constexpr struct {
        unsigned word;
        Addr offset;
    } kCommand[] = {{19, 0x821C}, {142, 0x204}, {143, 0x208}, {144, 0x20C}, {148, 0x238}, {149, 0x23C},
                    {158, 0x240}, {159, 0x244}, {160, 0x248}, {161, 0xA04}, {165, 0x250}};
    Drawing d;
    d.geometry = {put_in(0x63C, 3), put_in(0x24C, 1), put_in(0xA74, c[7] | 0x800'0000),
                  put_in(0x218, c[147] | 0x0130'0000)};
    for (const auto& [word, offset] : kCommand)
        d.geometry.push_back(put_in(offset, c[word]));
    d.geometry.push_back(put_in(0x200, 1));
    constexpr Addr kDetails[] = {0x084C0, 0x0C4C0, 0x104C0, 0x144C0, 0x0CAC, 0x0CB0,  0x0400,  0x0414,  0x042C,
                                 0x0424,  0x044C,  0x0408,  0x4510,  0x4514, 0x4518,  0x451C,  0x00528, 0x00520,
                                 0x00524, 0x00148, 0x0418,  0x041C,  0x0420, 0x850C,  0xC50C,  0x1050C, 0x1450C,
                                 0x0480,  0x0484,  0x0488,  0x048C,  0x0490, 0x004B8, 0x004BC, 0x004C4, 0x004CC,
                                 0x04C8,  0x04DC,  0x0800,  0x0A5C,  0x0A60};
    for (unsigned n = 0; n < std::size(kDetails); n++)
        d.picture.push_back(put_in(kDetails[n], w.memory().word(c[16] + 4 * n)));
    // The object for what is behind all: its programs, three texture coordinates, flags, three corners
    constexpr std::uint32_t kFar = 0x3F80'0000;
    constexpr std::uint32_t kFirst = 0x4000;
    const std::uint32_t background = w.put({c[2], c[3], c[4], 0, 0, kFar, 0, 0, kFar, 2, 0, kFirst << 16 | kFirst, kFar,
                                            (kFirst + 16 * Scene::kWidth) << 16 | kFirst, kFar,
                                            kFirst << 16 | (kFirst + 16 * Scene::kHeight), kFar});
    d.picture.push_back(put_in(0x4C4, background >> 4));
    d.picture.push_back(put_in(0x408, c[19]));
    d.picture.push_back(put_in(0x428, 1));
    return d;
}

TEST(gpu_units_scene) {
    Scene plain;
    const Words sheets = sheet(-0.5f, -0.5f, 0.5f, 0.75f, 0.25f, 1, 0.5f, 0.25f, 1);
    plain.draw(sheets, {0, 1, 2, 2, 1, 3});
    plain.render();

    Units w;
    w.start();
    w.draw(sheets, {0, 1, 2, 2, 1, 3});
    const Drawing d = drawing(w);
    w.kick(PageTable(w, 64).load(64) + d.geometry);
    if (w.diag.stopped())
        throw std::runtime_error(w.diag.report().detail);
    // While it is made something goes on in it
    w.scheduler.advance(2'000'000);
    const std::uint32_t before = w.read(0x904);
    w.scheduler.advance(2'000'000);
    CHECK(w.read(0x904) != before && w.read(0x910) == 0 && (w.read(0x8B18) & 0xFFFF) != 0 &&
          (w.read(0x8B14) & 0x1'FFFF) == 0x1'0000);
    const std::size_t so_far = w.seen().size();
    w.next({{read_to(0x12C, w.found), put_in(0x134, 0x2000)}});
    w.scheduler.advance(100 * kMillisecond);
    CHECK(w.seen().size() == so_far + 2 && w.seen()[so_far] == 0x10 && w.memory().word(w.found) == 0x2000 + 0x10'0000);
    CHECK(w.read(0x904) == 0);

    CHECK(w.at(40, 24) == 0x1234'5678);
    w.kick(d.picture);
    if (w.diag.stopped())
        throw std::runtime_error(w.diag.report().detail);
    const std::size_t then = w.seen().size();
    w.next({{read_to(0x12C, w.found)}});
    w.scheduler.advance(100 * kMillisecond);
    CHECK(w.seen().size() == then + 2 && w.seen()[then] == 0xC && (w.memory().word(w.found) & 0x4'0001) == 0x4'0001 &&
          !w.diag.stopped());
    for (unsigned y = 0; y < Scene::kHeight; y++) {
        for (unsigned x = 0; x < Scene::kWidth; x++)
            CHECK(w.at(x, y) == plain.at(x, y));
    }
    CHECK(plain.at(40, 24) != plain.at(0, 0));
    // Nobody is at work
    CHECK(w.read(0x8AA4) == 0xAAAA'AAAB && w.read(0xCAA4) == 0xAAAA'AAAA && w.read(0x8AA8) == 0xAAAA'AAAA);
}

// Which part asked for memory that is not there, and what the registers have of it
struct Missing {
    GpuPart part;
    std::uint32_t who, at;
    Addr bank;
};
void waits_for_good(Units& w, const std::vector<Do>& begins, const Missing& missing) {
    constexpr Addr kLives[] = {0x904, 0x910, 0x417C};
    const Addr lives = kLives[static_cast<unsigned>(missing.part)];
    w.kick(begins);
    w.scheduler.advance(kMillisecond);
    const std::uint32_t before = w.read(lives);
    const std::size_t so_far = w.seen().size();
    w.scheduler.advance(100 * kMillisecond);
    CHECK(!w.diag.stopped() && w.seen().size() == so_far && w.read(lives) == before);
    CHECK(w.gpu.read(missing.bank + 0xC04, 4) == missing.who && w.gpu.read(missing.bank + 0xC08, 4) == missing.at &&
          w.read(0xC04) == missing.who && w.gpu.read(0xCC04, 4) == 0);
    // It is at work, as far as the driver can see, and that one may save all of the registers, known or not
    CHECK(w.gpu.read(0x4008, 4) != 0 && w.gpu.read(0x018, 4) == 0 && w.gpu.read(0x8C84, 4) == kDirectory);
    w.gpu.write(0x8090, 4, 0);
    const unsigned begun = (missing.part == GpuPart::Geometry ? 1 : 0) | (missing.part == GpuPart::Pixels ? 2 : 0);
    CHECK(w.gpu.read(0x8070, 4) == begun);
    // The microkernel goes on. A start of it alone does not help the part, but a reset does
    w.start();
    w.kick({put_in(0x12C, 0x4000)});
    CHECK((w.gpu.read(0x12C, 4) & 0x4000) && w.gpu.read(0x4008, 4) != 0);
    w.gpu.write(0x4080, 4, 1);
    w.gpu.write(0x4080, 4, 0);
    CHECK(w.gpu.read(0x4008, 4) == 0 && w.gpu.read(missing.bank + 0xC04, 4) == 0 &&
          throws<UnmappedOffset>([&] { (void)w.gpu.read(0x018, 4); }));
}

// A copy, geometry or a picture that asks for a page that is not there stands still, and nothing else does: the
// microkernel finds counters that do not change, and tells the driver.
TEST(gpu_units_faults) {
    constexpr std::uint32_t kNowhere = 0x7000'0000;
    {
        Units w;
        w.start();
        std::vector<Do> what;
        for (const std::uint32_t word : {0x4000'0000u | 6 << 16 | 16, kNowhere, 0x5000'0000u | 6 << 16 | 16, kNowhere,
                                         0x6000'0010u, 0u, 0u, 4u << 13 | 4, 0x8000'0000u})
            what.push_back(put_in(0x4180, word));
        waits_for_good(w, what, {GpuPart::Transfers, 0x5'0010, kNowhere, 0x4000});
    }
    const auto scene = [](Units& w) {
        w.start();
        w.draw(sheet(-0.5f, -0.5f, 0.5f, 0.75f, 0.25f, 1, 0.5f, 0.25f, 1), {0, 1, 2, 2, 1, 3});
        return drawing(w);
    };
    {
        Units w;
        const Drawing d = scene(w);
        std::vector<Do> begins = PageTable(w, 64).load(64) + d.geometry;
        for (Do& each : begins) {
            if (each.offset == 0x238)  // where its commands are
                each.with = kNowhere;
        }
        waits_for_good(w, begins, {GpuPart::Geometry, 0x5'0008, kNowhere, 0x4000});
    }
    const auto made = [](Units& w, const Drawing& d) {
        w.kick(PageTable(w, 64).load(64) + d.geometry);
        w.scheduler.advance(100 * kMillisecond);
    };
    {
        Units w;
        const Drawing d = scene(w);
        made(w, d);
        w.bus.write(kTable + 4 * ((w.picture - kGpu) / 0x1000), 4, 0);  // the directory still has the table
        waits_for_good(w, d.picture, {GpuPart::Pixels, 0x1'0020, w.picture, 0x8000});
    }
    {  // One that is drawn on another thread may have ended before it is known: then the next one stands still
        Units w;
        w.gpu.draw_apart(true);
        w.front |= 0x4000;  // counts what is visible, where there is no memory
        w.detail_words[0] = kNowhere;
        const Drawing d = scene(w);
        made(w, d);
        const std::size_t so_far = w.seen().size();
        w.kick(d.picture);
        w.scheduler.advance(100 * kMillisecond);
        CHECK(w.seen().size() == so_far + 4 && w.gpu.read(0xC04, 4) == 0);
        w.gpu.finish();
        made(w, d);
        waits_for_good(w, d.picture, {GpuPart::Pixels, 0x5'0200, kNowhere, 0x8000});
    }
}

// The microkernel stops what goes on for the shader cores: then nothing changes, no task runs, and it takes longer
TEST(gpu_units_held) {
    const auto ends = [](bool holds) {
        Units w;
        w.start();
        w.draw(sheet(-0.5f, -0.5f, 0.5f, 0.75f, 0.25f, 1, 0.5f, 0.25f, 1), {0, 1, 2, 2, 1, 3});
        const Drawing d = drawing(w);
        w.kick(PageTable(w, 64).load(64) + d.geometry);
        CHECK(w.read(0xCAA4) == 0xAAAA'AAA6 && w.read(0x8AA4) == 0xAAAA'AAA7 && w.read(0x8B80) == 0xAAAA'AAA6 &&
              !(w.read(0x8B18) >> 16));
        const std::uint32_t masters = w.read(0xA74);
        if (holds) {
            w.kick({put_in(0xA74, masters | 7)});
            const std::uint32_t before = w.read(0x904);
            w.scheduler.advance(kMillisecond);
            CHECK(w.read(0x904) == before && w.read(0xCAA4) == 0xAAAA'AAAA && w.read(0x8B80) == 0xAAAA'AAAA &&
                  w.read(0x8B18) >> 16 == 1);
            w.kick({put_in(0xA74, masters)});
        }
        const std::size_t so_far = w.seen().size();
        while (w.seen().size() == so_far && w.scheduler.now() < 100 * kMillisecond)
            w.scheduler.advance(1'000'000);
        CHECK(w.seen()[so_far] == 0x10 && !w.diag.stopped());
        return w.scheduler.now();
    };
    const Picoseconds at_once = ends(false);
    const Picoseconds held = ends(true);
    CHECK(held > at_once + kMillisecond && held < at_once + kMillisecond + kMillisecond / 5);
    CHECK(stops(put_in(0xA74, 2)));  // one without the other
}

// How long a scene takes was measured with what the microkernel does for it: that does not come on top
TEST(gpu_units_not_twice) {
    const auto ends = [](unsigned more) {
        Units w;
        w.start();
        w.draw(sheet(-0.5f, -0.5f, 0.5f, 0.75f, 0.25f, 1, 0.5f, 0.25f, 1), {0, 1, 2, 2, 1, 3});
        const Drawing d = drawing(w);
        const std::vector<Do> load = PageTable(w, 64).load(64);
        std::array<Picoseconds, 2> took{};
        for (unsigned part = 0; part < 2; part++) {
            const Picoseconds from = w.scheduler.now();
            const std::size_t so_far = w.seen().size();
            w.next({std::vector<Do>(more, put_in(0x410, 0)) + (part ? d.picture : load + d.geometry)});
            w.gpu.write(0x8AC8, 4, 1);
            while (w.seen().size() < so_far + 4 && w.scheduler.now() < 100 * kMillisecond)
                w.scheduler.advance(100'000);
            CHECK(w.seen().back() == 0 && w.seen()[so_far + 2] == (part ? 0xCu : 0x10u) && !w.diag.stopped());
            took[part] = w.scheduler.now() - from;
        }
        return took;
    };
    const auto few = ends(1);
    const auto many = ends(200);  // 8,000 clocks, 72 microseconds
    for (unsigned part = 0; part < 2; part++)
        CHECK(few[part] > 200'000'000 && many[part] <= few[part] + 300'000 && few[part] <= many[part] + 300'000);
}

// Beside a picture the microkernel waits longer for memory: the pixels' tasks have their turn in between
TEST(gpu_units_beside_a_picture) {
    Units w;
    w.start();
    w.draw(sheet(-1, -1, 1, 1, 0.25f, 1, 0.5f, 0.25f, 1), {0, 1, 2, 2, 1, 3});
    const Drawing d = drawing(w);
    w.kick(PageTable(w, 64).load(64) + d.geometry);
    w.scheduler.advance(kMillisecond);
    constexpr std::size_t kLong = 40;  // of the list, each of which waits once
    const auto steps = [&] {
        w.next({std::vector<Do>(kLong, put_in(0x410, 0))});
        const Picoseconds from = w.scheduler.now();
        w.gpu.write(0x8AC8, 4, 1);
        while (w.works() && w.scheduler.now() < 100 * kMillisecond)
            w.scheduler.advance(100'000);
        return w.scheduler.now() - from;
    };
    const Picoseconds alone = steps();
    w.kick(d.picture);
    const std::size_t so_far = w.seen().size();
    const Picoseconds beside = steps();
    CHECK(w.seen().size() == so_far + 2);  // the picture has not ended meanwhile
    constexpr Picoseconds kClock = 1'000'000'000'000 / 111'000'000;
    CHECK(beside > alone + kLong * 100 * kClock && beside < alone + kLong * 400 * kClock);
    w.scheduler.advance(kMillisecond);
    CHECK(w.seen().size() == so_far + 4 && steps() <= alone + 200'000 && !w.diag.stopped());
}

// Shapes that lie over each other everywhere, as many as there are to be: with what each does to the
// colours that are there, and nearer ones first or last by turns, so that the order and the depth both count
Words layers(unsigned count, Words& indices) {
    Words all;
    for (unsigned n = 0; n < count; n++) {
        const float x = -1.0f + 0.17f * static_cast<float>(n % 9);
        const float y = -1.0f + 0.13f * static_cast<float>(n % 11);
        const float z = 0.25f + 0.5f * static_cast<float>((n * 7) % 16) / 16;
        const Words one = sheet(x, y, x + 0.6f, y + 0.7f, z, static_cast<float>(n % 3) / 2,
                                static_cast<float>(n % 5) / 4, static_cast<float>(n % 7) / 6, 1);
        all.insert(all.end(), one.begin(), one.end());
        for (const std::uint32_t k : {0u, 1u, 2u, 2u, 1u, 3u})
            indices.push_back(4 * n + k);
    }
    return all;
}
constexpr std::uint32_t kNearerAndKept = 0x00C0'0000;  // as Scene's front, and the depth changes

// What a microkernel does when it has run out: it ends what was begun, has that drawn and goes on
struct InParts {
    Units& w;
    const Drawing& d;
    std::uint32_t more = 0;  // pages that may be taken from one part to the next
    unsigned parts = 0;

    // What the event after this one is answered with is said at once, for it may come while this one is at work
    std::size_t events = 0;
    static std::vector<Do> taken() { return {put_in(0x134, 0x4'3007), put_in(0x114, 0xFF)}; }
    void kick(const std::vector<std::vector<Do>>& what) {
        events = w.seen().size() + 2 * what.size();
        std::vector<std::vector<Do>> all = what;
        all.push_back(taken());
        w.next(all);
        w.again();
    }
    void wait() {
        for (unsigned n = 0; n < 1000 && w.seen().size() == events; n++)
            w.scheduler.advance(kMillisecond / 10);
        w.settle();
        if (w.diag.stopped())
            throw std::runtime_error(w.diag.report().detail);
        CHECK(w.seen().size() == events + 2);
    }
    std::uint32_t last() const { return w.memory().word(w.memory().word(w.state + 4) - 8); }
    // with: what each picture is told beside the registers of d
    void picture(const std::vector<Do>& with) {
        kick({std::vector<Do>(d.picture.begin(), d.picture.end() - 1) + with + std::vector<Do>{d.picture.back()}});
        wait();
        CHECK(last() == 0xC);
    }
    // The geometry has begun. first and then: what the first part and the others are told
    void run(const std::vector<Do>& first, const std::vector<Do>& then) {
        const std::vector<Do> part{put_in(0x4800, 0x8000'0000), put_in(0x658, 1)};
        events = w.seen().size();
        w.next({taken()});
        for (wait(); last() == 0x200; wait()) {
            const Addr core = 0x8000 + 0x4000 * (w.read(0x720) >> 5 & 3);
            kick({{put_in(core + 0x69C, 4), read_to(core + 0x260, w.found), put_in(0x469C, 4)},
                  {}});  // an event comes of it at once
            CHECK(w.memory().word(w.found) == 1 && last() == 0x20);
            picture((parts++ ? then : first) + part);
            CHECK(parts < 100 && w.read(0x724) == 0);
            kick({{put_in(0x4800, 0), put_in(0x658, 0), put_in(0x624, w.read(0x624) + more), put_in(core + 0x69C, 1),
                   put_in(0x69C, 1)}});
        }
        CHECK(last() == 0x10);
        picture(parts ? then : first);
    }
};

// The same of the indices or a vertex of the last of many draws, which other threads work on
TEST(gpu_units_faults_of_vertices) {
    constexpr std::uint32_t kNowhere = 0x7000'0000;
    for (const bool vertex : {false, true}) {
        Units w;
        w.start();
        Words indices;
        const Words shapes = layers(200, indices);
        for (unsigned n = 0; n < 5; n++)
            w.draw(shapes, indices);
        std::uint32_t* const words = &w.stream[w.stream.size() - 6];
        if (vertex) {
            w.memory().set_word(words[4] << 4, kNowhere);  // where its program finds the first one
        } else {
            words[1] = kNowhere;
        }
        waits_for_good(
            w, PageTable(w, 64).load(64) + drawing(w).geometry,
            {GpuPart::Geometry, vertex ? 0x5'0400u : 0x5'0008u, kNowhere | (vertex ? 0x20u : 0x10u), 0x8000});
    }
}

// Pages are taken as shapes come, from the front of the list, and go back to its end once they are drawn
TEST(gpu_units_geometry_memory) {
    Units w;
    w.start();
    w.front = kNearerAndKept;
    Words indices;
    const Words shapes = layers(200, indices);
    w.draw(shapes, indices);
    const Drawing d = drawing(w);
    const PageTable table(w, 64);
    w.kick(table.load(64) + d.geometry);
    w.scheduler.advance(100 * kMillisecond);
    const std::uint32_t taken = w.read(0x724) >> 16;
    // Four vertices of 16 bytes at least for each two shapes, and two kinds of pages for what is in one part of the
    // picture
    CHECK(taken >= 200 * 4 * 16 / 4096 + 1 && taken < 40 && !w.diag.stopped());
    CHECK(w.read(0x700) == (table.first + taken | table.last() << 16) && w.read(0x710) == table.last() - 1 &&
          w.read(0x728) == taken);
    w.kick(d.picture);
    CHECK(w.read(0x724) >> 16 == taken);
    w.scheduler.advance(100 * kMillisecond);
    CHECK(w.read(0x724) == 0 && w.read(0x700) == (table.first + taken | (table.first + taken - 1) << 16) &&
          w.read(0x710) == table.first + taken - 2);
    // The list goes on behind its old end
    CHECK(w.memory().word(table.at + 4 * table.last()) == (table.first | (table.last() - 1) << 16) &&
          w.memory().word(table.at + 4 * table.first) == (table.first + 1 | table.last() << 16));
    CHECK(!w.diag.stopped());

    // A picture that gives nothing back, and then the scene's all at once
    const Words again = layers(200, indices);
    w.draw(again, indices);
    const Drawing e = drawing(w);
    w.kick(e.geometry);
    w.scheduler.advance(100 * kMillisecond);
    const std::uint32_t more = w.read(0x724) >> 16;
    w.kick(std::vector<Do>{put_in(0x63C, 0)} + e.picture);
    w.scheduler.advance(100 * kMillisecond);
    CHECK(more && w.read(0x724) >> 16 == more);
    w.kick({put_in(0x6A0, 1)});
    CHECK(w.read(0x724) == 0 && (w.read(0x12C) & 0x100'0000) && !w.diag.stopped());
}

// A scene's pages wait where the driver has room for them while another one is at hand
TEST(gpu_units_scenes_apart) {
    Units w;
    w.start();
    const PageTable table(w, 64);
    w.draw(sheet(-1, -1, 1, 1, 0.5f, 1, 0, 0, 1), {0, 1, 2, 2, 1, 3});
    const Drawing d = drawing(w);
    w.kick(table.load(64) + d.geometry);
    w.scheduler.advance(100 * kMillisecond);
    const std::uint32_t taken = w.read(0x724) >> 16;
    const std::uint32_t elsewhere = w.put(Words(64));
    w.kick(
        {put_in(0x62C, elsewhere), put_in(0x694, 1), put_in(0x694, 2), put_in(0x6A0, 1)});  // stored, none, given back
    CHECK(taken && w.read(0x724) >> 16 == taken);
    w.kick({put_in(0x630, 1), put_in(0x62C, elsewhere + 64), put_in(0x694, 4), put_in(0x630, 5),
            put_in(0x6A0, 1)});  // another's: none
    CHECK(w.read(0x724) >> 16 == taken);
    w.kick({put_in(0x62C, elsewhere), put_in(0x694, 4), put_in(0x6A0, 1)});  // the other of the two at hand
    CHECK(w.read(0x724) == 0 && !w.diag.stopped());
}

// It has run out: it says so and stops, and goes on when it may take more or when a picture has given some back
TEST(gpu_units_out_of_memory) {
    Scene plain;
    Words indices;
    const Words shapes = layers(200, indices);
    plain.front = kNearerAndKept;
    plain.draw(shapes, indices);
    plain.render();

    Units w;
    w.start();
    w.front = kNearerAndKept;
    w.draw(shapes, indices);
    const Drawing d = drawing(w);
    w.kick(PageTable(w, 64).load(4) + d.geometry);
    const std::size_t so_far = w.seen().size();
    w.next({{read_to(0x12C, w.found)}, {read_to(0x12C, w.found + 4)}});
    w.scheduler.advance(100 * kMillisecond);
    CHECK(w.seen().size() == so_far + 2 && w.seen()[so_far] == 0x200 && (w.memory().word(w.found) & 0x2004) == 4 &&
          w.read(0x724) >> 16 == 4);
    CHECK((w.read(0x720) & ~0xEFu) == 0);
    w.kick({put_in(0x134, 6), put_in(0x69C, 1)});  // still no more: it says so again
    w.scheduler.advance(100 * kMillisecond);
    CHECK(w.seen()[w.seen().size() - 2] == 0x200 && w.read(0x724) >> 16 == 4);
    w.kick({put_in(0x134, 6), put_in(0x624, 64), put_in(0x69C, 1)});
    w.next({{read_to(0x12C, w.found)}});
    w.scheduler.advance(100 * kMillisecond);
    CHECK(w.seen()[w.seen().size() - 2] == 0x10 && (w.memory().word(w.found) & 0x2004) == 0x2000 &&
          w.read(0x724) >> 16 > 4);
    w.kick(d.picture);
    w.scheduler.advance(100 * kMillisecond);
    CHECK(!w.diag.stopped() && w.read(0x724) == 0);
    for (unsigned y = 0; y < Scene::kHeight; y++) {
        for (unsigned x = 0; x < Scene::kWidth; x++)
            CHECK(w.at(x, y) == plain.at(x, y));
    }
}

// A scene that does not fit into its memory is drawn in parts, and looks as if it had been drawn at once
TEST(gpu_units_picture_in_parts) {
    constexpr std::uint32_t kLoads = 2;
    constexpr std::uint32_t kStores = 4;
    constexpr std::uint32_t kPlanes = 2u << 13 | 2u << 17;
    constexpr std::uint32_t kThere = 0x10'0000;
    // Depth that is nobody's business outside; that is kept; that was there already and goes elsewhere
    for (const std::uint32_t kept : {0u, kStores, kLoads | kStores}) {
        for (const bool samples : {false, true}) {
            const unsigned across = samples ? 160 : 96;
            const unsigned down = samples ? 96 : 64;
            std::uint32_t before = 0;
            std::uint32_t after = 0;
            const auto prepare = [&](Scene& s) {
                s.front = 0x00C0'0000;  // nearer or as near passes, and the depth changes
                if (samples) {
                    s.samples = 0xC000'0000;
                    s.places = 0xEAA6'2E62;
                    s.mean = 0x40'0000;
                }
                before = s.put(Words(std::size_t{across} * down, bits(0.5f)), 4096);
                after = s.put(Words(std::size_t{across} * down, 0xABAB'ABAB), 4096);
                s.detail_words = {{27, kThere | kPlanes | kept | (across / 32 - 1) << 3}, {28, before}, {29, after}};
                s.background = Scene::held(s.picture);  // as the library has it, for scenes in parts too
            };
            Words indices;
            const Words shapes = layers(400, indices);
            Scene plain;
            prepare(plain);
            plain.draw(shapes, indices);
            plain.render();
            const std::uint32_t depths = after;

            Units w;
            prepare(w);
            w.start();
            w.draw(shapes, indices);
            const Drawing d = drawing(w);
            w.kick(PageTable(w, 64).load(3) + d.geometry);
            const std::vector<Do> every{put_in(0x414, 0x100)};
            const std::vector<Do> from_there{put_in(0x484, after)};
            InParts it{w, d};
            it.run(kept & kLoads ? every : std::vector<Do>{}, from_there);
            CHECK(it.parts >= 2);
            unsigned others = 0;
            for (unsigned y = 0; y < Scene::kHeight; y++) {
                for (unsigned x = 0; x < Scene::kWidth; x++)
                    others += w.at(x, y) != plain.at(x, y);
            }
            // Of four samples only their mean is kept from one part to the next
            CHECK(samples ? others < Scene::kWidth * Scene::kHeight / 5 : !others);
            for (std::uint32_t n = 0; kept && n < across * down; n++)
                CHECK(w.memory().word(after + 4 * n) == plain.memory().word(depths + 4 * n));
        }
    }
}

// The same where every sample goes to memory: then nothing at all is lost from one part to the next
TEST(gpu_units_samples_in_parts) {
    for (const bool four : {false, true}) {
        const Words nothing(std::size_t{4} * Scene::kWidth * Scene::kHeight, 0xFF20'4060);
        Words indices;
        const Words shapes = layers(400, indices);
        Scene plain;
        plain.front = kNearerAndKept;
        plain.keep_every(four, nothing);
        plain.draw(shapes, indices);
        plain.render();

        Units w;
        w.front = kNearerAndKept;
        w.keep_every(four, nothing);
        const std::uint32_t depths = w.put(Words(160 * 96, 0), 4096);
        w.detail_words = {
            {27, 0x10'0000 | 2u << 13 | 2u << 17 | ((four ? 160 : 96) / 32 - 1) << 3}, {28, depths}, {29, depths}};
        w.start();
        w.draw(shapes, indices);
        const Drawing d = drawing(w);
        w.kick(PageTable(w, 64).load(3) + d.geometry);
        InParts it{w, d};
        it.run({}, {});
        CHECK(it.parts >= 2);
        Words one(nothing.size() / (four ? 1 : 2));
        Words other(one.size());
        plain.memory().read(plain.picture, one.data(), one.size() * 4);
        w.memory().read(w.picture, other.data(), other.size() * 4);
        CHECK(one == other && std::count(one.begin(), one.end(), 0xFF20'4060u) < std::ssize(one));
    }
}

// Depth stays only where something was drawn before, unless every tile is gone through
TEST(gpu_units_geometry_size) {
    std::array<std::array<unsigned, 16>, GeometrySize::kCores> pages{};
    const auto more = [&](unsigned core, unsigned part) { pages[core][part]++; };
    const auto all = [&] {
        unsigned sum = 0;
        for (const auto& core : pages) {
            for (const unsigned part : core)
                sum += part;
        }
        return sum;
    };
    const std::array<std::uint32_t, 3> same{0, 1, 2};
    std::uint32_t next = 3;
    const auto shape = [&](GeometrySize& size, int left, int top, int right, int bottom, bool apart = false) {
        const std::array<std::uint32_t, 3> other{next, next + 1, next + 2};
        next += 3;
        size.shape({left, top, right, bottom, apart ? other : same}, more);
    };
    GeometrySize size;
    size.divide(1u << 31 | 8u << 22, 0);  // two parts, side by side, the second from tile 8 on
    size.draw(16, 8192);
    shape(size, 0, 0, 0, 0);
    CHECK(pages[0][0] == 2 && all() == 2);  // one for the corners, one for the tiles
    shape(size, 7, 0, 8, 0);
    CHECK(pages[0][0] == 2 && pages[0][4] == 2 && all() == 4);  // in both; they are numbered down first
    // Three corners of 28 bytes in all, 2 bytes for each shape, and in the tiles as good as nothing
    for (unsigned n = 2; n < 1024; n++)
        shape(size, 0, 0, 0, 0);
    CHECK(all() == 4 && pages[1][0] == 0);
    shape(size, 0, 0, 0, 0);  // the next core's portion
    CHECK(pages[1][0] == 2);
    size.forget();
    shape(size, 0, 0, 0, 0);
    CHECK(pages[1][0] == 4);
    // Without the uppermost bit there are 2 x 2: a small picture, or one that the program divided itself.
    // The driver has the same place three times then.
    pages = {};
    GeometrySize small;
    small.divide(8u << 22 | 8u << 12 | 8, 4u << 22 | 4u << 12 | 4);
    small.draw(16, 32);
    shape(small, 7, 3, 8, 3);
    CHECK(pages[0][0] == 2 && pages[0][2] == 2 && all() == 4);
    small.draw(16, 8192);  // which begins a block of its own
    shape(small, 0, 0, 30, 20);
    CHECK(pages[0][1] == 2 && pages[0][3] == 2 && all() == 8);

    // What a triangle takes in a picture of 512 x 512, in bytes, as a dev kit has it
    struct Kind {
        double takes;
        unsigned bytes;  // of each corner's values
        float wide;      // in tiles, both ways from its right angle
        enum { There, InTurns, Net } where;
    };
    for (const Kind& k : {Kind{45.84, 0, 0.1f, Kind::There},
                          {69.91, 8, 0.1f, Kind::There},
                          {190.17, 48, 0.1f, Kind::There},
                          {57.91, 4, 0.1f, Kind::There},
                          {97.48, 16, 33 / 32.0f, Kind::There},
                          {344.6, 16, 500 / 32.0f, Kind::There},
                          {109.64, 16, 0.1f, Kind::InTurns},
                          {37.59, 16, 1 / 32.0f, Kind::Net},
                          {19.02, 0, 1 / 32.0f, Kind::Net}}) {
        pages = {};
        GeometrySize of;
        of.divide(1u << 31 | 4u << 22 | 8u << 12 | 12, 4u << 22 | 8u << 12 | 12);
        constexpr std::uint32_t kEach = 4096;
        constexpr std::uint32_t kDraws = 40;
        unsigned half = 0;  // of the pages, so that those that were only begun do not count
        for (std::uint32_t n = 0; n < kEach * kDraws; n++) {
            const std::uint32_t t = n % kEach;
            const std::uint32_t square = t / 2 % 64 + t / 128 * 65;
            if (n == kEach * kDraws / 2)
                half = all();
            if (!t)
                of.draw(k.bytes, 3 * kEach);
            std::array<std::array<float, 2>, 3> at{};
            std::array<std::uint32_t, 3> corners{3 * t, 3 * t + 1, 3 * t + 2};
            if (k.where == Kind::Net) {
                corners = t % 2 ? std::array{square + 65, square + 1, square + 66}
                                : std::array{square, square + 1, square + 65};
            }
            for (std::size_t c = 0; c < 3; c++) {
                if (k.where == Kind::Net) {
                    const std::uint32_t row = corners[c] / 65;
                    const std::uint32_t column = corners[c] % 65;
                    at[c] = {(3 + static_cast<float>(column)) / 32, (3 + static_cast<float>(row)) / 32};
                } else {
                    at[c] = {
                        5.3f / 32 + (c == 1 ? k.wide : 0) + (k.where == Kind::InTurns ? static_cast<float>(t % 16) : 0),
                        5.3f / 32 + (c == 2 ? k.wide : 0) +
                            (k.where == Kind::InTurns ? static_cast<float>(t / 16 % 16) : 0)};
                }
            }
            const auto [left, right] = std::minmax({at[0][0], at[1][0], at[2][0]});
            const auto [top, bottom] = std::minmax({at[0][1], at[1][1], at[2][1]});
            of.shape({static_cast<int>(left), static_cast<int>(top), static_cast<int>(right), static_cast<int>(bottom),
                      corners, &at},
                     more);
        }
        constexpr std::uint32_t kCounted = kEach * kDraws / 2;  // the second half of the draws
        const double takes = (all() - half) * double{GeometrySize::kPage} / kCounted;
        CHECK(std::abs(takes / k.takes - 1) < 0.025);
    }
}

TEST(gpu_units_depth_of_parts) {
    for (const bool every : {false, true}) {
        Units w;
        w.start();
        w.front = 0x00C0'0000;
        const std::uint32_t depth = w.put(Words(96 * 64, bits(0.125f)), 4096);
        w.detail_words = {
            {27, 0x10'0000 | 2u << 13 | 2u << 17 | 2u << 3}, {28, depth}, {29, depth}, {7, every ? 0x100 : 0}};
        w.background = Units::held(w.picture);
        w.draw(sheet(-1, 0.5f, -0.75f, 1, 0.25f, 1, 0, 0, 1), {0, 1, 2, 2, 1, 3});  // in the first tile
        w.draw(sheet(-1, -1, 1, 1, 0.5f, 0, 1, 0, 1), {0, 1, 2, 2, 1, 3});          // and all over, behind it
        w.command_words = {{143, 1u << 31 | 1u << 22}};  // the second part of the picture starts with the second tile
        const Drawing d = drawing(w);
        w.kick(PageTable(w, 64).load(3) + d.geometry);
        InParts it{w, d, 2};
        it.run({}, {});
        CHECK(it.parts == 1 && w.at(5, 5) == 0xFF00'00FF && w.at(20, 5) == 0xFF00'FF00 && w.at(70, 40) == 0xFF00'FF00);
        // The second tile was only gone through, if at all: then its depth is what the picture starts with
        CHECK(w.memory().word(depth) == bits(0.625f) && w.memory().word(depth + 4 * 31) == bits(1.0f));
        CHECK(w.memory().word(depth + 4 * 40) == (every ? bits(1.0f) : bits(0.125f)));
    }
}
}  // namespace

}  // namespace vitaemu
