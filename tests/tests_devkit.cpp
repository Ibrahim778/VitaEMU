// The debug SDIO blocks and the development kit's communication processor
// (docs/hardware/debug-sdio.md). The test plays the ARM's part, register by register.
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "core/bus.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "host/kit/kit_port.h"
#include "host/kit/kit_text.h"
#include "hw/arm/global_timer.h"
#include "hw/arm/private_timers.h"
#include "hw/devkit/cp.h"
#include "hw/devkit/debug_sdio.h"
#include "hw/devkit/pc_controller.h"
#include "hw/soc/dmac.h"
#include "hw/soc/perf_monitor.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

// Registers of a channel, and its two windows.
constexpr Addr control(unsigned n) { return 0x100 + 0x10 * n; }
constexpr Addr status(unsigned n) { return 0x108 + 0x10 * n; }
constexpr Addr to_kit(unsigned n) { return 0x800 + 0x100 * n; }
constexpr Addr from_kit(unsigned n) { return 0xC00 + 0x100 * n; }
constexpr Addr kPending = 0x140;

struct Card {
    Diagnostics diag;
    DebugSdio sdio;
    std::vector<std::pair<unsigned, Bytes>> got;
    std::vector<std::pair<unsigned, bool>> line;

    explicit Card(unsigned function = 0, unsigned channels = 4) : sdio(function, channels, diag) {
        sdio.on_message = [this](unsigned n, const Bytes& m) { got.emplace_back(n, m); };
        sdio.on_interrupt = [this](unsigned n, bool level) { line.emplace_back(n, level); };
    }
    std::uint32_t read(Addr at) { return sdio.read(at, 4); }
    void write(Addr at, std::uint32_t v) { sdio.write(at, 4, v); }
    void copy_in(Addr at, ByteSpan data) {
        for (std::size_t i = 0; i < data.size(); i++)
            sdio.write(at + static_cast<Addr>(i), 1, data[i]);
    }
    Bytes copy_out(Addr at, std::size_t size) {
        Bytes out(size);
        for (std::size_t i = 0; i < size; i++)
            out[i] = static_cast<std::uint8_t>(sdio.read(at + static_cast<Addr>(i), 1));
        return out;
    }
    // Waits for a status bit and acknowledges it, as the driver does.
    void take_status(unsigned n, std::uint32_t bits) {
        CHECK(read(status(n)) & bits);
        write(status(n), bits);
        CHECK(!(read(status(n)) & bits));
    }
    void descriptor(unsigned n, std::uint32_t offset, std::uint32_t size, std::uint32_t flags) {
        const Addr at = from_kit(n);
        write(at, offset);
        write(at + 4, size);
        write(at + 8, flags);
        write(at + 12, 0x100);
    }
    // The driver of function 0's write, all of it.
    void kit_sends(unsigned n, const Bytes& message) {
        const std::uint32_t size = static_cast<std::uint32_t>(message.size());
        if (size <= 0xE0) {
            copy_in(from_kit(n) + 0x20, message);
            descriptor(n, from_kit(n) + 0x20, size, 2);
            write(control(n), 2);
            CHECK(read(control(n)) == 0);
            take_status(n, 0x40000);
            return;
        }
        descriptor(n, from_kit(n), size, 0);
        write(control(n), 2);
        take_status(n, 0x20000);
        for (std::size_t at = 0; at < size; at += 0x100) {
            if (at)
                take_status(n, 0x40000);
            copy_in(from_kit(n), sub(message, at, std::min<std::size_t>(0x100, size - at)));
            write(control(n), 4);
            CHECK(read(control(n)) == 0);
        }
        take_status(n, 0x40000);
    }
    // And its read, after the status says something is there.
    Bytes kit_receives(unsigned n) {
        take_status(n, 3);
        const std::uint32_t size = read(to_kit(n)), flags = read(to_kit(n) + 4);
        if (flags & 2) {
            take_status(n, 4);
            const Bytes message = copy_out(to_kit(n) + 0x20, size);
            write(control(n), 0x40000);
            return message;
        }
        const Addr reply = to_kit(n) + 0x10;
        write(reply, to_kit(n));
        write(reply + 4, size);
        write(reply + 8, 0);
        write(reply + 12, 0x100);
        write(control(n), 0x20000);
        Bytes message;
        for (std::size_t at = 0; at < size; at += 0x100) {
            take_status(n, 4);
            const Bytes piece = copy_out(to_kit(n), std::min<std::size_t>(0x100, size - at));
            message.insert(message.end(), piece.begin(), piece.end());
            write(control(n), 0x40000);
        }
        return message;
    }
};

// A packet of `size` bytes with a pattern after its header.
Bytes packet(std::size_t size, std::uint32_t protocol = 0x100) {
    Bytes p = deci4p::packet(size, 0xA000, 0x6000, protocol);
    for (std::size_t i = deci4p::kHeader; i < size; i++)
        p[i] = static_cast<std::uint8_t>(i * 7 + size);
    return p;
}

void debug_sdio_short_out() {
    Card c;
    for (std::size_t size : {16u, 0x20u, 0xE0u}) {
        c.got.clear();
        c.kit_sends(2, packet(size));
        CHECK(c.got.size() == 1 && c.got[0].first == 2 && c.got[0].second == packet(size));
        CHECK(c.read(status(2)) == 0);
    }
    CHECK(!c.diag.stopped());
}

void debug_sdio_long_out() {
    Card c;
    for (std::size_t size : {0xE1u, 0x100u, 0x130u, 0x11000u}) {
        c.got.clear();
        c.kit_sends(1, packet(size));
        CHECK(c.got.size() == 1 && c.got[0].second == packet(size));
        CHECK(c.read(status(1)) == 0 && !c.diag.stopped());
    }
}

void debug_sdio_in() {
    Card c;
    for (std::size_t size : {0x20u, 0xE0u, 0x230u, 0x11000u}) {
        c.sdio.send(3, packet(size));
        CHECK(c.read(status(3)) == (size <= 0xE0 ? 7u : 3u));
        CHECK(c.kit_receives(3) == packet(size) && c.read(status(3)) == 0);
    }
    // A second message waits until the first has been taken.
    c.sdio.send(0, packet(0x30));
    c.sdio.send(0, packet(0x40));
    CHECK(c.read(to_kit(0)) == 0x30);
    c.take_status(0, 7);
    CHECK(c.read(status(0)) == 0);
    c.write(control(0), 0x40000);
    CHECK(c.read(status(0)) == 7 && c.read(to_kit(0)) == 0x40);
    CHECK(c.kit_receives(0) == packet(0x40) && !c.diag.stopped());
}

void debug_sdio_both_ways() {
    Card c;
    const Bytes out = packet(0x250), in = packet(0x180);
    c.descriptor(0, from_kit(0), 0x250, 0);
    c.write(control(0), 2);
    c.take_status(0, 0x20000);
    c.copy_in(from_kit(0), sub(out, 0, 0x100));
    c.write(control(0), 4);
    c.sdio.send(0, in);  // in the middle of it
    CHECK(c.read(status(0)) == (0x40000u | 3u));
    c.take_status(0, 0x40000);
    c.copy_in(from_kit(0), sub(out, 0x100, 0x100));
    c.write(control(0), 4);
    CHECK(c.kit_receives(0) == in);
    c.take_status(0, 0x40000);
    c.copy_in(from_kit(0), sub(out, 0x200, 0x50));
    c.write(control(0), 4);
    c.take_status(0, 0x40000);
    CHECK(c.got.size() == 1 && c.got[0].second == out && !c.diag.stopped());
}

void debug_sdio_interrupts() {
    Card c;
    c.sdio.send(1, packet(0x20));
    c.sdio.send(2, packet(0x20));
    CHECK((c.line == std::vector<std::pair<unsigned, bool>>{{1, true}, {2, true}}) && c.read(kPending) == 6);
    c.write(status(1), 1);
    CHECK(c.line.size() == 2 && c.read(kPending) == 6);  // two of the low bits stand
    c.write(status(1), 6);
    CHECK(c.line.back() == std::pair(1u, false) && c.line.size() == 3 && c.read(kPending) == 4);
    // The bits above the low sixteen raise nothing.
    c.line.clear();
    c.kit_sends(0, packet(0x20));
    CHECK(c.line.empty());
    c.sdio.reset();
    CHECK((c.line == std::vector<std::pair<unsigned, bool>>{{2, false}}) && c.read(kPending) == 0 &&
          c.read(status(2)) == 0);
}

void debug_sdio_unknown_stops() {
    Card c;
    // Storage: the valid flag, the card's information and the windows.
    c.write(0x040, 1);
    c.sdio.write(0x400, 1, 0x20);
    c.sdio.write(0x480, 2, 0x0304);
    c.write(from_kit(3) + 0xFC, 5);
    CHECK(c.read(0x040) == 1 && c.sdio.read(0x400, 1) == 0x20 && c.sdio.read(0x481, 1) == 3 &&
          c.read(from_kit(3) + 0xFC) == 5);
    for (Addr at :
         {Addr{0}, Addr{0x44}, Addr{0x104}, Addr{0x144}, Addr{0x3FC}, Addr{0x1000}, Addr{0xFFE8}, Addr{0xFFF4}}) {
        CHECK(throws<UnmappedOffset>([&] { c.read(at); }));
        CHECK(throws<UnmappedOffset>([&] { c.write(at, 0); }));
    }
    CHECK(throws<UnmappedOffset>([&] { c.write(kPending, 0); }));
    CHECK(throws<UnmappedOffset>([&] { c.sdio.write(control(0), 1, 2); }));
    // Function 1 has two channels, and no window or register for a third.
    Card two(1, 2);
    CHECK(throws<UnmappedOffset>([&] { two.read(control(2)); }));
    CHECK(throws<UnmappedOffset>([&] { two.read(to_kit(2)); }));
    CHECK(two.read(to_kit(1)) == 0 && !two.diag.stopped() && !c.diag.stopped());

    const auto stops = [](const auto& what) {
        Card card;
        what(card);
        return card.diag.stopped() && card.diag.report().kind == "debug sdio";
    };
    CHECK(stops([](Card& k) { k.write(control(0), 1); }));
    CHECK(stops([](Card& k) { k.write(control(0), 6); }));
    CHECK(stops([](Card& k) { k.write(control(0), 4); }));        // data, and no descriptor
    CHECK(stops([](Card& k) { k.write(control(0), 0x40000); }));  // taken, and nothing sent
    CHECK(stops([](Card& k) { k.write(control(0), 0x20000); }));  // a reply, and nothing offered
    CHECK(stops([](Card& k) {
        k.descriptor(0, from_kit(0), 0x11001, 0);
        k.write(control(0), 2);
    }));
    CHECK(stops([](Card& k) {
        k.descriptor(0, from_kit(0) + 0x20, 0xE1, 2);
        k.write(control(0), 2);
    }));
    CHECK(stops([](Card& k) {
        k.descriptor(0, from_kit(0), 0x300, 4);
        k.write(control(0), 2);
    }));
    // A reply that asks for DMA towards the kit.
    CHECK(stops([](Card& k) {
        k.sdio.send(0, packet(0x200));
        k.write(to_kit(0) + 0x18, 1);
        k.write(control(0), 0x20000);
    }));
}

// The kit writes a packet in as many transfers as it likes; what is not one stops.
void debug_sdio_packets() {
    Card c;
    const Bytes p = packet(0x300);
    for (auto [at, size] : {std::pair<std::size_t, std::size_t>{0, 16}, {16, 0x200}, {0x210, 0xF0}}) {
        CHECK(c.got.empty());
        const Bytes part = Bytes(p.begin() + at, p.begin() + at + size);
        if (size <= 0xE0) {
            c.copy_in(from_kit(0) + 0x20, part);
            c.descriptor(0, from_kit(0) + 0x20, static_cast<std::uint32_t>(size), 2);
            c.write(control(0), 2);
            c.take_status(0, 0x40000);
        } else {
            c.kit_sends(0, part);
        }
    }
    CHECK(c.got.size() == 1 && c.got[0].second == p && !c.diag.stopped());
    const auto stops = [](const Bytes& message) {
        Card card;
        card.copy_in(from_kit(0) + 0x20, message);
        card.descriptor(0, from_kit(0) + 0x20, static_cast<std::uint32_t>(message.size()), 2);
        card.write(control(0), 2);
        return card.diag.stopped() && card.got.empty();
    };
    Bytes longer = packet(0x20);
    longer.resize(0x24);
    CHECK(stops(longer));
    Bytes version = packet(0x20);
    version[3] = 0x41;
    CHECK(stops(version));
    Bytes tiny = packet(0x20);
    tiny[0] = 8;
    CHECK(stops(tiny));
    CHECK(stops(Bytes{1, 2}));
}

// ---------------------------------------------------------------- the CP

constexpr std::uint32_t kClock = 1'700'000'000;
constexpr Picoseconds kMicrosecond = 1'000'000;

struct Kit {
    Diagnostics diag;
    Scheduler scheduler;
    Cp cp{CpClock{kClock}, scheduler, diag, [this] { return scheduler.now(); }};
    struct Sent {
        unsigned link, channel;
        Bytes packet;
    };
    std::vector<Sent> sent;
    int alarms = 0;
    Kit() {
        cp.send = [this](unsigned link, unsigned channel, Bytes p) { sent.push_back({link, channel, std::move(p)}); };
        cp.on_alarm_set = [this] { alarms++; };
    }
    void give(unsigned link, unsigned channel, const Bytes& p) { cp.receive(link, channel, p); }
    void wait() { scheduler.advance(100 * kMicrosecond); }
};

Bytes words(std::uint32_t protocol, std::initializer_list<std::uint32_t> list, std::uint16_t from = 0xA000,
            std::uint16_t to = 0) {
    Bytes p = deci4p::packet(deci4p::kHeader + 4 * list.size(), from, to, protocol);
    std::size_t at = deci4p::kHeader;
    for (std::uint32_t w : list) {
        wr32(p, at, w);
        at += 4;
    }
    return p;
}
// DCMP's word of type and code, then the data.
Bytes power(unsigned kind, unsigned state) { return words(0x100, {2 | 4 << 8, kind | state << 8}); }

void cp_says_down() {
    Kit k;
    k.give(0, 1, power(0xF, 1));                                // it starts
    k.give(0, 1, power(0, 2));                                  // another state of its power
    k.give(0, 1, words(0x100, {2 | 1 << 8, 0x2000, 1, 0, 0}));  // a protocol it takes
    k.wait();
    CHECK(k.sent.empty() && !k.diag.stopped());
    for (unsigned kind : {0u, 1u}) {
        k.sent.clear();
        k.give(kind, kind, power(kind, 1));
        k.scheduler.advance(99 * kMicrosecond);
        CHECK(k.sent.empty());
        k.scheduler.advance(kMicrosecond);
        CHECK(k.sent.size() == 1 && k.sent[0].link == kind && k.sent[0].channel == kind);
        const Bytes& p = k.sent[0].packet;
        CHECK(p.size() == 0x14 && deci4p::size_of(p) == 0x14 && p[3] == 0x40 && deci4p::protocol(p) == 0x100);
        CHECK(deci4p::source(p) == 0x6000 && deci4p::destination(p) == 0xA000 && rd32(p, 16) == (0u | 1u << 8));
    }
    CHECK(k.alarms == 2 && !k.diag.stopped());
}

void cp_echoes() {
    Kit k;
    Bytes echo = deci4p::packet(deci4p::kHeader + 8 + 32, 0xA000, 0x6000, 0x100);
    wr32(echo, 16, 1);
    wr32(echo, 20, 0x00050007);
    for (std::size_t i = 24; i < echo.size(); i++)
        echo[i] = static_cast<std::uint8_t>(i);
    k.give(1, 0, echo);
    k.wait();
    CHECK(k.sent.size() == 1 && k.sent[0].link == 1);
    const Bytes& p = k.sent[0].packet;
    CHECK(deci4p::source(p) == 0x6000 && deci4p::destination(p) == 0xA000 && rd32(p, 16) == (1u | 1u << 8));
    CHECK(p.size() == echo.size() && Bytes(p.begin() + 20, p.end()) == Bytes(echo.begin() + 20, echo.end()));
    CHECK(!k.diag.stopped());
}

void cp_answers_cpup() {
    Kit k;
    k.give(1, 0, words(0x3000, {0x00, 0, 41}));  // the version
    k.wait();
    CHECK(k.sent.size() == 1);
    Bytes p = k.sent[0].packet;
    CHECK(p.size() == 52 && deci4p::protocol(p) == 0x3000 && deci4p::source(p) == 0 &&
          deci4p::destination(p) == 0xA000);
    // code, the sequence number, no error; protocol, firmware 1.3.0.1, board 4, recovery and its flag
    CHECK(rd32(p, 16) == 1 && rd32(p, 20) == 0 && rd32(p, 24) == 41 && rd32(p, 28) == 0);
    CHECK(rd32(p, 32) == 0x01000700 && rd32(p, 36) == 0x01030001 && rd32(p, 40) == 4 && rd32(p, 44) == 0x01030001 &&
          rd32(p, 48) == 0);
    // The clock, with and without the difference, which is 0: it runs with the machine.
    for (std::uint32_t raw : {0u, 1u}) {
        k.scheduler.advance(2'000'000 * kMicrosecond);
        k.give(1, 0, words(0x3000, {0x10, 0, 42 + raw, raw}));
        k.wait();
        p = k.sent.back().packet;
        CHECK(p.size() == 40 && rd32(p, 16) == 0x11 && rd32(p, 24) == 42 + raw && rd32(p, 28) == 0);
        CHECK(rd32(p, 32) == kClock + 2 * (raw + 1) && rd32(p, 36) == 0);
    }
    CHECK(k.sent.size() == 3 && !k.diag.stopped());
}

// The user's time is kept as a difference to the clock's own; or the clock itself is set.
void cp_clock_set() {
    Kit k;
    const auto ask = [&](std::initializer_list<std::uint32_t> list) {
        k.give(1, 0, words(0x3000, list));
        k.wait();
        return k.sent.back().packet;
    };
    const auto with_and_without = [&](std::uint32_t with, std::uint32_t without) {
        CHECK(rd32(ask({0x10, 0, 1, 0}), 32) == with && rd32(ask({0x10, 0, 2, 1}), 32) == without);
    };
    k.scheduler.advance(5'000'000 * kMicrosecond);
    Bytes p = ask({0x12, 0, 7, 0, kClock + 105, 0});
    CHECK(p.size() == 32 && rd32(p, 16) == 0x13 && rd32(p, 24) == 7 && rd32(p, 28) == 0);
    with_and_without(kClock + 105, kClock + 5);
    CHECK(k.cp.clock().seconds == kClock && k.cp.clock().difference == 100);  // as they were when the machine began
    ask({0x12, 0, 8, 0, 0, 0});                                               // no time: nothing is set
    with_and_without(kClock + 105, kClock + 5);
    k.scheduler.advance(1'000'000 * kMicrosecond);
    ask({0x12, 0, 9, 1, kClock - 50, 0});  // the clock itself: the difference goes
    with_and_without(kClock - 50, kClock - 50);
    CHECK(k.cp.clock().seconds == kClock - 56 && k.cp.clock().difference == 0 && !k.diag.stopped());
    const std::size_t sent = k.sent.size();
    k.give(1, 0, words(0x3000, {0x12, 0, 10, 2, 0, 0, 0xABCDEF01, 0, 0, 0, 0}));  // with a key
    k.wait();
    CHECK(k.diag.stopped() && k.sent.size() == sent && k.diag.report().detail.find("key") != std::string::npos);
    CHECK(k.diag.report().detail.find("abcdef01") == std::string::npos);
}

// What the updater orders of the kit's power: hold it, let it go, off, off and on again.
void cp_switches_power() {
    Kit k;
    std::vector<bool> went;
    k.cp.on_power = [&](bool restart) {
        CHECK(!k.sent.empty() && rd32(k.sent.back().packet, 16) == 0x0F);  // the kit has its answer first
        went.push_back(restart);
    };
    const auto order = [&](std::uint32_t what) {
        k.give(1, 0, words(0x3000, {0x0E, 0, 60 + what, what}));
        k.wait();
        const Bytes& p = k.sent.back().packet;
        CHECK(p.size() == 32 && rd32(p, 16) == 0x0F && rd32(p, 24) == 60 + what && rd32(p, 28) == 0);
        k.wait();
    };
    CHECK(!k.cp.holds_power());
    order(0);
    CHECK(k.cp.holds_power());
    order(1);
    CHECK(!k.cp.holds_power());
    order(0);
    order(6);
    order(5);
    CHECK(went.empty() && k.sent.size() == 5);
    order(4);  // it goes although the power is held: the updater does not let go of it first
    CHECK(went == std::vector<bool>{true} && !k.cp.holds_power());
    order(2);
    CHECK((went == std::vector<bool>{true, false}) && !k.diag.stopped());
    k.give(1, 0, words(0x3000, {0x0E, 0, 1, 3}));
    k.wait();
    CHECK(k.diag.stopped() && k.diag.report().detail.find("order 3") != std::string::npos);
}

// The kit brings the CP a program of its own. It is taken in pieces, and with the last order the CP installs it:
// the kit goes off for that, and comes on again if it said so before.
void cp_takes_its_update() {
    const Bytes program = [] {
        Bytes b(0x10000 + 0x123);
        for (std::size_t i = 0; i < b.size(); i++)
            b[i] = static_cast<std::uint8_t>(i * 7);
        return b;
    }();
    const auto size = static_cast<std::uint32_t>(program.size());
    struct Updated : Kit {
        std::vector<bool> went;
        std::uint32_t context = 0;
        Updated() {
            cp.on_power = [this](bool restart) { went.push_back(restart); };
        }
        std::vector<std::uint32_t> ask(const Bytes& p) {  // the words behind the sequence number
            const std::size_t before = sent.size();
            give(1, 0, p);
            wait();
            if (diag.stopped())
                return {};
            CHECK(sent.size() == before + 1 && rd32(sent.back().packet, 16) == rd32(p, 16) + 1);
            std::vector<std::uint32_t> out;
            for (std::size_t at = 28; at < sent.back().packet.size(); at += 4)
                out.push_back(rd32(sent.back().packet, at));
            wait();
            return out;
        }
        std::vector<std::uint32_t> ask(std::initializer_list<std::uint32_t> list) { return ask(words(0x3000, list)); }
        std::vector<std::uint32_t> piece(ByteSpan data, std::uint32_t offset) {
            Bytes p = words(0x3000, {0x04, 0, 3, context, offset, static_cast<std::uint32_t>(data.size())});
            p.insert(p.end(), data.begin(), data.end());
            wr32(p, 0, static_cast<std::uint32_t>(p.size()) | (rd32(p, 0) & 0xFF000000));
            return ask(p);
        }
        void begin(std::uint32_t version, std::uint32_t bytes) {
            const auto a = ask({0x02, 0, 1, version, bytes, 0});
            CHECK(a.size() == 2 && a[0] == 0 && a[1] != 0);
            context = a[1];
        }
    };
    for (const bool restart : {true, false}) {
        Updated k;
        k.begin(0x01040002, size);
        CHECK(k.piece(sub(program, 0, 0x10000), 0) == std::vector<std::uint32_t>{0});
        CHECK(k.piece(sub(program, 0x10000, 0x123), 0x10000) == std::vector<std::uint32_t>{0});
        CHECK(k.ask({0x08, 0, 1, k.context}) == std::vector<std::uint32_t>{0});
        CHECK((k.ask({0x0A, 0, 1, k.context}) == std::vector<std::uint32_t>{0, 0, 100, 0}));
        CHECK(k.ask({0x00, 0, 1})[2] == 0x01030001);  // it still is what it was
        if (restart)
            k.ask({0x0E, 0, 1, 5});
        k.ask({0x0E, 0, 1, 6});
        CHECK(k.went.empty());
        CHECK(k.ask({0x0C, 0, 1, k.context}) == std::vector<std::uint32_t>{0});
        CHECK(k.went == std::vector<bool>{restart} && !k.diag.stopped() && k.cp.firmware() == 0x01040002);
    }
    // Which one it has goes on to the next machine.
    Scheduler scheduler;
    Diagnostics diag;
    CHECK(Cp(CpClock{}, scheduler, diag, [] { return Picoseconds{0}; }, 0x01040002).firmware() == 0x01040002);
    // Given up: the next one may begin.
    Updated k;
    k.begin(0x01040002, size);
    k.piece(sub(program, 0, 0x10000), 0);
    CHECK(k.ask({0x06, 0, 1, k.context}) == std::vector<std::uint32_t>{0});
    k.begin(0x01040003, 4);
    CHECK(k.cp.firmware() == 0x01030001 && !k.diag.stopped());
    // What the updater never does has no answer here.
    const auto stops = [&](auto&& what) {
        Updated other;
        other.begin(0x01040002, size);
        what(other);
        return other.diag.stopped() && other.diag.report().kind == "unknown cp message";
    };
    CHECK(stops([&](Updated& u) { u.piece(sub(program, 0, 16), 16); }));  // a hole
    CHECK(stops([&](Updated& u) { u.ask({0x08, 0, 1, u.context}); }));    // not all of it
    CHECK(stops([&](Updated& u) { u.ask({0x0C, 0, 1, u.context}); }));    // nor asked to look at it
    CHECK(stops([&](Updated& u) {
        u.context++;
        u.piece(sub(program, 0, 16), 0);
    }));                                                                       // another one's
    CHECK(stops([&](Updated& u) { u.ask({0x04, 0, 1, u.context, 0, 16}); }));  // no data in it
}

void cp_unknown_cpup_stops() {
    for (std::uint32_t code : {0x02u, 0x0Eu, 0x14u, 0x16u, 0x100u}) {
        Kit k;
        k.give(1, 0, words(0x3000, {code, 0, 1, code == 0x0E ? 7u : 0u}));
        k.wait();
        CHECK(k.diag.stopped() && k.diag.report().kind == "unknown cp message" && k.sent.empty());
    }
}

void cp_takes_notices() {
    Kit k;
    k.give(1, 0, words(0x2000, {6 | 1 << 8, 0, 0}));  // TSMP: a notice
    for (unsigned core = 0; core < 4; core++)
        k.give(0, core, words(0x90030080 + core, {1, 2}));
    k.wait();
    CHECK(k.sent.empty() && !k.diag.stopped());
    const auto stops = [](const Bytes& p) {
        Kit other;
        other.give(1, 0, p);
        other.wait();
        return other.diag.stopped() && other.diag.report().kind == "unknown cp message" && other.sent.empty();
    };
    CHECK(stops(words(0x2000, {5 | 1 << 8, 0, 0})));
    CHECK(stops(words(0x4000, {0})));
    CHECK(stops(words(0x90030084, {0})));
    CHECK(stops(words(0x100, {3 | 2 << 8, 0})));  // DCMP: an error about what it was sent
    CHECK(stops(words(0x100, {0})));
    CHECK(stops(words(0x100, {})));
}

// ---------------------------------------------------------------- the CP with a PC

// DCMP's notice about a protocol: its number, two versions, the port, and whether it is there.
Bytes notice(std::uint32_t protocol, bool there) {
    return words(0x100, {2 | 1 << 8, protocol, 0x01000004, 0x00020001, 0xA000, there ? 3u : 0u}, 0xA000, 0x4000);
}
Bytes start(std::uint32_t protocol) { return words(0x100, {0 | 4 << 8, protocol}, 0x4000, 0x8000); }
Bytes connection(bool up) { return words(0x100, {up ? 0u : 1u << 8}, 0x6000, 0xA000); }

struct KitWithPc : Kit {
    std::vector<Bytes> at_pc;
    KitWithPc() {
        cp.to_pc = [this](ByteSpan p) { at_pc.emplace_back(p.begin(), p.end()); };
    }
};

// The kit sleeps only once its links are down, and asks for them again when it wakes.
void cp_kit_sleeps() {
    for (bool pc : {false, true}) {
        KitWithPc k;
        k.give(1, 0, power(0, 1));
        k.cp.pc(pc);
        k.wait();
        k.sent.clear();
        for (unsigned kind : {0x80u, 0x81u}) {  // it is going to, and that it cannot after all
            k.give(1, 0, power(kind, 0));
            k.give(1, 0, power(kind, 3));
        }
        k.give(1, 0, power(0x8E, 1));
        k.wait();
        CHECK(k.sent.empty());
        for (unsigned kind : {0x8Eu, 0x8Fu}) {
            k.give(0, 0, power(kind, 0));
            k.give(1, 0, power(kind, 0));
            k.wait();
            CHECK(k.sent.size() == 2 && k.sent[0].link == 0 && k.sent[1].link == 1 &&
                  k.sent[1].packet == connection(false));
            CHECK(k.sent[0].packet == connection(false));
            // A PC that comes or goes meanwhile is nothing a sleeping kit hears of.
            k.sent.clear();
            k.cp.pc(!pc);
            k.cp.pc(pc);
            k.wait();
            CHECK(k.sent.empty());
            // It wakes: link by link it says so.
            k.give(0, 0, power(0xE, 1));
            k.wait();
            CHECK(k.sent.size() == 1 && k.sent[0].link == 0 &&
                  k.sent[0].packet == connection(true));  // the kernel's always is
            k.give(1, 0, power(0xE, 1));
            k.wait();
            CHECK(k.sent.size() == 2 && k.sent[1].link == 1 && k.sent[1].packet == connection(pc));
            k.sent.clear();
        }
        CHECK(!k.diag.stopped());
    }
}

void cp_says_up() {
    KitWithPc k;
    k.give(1, 0, power(0, 1));
    k.give(0, 2, notice(0x90030082, true));
    k.wait();
    CHECK(k.sent.size() == 1 && k.sent[0].packet == connection(false) && k.at_pc.empty());
    k.sent.clear();
    // A PC comes: each link that was ready hears of it, and the PC of what the kit speaks.
    k.cp.pc(true);
    k.wait();
    CHECK(k.sent.size() == 1 && k.sent[0].link == 1 && k.sent[0].channel == 0 && k.sent[0].packet == connection(true));
    CHECK(k.at_pc.size() == 1 && k.at_pc[0] == notice(0x90030082, true));
    k.sent.clear();
    k.give(0, 1, power(1, 1));  // a link that is ready only now; the PC reads of it as well
    k.wait();
    CHECK(k.sent.size() == 1 && k.sent[0].link == 0 && k.sent[0].channel == 1 && k.sent[0].packet == connection(true));
    k.sent.clear();
    k.cp.pc(false);
    k.wait();
    CHECK(k.sent.size() == 2 && k.sent[0].packet == connection(false) && k.sent[1].packet == connection(false));
    k.sent.clear();
    k.at_pc.clear();
    // What was on its way to the PC is no reason to stop, and nobody gets it.
    k.give(1, 0, words(0x80030000, {1}));
    k.give(1, 0, words(0x100, {3 | 2 << 8, 0}));
    k.wait();
    CHECK(k.sent.empty() && k.at_pc.empty() && !k.diag.stopped());
}

// A PC that comes is told of at once on each link that is there, whether the kit has said yet that
// it is ready or not. The kernel's own count as up without.
void cp_up_before_ready() {
    KitWithPc k;
    k.give(0, 1, power(0xF, 1));
    k.give(1, 0, power(0xF, 1));
    k.give(1, 0, power(0, 2));
    k.cp.pc(true);
    k.wait();
    CHECK(k.sent.size() == 1 && k.sent[0].link == 1 && k.sent[0].channel == 0 && k.sent[0].packet == connection(true));
    k.cp.pc(false);
    k.wait();
    CHECK(k.sent.size() == 2 && k.sent[1].packet == connection(false));
    // It was there before the kit: the kit hears of it when it is ready.
    KitWithPc later;
    later.cp.pc(true);
    later.give(1, 0, power(0xF, 1));
    later.wait();
    CHECK(later.sent.empty());
    later.give(1, 0, power(0, 1));
    later.wait();
    CHECK(later.sent.size() == 1 && later.sent[0].packet == connection(true) && !later.diag.stopped());
}

void cp_passes_packets() {
    KitWithPc k;
    k.give(1, 0, power(0, 1));
    k.cp.pc(true);
    k.give(1, 0, notice(0x24000, true));
    k.give(1, 1, notice(0x11100, true));
    k.give(1, 1, words(0x100, {2 | 2 << 8, 0x11100, 0x11000}, 0xA000, 0x4000));  // its second number
    k.give(1, 0, words(0x80030000, {7, 8}));
    k.give(1, 0, words(0x3000, {0x10, 0, 0, 0}));  // for the CP itself, still
    k.wait();
    CHECK(k.at_pc.size() == 4 && k.at_pc[1] == notice(0x11100, true) && k.at_pc[3] == words(0x80030000, {7, 8}));
    CHECK(k.sent.size() == 3 && k.sent[0].packet == connection(false) && k.sent[1].packet == connection(true) &&
          deci4p::protocol(k.sent[2].packet) == 0x3000);
    k.sent.clear();
    k.at_pc.clear();
    // From the PC, by protocol; a start goes to the protocol it names.
    const Bytes load = words(0x24000, {1, 2, 3}, 0x4000, 0x8000), file = words(0x11000, {4}, 0x4000, 0x8000);
    for (const Bytes& p : {load, file, start(0x11100)})
        k.cp.from_pc(p);
    CHECK(k.sent.empty());  // not at once
    k.wait();
    CHECK(k.sent.size() == 3 && k.at_pc.empty());
    CHECK(k.sent[0].link == 1 && k.sent[0].channel == 0 && k.sent[0].packet == load);
    CHECK(k.sent[1].channel == 1 && k.sent[1].packet == file);
    CHECK(k.sent[2].channel == 1 && k.sent[2].packet == words(0x100, {0 | 4 << 8, 0x11100}, 0x6000, 0x8000));
    k.sent.clear();
    // An echo is the CP's to answer.
    Bytes echo = deci4p::packet(56, 0x4000, 0x6000, 0x100);
    wr32(echo, 16, 1);
    wr32(echo, 20, 0x00050007);
    k.cp.from_pc(echo);
    CHECK(k.at_pc.size() == 1 && k.at_pc[0].size() == 56 && k.at_pc[0][17] == 1 && rd32(k.at_pc[0], 20) == 0x00050007);
    k.at_pc.clear();
    // What nobody takes comes back behind an error, also when the protocol has gone.
    k.give(1, 0, notice(0x24000, false));
    k.give(1, 0, notice(0x3000, true));  // the CP's own, which no PC may speak for it
    k.at_pc.clear();
    k.cp.from_pc(load);
    k.cp.from_pc(start(0x20000));
    k.cp.from_pc(words(0x3000, {0x10, 0, 0, 0}, 0x4000, 0x6000));
    k.wait();
    CHECK(k.sent.empty() && k.at_pc.size() == 3 && !k.diag.stopped());
    const Bytes& error = k.at_pc[0];
    CHECK(error.size() == 20 + load.size() && deci4p::size_of(error) == error.size() &&
          deci4p::protocol(error) == 0x100);
    CHECK(deci4p::source(error) == 0x8000 && deci4p::destination(error) == 0x4000 && error[16] == 3 && error[17] == 2);
    CHECK(Bytes(error.begin() + 20, error.end()) == load);
    Bytes longest = deci4p::packet(deci4p::kLargest, 0x4000, 0x8000, 0x24000);
    k.cp.from_pc(longest);
    CHECK(k.at_pc.back().size() == deci4p::kLargest);
}

// A start order has no answer. The kit repeats its notices when the connection comes up, and only
// those show what was started before; an order for a repeated notice counts.
void deci4p_starter() {
    deci4p::Starter s(0x24000);
    const auto state = [](std::uint32_t protocol, std::uint32_t bits) {
        Bytes n = notice(protocol, true);
        wr32(n, 36, bits);
        return n;
    };
    const Bytes order = start(0x24000);
    CHECK(!s.packet(state(0x11100, 3)) && !s.packet(words(0x24000, {1})) && !s.started());
    CHECK(s.packet(state(0x24000, 1)) == order && !s.started());  // the kit is still starting
    CHECK(!s.packet(state(0x24000, 3)) && s.started());           // and is up: the order was heard
    CHECK(!s.packet(state(0x24000, 0)) && !s.started());          // the protocol has gone
    CHECK(s.packet(state(0x24000, 5)) == order && !s.started());  // it was up before the PC came
    CHECK(s.packet(state(0x24000, 1)) == order && s.started());
    CHECK(!s.packet(power(0, 1)) && s.started());
    CHECK(!s.packet(power(0xF, 1)) && !s.started());  // another start of the kit
    CHECK(s.packet(state(0x24000, 1)) == order && !s.started());
}

// ---------------------------------------------------------------- a PC with a controller

struct KitWithController : Kit {
    std::vector<std::string> said;
    PcController pc{[this](const std::string& line) { said.push_back(line); }};
    bool answers = true;
    std::uint32_t result = 0;
    unsigned starts = 0, ups = 0;
    KitWithController() { pc.attached(cp, scheduler); }
    ~KitWithController() { pc.detached(); }
    bool runs = false;
    void tells() {
        Bytes n = notice(0x2C000, true);
        wr32(n, 36, runs ? 3 : 1);
        give(1, 0, n);
    }
    void ready() {
        give(1, 0, power(0, 1));
        tells();
    }
    // What has gone to the controller's protocol in the time that follows. As the kit does, it
    // starts on the order to, repeats its notice when the connection comes up, and has an answer for each request, with
    // the request's number.
    std::vector<Bytes> presses(unsigned ms = 40) {
        std::vector<Bytes> out;
        for (unsigned i = 0; i < ms; i++) {
            scheduler.advance(1'000 * kMicrosecond);
            for (const Sent& s : std::exchange(sent, {})) {
                if (s.packet == words(0x100, {0 | 4 << 8, 0x2C000}, 0x6000, 0x8000)) {
                    starts++;
                    runs = true;
                } else if (s.packet == connection(true)) {
                    ups++;
                    tells();
                } else if (deci4p::protocol(s.packet) == 0x2C000) {
                    out.push_back(s.packet);
                    if (answers)
                        give(1, 0, words(0x2C000, {12u | 0x11u << 16, rd32(s.packet, 20), result}));
                }
            }
        }
        return out;
    }
};

// A press: length and code, a number, port 0, 16 bytes with the buttons and the sticks, these twice.
bool is_press(const Bytes& p, std::uint32_t buttons, std::uint32_t sticks) {
    return p.size() == 44 && deci4p::size_of(p) == 44 && deci4p::source(p) == 0x4000 &&
           deci4p::destination(p) == 0x8000 && rd32(p, 16) == (28u | 0x10u << 16) && rd32(p, 24) == 0 &&
           rd32(p, 28) == 16 && rd32(p, 32) == buttons && rd32(p, 36) == sticks && rd32(p, 40) == sticks;
}
Controls holding(std::uint32_t buttons) {
    Controls c;
    c.buttons = buttons;
    return c;
}

void pc_controller_presses() {
    KitWithController k;
    k.give(1, 0, power(0xF, 1));  // it starts, and may be long about it
    CHECK(k.presses().empty() && k.starts == 0);
    k.tells();
    CHECK(k.presses().empty() && k.starts == 2 && k.ups == 1);  // nothing is held, and nothing said
    Controls held = holding(button::ps | button::cross);
    held.sticks = {0x01, 0x80, 0xFF, 0x40};
    k.pc.controls(held);
    CHECK(k.sent.empty());  // not at once
    std::vector<Bytes> got = k.presses();
    CHECK(got.size() == 1 && is_press(got[0], 0x14000, 0x40FF8001));
    const std::uint32_t number = rd32(got[0], 20);
    CHECK(k.presses().empty());  // once is enough
    held.usb_cable = true;       // nothing of a controller's
    k.pc.controls(held);
    CHECK(k.presses().empty());
    k.pc.controls({});
    got = k.presses();
    CHECK(got.size() == 1 && is_press(got[0], 0, 0x80808080) && rd32(got[0], 20) != number);
    k.pc.controls(holding(button::power));  // the console's own
    CHECK(k.presses().empty() && k.said.empty() && k.starts == 2 && !k.diag.stopped());
}

// The kit lets go of what it hears nothing more about for a minute.
void pc_controller_holds() {
    KitWithController k;
    k.ready();
    k.pc.controls(holding(button::up));
    CHECK(k.presses().size() == 1);
    CHECK(k.presses(50'000).size() == 1);
    k.pc.controls({});
    CHECK(k.presses().size() == 1);
    CHECK(k.presses(70'000).empty());
}

// The kit has room for one request, and refuses the next one until its answer has gone.
void pc_controller_one_at_a_time() {
    KitWithController k;
    k.ready();
    (void)k.presses();
    k.answers = false;
    k.pc.controls(holding(button::up));
    std::vector<Bytes> got = k.presses(500);
    CHECK(got.size() == 1 && is_press(got[0], 0x10, 0x80808080));
    k.pc.controls(holding(button::down));  // meanwhile
    CHECK(k.presses(100).empty());
    k.answers = true;
    k.give(1, 0, words(0x2C000, {12u | 0x11u << 16, rd32(got[0], 20), 0}));
    got = k.presses();
    CHECK(got.size() == 1 && is_press(got[0], 0x40, 0x80808080));
    // Refused all the same: it comes again.
    k.answers = false;
    k.pc.controls({});
    got = k.presses();
    CHECK(got.size() == 1);
    Bytes error = words(0x100, {3 | 3 << 8}, 0x8000, 0x4000);
    error.insert(error.end(), got[0].begin(), got[0].end());
    wr32(error, 0, static_cast<std::uint32_t>(error.size()) | 0x40000000);
    k.answers = true;
    k.give(1, 0, error);
    CHECK(k.presses().size() == 1);
    CHECK(k.presses().empty());
    // And so does what has no answer for a second.
    k.answers = false;
    k.pc.controls(holding(button::left));
    CHECK(k.presses(900).size() == 1);
    k.answers = true;
    CHECK(k.presses(200).size() == 1 && k.presses().empty());
}

void pc_controller_waits() {
    KitWithController k;
    k.pc.controls(holding(button::start));
    CHECK(k.presses().empty());  // the kit has not started yet
    k.ready();
    CHECK(k.presses().size() == 1);
    // It sleeps, and hears of it when it is awake.
    k.give(1, 0, power(0x8F, 0));
    k.pc.controls({});
    CHECK(k.presses().empty());
    k.give(1, 0, power(0xE, 1));
    std::vector<Bytes> got = k.presses();
    CHECK(got.size() == 1 && is_press(got[0], 0, 0x80808080));
    // What was pressed and let go meanwhile does not count.
    k.give(1, 0, power(0x8F, 0));
    k.pc.controls(holding(button::start));
    CHECK(k.presses(100).empty());
    k.pc.controls({});
    k.give(1, 0, power(0xE, 1));
    CHECK(k.presses().empty());
    // The protocol is stopped: it is started anew.
    k.runs = false;
    k.starts = 0;
    k.tells();
    k.pc.controls(holding(button::start));
    CHECK(k.presses().size() == 1 && k.starts == 1);
    // Another machine: it is told anew what is held.
    k.pc.detached();
    KitWithController other;
    other.pc.detached();
    k.pc.attached(other.cp, other.scheduler);
    CHECK(other.presses().empty());
    other.ready();
    CHECK(other.presses().size() == 1);
    k.pc.detached();
    // One that sleeps goes on with another communication processor, which has heard no notices. The kit
    // still knows what was started, and says so when the connection is up.
    KitWithController woken;
    woken.runs = true;
    woken.pc.controls(holding(button::start));
    CHECK(woken.presses().empty());
    woken.give(1, 0, power(0xE, 1));
    CHECK(woken.presses().size() == 1 && woken.ups == 1 && woken.starts == 0);
}

void pc_controller_refused() {
    KitWithController k;
    k.ready();
    k.result = 7;
    k.pc.controls(holding(button::left));
    CHECK(k.presses().size() == 1 && k.presses().empty());  // it is not asked again
    CHECK(k.said.size() == 1 && k.said[0].find("error 0x7") != std::string::npos);
}

// ---------------------------------------------------------------- the port for the PC

void kit_packets_split() {
    Bytes buffer;
    CHECK(!deci4p::take_packet(buffer));
    const Bytes a = packet(0x30), b = packet(0x11000);
    buffer = a;
    buffer.insert(buffer.end(), b.begin(), b.end() - 1);
    CHECK(deci4p::take_packet(buffer) == a && !deci4p::take_packet(buffer) && buffer.size() == b.size() - 1);
    buffer.push_back(b.back());
    CHECK(deci4p::take_packet(buffer) == b && buffer.empty());
    const auto bad = [](std::uint32_t first) {
        Bytes p(16);
        wr32(p, 0, first);
        return throws<FormatError>([&] { (void)deci4p::take_packet(p); });
    };
    CHECK(bad(0x4000000F) && bad(0x40011001) && bad(0x41000010) && !bad(0x40000010));
}

struct PortWorld {
    std::vector<std::string> said;
    KitPort port{0, [this](const std::string& line) { said.push_back(line); }};
    std::unique_ptr<KitWithPc> kit;
    void switch_on() {
        port.detached();
        kit = std::make_unique<KitWithPc>();
        port.attached(kit->cp, kit->scheduler);
    }
    template <typename F>
    void until(F&& done) {
        for (int i = 0; i < 5000; i++) {
            kit->scheduler.advance(1'000 * kMicrosecond);
            if (done())
                return;
            std::this_thread::sleep_for(std::chrono::milliseconds(1));
        }
        throw TestFailure("the port did nothing in 5 s");
    }
    NetStream connect() {
        NetStream pc = NetStream::connect_loopback(port.port());
        until([&] { return pc.state() == NetStream::State::Open; });
        return pc;
    }
    Bytes read(NetStream& pc, std::size_t size) {
        Bytes in;
        until([&] {
            pc.receive(in, size - in.size());
            return in.size() == size;
        });
        return in;
    }
    bool ends(NetStream& pc) {
        Bytes rest;
        until([&] {
            pc.receive(rest, 65536);
            return pc.state() == NetStream::State::Closed;
        });
        return true;
    }
};

void kit_port_local_only() {
    PortWorld w;
    CHECK(w.port.port() != 0);
    CHECK(throws<std::runtime_error>([&] { KitPort second(w.port.port(), [](const std::string&) {}); }));
    w.switch_on();
    w.kit->give(1, 0, power(0, 1));
    w.kit->wait();
    w.kit->sent.clear();
    NetStream pc = w.connect();
    w.until([&] { return !w.kit->sent.empty(); });
    CHECK(w.kit->sent[0].packet == connection(true));
    // One PC at a time: the second is sent away, and the first does not notice.
    NetStream other = NetStream::connect_loopback(w.port.port());
    CHECK(w.ends(other) && pc.state() == NetStream::State::Open && w.kit->sent.size() == 1);
    pc.close();
    w.until([&] { return w.kit->sent.size() == 2; });
    CHECK(w.kit->sent[1].packet == connection(false));
    NetStream third = w.connect();
    w.until([&] { return w.kit->sent.size() == 3; });
    CHECK(w.kit->sent[2].packet == connection(true));
    // One that leaves and is back before the port has looked.
    third.close();
    NetStream back = NetStream::connect_loopback(w.port.port());
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    w.until([&] { return w.kit->sent.size() == 5; });
    CHECK(w.kit->sent[3].packet == connection(false) && w.kit->sent[4].packet == connection(true));
    CHECK(back.state() == NetStream::State::Open);
}

void kit_port_connects() {
    PortWorld w;
    w.switch_on();
    w.kit->give(1, 0, power(0, 1));
    w.kit->give(1, 0, notice(0x24000, true));
    NetStream pc = w.connect();
    const Bytes hello = notice(0x24000, true);
    CHECK(w.read(pc, hello.size()) == hello);
    w.kit->wait();
    w.kit->sent.clear();
    // Many packets at once, whole at the other end and in order; the CP takes no more than it can pass on.
    Bytes all;
    for (unsigned n = 0; n < 40; n++) {
        const Bytes p = words(0x24000, {n}, 0x4000, 0x8000);
        all.insert(all.end(), p.begin(), p.end());
    }
    std::size_t waiting = 100;
    w.kit->cp.waiting = [&] { return waiting; };
    CHECK(pc.send(all) == all.size());
    for (int i = 0; i < 20; i++)
        w.kit->scheduler.advance(1'000 * kMicrosecond);
    CHECK(w.kit->sent.empty());
    waiting = 0;
    w.until([&] { return w.kit->sent.size() == 40; });
    for (unsigned n = 0; n < 40; n++)
        CHECK(rd32(w.kit->sent[n].packet, 16) == n);
    // The kit's own, a long one.
    const Bytes text = packet(0x11000, 0x80030000);
    w.kit->give(1, 0, text);
    CHECK(w.read(pc, text.size()) == text);
    // The kit starts again: the PC stays, and hears of the new kit's protocols.
    w.switch_on();
    w.kit->give(1, 0, power(0, 1));
    w.kit->give(1, 0, notice(0x11100, true));
    w.kit->wait();
    CHECK(w.kit->sent.size() == 1 && w.kit->sent[0].packet == connection(true));
    const Bytes ready = power(0, 1), again = notice(0x11100, true);
    CHECK(w.read(pc, ready.size()) == ready && w.read(pc, again.size()) == again);
}

void kit_port_bad_packet() {
    PortWorld w;
    w.switch_on();
    w.kit->give(1, 0, power(0, 1));
    NetStream pc = w.connect();
    w.until([&] { return w.kit->sent.size() >= 1 && w.kit->sent.back().packet == connection(true); });
    const std::size_t said = w.said.size();
    pc.send(hex("0000000000000000000000000000000000"));
    CHECK(w.ends(pc) && w.said.size() == said + 1);
    w.until([&] { return w.kit->sent.back().packet == connection(false); });
    // One that goes in the middle of a packet.
    NetStream next = w.connect();
    w.until([&] { return w.kit->sent.back().packet == connection(true); });
    next.send(hex("3000004000"));
    next.close();
    w.until([&] { return w.kit->sent.back().packet == connection(false); });
    CHECK(!w.kit->diag.stopped());
}

// A text packet: port, kind, process, thread, tag, time, length, text.
Bytes text_packet(std::uint32_t protocol, std::uint16_t port, std::uint8_t kind, std::uint32_t process,
                  const std::string& text) {
    Bytes p = deci4p::packet(44 + text.size(), 0xA000, 0x4000, protocol);
    wr32(p, 16, port | std::uint32_t{kind} << 16);
    wr32(p, 20, process);
    wr32(p, 40, static_cast<std::uint32_t>(text.size()));
    std::copy(text.begin(), text.end(), p.begin() + 44);
    return p;
}

void kit_tool_text() {
    std::vector<std::string> lines;
    KitText text([&](const std::string& line) { lines.push_back(line); });
    text.packet(text_packet(0x90030080, 0x8000, 0, 0, "one\ntw"));
    text.packet(text_packet(0x90030081, 0x8000, 0, 0, "other\r\n"));
    text.packet(text_packet(0x90030080, 0x8000, 0, 0, "o\n"));
    CHECK((lines == std::vector<std::string>{"[kernel 0] one", "[kernel 1] other", "[kernel 0] two"}));
    lines.clear();
    text.packet(text_packet(0x80030000, 0x1000, 0, 0x10005, "hello\n"));
    text.packet(text_packet(0x80030002, 0x1000, 0, 0x10005, "error\n"));
    text.packet(text_packet(0x80030000, 0x8000, 0, 0x10005, "driver\n"));
    text.packet(text_packet(0x900300C0, 0x8000, 0, 0, "secure\n"));
    CHECK((lines == std::vector<std::string>{"[process 10005] hello", "[process 10005 tty2] error", "[kernel] driver",
                                             "[secure] secure"}));
    lines.clear();
    // Nothing that could command a terminal; the end of a process gives out what it has left.
    text.packet(text_packet(0x80030000, 0x1000, 0, 0x10005, "a\x1b[2J\tb\x07"));
    CHECK(lines.empty());
    text.packet(text_packet(0x80030000, 0x1000, 2, 0x10005, ""));
    CHECK((lines == std::vector<std::string>{"[process 10005] a\\x1B[2J\tb\\x07", "[process 10005] has ended"}));
    lines.clear();
    text.packet(text_packet(0x80030000, 0x1000, 0, 0x10007, "prompt> "));
    text.flush();
    text.flush();
    CHECK((lines == std::vector<std::string>{"[process 10007] prompt> "}));
    lines.clear();
    text.packet(text_packet(0x80030000, 0x1000, 0, 0x10007,
                            std::string(5000, 'x')));  // no end of line: it does not wait for ever
    CHECK(!lines.empty());
    lines.clear();
    text.flush();
    lines.clear();
    // Other packets, an acknowledgement, and lengths that are not true.
    text.packet(packet(0x100, 0x24000));
    text.packet(text_packet(0x80030000, 0x1000, 1, 0x10005, "no\n"));
    text.packet(sub(text_packet(0x80030000, 0x1000, 0, 0x10005, "no\n"), 0, 30));
    Bytes lies = text_packet(0x80030000, 0x1000, 0, 0x10005, "yes\n");
    wr32(lies, 40, 0xFFFFFFFF);
    text.packet(lies);
    CHECK((lines == std::vector<std::string>{"[process 10005] yes"}));
}

// The text of programs comes only once the PC has started it.
void kit_tool_starts_text() {
    const auto state = [](std::uint32_t protocol, std::uint32_t bits) {
        Bytes p = notice(protocol, true);
        p[36] = static_cast<std::uint8_t>(bits);
        return p;
    };
    CHECK(start_text(state(0x80030000, 1)) == start(0x80030000) &&
          start_text(state(0x80030007, 1)) == start(0x80030007));
    CHECK(start_text(state(0x90030081, 5)) == start(0x90030081) &&
          start_text(state(0x900300C0, 1)) == start(0x900300C0));
    for (const Bytes& p : {state(0x80030000, 3), state(0x80030000, 0), state(0x80030008, 1), state(0x24000, 1),
                           power(0, 1), text_packet(0x80030000, 0x1000, 0, 1, "text")})
        CHECK(!start_text(p));
}

// ---------------------------------------------------------------- DMA to the block

void dmac_to_debug_sdio() {
    Diagnostics diag;
    Bus bus;
    Scheduler scheduler;
    const auto ram = std::make_shared<Ram>(0x10000);
    bus.map_ram(0x1000'0000, ram, 0, 0x10000, "ram");
    Dmac dmac(6, bus, diag, scheduler, [] { return Picoseconds{0}; });
    Card c(1, 2);
    dmac.on_fifo_write = [&c](Addr at, ByteSpan data) { return at == 0xE581'0000 && (c.sdio.fifo_write(data), true); };

    const Bytes message = packet(0x1030, 0x2000);
    CHECK(bus.write_block(0x1000'0000, message));
    c.descriptor(0, 0, 0x1030, 1);
    c.write(control(0), 2);
    c.take_status(0, 0x20000);
    c.write(control(0), 4);
    CHECK(c.read(control(0)) == 4 && c.got.empty());  // until the card has it all
    // Two tags, as the driver makes them: the whole blocks, and one for the rest.
    constexpr std::uint32_t kFixed = 0x4000'0000, kCommand = 0x0010'0000, kBlock = 64 << 16;
    const auto tag = [&](Addr at, std::uint32_t src, std::uint32_t length, std::uint32_t command, std::uint32_t next) {
        const std::uint32_t all[8] = {src, 0xE581'0000, length | kFixed, command, 0, 0, kBlock, next};
        for (unsigned n = 0; n < 8; n++)
            CHECK(bus.write(at + 4 * n, 4, all[n]));
    };
    tag(0x1000'8000, 0x1000'0000, 0x1000, kCommand | 0x0100'0000, 0x1000'8020);
    tag(0x1000'8020, 0x1000'1000, 0x40, kCommand | 0x1000, 0xFFFF'FFFF);
    dmac.write(0x20, 4, 0x1000'8000);
    CHECK(c.got.size() == 1 && c.got[0].second == message && c.read(control(0)) == 0);
    CHECK(dmac.read(0x28, 4) == 1 && dmac.read(0x24, 4) == 0 && c.read(status(0)) == 0 && !diag.stopped() &&
          !c.diag.stopped());
    // The FIFO with nothing expected of it.
    dmac.write(0x20, 4, 0x1000'8000);
    CHECK(c.diag.stopped() && c.got.size() == 1);
    // Another form stops: another address, another block size, a length of part of a block.
    const auto stops = [&](std::uint32_t dst, std::uint32_t length, std::uint32_t block) {
        Diagnostics other;
        Dmac d(6, bus, other, scheduler, [] { return Picoseconds{0}; });
        d.on_fifo_write = [](Addr at, ByteSpan) { return at == 0xE581'0000; };
        for (const auto& [at, value] : {std::pair{0x00u, 0x1000'0000u},
                                        {0x04u, dst},
                                        {0x08u, length | kFixed},
                                        {0x0Cu, kCommand},
                                        {0x18u, block},
                                        {0x1Cu, 1u}})
            d.write(at, 4, value);
        return other.stopped();
    };
    CHECK(!stops(0xE581'0000, 0x40, kBlock));
    CHECK(stops(0xE580'0000, 0x40, kBlock) && stops(0xE581'0000, 0x40, 16 << 16) && stops(0xE581'0000, 0x30, kBlock));
    // A controller with no device's FIFO.
    Diagnostics none;
    Dmac d(2, bus, none, scheduler, [] { return Picoseconds{0}; });
    for (const auto& [at, value] : {std::pair{0x00u, 0x1000'0000u},
                                    {0x04u, 0xE581'0000u},
                                    {0x08u, 0x40u | kFixed},
                                    {0x0Cu, kCommand},
                                    {0x18u, kBlock},
                                    {0x1Cu, 1u}})
        d.write(at, 4, value);
    CHECK(none.stopped());
}

// The other way: the driver asks for DMA in its reply, and reads the FIFO in whole blocks.
void dmac_from_debug_sdio() {
    Diagnostics diag;
    Bus bus;
    Scheduler scheduler;
    const auto ram = std::make_shared<Ram>(0x40000);
    bus.map_ram(0x1000'0000, ram, 0, 0x40000, "ram");
    Dmac dmac(6, bus, diag, scheduler, [] { return Picoseconds{0}; });
    Card c(1, 2);
    dmac.on_fifo_read = [&c](Addr at, std::size_t size) {
        return at == 0xE581'0000 ? c.sdio.fifo_read(size) : std::nullopt;
    };
    constexpr std::uint32_t kFixed = 0x0400'0000, kCommand = 0xA000;
    for (const std::size_t size : {0xE1u, 0x1000u, 0x1001u, 0x11000u}) {
        const auto length = static_cast<std::uint32_t>(size), whole = length & ~63u;
        c.sdio.send(0, packet(size));
        c.sdio.send(0, packet(0x30));  // behind it
        c.take_status(0, 3);
        CHECK(c.read(to_kit(0)) == size && !(c.read(to_kit(0) + 4) & 2));
        const Addr reply = to_kit(0) + 0x10;
        c.write(reply, 0);
        c.write(reply + 4, length);
        c.write(reply + 8, 1);
        c.write(reply + 12, length);
        c.write(control(0), 0x20000);
        CHECK(c.read(status(0)) == 4);
        c.take_status(0, 4);
        const auto tag = [&](Addr at, std::uint32_t dst, std::uint32_t bytes, std::uint32_t command,
                             std::uint32_t next) {
            const std::uint32_t all[8] = {0xE581'0000, dst, bytes | kFixed, command, 0, 0, 64, next};
            for (unsigned n = 0; n < 8; n++)
                CHECK(bus.write(at + 4 * n, 4, all[n]));
        };
        const bool rest = length != whole;
        tag(0x1003'0000, 0x1000'0000, whole, kCommand | 0x0800'0000 | (rest ? 0 : 0x1000),
            rest ? 0x1003'0020 : 0xFFFF'FFFF);
        tag(0x1003'0020, 0x1002'0000, 64, kCommand | 0x1000, 0xFFFF'FFFF);
        dmac.write(0x80 + 0x20, 4, 0x1003'0000);
        Bytes got(whole), tail(64);
        CHECK(bus.read_block(0x1000'0000, got) && bus.read_block(0x1002'0000, tail));
        got.insert(got.end(), tail.begin(), tail.begin() + (length - whole));
        CHECK(got == packet(size) && !diag.stopped() && !c.diag.stopped());
        CHECK(c.read(status(0)) == 7 && c.kit_receives(0) == packet(0x30));  // without a mail
    }
    // Nothing is offered: the card says so, not the controller.
    dmac.write(0x80 + 0x20, 4, 0x1003'0020);
    CHECK(c.diag.stopped());
    Diagnostics none;
    Dmac d(2, bus, none, scheduler, [] { return Picoseconds{0}; });
    for (const auto& [at, value] : {std::pair{0x00u, 0xE581'0000u},
                                    {0x04u, 0x1000'0000u},
                                    {0x08u, 0x40u | kFixed},
                                    {0x0Cu, kCommand},
                                    {0x18u, 64u},
                                    {0x1Cu, 1u}})
        d.write(at, 4, value);
    CHECK(none.stopped());
    // Function 0 has no FIFO.
    Card zero;
    zero.sdio.send(0, packet(0x200));
    zero.write(to_kit(0) + 0x18, 1);
    zero.write(control(0), 0x20000);
    CHECK(zero.diag.stopped());
}

struct GlobalRig {
    Scheduler scheduler;
    Picoseconds ahead = 0;  // of the scheduler's clock: where the core that asks is
    unsigned core = 0;
    int alarms = 0;
    std::vector<std::pair<Picoseconds, unsigned>> asked;
    GlobalTimer timer{scheduler, [this] { return scheduler.now() + ahead; }};
    GlobalRig() {
        timer.core = [this] { return core; };
        timer.on_match = [this](unsigned n) { asked.emplace_back(scheduler.now(), n); };
        timer.on_alarm_set = [this] { alarms++; };
    }
    std::uint32_t r(Addr at) { return timer.read(at, 4); }
    void w(Addr at, std::uint32_t value) { timer.write(at, 4, value); }
};

struct PrivateRig {
    Scheduler scheduler;
    Picoseconds ahead = 0;
    unsigned core = 0;
    int alarms = 0;
    std::vector<std::tuple<Picoseconds, unsigned, unsigned>> asked;
    std::vector<unsigned> resets;
    PrivateTimers timers{scheduler, [this] { return scheduler.now() + ahead; }};
    PrivateRig() {
        timers.core = [this] { return core; };
        timers.on_zero = [this](unsigned n, unsigned id) { asked.emplace_back(scheduler.now(), n, id); };
        timers.on_reset_request = [this](unsigned n) { resets.push_back(n); };
        timers.on_alarm_set = [this] { alarms++; };
    }
    std::uint32_t r(Addr at) { return timers.read(at, 4); }
    void w(Addr at, std::uint32_t value) { timers.write(at, 4, value); }
};

// Down from what was written, 333 ticks to 2 us, and at 0 it stays. Each core has its own.
void private_timer_counts() {
    PrivateRig p;
    p.w(0, 1000);
    CHECK(p.r(0) == 1000 && p.r(4) == 1000);
    p.scheduler.advance(4'000'000);
    CHECK(p.r(4) == 1000 && p.scheduler.until_next_event() == UINT64_MAX);  // off: it holds
    p.w(8, 5);
    p.scheduler.advance(2'000'000);
    CHECK(p.r(4) == 667 && p.r(8) == 5 && p.r(0xC) == 0);
    p.core = 3;
    CHECK(p.r(0) == 0 && p.r(4) == 0 && p.r(8) == 0);
    p.w(0, 333);
    p.w(8, 0x101);  // half as fast, and it does not ask
    p.core = 0;
    p.scheduler.advance(4'000'000);
    CHECK(p.r(4) == 1 && p.r(0xC) == 0 && p.asked.empty());
    p.scheduler.advance(6'007);  // a tick is 6006.006 ps
    CHECK(p.r(4) == 0 && p.r(0xC) == 1 && p.asked.size() == 1 &&
          p.asked[0] == std::make_tuple(Picoseconds{10'006'007}, 0u, 29u));
    p.scheduler.advance(10'000'000);
    CHECK(p.r(4) == 0 && p.asked.size() == 1);
    p.core = 3;
    CHECK(p.r(0xC) == 1 && p.r(4) == 0);
    p.w(8, 5);  // told to ask while its flag is up
    CHECK(p.asked.size() == 2 && std::get<1>(p.asked[1]) == 3);
    p.w(0xC, 0);
    CHECK(p.r(0xC) == 1);
    p.w(0xC, 1);
    CHECK(p.r(0xC) == 0);
    // The counter alone is written too, and it goes on from there.
    p.w(4, 333);
    CHECK(p.r(0) == 333);
    p.scheduler.advance(2'000'000);
    CHECK(p.r(0xC) == 1 && p.asked.size() == 3);
    // Stopped in between it keeps what it has.
    p.w(4, 333);
    p.w(0xC, 1);
    p.scheduler.advance(1'000'000);
    p.w(8, 0);
    const std::uint32_t left = p.r(4);
    p.scheduler.advance(9'000'000);
    CHECK(left == 333 - 166 && p.r(4) == left && p.r(0xC) == 0);
    for (const std::uint32_t control : {0x8u, 0x10u, 0x80u, 0x10000u})
        CHECK(throws<UnmappedOffset>([&] { p.w(8, control); }));
    CHECK(throws<UnmappedOffset>([&] { (void)p.r(0x10); }) && throws<UnmappedOffset>([&] { p.w(0x38, 0); }) &&
          throws<UnmappedOffset>([&] { (void)p.r(0x34); }) &&
          throws<UnmappedOffset>([&] { (void)p.timers.read(0, 1); }));
    p.w(8, 5);
    p.timers.reset();
    CHECK(p.r(0) == 0 && p.r(4) == 0 && p.r(8) == 0 && p.scheduler.until_next_event() == UINT64_MAX);
}

// With bit 1 it goes round: a round is one tick more than what it is loaded with.
void private_timer_rounds() {
    PrivateRig p;
    p.w(0, 332);
    p.w(8, 7);
    CHECK(p.alarms == 1);
    p.scheduler.advance(1'994'000);
    CHECK(p.asked.size() == 1 && p.r(4) == 0);
    p.w(0xC, 1);
    for (int n = 1; n < 1000; n++) {
        p.scheduler.advance(2'000'000);
        CHECK(p.r(0xC) == 1 && p.r(4) == 0);
        p.w(0xC, 1);
    }
    CHECK(p.asked.size() == 1000 && std::get<0>(p.asked[999]) / 1000 == 1'999'993);  // nothing is lost over time
    // Its flag up, it goes round and does not ask again.
    p.scheduler.advance(20'000'000);
    CHECK(p.asked.size() == 1001 && p.scheduler.until_next_event() == UINT64_MAX);
    p.scheduler.advance(6'007);
    CHECK(p.r(4) == 332);
    p.w(0xC, 1);
    CHECK(p.r(0xC) == 0 && p.scheduler.until_next_event() != UINT64_MAX);
    // A core ahead of the clock
    p.ahead = 2'000'000;
    CHECK(p.r(0xC) == 1 && p.asked.size() == 1002);
    p.ahead = 0;
    p.w(8, 0);
    p.w(0xC, 1);
    // From 0 the first thing it does is to load.
    p.w(4, 0);
    p.w(8, 7);
    p.scheduler.advance(1'000'000);
    CHECK(p.r(0xC) == 0 && p.r(4) == 332 - 165);
    p.scheduler.advance(1'000'000);
    CHECK(p.r(0xC) == 1 && p.r(4) == 0);
}

// The watchdog is a second one of these until it is told to guard: then only a load feeds it, two words end that, and
// at 0 it asks for a reset.
void private_watchdog() {
    PrivateRig p;
    p.core = 2;
    p.w(0x20, 333);
    p.w(0x28, 7);
    p.scheduler.advance(2'000'000);
    CHECK(p.r(0x2C) == 1 && p.r(0xC) == 0 && p.asked.size() == 1 &&
          p.asked[0] == std::make_tuple(Picoseconds{2'000'000}, 2u, 30u));
    p.w(0x2C, 1);
    p.w(0x28, 9);
    p.w(0x20, 666);
    p.scheduler.advance(2'000'000);
    p.w(0x24, 5);
    CHECK(p.r(0x24) == 333 && p.r(0x28) == 9);
    p.w(0x20, 666);
    p.w(0x28, 1);  // that bit cannot be cleared so
    CHECK(p.r(0x28) == 9 && p.r(0x24) == 666);
    p.scheduler.advance(3'000'000);
    CHECK(p.resets.empty() && p.r(0x30) == 0);
    p.w(0x34, 0x12345678);
    p.w(0x20, 666);  // something in between
    p.w(0x34, 0x87654321);
    CHECK(p.r(0x28) == 9);
    p.w(0x34, 0x87654321);
    p.w(0x34, 0x12345678);
    p.w(0x34, 0x87654321);
    CHECK(p.r(0x28) == 1 && p.r(0x24) == 666);
    p.w(0x28, 0xD);
    p.scheduler.advance(4'000'000);
    CHECK(p.resets == std::vector<unsigned>{2} && p.r(0x30) == 1 && p.r(0x2C) == 0 && p.asked.size() == 1);
    p.timers.reset();
    CHECK(p.r(0x30) == 1 && p.r(0x28) == 0);  // how software tells such a start from another
    p.w(0x30, 1);
    CHECK(p.r(0x30) == 0);
}

// The global timer counts from what was written, while it is on: 333 ticks to 2 us.
void global_timer_counts() {
    GlobalRig g;
    g.scheduler.advance(1'000'000);
    CHECK(g.r(8) == 0 && g.r(0) == 0);
    g.w(0, 0xFFFFFFFF);
    g.w(4, 2);
    g.scheduler.advance(4'000'000);
    CHECK(g.r(0) == 0xFFFFFFFF && g.r(4) == 2);  // off: it holds
    g.w(8, 1);
    g.scheduler.advance(4'000'000);
    CHECK(g.r(8) == 1 && g.r(0) == 665 && g.r(4) == 3);
    CHECK(throws<UnmappedOffset>([&] { g.w(0, 0); }) && throws<UnmappedOffset>([&] { g.w(4, 0); }));
    g.w(8, 0);
    g.scheduler.advance(4'000'000);
    CHECK(g.r(0) == 665);
    // Each core sets the control for its own comparator: a part of a tick is not lost by it.
    g.w(8, 1);
    for (int i = 0; i < 1000; i++) {
        g.scheduler.advance(2'000);
        g.w(8, i % 2 ? 1 : 3);
    }
    CHECK(g.r(0) == 665 + 333);
    g.w(8, 0);
    g.w(0, 665);
    // The prescaler: one of so many ticks and one. What was counted stays.
    g.w(8, 0x201);
    g.scheduler.advance(4'000'000);
    CHECK(g.r(8) == 0x201 && g.r(0) == 665 + 222 && g.asked.empty() && g.alarms == 0);
    g.w(8, 0xFF01);
    g.scheduler.advance(2'000'000 * 256);
    CHECK(g.r(0) == 665 + 222 + 333);
    // A core that is behind the one that starts it.
    g.w(8, 0);
    g.ahead = 5'000'000;
    g.w(8, 1);
    g.ahead = 0;
    CHECK(g.r(0) == 665 + 222 + 333 && g.r(4) == 3);
    for (const std::uint32_t control : {0x10u, 0x80u, 0x10000u, 0x80000000u})
        CHECK(throws<UnmappedOffset>([&] { g.w(8, control); }));
    CHECK(throws<UnmappedOffset>([&] { g.w(0xC, 2); }) && throws<UnmappedOffset>([&] { g.w(0x1C, 0); }) &&
          throws<UnmappedOffset>([&] { (void)g.r(0x1C); }));
    CHECK(throws<UnmappedOffset>([&] { (void)g.timer.read(0, 2); }) && throws<UnmappedOffset>([&] { (void)g.r(2); }));
    g.timer.reset();
    CHECK(g.r(0) == 0 && g.r(4) == 0 && g.r(8) == 0);
}

// Each core has a comparator of its own for the one count.
void global_timer_comparators() {
    GlobalRig g;
    g.w(0x10, 333);
    g.w(0x14, 0);
    g.w(8, 7);  // on, compares, asks
    CHECK(g.alarms == 1 && g.scheduler.until_next_event() == 2'000'000);
    g.core = 2;
    CHECK(g.r(8) == 1 && g.r(0x10) == 0);
    g.w(0x10, 666);
    g.w(8, 3);  // compares and does not ask
    g.core = 1;
    g.w(0x10, 100);
    g.w(0x18, 200);
    g.w(8, 0xF);  // goes on by 200 each time
    g.scheduler.advance(1'999'999);
    g.core = 0;
    CHECK(g.r(0xC) == 0 && g.asked.size() == 1 && g.asked[0] == std::make_pair(Picoseconds{600'601}, 1u));  // 100 ticks
    g.scheduler.advance(1);
    CHECK(g.r(0xC) == 1 && g.asked.size() == 2 && g.asked[1] == std::make_pair(Picoseconds{2'000'000}, 0u));
    // The status of one stays until it is cleared, so there is one request for all of its matches.
    g.core = 1;
    CHECK(g.r(0xC) == 1 && g.r(0x10) == 500);
    g.w(0xC, 0);
    CHECK(g.r(0xC) == 1);
    g.w(0xC, 1);
    CHECK(g.r(0xC) == 0);
    g.scheduler.advance(2'000'000);  // 666: past 500
    CHECK(g.asked.size() == 3 && g.asked[2] == std::make_pair(Picoseconds{3'003'004}, 1u) && g.r(0x10) == 700);
    // The one that does not ask has its status, and asks when it is told to.
    g.core = 2;
    CHECK(g.r(0xC) == 1 && g.asked.size() == 3);
    g.w(8, 7);
    CHECK(g.asked.size() == 4 && g.asked[3].second == 2);
    g.w(8, 7);
    CHECK(g.asked.size() == 4);
    // Cleared with its value still behind the count, it matches again at once; with a later one not.
    g.w(0xC, 1);
    CHECK(g.r(0xC) == 1 && g.asked.size() == 5);
    g.w(0x14, 1);
    g.w(0xC, 1);
    CHECK(g.r(0xC) == 0 && g.asked.size() == 5);
    // Off, nothing matches.
    g.core = 1;
    g.w(0xC, 1);
    g.w(8, 0xE);
    CHECK(g.scheduler.until_next_event() == UINT64_MAX);
    g.scheduler.advance(50'000'000);
    CHECK(g.asked.size() == 5);
    // With the prescaler it takes as many times longer. Seen by a core ahead of the clock too.
    g.w(0, 0);
    g.w(4, 0);
    g.w(0x10, 333);
    g.w(0x14, 0);
    g.w(8, 0x30F);
    CHECK(g.scheduler.until_next_event() == 8'000'000);
    g.ahead = 8'000'000;
    CHECK(g.r(0xC) == 1 && g.asked.size() == 6);
    g.ahead = 0;
    g.timer.reset();
    CHECK(g.scheduler.until_next_event() == UINT64_MAX && g.r(0xC) == 0 && g.r(0x18) == 0);
}

// The timebase counts 333 to a microsecond while its control is on, and holds while off. It
// starts from the two words beside the control: that is how it goes on after a sleep.
void perf_monitor_timebase() {
    Picoseconds now = 5'000'000;
    PerfMonitor monitor([&] { return now; });
    CHECK(monitor.read(0x10BC, 4) == 0 && monitor.read(0x88, 4) == 0);
    monitor.write(0x10BC, 4, 1);
    now += 2'000'000;
    CHECK(monitor.read(0x10BC, 4) == 1 && monitor.read(0x88, 4) == 666 && monitor.read(0x8C, 4) == 0);
    monitor.write(0x10BC, 4, 0);
    now += 1'000'000'000;
    CHECK(monitor.read(0x88, 4) == 666);
    monitor.write(0x10C4, 4, 0);
    monitor.write(0x10C0, 4, 666);
    CHECK(monitor.read(0x84, 4) == 0);  // nothing is traced, and never was
    monitor.write(0x10BC, 4, 1);
    now += 20'000'000'000'000;  // 20 s: past 32 bits
    const std::uint64_t ticks = 666 + 20'000'000ull * 333;
    CHECK(monitor.read(0x88, 4) == static_cast<std::uint32_t>(ticks) && monitor.read(0x8C, 4) == ticks >> 32);
    monitor.write(0x10BC, 4, 0);
    monitor.write(0x10C4, 4, 0x1234);
    monitor.write(0x10C0, 4, 0x89ABCDEF);
    monitor.write(0x10BC, 4, 1);
    now += 1'000'000;
    CHECK(monitor.read(0x88, 4) == 0x89ABCDEF + 333u && monitor.read(0x8C, 4) == 0x1234);
    monitor.write(0x10BC, 4, 1);  // on already
    CHECK(monitor.read(0x88, 4) == 0x89ABCDEF + 333u);
    // The masks are storage; the rest stops.
    for (Addr at : {0x1048u, 0x1050u, 0x10C0u, 0x10C4u}) {
        monitor.write(at, 4, 0xFFFF);
        CHECK(monitor.read(at, 4) == 0xFFFF);
    }
    for (Addr at : {0x0u, 0x80u, 0x1000u, 0x1080u})
        CHECK(throws<UnmappedOffset>([&] { (void)monitor.read(at, 4); }));
    CHECK(throws<UnmappedOffset>([&] { monitor.write(0x88, 4, 0); }));
    CHECK(throws<UnmappedOffset>([&] { monitor.write(0x10BC, 4, 2); }));
    CHECK(throws<UnmappedOffset>([&] { (void)monitor.read(0x88, 2); }));
}

// Two banks of sixteen registers take marks for a trace: from programs, and from the GPU's
// microkernel. Nothing is traced, so they go nowhere.
void perf_monitor_marks() {
    PerfMonitor monitor([] { return Picoseconds{0}; });
    for (Addr bank : {0x0u, 0x1000u}) {
        for (Addr at = bank; at < bank + 0x40; at += 4)
            monitor.write(at, 4, 0x3400'0001);
        CHECK(throws<UnmappedOffset>([&] { monitor.write(bank + 0x40, 4, 1); }));  // its status
        CHECK(throws<UnmappedOffset>([&] { monitor.write(bank + 8, 2, 1); }));
        CHECK(throws<UnmappedOffset>([&] { monitor.write(bank + 2, 4, 1); }));
        CHECK(throws<UnmappedOffset>([&] { (void)monitor.read(bank + 8, 4); }));  // what it says is not known
    }
}

}  // namespace

void register_devkit_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["debug_sdio_short_out"] = debug_sdio_short_out;
    tests["debug_sdio_long_out"] = debug_sdio_long_out;
    tests["debug_sdio_in"] = debug_sdio_in;
    tests["debug_sdio_both_ways"] = debug_sdio_both_ways;
    tests["debug_sdio_interrupts"] = debug_sdio_interrupts;
    tests["debug_sdio_unknown_stops"] = debug_sdio_unknown_stops;
    tests["debug_sdio_packets"] = debug_sdio_packets;
    tests["cp_says_down"] = cp_says_down;
    tests["cp_echoes"] = cp_echoes;
    tests["cp_answers_cpup"] = cp_answers_cpup;
    tests["cp_clock_set"] = cp_clock_set;
    tests["cp_switches_power"] = cp_switches_power;
    tests["cp_takes_its_update"] = cp_takes_its_update;
    tests["cp_unknown_cpup_stops"] = cp_unknown_cpup_stops;
    tests["cp_takes_notices"] = cp_takes_notices;
    tests["cp_says_up"] = cp_says_up;
    tests["cp_kit_sleeps"] = cp_kit_sleeps;
    tests["cp_up_before_ready"] = cp_up_before_ready;
    tests["cp_passes_packets"] = cp_passes_packets;
    tests["kit_packets_split"] = kit_packets_split;
    tests["deci4p_starter"] = deci4p_starter;
    tests["pc_controller_presses"] = pc_controller_presses;
    tests["pc_controller_holds"] = pc_controller_holds;
    tests["pc_controller_one_at_a_time"] = pc_controller_one_at_a_time;
    tests["pc_controller_waits"] = pc_controller_waits;
    tests["pc_controller_refused"] = pc_controller_refused;
    tests["kit_port_local_only"] = kit_port_local_only;
    tests["kit_port_connects"] = kit_port_connects;
    tests["kit_port_bad_packet"] = kit_port_bad_packet;
    tests["kit_tool_text"] = kit_tool_text;
    tests["kit_tool_starts_text"] = kit_tool_starts_text;
    tests["dmac_to_debug_sdio"] = dmac_to_debug_sdio;
    tests["dmac_from_debug_sdio"] = dmac_from_debug_sdio;
    tests["perf_monitor_timebase"] = perf_monitor_timebase;
    tests["perf_monitor_marks"] = perf_monitor_marks;
    tests["global_timer_counts"] = global_timer_counts;
    tests["global_timer_comparators"] = global_timer_comparators;
    tests["private_timer_counts"] = private_timer_counts;
    tests["private_timer_rounds"] = private_timer_rounds;
    tests["private_watchdog"] = private_watchdog;
}
