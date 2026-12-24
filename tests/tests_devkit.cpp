// The debug SDIO blocks and the development kit's communication processor
// (docs/hardware/debug-sdio.md). The test plays the ARM's part, register by register.
#include <map>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "core/bus.h"
#include "core/diagnostics.h"
#include "core/scheduler.h"
#include "hw/arm/global_timer.h"
#include "hw/devkit/cp.h"
#include "hw/devkit/debug_sdio.h"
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
        write(at, offset), write(at + 4, size), write(at + 8, flags), write(at + 12, 0x100);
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
        write(reply, to_kit(n)), write(reply + 4, size), write(reply + 8, 0), write(reply + 12, 0x100);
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
    CHECK((c.line == std::vector<std::pair<unsigned, bool>>{{2, false}}) && c.read(kPending) == 0 && c.read(status(2)) == 0);
}

void debug_sdio_unknown_stops() {
    Card c;
    // Storage: the valid flag, the card's information and the windows.
    c.write(0x040, 1);
    c.sdio.write(0x400, 1, 0x20), c.sdio.write(0x480, 2, 0x0304);
    c.write(from_kit(3) + 0xFC, 5);
    CHECK(c.read(0x040) == 1 && c.sdio.read(0x400, 1) == 0x20 && c.sdio.read(0x481, 1) == 3 && c.read(from_kit(3) + 0xFC) == 5);
    for (Addr at : {Addr{0}, Addr{0x44}, Addr{0x104}, Addr{0x144}, Addr{0x3FC}, Addr{0x1000}, Addr{0xFFE8}, Addr{0xFFF4}}) {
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
    CHECK(stops([](Card& k) { k.descriptor(0, from_kit(0), 0x11001, 0), k.write(control(0), 2); }));
    CHECK(stops([](Card& k) { k.descriptor(0, from_kit(0) + 0x20, 0xE1, 2), k.write(control(0), 2); }));
    CHECK(stops([](Card& k) { k.descriptor(0, from_kit(0), 0x300, 4), k.write(control(0), 2); }));
    // A reply that asks for DMA towards the kit.
    CHECK(stops([](Card& k) {
        k.sdio.send(0, packet(0x200));
        k.write(to_kit(0) + 0x18, 1), k.write(control(0), 0x20000);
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

Bytes words(std::uint32_t protocol, std::initializer_list<std::uint32_t> list, std::uint16_t from = 0xA000, std::uint16_t to = 0) {
    Bytes p = deci4p::packet(deci4p::kHeader + 4 * list.size(), from, to, protocol);
    std::size_t at = deci4p::kHeader;
    for (std::uint32_t w : list)
        wr32(p, at, w), at += 4;
    return p;
}
// DCMP's word of type and code, then the data.
Bytes power(unsigned kind, unsigned state) { return words(0x100, {2 | 4 << 8, kind | state << 8}); }

void cp_says_down() {
    Kit k;
    for (unsigned kind : {0xFu, 0xEu})
        k.give(0, 1, power(kind, 1));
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
    wr32(echo, 16, 1), wr32(echo, 20, 0x00050007);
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
    CHECK(p.size() == 52 && deci4p::protocol(p) == 0x3000 && deci4p::source(p) == 0 && deci4p::destination(p) == 0xA000);
    // code, the sequence number, no error; protocol, firmware 1.3.0.1, board 4, recovery and its flag
    CHECK(rd32(p, 16) == 1 && rd32(p, 20) == 0 && rd32(p, 24) == 41 && rd32(p, 28) == 0);
    CHECK(rd32(p, 32) == 0x01000700 && rd32(p, 36) == 0x01030001 && rd32(p, 40) == 4 && rd32(p, 44) == 0x01030001 && rd32(p, 48) == 0);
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
    ask({0x12, 0, 8, 0, 0, 0});                                                // no time: nothing is set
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

void cp_unknown_cpup_stops() {
    for (std::uint32_t code : {0x02u, 0x0Eu, 0x14u, 0x16u, 0x100u}) {
        Kit k;
        k.give(1, 0, words(0x3000, {code, 0, 1, 0}));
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
    CHECK(dmac.read(0x28, 4) == 1 && dmac.read(0x24, 4) == 0 && c.read(status(0)) == 0 && !diag.stopped() && !c.diag.stopped());
    // The FIFO with nothing expected of it.
    dmac.write(0x20, 4, 0x1000'8000);
    CHECK(c.diag.stopped() && c.got.size() == 1);
    // Another form stops: another address, another block size, a length of part of a block.
    const auto stops = [&](std::uint32_t dst, std::uint32_t length, std::uint32_t block) {
        Diagnostics other;
        Dmac d(6, bus, other, scheduler, [] { return Picoseconds{0}; });
        d.on_fifo_write = [](Addr at, ByteSpan) { return at == 0xE581'0000; };
        for (const auto& [at, value] : {std::pair{0x00u, 0x1000'0000u}, {0x04u, dst}, {0x08u, length | kFixed}, {0x0Cu, kCommand}, {0x18u, block}, {0x1Cu, 1u}})
            d.write(at, 4, value);
        return other.stopped();
    };
    CHECK(!stops(0xE581'0000, 0x40, kBlock));
    CHECK(stops(0xE580'0000, 0x40, kBlock) && stops(0xE581'0000, 0x40, 16 << 16) && stops(0xE581'0000, 0x30, kBlock));
    // A controller with no device's FIFO.
    Diagnostics none;
    Dmac d(2, bus, none, scheduler, [] { return Picoseconds{0}; });
    for (const auto& [at, value] : {std::pair{0x00u, 0x1000'0000u}, {0x04u, 0xE581'0000u}, {0x08u, 0x40u | kFixed}, {0x0Cu, kCommand}, {0x18u, kBlock}, {0x1Cu, 1u}})
        d.write(at, 4, value);
    CHECK(none.stopped());
}


// The global timer counts from what was written, while it is on: 333 ticks to 2 us.
void global_timer_counts() {
    Picoseconds now = 1'000'000;
    GlobalTimer timer([&] { return now; });
    CHECK(timer.read(8, 4) == 0 && timer.read(0, 4) == 0);
    timer.write(0, 4, 0xFFFFFFFF);
    timer.write(4, 4, 2);
    now += 4'000'000;
    CHECK(timer.read(0, 4) == 0xFFFFFFFF && timer.read(4, 4) == 2);  // off: it holds
    timer.write(8, 4, 1);
    now += 4'000'000;
    CHECK(timer.read(8, 4) == 1 && timer.read(0, 4) == 665 && timer.read(4, 4) == 3);
    CHECK(throws<UnmappedOffset>([&] { timer.write(0, 4, 0); }));
    timer.write(8, 4, 0);
    now += 4'000'000;
    CHECK(timer.read(0, 4) == 665);
    for (Addr at : {0x0Cu, 0x10u, 0x14u, 0x18u})
        CHECK(throws<UnmappedOffset>([&] { (void)timer.read(at, 4); }));
    CHECK(throws<UnmappedOffset>([&] { timer.write(8, 4, 3); }) && throws<UnmappedOffset>([&] { (void)timer.read(0, 2); }));
}

// The timebase counts 333 to a microsecond while its control is on, and holds while off.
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
    monitor.write(0x10BC, 4, 1);
    now += 20'000'000'000'000;  // 20 s: past 32 bits
    const std::uint64_t ticks = 666 + 20'000'000ull * 333;
    CHECK(monitor.read(0x88, 4) == static_cast<std::uint32_t>(ticks) && monitor.read(0x8C, 4) == ticks >> 32);
    // Masks and configurations are storage; the rest stops.
    for (Addr at : {0x1048u, 0x1050u, 0x10C0u, 0x10C4u}) {
        monitor.write(at, 4, 0xFFFF);
        CHECK(monitor.read(at, 4) == 0xFFFF);
    }
    for (Addr at : {0x0u, 0x84u, 0x1000u, 0x1080u})
        CHECK(throws<UnmappedOffset>([&] { (void)monitor.read(at, 4); }));
    CHECK(throws<UnmappedOffset>([&] { monitor.write(0x88, 4, 0); }));
    CHECK(throws<UnmappedOffset>([&] { monitor.write(0x10BC, 4, 2); }));
    CHECK(throws<UnmappedOffset>([&] { (void)monitor.read(0x88, 2); }));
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
    tests["cp_unknown_cpup_stops"] = cp_unknown_cpup_stops;
    tests["cp_takes_notices"] = cp_takes_notices;
    tests["dmac_to_debug_sdio"] = dmac_to_debug_sdio;
    tests["perf_monitor_timebase"] = perf_monitor_timebase;
    tests["global_timer_counts"] = global_timer_counts;
}
