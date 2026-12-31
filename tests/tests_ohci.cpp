// The OHCI companion with a device at its port, and the hub: hand-made lists as the kernel's
// driver makes them, against a toy device.
#include <algorithm>
#include <array>
#include <deque>
#include <string>
#include <utility>
#include <vector>

#include "hw/usb/host_ports.h"
#include "hw/usb/usb_hub.h"
#include "test_util.h"

namespace vitaemu {

namespace {

using Speed = UsbLink::Speed;
constexpr Picoseconds kMs = 1'000'000'000;
constexpr Addr kMemory = 0x40000000, kArea = 0x40001000, kStatic = 0x40002000, kEds = 0x40002100, kTds = 0x40003000,
               kData = 0x40010000;
constexpr Addr kControlHead = kStatic, kBulkHead = kStatic + 0x10;
// ED and TD.
constexpr std::uint32_t kEdOut = 1 << 11, kEdIn = 2 << 11, kEdLow = 1 << 13, kEdSkip = 1 << 14, kEdIso = 1 << 15;
constexpr std::uint32_t kRound = 1 << 18, kPidSetup = 0, kPidOut = 1 << 19, kPidIn = 2 << 19, kQuiet = 7 << 21,
                        kData0 = 2 << 24, kData1 = 3 << 24, kFresh = 0xEu << 28;
constexpr std::uint32_t kDone = 2, kHubChange = 0x40, kMaster = 0x80000000;
constexpr std::uint32_t kAllLists = 0xBF;  // operational, every list, 4 control to 1 bulk

constexpr std::uint32_t code(std::uint32_t td) { return td >> 28; }
constexpr std::uint32_t errors(std::uint32_t td) { return td >> 26 & 3; }

struct Toy : UsbLink {
    Speed fastest = Speed::Full;
    bool up = true, frames = false, stall = false, hold = false, can_fall = true, fell = false;
    unsigned largest = 64, resets_begun = 0, resets_ended = 0;
    std::vector<unsigned> numbers;
    std::vector<std::string> log;
    std::array<std::deque<Bytes>, 16> to_host;
    std::vector<Bytes> from_host;

    explicit Toy(Speed s = Speed::Full) : fastest(s), largest(s == Speed::Low ? 8 : 64) {}
    bool pulled_up() const override { return up; }
    Speed speed() const override { return fastest; }
    bool fall_back() override { return fell = can_fall; }
    void begin_bus_reset() override { resets_begun++; }
    void end_bus_reset() override { resets_ended++; }
    bool wants_frames() const override { return frames; }
    void start_of_frame(unsigned number) override { numbers.push_back(number); }
    Answer setup(std::span<const std::uint8_t, 8> p) override {
        log.emplace_back("setup");
        to_host[0].clear();
        const unsigned length = p[6] | p[7] << 8;
        if (p[0] & 0x80) {
            Bytes reply(std::min(length, 18u));
            for (std::size_t i = 0; i < reply.size(); i++)
                reply[i] = static_cast<std::uint8_t>(0xA0 + i);
            for (std::size_t at = 0; at < reply.size(); at += largest) {
                to_host[0].emplace_back(reply.data() + at,
                                        reply.data() + std::min<std::size_t>(at + largest, reply.size()));
            }
        } else {
            to_host[0].emplace_back();
        }
        return Answer::Ack;
    }
    Answer in(unsigned endpoint, Bytes& packet) override {
        log.push_back("in" + std::to_string(endpoint));
        if (stall)
            return Answer::Stall;
        if (to_host[endpoint].empty())
            return Answer::Nak;
        packet = to_host[endpoint].front();
        to_host[endpoint].pop_front();
        return Answer::Ack;
    }
    Answer out(unsigned endpoint, ByteSpan packet) override {
        log.push_back("out" + std::to_string(endpoint));
        if (stall)
            return Answer::Stall;
        if (hold)
            return Answer::Nak;
        from_host.emplace_back(packet.begin(), packet.end());
        return Answer::Ack;
    }
    std::size_t count(const char* what) const {
        return static_cast<std::size_t>(std::count(log.begin(), log.end(), what));
    }
};

Bytes pattern(std::size_t n, unsigned seed = 0) {
    Bytes out(n);
    for (std::size_t i = 0; i < n; i++)
        out[i] = static_cast<std::uint8_t>(i * 7 + i / 251 + seed);
    return out;
}

struct Rig {
    Diagnostics diag;
    Scheduler scheduler;
    Bus bus;
    Toy toy;  // before the controller: it outlives it
    UsbHostPorts p{"usb host 2", bus, diag, scheduler, [this] { return scheduler.now(); }};
    std::vector<bool> line;
    explicit Rig(Speed speed = Speed::Full) : toy(speed) {
        bus.map_ram(kMemory, std::make_shared<Ram>(0x40000), 0, 0x40000, "ram");
        p.on_ohci_interrupt = [this](bool level) { line.push_back(level); };
        p.reset();
    }
    std::uint32_t r(Addr at) { return p.read(at, 4); }
    void w(Addr at, std::uint32_t value) { p.write(at, 4, value); }
    std::uint32_t get(Addr at) {
        std::uint32_t value = 0;
        CHECK(bus.read(at, 4, value));
        return value;
    }
    void set(Addr at, std::uint32_t value) { CHECK(bus.write(at, 4, value)); }
    void run(Picoseconds time) { scheduler.advance(time); }
    Bytes read(Addr at, std::size_t n) const {
        Bytes out(n);
        CHECK(bus.read_block(at, out));
        return out;
    }
    void write(Addr at, const Bytes& data) { CHECK(bus.write_block(at, data)); }
    bool idle() const { return scheduler.until_next_event() == UINT64_MAX; }
    bool stopped_for(const char* part) const {
        return diag.stopped() && diag.report().detail.find(part) != std::string::npos;
    }

    // The driver's order: EHCI first, then OHCI, each with its power.
    void start() {
        w(0x10, 0x00010008);
        w(0x10, r(0x10) | 0x01);
        w(0x50, 1);
        w(0x54, r(0x54) | 0x1000);
        for (unsigned i = 0; i < 32; i++)
            set(kArea + 4 * i, 0);
        ed(kControlHead, kEdSkip, 0, 0);
        ed(kBulkHead, kEdSkip, 0, 0);
        w(0x218, kArea);
        w(0x220, kControlHead);
        w(0x228, kBulkHead);
        w(0x234, 0x27782EDF);
        w(0x240, 0x2A2F);
        w(0x210, kMaster | 0x53);
        w(0x204, kAllLists);
        w(0x254, 0x100);
    }
    void hand_over() {
        w(0x54, r(0x54) | 0x2A);
        w(0x54, r(0x54) | 0x2000);
    }
    void reset_port() {
        w(0x254, 0x10);
        run(10 * kMs);
        w(0x254, 0x1F0000);
        w(0x20C, kHubChange);
    }
    void attach(UsbLink* what = nullptr) {
        p.plug(what ? what : &toy);
        start();
        hand_over();
        reset_port();
        line.clear();
        CHECK((r(0x254) & 0x1F0113) == 0x103 && !diag.stopped());
    }

    void ed(Addr at, std::uint32_t what, Addr head, Addr tail, Addr next = 0) {
        set(at, what);
        set(at + 4, tail);
        set(at + 8, head);
        set(at + 12, next);
    }
    // An ED behind the head of one of the two lists.
    void pipe(Addr list, unsigned address, unsigned endpoint, std::uint32_t more, Addr head, Addr tail,
              unsigned largest = 64, Addr at = kEds) {
        ed(at, address | endpoint << 7 | more | largest << 16, head, tail, get(list + 12));
        set(list + 12, at);
    }
    void td(Addr at, std::uint32_t what, Addr data = 0, std::uint32_t size = 0, Addr next = 0) {
        set(at, what | kFresh);
        set(at + 4, size ? data : 0);
        set(at + 8, next);
        set(at + 12, size ? data + size - 1 : 0);
    }
    void bulk(Addr head, Addr tail, std::uint32_t direction) {
        set(kBulkHead + 12, 0);
        pipe(kBulkHead, 0, 1, direction, head, tail);
        w(0x208, r(0x208) | 4);
    }
    std::uint32_t head(Addr ed = kEds) { return get(ed + 8); }
    std::uint32_t area_done() { return get(kArea + 0x84); }
    void setup_packet(Addr at, unsigned type, unsigned request, unsigned value, unsigned index, unsigned length) {
        write(at, {static_cast<std::uint8_t>(type), static_cast<std::uint8_t>(request),
                   static_cast<std::uint8_t>(value), static_cast<std::uint8_t>(value >> 8),
                   static_cast<std::uint8_t>(index), static_cast<std::uint8_t>(index >> 8),
                   static_cast<std::uint8_t>(length), static_cast<std::uint8_t>(length >> 8)});
    }
    // A whole control transfer of the device at `address`, as the driver queues it. The condition code of the first
    // TD that failed, or 0.
    unsigned control(unsigned address, unsigned type, unsigned request, unsigned value, unsigned index, unsigned length,
                     Bytes* data = nullptr, std::uint32_t more = 0, unsigned largest = 64) {
        const Addr a = kTds + 0x800;
        const Addr b = a + 0x10;
        const Addr c = a + 0x20;
        const Addr end = a + 0x30;
        const Addr packet = kData + 0x8000;
        const Addr buffer = packet + 0x100;
        setup_packet(packet, type, request, value, index, length);
        const bool in = type & 0x80;
        td(a, kPidSetup | kData0 | kQuiet, packet, 8, length ? b : c);
        td(b, (in ? kPidIn : kPidOut) | kData1 | kQuiet | kRound, buffer, length, c);
        td(c, (in ? kPidOut : kPidIn) | kData1, 0, 0, end);
        set(kControlHead + 12, 0);
        pipe(kControlHead, address, 0, more, a, end, largest, kEds + 0x80);
        w(0x20C, kDone);
        w(0x208, 2);
        for (int i = 0; i < 20 && !(r(0x20C) & kDone); i++)
            run(kMs);
        CHECK(r(0x20C) & kDone);
        w(0x20C, kDone);
        set(kControlHead + 12, 0);
        for (const Addr at : {a, b, c}) {
            if ((length || at != b) && code(get(at)) && code(get(at)) != 0xE)
                return code(get(at));
        }
        if (data)
            *data = read(buffer, (get(b + 4) ? get(b + 4) : buffer + length) - buffer);
        return 0;
    }
};

// The companion's port: power, connection, reset, enable, and what is told of them.
TEST(ohci_port) {
    Rig g;
    g.p.plug(&g.toy);
    CHECK(g.r(0x54) == 0x2000 && g.r(0x254) == 0);
    g.w(0x210, kMaster | kHubChange);
    g.w(0x254, 0x100);  // not configured, EHCI leaves every port to its companion
    CHECK(g.r(0x254) == 0x10101 && g.r(0x20C) == kHubChange && g.line == std::vector<bool>{true});
    g.w(0x254, 0x10000);
    g.w(0x20C, kHubChange);
    CHECK(g.r(0x254) == 0x101 && !g.line.back());
    g.w(0x254, 0x10);
    CHECK(g.r(0x254) == 0x111 && g.toy.resets_begun == 1 && g.toy.resets_ended == 0);
    g.w(0x254, 0x12);  // held: neither again nor enabled
    CHECK(g.r(0x254) == 0x111 && g.toy.resets_begun == 1);
    g.run(10 * kMs - 1);
    CHECK(g.r(0x254) == 0x111);
    g.run(1);  // it ends by itself, and the port is on
    CHECK(g.r(0x254) == 0x100103 && g.toy.resets_ended == 1 && !g.toy.fell && g.r(0x20C) == kHubChange &&
          g.line.back());
    g.w(0x254, 0x100001);
    CHECK(g.r(0x254) == 0x101);
    g.w(0x254, 2);
    CHECK(g.r(0x254) == 0x103);
    // Pulled out while it is on: both changes. Then nobody can be reset.
    g.p.plug(nullptr);
    CHECK(g.r(0x254) == 0x30100 && !g.toy.on_change);
    g.w(0x254, 0x30000);
    g.w(0x20C, kHubChange);
    // By its own pull-up.
    g.toy.up = false;
    g.p.plug(&g.toy);
    CHECK(g.r(0x254) == 0x100);
    g.toy.up = true;
    g.toy.on_change();
    g.run(kMs);
    CHECK(g.r(0x254) == 0x10101);
    // Out in the middle of a reset: the reset does not end later.
    g.w(0x254, 0x10010);
    g.run(5 * kMs);
    g.p.plug(nullptr);
    g.run(20 * kMs);
    CHECK(g.r(0x254) == 0x10100 && !g.diag.stopped());
    // Power off.
    g.w(0x254, 0x10000);
    g.p.plug(&g.toy);
    g.w(0x254, 0x10200);
    CHECK(g.r(0x254) == 0x10000);
    // The unit's reset ends a reset of the port, and the device's with it.
    g.w(0x254, 0x10100);
    const unsigned ended = g.toy.resets_ended;
    g.w(0x254, 0x10);
    g.p.reset();
    CHECK(g.toy.resets_ended == ended + 1 && g.r(0x254) == 0 && g.idle());
    // A low speed device says so.
    Rig low(Speed::Low);
    low.p.plug(&low.toy);
    low.w(0x254, 0x100);
    CHECK(low.r(0x254) == 0x10301);
    CHECK(!g.diag.stopped() && !low.diag.stopped());
}

// EHCI has the port first; who is not a high speed device goes to the companion and comes back when it leaves.
TEST(ohci_handover) {
    for (const Speed speed : {Speed::Low, Speed::Full}) {
        Rig g(speed);
        g.p.plug(&g.toy);
        g.start();
        CHECK((g.r(0x54) & 0x3FFF) == (speed == Speed::Low ? 0x1403u : 0x1803u) &&
              (g.r(0x254) & 0x101) == 0x100);  // K or J
        g.w(0x54, g.r(0x54) | 0x2A);
        g.w(0x54, g.r(0x54) | 0x100);
        g.run(50 * kMs);
        g.w(0x54, g.r(0x54) & ~0x100u);
        CHECK((g.r(0x54) & 7) == 1 && g.toy.resets_ended == 1);  // there, and not enabled
        g.w(0x14, 4);  // EHCI has told of the connection; it does not tell of what comes now
        g.w(0x54, g.r(0x54) | 0x2000);
        CHECK(g.r(0x54) == 0x3000 && (g.r(0x254) & 0x10101) == 0x10101 &&
              bool(g.r(0x254) & 0x200) == (speed == Speed::Low));
        CHECK(g.r(0x20C) & kHubChange && !(g.r(0x14) & 4));
        g.reset_port();
        CHECK((g.r(0x254) & 3) == 3);
        // Out: the port is EHCI's again, which has seen nothing. In again: EHCI's to find.
        g.p.plug(nullptr);
        CHECK(g.r(0x54) == 0x1000 && (g.r(0x254) & 0x1F01FF) == 0x30100 && !(g.r(0x14) & 4));
        g.p.plug(&g.toy);
        CHECK((g.r(0x54) & 3) == 3 && !(g.r(0x254) & 1) && g.r(0x14) & 4);
        // Taken back by software.
        g.w(0x54, g.r(0x54) | 0x2000);
        CHECK(g.r(0x254) & 1);
        g.w(0x54, g.r(0x54) & ~0x2000u);
        CHECK((g.r(0x54) & 1) && !(g.r(0x254) & 1) && !g.diag.stopped());
        // The controller's reset gives every port to the companion.
        g.w(0x10, 2);
        CHECK((g.r(0x254) & 1) && g.r(0x54) == 0x2000);
    }
    // A high speed device goes on at full speed there, if it can.
    Rig g(Speed::High);
    g.attach();
    CHECK(g.toy.fell);
    Rig h(Speed::High);
    h.toy.can_fall = false;
    h.p.plug(&h.toy);
    h.start();
    h.hand_over();
    h.w(0x254, 0x10);
    h.run(10 * kMs);
    CHECK(h.stopped_for("only high speed"));
}

TEST(ohci_control) {
    for (const Speed speed : {Speed::Full, Speed::Low}) {
        Rig g(speed);
        g.attach();
        const std::uint32_t low = speed == Speed::Low ? kEdLow : 0;
        const unsigned largest = speed == Speed::Low ? 8 : 64;
        Bytes data;
        CHECK(g.control(0, 0x80, 6, 0x100, 0, 18, &data, low, largest) == 0);
        CHECK(data.size() == 18 && data[0] == 0xA0 && data[17] == 0xB1);
        // Three TDs on the done queue, the last one first, and the ED at its end.
        const Addr a = kTds + 0x800;
        CHECK(g.area_done() == a + 0x20 && g.get(a + 0x28) == a + 0x10 && g.get(a + 0x18) == a && g.get(a + 8) == 0);
        CHECK((g.head(kEds + 0x80) & ~0xFu) == a + 0x30 && !(g.head(kEds + 0x80) & 1));
        CHECK(g.get(a + 4) == 0 && g.get(a + 0x14) == 0 && !errors(g.get(a)));  // buffers used up
        CHECK(g.toy.log.size() == (low ? 5u : 3u));
        // Less than asked for: the place behind the last byte stays.
        CHECK(g.control(0, 0x80, 6, 0x100, 0, 64, &data, low, largest) == 0 && data.size() == 18);
        // The address counts from the next transfer on.
        CHECK(g.control(0, 0, 5, 9, 0, 0, nullptr, low, largest) == 0);
        CHECK(g.control(9, 0x80, 6, 0x100, 0, 8, &data, low, largest) == 0 && data.size() == 8);
        CHECK(g.control(0, 0x80, 6, 0x100, 0, 8, nullptr, low, largest) == 5);  // nobody at 0 now
        // A packet at the wrong speed is not understood.
        CHECK(g.control(9, 0x80, 6, 0x100, 0, 8, nullptr, low ^ kEdLow, 8) == 5);
        // A new reset: address 0 again.
        g.reset_port();
        CHECK(g.control(0, 0x80, 6, 0x100, 0, 8, nullptr, low, largest) == 0 && !g.diag.stopped());
    }
}

TEST(ohci_bulk) {
    // Page crossings at every kind of offset, the second page anywhere.
    for (const unsigned offset : {0u, 1u, 63u, 64u, 0x800u, 0xFC0u, 0xFFFu}) {
        for (const bool to_host : {true, false}) {
            Rig g;
            g.attach();
            const Addr first = kData + 0x5000 + offset;
            const Addr second = kData + 0x2000;
            const unsigned front = 0x1000 - offset;
            const unsigned size = front + 0x800;
            const Bytes data = pattern(size, offset);
            g.td(kTds, (to_host ? kPidIn : kPidOut) | kRound, first, size, kTds + 0x10);
            g.set(kTds + 12, second + 0x7FF);
            if (to_host) {
                for (std::size_t at = 0; at < size; at += 64) {
                    g.toy.to_host[1].emplace_back(data.data() + at, data.data() + std::min<std::size_t>(at + 64, size));
                }
            } else {
                g.write(first, Bytes(data.begin(), data.begin() + front));
                g.write(second, Bytes(data.begin() + front, data.end()));
            }
            g.bulk(kTds, kTds + 0x10, to_host ? kEdIn : kEdOut);
            g.run(10 * kMs);
            CHECK(code(g.get(kTds)) == 0 && g.get(kTds + 4) == 0 && (g.head() & ~2u) == kTds + 0x10 &&
                  !g.diag.stopped());
            Bytes got;
            if (to_host) {
                got = g.read(first, front);
                const Bytes rest = g.read(second, size - front);
                got.insert(got.end(), rest.begin(), rest.end());
            } else {
                for (const Bytes& packet : g.toy.from_host) {
                    CHECK(packet.size() <= 64);
                    got.insert(got.end(), packet.begin(), packet.end());
                }
            }
            CHECK(got == data);
            CHECK(bool(g.head() & 2) == bool((size + 63) / 64 % 2));  // the toggle goes on in the ED
        }
    }
    // At most 19 packets of 64 bytes fit in a frame.
    Rig g;
    g.attach();
    g.td(kTds, kPidOut, kData, 64 * 40, kTds + 0x10);
    g.bulk(kTds, kTds + 0x10, kEdOut);
    g.run(kMs);
    CHECK(g.toy.from_host.size() == 19 && g.get(kTds + 4) == kData + 19 * 64 && g.r(0x22C) == kEds);
    CHECK((g.get(kTds) >> 24 & 3) == 3);  // the TD's own toggle, after an odd number
    g.run(kMs);
    CHECK(g.toy.from_host.size() == 38);
    // A short packet ends it only if the TD allows one.
    for (const bool allowed : {true, false}) {
        Rig s;
        s.attach();
        s.toy.to_host[1] = {pattern(64), pattern(10)};
        s.td(kTds, kPidIn | (allowed ? kRound : 0), kData, 200, kTds + 0x10);
        s.td(kTds + 0x10, kPidIn, kData, 200, kTds + 0x20);
        s.bulk(kTds, kTds + 0x20, kEdIn);
        s.run(2 * kMs);
        CHECK(code(s.get(kTds)) == (allowed ? 0u : 9u) && s.get(kTds + 4) == kData + 74 &&
              (s.head() & 1) == (allowed ? 0u : 1u));
        CHECK(code(s.get(kTds + 0x10)) == 0xE && (s.head() & ~0xFu) == kTds + 0x10 &&
              s.read(kData + 64, 10) == pattern(10));
    }
    // An empty transfer sends an empty packet; an empty answer ends one.
    Rig e;
    e.attach();
    e.td(kTds, kPidOut, 0, 0, kTds + 0x10);
    e.bulk(kTds, kTds + 0x10, kEdOut);
    e.run(kMs);
    CHECK(e.toy.from_host == std::vector<Bytes>{{}} && code(e.get(kTds)) == 0);
    e.toy.to_host[1] = {{}};
    e.td(kTds, kPidIn | kRound, kData, 100, kTds + 0x10);
    e.bulk(kTds, kTds + 0x10, kEdIn);
    e.run(kMs);
    CHECK(code(e.get(kTds)) == 0 && e.get(kTds + 4) == kData && !e.diag.stopped());
}

TEST(ohci_errors) {
    {  // A stall stands still at once, with what was queued behind it.
        Rig g;
        g.attach();
        g.toy.stall = true;
        g.td(kTds, kPidOut | kQuiet, kData, 8, kTds + 0x10);
        g.td(kTds + 0x10, kPidOut, kData, 8, kTds + 0x20);
        g.bulk(kTds, kTds + 0x20, kEdOut);
        g.run(2 * kMs);
        CHECK(code(g.get(kTds)) == 4 && g.head() == (kTds + 0x10 | 1) && g.toy.count("out1") == 1);
        CHECK(g.r(0x20C) & kDone && g.area_done() == kTds);  // told though it asks for no interrupt
        g.toy.stall = false;
        g.set(kEds + 8, kTds + 0x10);
        g.w(0x208, 4);
        g.run(kMs);
        CHECK(code(g.get(kTds + 0x10)) == 0 && g.toy.from_host.size() == 1);
    }
    {  // Nobody answers: three tries.
        Rig g;
        g.attach();
        g.td(kTds, kPidOut, kData, 8, kTds + 0x10);
        g.bulk(kTds, kTds + 0x10, kEdOut);
        g.set(kEds, g.get(kEds) | 5);
        g.run(kMs);
        CHECK(code(g.get(kTds)) == 5 && errors(g.get(kTds)) == 2 && g.head() & 1 && g.toy.log.empty());
    }
    {  // Pulled out with a transfer under way: it fails, and then the controller rests.
        Rig g;
        g.attach();
        g.td(kTds, kPidIn, kData, 8, kTds + 0x10);
        g.bulk(kTds, kTds + 0x10, kEdIn);
        g.run(5 * kMs);
        CHECK(code(g.get(kTds)) == 0xE && g.toy.count("in1") == 5);  // asked once in every frame
        g.p.plug(nullptr);
        g.run(3 * kMs);
        CHECK(code(g.get(kTds)) == 5 && g.r(0x20C) & kDone);
        g.run(200 * kMs);
        CHECK(g.idle() && !g.diag.stopped());
        const std::uint32_t frame = g.r(0x23C);
        g.run(5 * kMs);
        CHECK(g.r(0x23C) == frame + 5);
        // A transfer for nobody fails as well.
        g.td(kTds, kPidIn, kData, 8, kTds + 0x10);
        g.bulk(kTds, kTds + 0x10, kEdIn);
        g.run(kMs);
        CHECK(code(g.get(kTds)) == 5);
        g.w(0x20C, kDone);
        g.run(5 * kMs);
        CHECK(g.r(0x20C) & kDone && g.idle());
    }
    {  // More than there is room for: what fits is kept.
        Rig g;
        g.attach();
        g.write(kData, pattern(32, 99));
        g.toy.to_host[1] = {pattern(20)};
        g.td(kTds, kPidIn | kRound, kData, 16, kTds + 0x10);
        g.bulk(kTds, kTds + 0x10, kEdIn);
        g.run(kMs);
        CHECK(code(g.get(kTds)) == 8 && g.head() & 1 && g.read(kData, 16) == pattern(16) &&
              g.read(kData + 16, 1)[0] == pattern(32, 99)[16]);
    }
    {  // Not now, then yes: nothing changes in memory before.
        Rig g;
        g.attach();
        g.toy.hold = true;
        g.td(kTds, kPidOut, kData, 100, kTds + 0x10);
        g.bulk(kTds, kTds + 0x10, kEdOut);
        const Bytes before = g.read(kTds, 16);
        g.run(3 * kMs);
        CHECK(g.read(kTds, 16) == before && g.toy.count("out1") == 3);
        g.toy.hold = false;
        g.run(kMs);
        CHECK(code(g.get(kTds)) == 0 && g.toy.from_host.size() == 2 && !g.diag.stopped());
    }
}

// The done queue: when it is handed over, and in which order.
TEST(ohci_done_queue) {
    Rig g;
    g.attach();
    const auto delay = [](unsigned frames) { return frames << 21; };
    g.td(kTds, kPidOut | kQuiet, kData, 8, kTds + 0x10);
    g.td(kTds + 0x10, kPidOut | delay(2), kData, 8, kTds + 0x20);
    g.bulk(kTds, kTds + 0x20, kEdOut);
    g.set(kArea + 0x84, 0);
    g.run(kMs);
    CHECK(g.r(0x230) == kTds + 0x10 && g.get(kTds + 0x18) == kTds && g.toy.from_host.size() == 2);
    g.run(2 * kMs);
    CHECK(!(g.r(0x20C) & kDone) && g.area_done() == 0);
    g.run(kMs);
    CHECK(g.r(0x20C) & kDone && g.area_done() == kTds + 0x10 && g.r(0x230) == 0 && g.line.back());
    // The next one waits until software has seen this one, however long.
    g.td(kTds, kPidOut, kData, 8, kTds + 0x10);
    g.bulk(kTds, kTds + 0x10, kEdOut);
    g.run(5 * kMs);
    CHECK(g.area_done() == kTds + 0x10 && g.r(0x230) == kTds);
    g.w(0x20C, kDone);
    CHECK(!g.line.back());
    g.run(kMs);
    CHECK(g.area_done() == kTds && g.r(0x20C) & kDone);
    // Bit 0 says that another interrupt waits too.
    g.w(0x20C, kDone);
    g.w(0x210, 4);
    g.run(kMs);
    g.td(kTds, kPidOut, kData, 8, kTds + 0x10);
    g.bulk(kTds, kTds + 0x10, kEdOut);
    g.run(2 * kMs);
    CHECK(g.area_done() == (kTds | 1));
    g.w(0x214, 4);
    // One that nobody wants to hear of is kept.
    g.w(0x20C, kDone | 4);
    g.td(kTds, kPidOut | kQuiet, kData, 8, kTds + 0x10);
    g.bulk(kTds, kTds + 0x10, kEdOut);
    g.run(20 * kMs);
    CHECK(g.r(0x230) == kTds && !(g.r(0x20C) & kDone));
    // The controller's reset forgets it.
    g.w(0x208, 1);
    CHECK(g.r(0x230) == 0 && g.r(0x208) == 0 && g.r(0x220) == 0 && (g.r(0x254) & 3) == 3 && !g.diag.stopped());
}

// Frame numbers, "filled", the switches of the lists, and whose turn it is.
TEST(ohci_frames) {
    Rig g;
    g.attach();
    g.toy.frames = true;
    const std::uint32_t first = g.r(0x23C);
    g.run(3 * kMs);
    CHECK(g.get(kArea + 0x80) == first + 3 &&
          g.toy.numbers == (std::vector<unsigned>{first + 1, first + 2, first + 3}));
    // Without "filled" a list is not looked at; with nothing in it "filled" goes.
    g.td(kTds, kPidOut, kData, 8, kTds + 0x10);
    g.pipe(kBulkHead, 0, 1, kEdOut, kTds, kTds + 0x10);
    g.run(2 * kMs);
    CHECK(g.toy.from_host.empty() && g.r(0x208) == 0);
    g.w(0x204, kAllLists & ~0x20u);
    g.w(0x208, 4);
    g.run(2 * kMs);
    CHECK(g.toy.from_host.empty() && g.r(0x208) == 4);  // the list is off
    g.w(0x204, kAllLists);
    g.run(kMs);
    CHECK(g.toy.from_host.size() == 1 && g.r(0x208) == 0);
    // An ED that is to be skipped, or stands still.
    for (const bool halted : {true, false}) {
        g.td(kTds, kPidOut, kData, 8, kTds + 0x10);
        g.bulk(kTds | (halted ? 1 : 0), kTds + 0x10, kEdOut | (halted ? 0 : kEdSkip));
        g.run(2 * kMs);
        CHECK(g.toy.from_host.size() == 1 && g.r(0x208) == 0);
    }
    // One to four control EDs for each bulk ED, one packet each. EDs without work do not count.
    for (unsigned ratio = 1; ratio <= 4; ratio++) {
        Rig t;
        t.attach();
        t.w(0x204, (kAllLists & ~3u) | (ratio - 1));
        for (unsigned i = 0; i < 10; i++) {
            const Addr td = kTds + 0x20 * i;
            t.td(td, kPidOut, kData, 8, td + 0x10);
            t.pipe(i < 8 ? kControlHead : kBulkHead, 0, i < 8 ? 1 : 2, kEdOut, td, td + 0x10, 64, kEds + 0x10 * i);
        }
        t.w(0x208, 6);
        t.run(kMs);
        std::vector<std::string> order;
        for (unsigned control = 0, bulk = 0; control < 8 || bulk < 2;) {
            for (unsigned i = 0; i < ratio && control < 8; i++, control++)
                order.emplace_back("out1");
            if (bulk < 2) {
                bulk++;
                order.emplace_back("out2");
            }
        }
        CHECK(t.toy.log == order && !t.diag.stopped());
    }
    // Nothing there and nothing to do: no events.
    Rig n;
    n.start();
    n.run(kMs);
    CHECK(n.idle());
    // The number's top bit changes.
    n.w(0x210, 0x20);
    n.run(0x8000 * kMs);
    CHECK(n.r(0x20C) & 0x20 && !n.diag.stopped() && !g.diag.stopped());
}

// Interrupt transfers: once in each frame whose chain has the ED.
TEST(ohci_periodic) {
    for (const Speed speed : {Speed::Full, Speed::Low}) {
        Rig g(speed);
        g.attach();
        const std::uint32_t more = kEdIn | (speed == Speed::Low ? kEdLow : 0);
        g.ed(kEds + 0x20, kEdSkip, 0, 0);
        g.ed(kEds, 0 | 2 << 7 | more | 8 << 16, kTds, kTds + 0x10, kEds + 0x20);
        for (unsigned i = 0; i < 32; i++)
            g.set(kArea + 4 * i, i % 8 == 5 ? kEds : kEds + 0x20);
        g.td(kTds, kPidIn | kRound, kData, 8, kTds + 0x10);
        g.run(32 * kMs);
        CHECK(g.toy.count("in2") == 4);
        g.toy.to_host[2] = {pattern(8)};
        g.run(9 * kMs);
        CHECK(g.read(kData, 8) == pattern(8) && code(g.get(kTds)) == 0 && g.r(0x20C) & kDone && g.area_done() == kTds);
        const std::size_t asked = g.toy.log.size();
        g.w(0x20C, kDone);
        g.w(0x204, kAllLists & ~4u);
        g.td(kTds, kPidIn | kRound, kData, 8, kTds + 0x10);
        g.set(kEds + 8, kTds);
        g.run(16 * kMs);
        CHECK(g.toy.log.size() == asked && !g.diag.stopped());  // the periodic list is off
        g.w(0x204, kAllLists);
        g.run(16 * kMs);
        CHECK(g.toy.log.size() == asked + 2);
    }
    {  // Each of the 32 slots has a chain of its own. Pulled out, a waiting transfer fails there too.
        Rig g;
        g.attach();
        g.ed(kEds, 2 << 7 | kEdIn | 8 << 16, kTds, kTds + 0x10);
        g.td(kTds, kPidIn, kData, 8, kTds + 0x10);
        for (const unsigned slot : {3u, 21u}) {
            for (unsigned i = 0; i < 32; i++)
                g.set(kArea + 4 * i, i == slot ? kEds : 0);
            const std::size_t asked = g.toy.count("in2");
            while (g.r(0x23C) % 32 != slot - 1)
                g.run(kMs);
            CHECK(g.toy.count("in2") == asked);
            g.run(kMs);
            CHECK(g.toy.count("in2") == asked + 1);
        }
        for (unsigned i = 0; i < 32; i++)
            g.set(kArea + 4 * i, kEds);
        g.p.plug(nullptr);
        g.run(4 * kMs);
        CHECK(code(g.get(kTds)) == 5 && g.r(0x20C) & kDone && !g.diag.stopped());
    }
    // At low speed a packet takes eight times as long: eight of 8 bytes fill a frame, a ninth is an overrun.
    Rig g(Speed::Low);
    g.attach();
    for (unsigned i = 0; i < 9; i++) {
        g.ed(kEds + 0x10 * i, 1 << 7 | kEdOut | kEdLow | 8 << 16, kTds + 0x20 * i, kTds + 0x20 * i + 0x10,
             i < 8 ? kEds + 0x10 * (i + 1) : 0);
        g.td(kTds + 0x20 * i, kPidOut, kData, 8, kTds + 0x20 * i + 0x10);
    }
    g.set(kArea + 4 * ((g.r(0x23C) + 1) % 32), kEds);
    g.run(kMs);
    CHECK(g.toy.from_host.size() == 8 && g.r(0x20C) & 1 && !g.diag.stopped());
}

// An isochronous TD: `packets` of `size` bytes, one behind the other, for the frames from `frame` on.
void iso_td(Rig& g, Addr at, unsigned frame, unsigned packets, Addr data, unsigned size, Addr next) {
    g.set(at, (frame & 0xFFFF) | (packets - 1) << 24 | kFresh);
    g.set(at + 4, data & ~0xFFFu);
    g.set(at + 8, next);
    g.set(at + 12, data + packets * size - 1);
    for (unsigned i = 0; i < 8; i++)
        CHECK(g.bus.write(at + 16 + 2 * i, 2, 0xE000 | ((data & 0xFFF) + i * size)));
}

// What became of one of its packets: the condition code and the size.
std::pair<unsigned, unsigned> iso_packet(Rig& g, Addr td, unsigned n) {
    const std::uint32_t word = g.get(td + 16 + 4 * (n / 2)) >> 16 * (n % 2) & 0xFFFF;
    return {word >> 12, word & 0x7FF};
}

TEST(ohci_isochronous) {
    using Packet = std::pair<unsigned, unsigned>;
    const auto pipe = [](Rig& g, std::uint32_t direction, unsigned largest, Addr tail) {
        g.ed(kEds, 1 << 7 | direction | kEdIso | largest << 16, kTds, tail);
        for (unsigned i = 0; i < 32; i++)
            g.set(kArea + 4 * i, kEds);
    };
    {  // Out, over the end of a page: one packet in each of its frames and none before
        Rig g;
        g.attach();
        const Addr data = kData + 0xE80;
        g.write(data, pattern(8 * 192));
        const unsigned now = g.r(0x23C);
        iso_td(g, kTds, now + 3, 8, data, 192, kTds + 0x20);
        pipe(g, kEdOut, 192, kTds + 0x20);
        g.run(2 * kMs);
        CHECK(g.toy.from_host.empty());
        for (unsigned i = 0; i < 8; i++) {
            CHECK(g.head() == kTds);
            g.run(kMs);
            CHECK(g.toy.from_host.size() == i + 1 && g.toy.from_host[i] == g.read(data + 192 * i, 192));
            CHECK(iso_packet(g, kTds, i) == Packet(0, 0));
        }
        CHECK(g.head() == kTds + 0x20 && code(g.get(kTds)) == 0);
        g.run(kMs);
        CHECK(g.r(0x20C) & kDone && g.area_done() == kTds && !g.diag.stopped());
    }
    {  // In: whole, short, empty, too long, and nobody who answers. None of them halts the endpoint.
        Rig g;
        g.attach();
        iso_td(g, kTds, g.r(0x23C) + 1, 5, kData, 96, kTds + 0x20);
        pipe(g, kEdIn, 96, kTds + 0x20);
        g.toy.to_host[1] = {pattern(96, 1), pattern(40, 2), {}, pattern(100, 3)};
        g.run(5 * kMs);
        CHECK(iso_packet(g, kTds, 0) == Packet(0, 96) && iso_packet(g, kTds, 1) == Packet(9, 40));
        CHECK(iso_packet(g, kTds, 2) == Packet(9, 0) && iso_packet(g, kTds, 3) == Packet(8, 96));
        CHECK(iso_packet(g, kTds, 4) == Packet(5, 0) && iso_packet(g, kTds, 5) == Packet(0xE, 5 * 96));
        CHECK(g.read(kData, 96) == pattern(96, 1) && g.read(kData + 96, 40) == pattern(40, 2));
        CHECK(g.head() == kTds + 0x20 && code(g.get(kTds)) == 0 && !g.diag.stopped());
    }
    {  // Too late, by a frame number that comes round: it is done with an overrun, and the one behind has this frame.
        Rig g;
        g.attach();
        iso_td(g, kTds, g.r(0x23C) - 7, 8, kData, 8, kTds + 0x20);
        iso_td(g, kTds + 0x20, g.r(0x23C) + 1, 1, kData, 8, kTds + 0x40);
        pipe(g, kEdOut, 8, kTds + 0x40);
        g.run(kMs);
        CHECK(code(g.get(kTds)) == 8 && code(g.get(kTds + 0x20)) == 0 && g.toy.from_host.size() == 1);
        CHECK(g.head() == kTds + 0x40 && !g.diag.stopped());
    }
    // Switched off, it is where the periodic list ends.
    Rig g;
    g.attach();
    iso_td(g, kTds, g.r(0x23C) + 2, 8, kData, 8, kTds + 0x20);
    pipe(g, kEdOut, 8, kTds + 0x20);
    g.w(0x204, kAllLists & ~8u);
    g.run(5 * kMs);
    CHECK(g.toy.from_host.empty() && g.head() == kTds);
    g.w(0x204, kAllLists);
    g.run(kMs);
    CHECK(g.toy.from_host.size() == 1);
}

// Its lists end at address 0, so memory that is wiped while it runs only empties them.
TEST(ohci_lists_wiped) {
    Rig g;
    g.attach();
    g.td(kTds, 0, kData, 8, kTds + 0x10);
    g.bulk(kTds, kTds + 0x10, kEdIn);
    g.run(3 * kMs);
    for (Addr at = kMemory; at < kMemory + 0x8000; at += 4)
        g.set(at, 0);
    const std::size_t asked = g.toy.count("in1");
    CHECK(asked > 0);
    g.run(5 * kMs);
    CHECK(!g.diag.stopped() && g.toy.count("in1") == asked);
}

TEST(ohci_unknown) {
    const auto stops = [](const char* word, const std::function<void(Rig&)>& what) {
        Rig g;
        g.attach();
        what(g);
        g.run(3 * kMs);
        return g.stopped_for(word) && g.diag.report().detail.starts_with("usb host 2");
    };
    const auto pipe = [](std::uint32_t more, std::uint32_t td, unsigned largest = 64, unsigned size = 8) {
        return [=](Rig& g) {
            g.td(kTds, td, kData, size, kTds + 0x10);
            g.pipe(kBulkHead, 0, 1, more, kTds, kTds + 0x10, largest);
            g.w(0x208, 4);
        };
    };
    CHECK(stops("isochronous", pipe(kEdIn | kEdIso, 0)));
    CHECK(stops("packet size", pipe(kEdIn, 0, 65)));
    CHECK(stops("packet size", pipe(kEdIn, 0, 0)));
    CHECK(stops("packet size", pipe(kEdIn | kEdLow, 0, 9)));
    CHECK(stops("bad PID", pipe(0, 3 << 19)));
    CHECK(stops("SETUP", pipe(0, kPidSetup, 64, 7)));
    CHECK(stops("outside memory", [&](Rig& g) {
        pipe(kEdOut, 0)(g);
        g.set(kTds + 4, 0x10000000);
        g.set(kTds + 12, 0x10000007);
    }));
    CHECK(stops("before it begins", [&](Rig& g) {
        pipe(kEdOut, 0)(g);
        g.set(kTds + 12, kData - 2 + 0);
        g.set(kTds + 4, kData + 8);
        g.set(kTds + 12, kData);
    }));
    CHECK(stops("outside memory", [&](Rig& g) {
        pipe(kEdOut, 0)(g);
        g.set(kEds + 8, 0x10000000);
    }));
    CHECK(stops("does not end", [&](Rig& g) {
        pipe(kEdOut | kEdSkip, 0)(g);
        g.set(kEds + 12, kEds);
    }));
    CHECK(stops("does not end", [&](Rig& g) {
        g.ed(kEds, kEdSkip, 0, 0, kEds);
        for (unsigned i = 0; i < 32; i++)
            g.set(kArea + 4 * i, kEds);
    }));
    CHECK(stops("suspending", [](Rig& g) { g.w(0x254, 4); }));
    CHECK(stops("suspending", [](Rig& g) { g.w(0x204, 0xFF); }));
    const auto isochronous = [](std::uint32_t more, unsigned largest, unsigned size) {
        return [=](Rig& g) {
            iso_td(g, kTds, g.r(0x23C) + 1, 2, kData, size, kTds + 0x20);
            g.ed(kEds, 1 << 7 | more | kEdIso | largest << 16, kTds, kTds + 0x20);
            for (unsigned i = 0; i < 32; i++)
                g.set(kArea + 4 * i, kEds);
        };
    };
    CHECK(stops("isochronous packet", isochronous(kEdOut, 64, 65)));
    CHECK(stops("isochronous endpoint", isochronous(kEdOut, 1024, 8)));
    CHECK(stops("isochronous endpoint", isochronous(kEdOut | kEdLow, 8, 8)));
    CHECK(stops("isochronous endpoint", isochronous(0, 8, 8)));
    // An empty TD queue of an isochronous ED is nothing to stop for.
    Rig g;
    g.attach();
    g.pipe(kBulkHead, 0, 1, kEdIso | kEdIn, kTds, kTds);
    g.w(0x208, 4);
    g.run(3 * kMs);
    CHECK(!g.diag.stopped());
}

// ---- the hub

struct HubRig : Rig {
    UsbHub hub{diag, scheduler};
    HubRig() {
        attach(&hub);
        CHECK(control(0, 0, 5, 1, 0, 0) == 0 && control(1, 0, 9, 1, 0, 0) == 0);
    }
    HubRig(const HubRig&) = delete;
    HubRig& operator=(const HubRig&) = delete;
    HubRig(HubRig&&) = delete;
    HubRig& operator=(HubRig&&) = delete;
    ~HubRig() { p.plug(nullptr); }
    std::uint32_t status(unsigned port) {
        Bytes data;
        CHECK(control(1, 0xA3, 0, 0, port, 4, &data) == 0 && data.size() == 4);
        return rd32(data, 0);
    }
    void feature(bool on, unsigned what, unsigned port) { CHECK(control(1, 0x23, on ? 3 : 1, what, port, 0) == 0); }
    // What the interrupt pipe says, or 0 if it has nothing to say.
    unsigned changes() {
        Bytes packet;
        return hub.in(1, packet) == UsbLink::Answer::Ack && packet.size() == 1 ? packet[0] : 0;
    }
};

TEST(usb_hub_ports) {
    HubRig g;
    Bytes data;
    CHECK(g.control(1, 0x80, 6, 0x100, 0, 18, &data) == 0 && data.size() == 18 && data[4] == 9 && data[17] == 1);
    CHECK(g.control(1, 0x80, 6, 0x200, 0, 255, &data) == 0 && data.size() == 25 && data[2] == 25 && data[14] == 9 &&
          data[21] == 3);
    CHECK(g.control(1, 0xA0, 6, 0x2900, 0, 32, &data) == 0 && data.size() == 9 && data[2] == 4);
    CHECK(g.control(1, 0xA0, 0, 0, 0, 4, &data) == 0 && data == Bytes(4));
    CHECK(g.control(1, 0x80, 0, 0, 0, 2, &data) == 0 && data == (Bytes{1, 0}));
    CHECK(g.control(1, 0x80, 8, 0, 0, 1, &data) == 0 && data == Bytes{1});

    Toy toy;
    g.hub.plug(2, &toy);
    CHECK(g.changes() == 0 && g.status(2) == 0);  // no power, so nobody
    g.feature(true, 8, 2);
    CHECK(g.changes() == 4 && g.status(2) == 0x10101 && g.status(1) == 0);
    g.feature(false, 16, 2);
    CHECK(g.changes() == 0 && g.status(2) == 0x101);
    g.feature(true, 4, 2);
    CHECK(toy.resets_begun == 1);
    g.run(20 * kMs);
    CHECK(toy.resets_ended == 1 && g.changes() == 4 && g.status(2) == 0x100103);
    g.feature(false, 20, 2);
    // Behind the hub, at an address of its own.
    CHECK(g.control(0, 0x80, 6, 0x100, 0, 18, &data) == 0 && data[0] == 0xA0);
    CHECK(g.control(0, 0, 5, 2, 0, 0) == 0 && g.control(2, 0x80, 6, 0x100, 0, 18, &data) == 0 && data[0] == 0xA0);
    CHECK(g.control(1, 0x80, 6, 0x100, 0, 18, &data) == 0 && data[0] == 18);
    // A port that is switched off by software passes nothing on.
    g.feature(false, 1, 2);
    CHECK(g.status(2) == 0x101 && g.control(2, 0x80, 6, 0x100, 0, 18) == 5);
    g.feature(true, 4, 2);
    g.run(20 * kMs);
    g.feature(false, 20, 2);
    CHECK(g.control(0, 0x80, 6, 0x100, 0, 18) == 0);  // the reset took its address
    // Frames are passed on to who wants them.
    const std::size_t none = toy.numbers.size();
    g.run(3 * kMs);
    CHECK(none == 0 && toy.numbers.empty());
    toy.frames = true;
    g.run(3 * kMs);
    CHECK(toy.numbers.size() == 3);
    // Out; and in the middle of a reset.
    g.hub.plug(2, nullptr);
    CHECK(!toy.on_change && g.changes() == 4 && g.status(2) == 0x10100);
    g.feature(false, 16, 2);
    g.hub.plug(2, &toy);
    g.feature(true, 4, 2);
    g.hub.plug(2, nullptr);
    g.run(20 * kMs);
    CHECK(g.status(2) == 0x10100 && !g.diag.stopped());
    // Nobody to reset.
    g.feature(true, 4, 3);
    g.run(20 * kMs);
    CHECK(g.status(3) == 0);
    // Power off; and a reset of the hub, which begins anew.
    g.hub.plug(2, &toy);
    g.feature(false, 8, 2);
    CHECK(g.status(2) == 0 && g.changes() == 0);
    g.feature(true, 8, 2);
    g.reset_port();
    CHECK(g.control(0, 0, 5, 1, 0, 0) == 0 && g.control(1, 0, 9, 1, 0, 0) == 0 && g.status(2) == 0 &&
          !g.diag.stopped());
}

TEST(usb_hub_speeds) {
    HubRig g;
    Toy low(Speed::Low);
    Toy full;
    Toy high(Speed::High);
    unsigned port = 1;
    for (Toy* toy : {&low, &full, &high})
        g.hub.plug(port++, toy);
    for (port = 1; port <= 3; port++) {
        g.feature(true, 8, port);
        g.feature(true, 4, port);
        g.run(20 * kMs);
        CHECK((g.status(port) & 0x203) == (port == 1 ? 0x203u : 0x003u));
        const std::uint32_t speed = port == 1 ? kEdLow : 0;
        CHECK(g.control(0, 0, 5, 1 + port, 0, 0, nullptr, speed, 8) == 0);
        CHECK(g.control(1 + port, 0x80, 6, 0x100, 0, 8, nullptr, speed, 8) == 0);
        CHECK(g.control(1 + port, 0x80, 6, 0x100, 0, 8, nullptr, speed ^ kEdLow, 8) == 5);
    }
    CHECK(high.fell && !low.fell && !full.fell && !g.diag.stopped());
    Toy stubborn(Speed::High);
    stubborn.can_fall = false;
    g.hub.plug(4, &stubborn);
    g.feature(true, 8, 4);
    g.feature(true, 4, 4);
    g.run(20 * kMs);
    CHECK(g.stopped_for("only high speed"));
}

TEST(usb_hub_unknown) {
    const auto stops = [](unsigned type, unsigned request, unsigned value, unsigned index) {
        HubRig g;
        CHECK(g.control(1, type, request, value, index, type & 0x80 ? 4 : 0) == 4);
        return g.stopped_for("hub: request");
    };
    CHECK(stops(0x80, 6, 0x300, 0));
    CHECK(stops(0x23, 3, 2, 1));  // suspend
    CHECK(stops(0x23, 1, 21, 1));
    CHECK(stops(0x23, 3, 8, 5));  // four ports
    CHECK(stops(0x23, 3, 8, 0));
    CHECK(stops(0xA3, 0, 0, 5));
    CHECK(stops(0x00, 9, 2, 0));
    HubRig g;
    Bytes packet;
    CHECK(g.hub.in(2, packet) == UsbLink::Answer::Stall && g.stopped_for("endpoint 2"));
    HubRig h;
    CHECK(h.hub.out(1, Bytes(3)) == UsbLink::Answer::Stall && h.stopped_for("OUT of 3"));
}

}  // namespace

}  // namespace vitaemu
