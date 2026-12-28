// The EHCI port with a device in it and its lists, driven with hand-made lists as the kernel's
// driver makes them, against a toy device.
#include <algorithm>
#include <array>
#include <deque>
#include <string>
#include <vector>

#include "hw/usb/host_ports.h"
#include "test_util.h"

namespace vitaemu {

namespace {

constexpr Picoseconds kMs = 1'000'000'000, kMicroframe = kMs / 8;
constexpr Addr kMemory = 0x40000000, kFrames = 0x40001000, kHead = 0x40002000, kAnchor = 0x40002040, kPipe = 0x40002080,
               kSecond = 0x400020C0, kTransfers = 0x40003000, kData = 0x40010000;
constexpr std::uint32_t kEnd = 1, kQueueHead = 2;
constexpr std::uint32_t kHigh = 0x2000, kDtc = 0x4000, kListHead = 0x8000, kMult = 0x40000000;
constexpr std::uint32_t kPing = 1, kXact = 8, kHalted = 0x40, kActive = 0x80, kOut = 0, kIn = 0x100, kSetup = 0x200,
                        kThree = 0xC00, kIoc = 0x8000, kToggle = 0x80000000;

constexpr std::uint32_t bytes(std::uint32_t n) { return n << 16; }
constexpr std::uint32_t left(std::uint32_t token) { return token >> 16 & 0x7FFF; }

struct Toy : UsbLink {
    bool up = true, frames = false, stall = false, hold = false;  // hold: OUT is not taken
    unsigned resets_begun = 0, resets_ended = 0, address = 0, configured = 0;
    std::vector<unsigned> numbers;  // of the frames
    std::vector<std::string> log;
    std::vector<std::array<std::uint8_t, 8>> setups;
    std::array<std::deque<Bytes>, 16> to_host;
    std::vector<Bytes> from_host;

    bool pulled_up() const override { return up; }
    void begin_bus_reset() override {
        resets_begun++;
        address = 0;
    }
    void end_bus_reset() override { resets_ended++; }
    bool wants_frames() const override { return frames; }
    void start_of_frame(unsigned number) override { numbers.push_back(number); }
    void changed() {
        if (on_change)
            on_change();
    }
    Answer setup(std::span<const std::uint8_t, 8> p) override {
        std::array<std::uint8_t, 8> packet{};
        std::ranges::copy(p, packet.begin());
        setups.push_back(packet);
        log.emplace_back("setup");
        to_host[0].clear();
        const unsigned value = packet[2] | packet[3] << 8;
        const unsigned length = packet[6] | packet[7] << 8;
        Bytes reply;
        if (packet[1] == 6 && value >> 8 == 1) {
            reply = {18, 1, 0, 2, 0, 0, 0, 64, 0x24, 0x04, 0x00, 0x95, 0, 1, 0, 0, 0, 1};
        } else if (packet[1] == 6 && value >> 8 == 2) {
            reply.assign(100, 0x5A);
            reply[0] = 9;
            reply[1] = 2;
            reply[2] = 100;
            reply[3] = 0;
        } else if (packet[1] == 5) {
            address = value;
        } else if (packet[1] == 9) {
            configured = value;
        }
        if (reply.size() > length)
            reply.resize(length);
        for (std::size_t at = 0; at < reply.size(); at += 64) {
            const ByteSpan part = ByteSpan(reply).subspan(at, std::min<std::size_t>(64, reply.size() - at));
            to_host[0].emplace_back(part.begin(), part.end());
        }
        if (!(packet[0] & 0x80))
            to_host[0].emplace_back();  // the status stage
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
};

struct Rig {
    Diagnostics diag;
    Scheduler scheduler;
    Bus bus;
    Toy toy, other;  // before the controller: they outlive it
    Picoseconds skew = 0;
    UsbHostPorts p{"usb host 2", bus, diag, scheduler, [this] { return scheduler.now() + skew; }};
    std::vector<bool> line;
    unsigned alarms = 0;
    Rig() {
        bus.map_ram(kMemory, std::make_shared<Ram>(0x40000), 0, 0x40000, "ram");
        p.on_ehci_interrupt = [this](bool level) { line.push_back(level); };
        p.on_alarm_set = [this] { alarms++; };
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
    std::uint32_t status() { return r(0x14) & 0x3F; }
    bool idle() const { return scheduler.until_next_event() == UINT64_MAX; }

    // The driver's order: start, give the port to EHCI, power, reset the port.
    void power() {
        w(0x50, 1);
        w(0x54, r(0x54) | 0x1000);
    }
    void reset_port() {
        w(0x54, r(0x54) | 0x100);
        w(0x54, r(0x54) & ~0x100u);
    }
    void start() {
        // An empty ring: its head and one anchor, both halted.
        queue(kHead, kAnchor, kListHead, 0, kHalted);
        queue(kAnchor, kHead, 0, 0, kHalted);
        w(0x28, kHead);
        w(0x24, kFrames);
        for (unsigned i = 0; i < 1024; i++)
            set(kFrames + 4 * i, kEnd);
        w(0x10, 0x00010008);
        w(0x10, r(0x10) | 0x31);
    }
    void attach() {
        p.plug(&toy);
        start();
        power();
        w(0x54, r(0x54));
        reset_port();
        w(0x14, 0x3F);
        w(0x18, 0x07);
        line.clear();
        CHECK(r(0x54) == 0x1005 && !diag.stopped());
    }

    void queue(Addr at, Addr next, std::uint32_t what, Addr transfer = 0, std::uint32_t token = 0) {
        set(at, next | kQueueHead);
        set(at + 4, what);
        set(at + 8, kMult);
        set(at + 12, 0);
        set(at + 16, transfer ? transfer : kEnd);
        set(at + 20, kEnd);
        set(at + 24, token);
        for (Addr i = 28; i < 48; i += 4)
            set(at + i, 0);
    }
    // A pipe behind the anchor.
    void pipe(unsigned address, unsigned endpoint, unsigned largest = 512, std::uint32_t more = 0, Addr transfer = 0) {
        queue(kPipe, kHead, address | endpoint << 8 | kHigh | largest << 16 | more, transfer);
        set(kAnchor, kPipe | kQueueHead);
    }
    void transfer(Addr at, std::uint32_t token, Addr data = 0, Addr next = kEnd, Addr alternate = kEnd) {
        set(at, next);
        set(at + 4, alternate);
        set(at + 8, token);
        set(at + 12, data);
        for (unsigned i = 1; i < 5; i++)
            set(at + 12 + 4 * i, data ? (data & ~0xFFFu) + 0x1000 * i : 0);
    }
    Bytes read(Addr at, std::size_t n) const {
        Bytes out(n);
        CHECK(bus.read_block(at, out));
        return out;
    }
};

Bytes pattern(std::size_t n, unsigned seed = 0) {
    Bytes out(n);
    for (std::size_t i = 0; i < n; i++)
        out[i] = static_cast<std::uint8_t>(i * 7 + i / 251 + seed);
    return out;
}

void queue_packets(std::deque<Bytes>& into, const Bytes& data, std::size_t largest = 512) {
    for (std::size_t at = 0; at < data.size(); at += largest) {
        const ByteSpan part = ByteSpan(data).subspan(at, std::min(largest, data.size() - at));
        into.emplace_back(part.begin(), part.end());
    }
}

TEST(ehci_port) {
    Rig g;
    g.p.plug(&g.toy);
    CHECK(g.r(0x54) == 0x2000 && g.status() == 0 && g.idle());  // the companion's port shows nobody
    g.w(0x18, 0x07);
    g.w(0x50, 1);
    CHECK(g.r(0x54) == 0 && g.line.empty());  // no power
    g.w(0x54, 0x1000);
    CHECK(g.r(0x54) == 0x1803 && g.status() == 4 && g.line == std::vector<bool>{true});  // connected, J, changed
    g.w(0x14, 4);
    CHECK(g.line.size() == 2 && !g.line.back());
    g.w(0x54, g.r(0x54));  // the change is cleared by writing it back
    CHECK(g.r(0x54) == 0x1801 && g.status() == 0);
    g.w(0x54, g.r(0x54) | 0x100);
    CHECK(g.r(0x54) == 0x1101 && g.toy.resets_begun == 1 && g.toy.resets_ended == 0);
    g.w(0x54, g.r(0x54));  // held
    CHECK(g.r(0x54) == 0x1101 && g.toy.resets_begun == 1);
    g.w(0x54, g.r(0x54) & ~0x100u);
    CHECK(g.r(0x54) == 0x1005 && g.toy.resets_ended == 1 && g.status() == 0);  // enabled, and no enable change
    g.w(0x54, g.r(0x54) | 0x2A);  // writing the change bits back leaves the port enabled
    CHECK(g.r(0x54) == 0x1005);
    g.w(0x54, g.r(0x54) & ~4u);  // software disables
    CHECK(g.r(0x54) == 0x1801);
    g.w(0x54, g.r(0x54) | 4);  // and cannot enable
    CHECK(g.r(0x54) == 0x1801);
    g.reset_port();
    CHECK(g.r(0x54) == 0x1005 && g.toy.resets_ended == 2);
    // Pulled out, and put back.
    g.line.clear();
    g.p.plug(nullptr);
    CHECK(g.r(0x54) == 0x1002 && g.status() == 4 && g.line == std::vector<bool>{true} && !g.toy.on_change);
    g.w(0x14, 4);
    g.w(0x54, g.r(0x54));
    g.p.plug(&g.toy);
    CHECK(g.r(0x54) == 0x1803 && g.status() == 4);
    g.w(0x14, 4);
    g.w(0x54, g.r(0x54));
    // The device's own pull-up does the same, seen at the next microframe.
    g.toy.up = false;
    g.toy.changed();
    CHECK(g.r(0x54) == 0x1801 && g.scheduler.until_next_event() <= kMicroframe);
    g.run(kMicroframe);
    CHECK(g.r(0x54) == 0x1002 && g.status() == 4 && g.idle());
    g.toy.up = true;
    g.toy.changed();
    g.run(kMicroframe);
    CHECK(g.r(0x54) == 0x1803);
    // Power off shows nothing and tells of no change; power on finds the device again.
    g.reset_port();
    g.w(0x54, g.r(0x54) | 2);
    g.w(0x14, 4);
    g.w(0x54, g.r(0x54) & ~0x1000u);
    CHECK(g.r(0x54) == 0 && g.status() == 0 && g.idle());
    g.w(0x54, 0x1000);
    CHECK(g.r(0x54) == 0x1803 && g.status() == 4);
    // Another device in its place.
    g.reset_port();
    g.w(0x54, g.r(0x54) | 2);
    g.p.plug(&g.other);
    CHECK(g.r(0x54) == 0x1803 && !g.toy.on_change && g.other.on_change);
    // The controller's reset leaves the device in; the unit's too.
    g.w(0x54, g.r(0x54) | 0x100);
    const unsigned ended = g.other.resets_ended;
    g.w(0x10, 2);
    CHECK(g.r(0x54) == 0x2000 && g.other.resets_ended == ended + 1 && g.idle());
    g.power();
    CHECK(g.r(0x54) == 0x1803);
    g.p.reset();
    CHECK(g.r(0x54) == 0x2000 && g.idle() && !g.diag.stopped());
    g.power();
    CHECK(g.r(0x54) == 0x1803);
    // An empty port again: as it was before anything was ever in it.
    g.p.plug(nullptr);
    g.w(0x54, g.r(0x54));
    CHECK(g.r(0x54) == 0x1000 && !g.diag.stopped());
    g.w(0x54, 0x1100);
    CHECK(g.diag.stopped() && g.diag.report().detail.find("empty port") != std::string::npos);

    const auto stops = [](std::uint32_t add, const char* word) {
        Rig h;
        h.attach();
        h.w(0x54, h.r(0x54) | add);
        return h.diag.stopped() && h.diag.report().detail.starts_with("usb host 2") &&
               h.diag.report().detail.find(word) != std::string::npos;
    };
    CHECK(stops(0x80, "suspend"));
    CHECK(stops(0x40, "suspend"));
    CHECK(stops(0x00100000, "unknown bits"));
    CHECK(stops(0x200, "unknown bits"));
    Rig h;  // a device that does not want to be seen is nobody
    h.toy.up = false;
    h.p.plug(&h.toy);
    h.power();
    CHECK(h.r(0x54) == 0x1000);
    h.w(0x54, 0x1100);
    CHECK(h.diag.stopped() && h.toy.resets_begun == 0);
}

TEST(ehci_async) {
    {  // A ring: halted anchors are passed, the pipe's transfer is done.
        Rig g;
        g.attach();
        g.transfer(kTransfers, kActive | kIn | kThree | bytes(1024) | kIoc, kData);
        g.transfer(kTransfers + 0x40, kActive | kOut | kThree | bytes(8), kData);
        g.queue(kAnchor, kHead, 1 | kHigh | 512 << 16, kTransfers + 0x40, kHalted);  // halted: not to be touched
        g.pipe(0, 1, 512, 0, kTransfers);
        queue_packets(g.toy.to_host[1], pattern(1024));
        g.run(kMicroframe);
        CHECK(g.read(kData, 1024) == pattern(1024) && g.get(kTransfers + 8) == (kIn | kThree | kIoc | 0x0000));
        CHECK(g.get(kPipe + 12) == kTransfers && g.get(kPipe + 24) == g.get(kTransfers + 8));
        CHECK((g.get(kPipe + 28) & 0xFFF) == 0x400 && g.get(kTransfers + 0x48) & kActive);
        CHECK(g.status() == 1 && g.line == std::vector<bool>{true} && !g.diag.stopped());
        CHECK(g.toy.log == (std::vector<std::string>{"in1", "in1"}));
        g.w(0x14, 1);
        g.run(5 * kMs);
        CHECK(g.status() == 0 && g.toy.log.size() == 2);  // nothing left to do
    }
    {  // A short packet: the alternate next, and a word even without IOC.
        for (const bool with_alternate : {true, false}) {
            Rig g;
            g.attach();
            const Addr a = kTransfers;
            const Addr b = a + 0x40;
            const Addr c = a + 0x80;
            g.transfer(a, kActive | kIn | kThree | bytes(1024), kData, b, with_alternate ? c : kEnd);
            g.transfer(b, kActive | kIn | kThree | bytes(512) | kIoc, kData + 0x1000);
            g.transfer(c, kActive | kIn | kThree | bytes(512) | kIoc, kData + 0x2000);
            g.pipe(0, 1, 512, 0, a);
            g.toy.to_host[1] = {pattern(100)};
            g.run(kMicroframe);
            CHECK(left(g.get(a + 8)) == 924 && !(g.get(a + 8) & kActive) && g.status() == 1);
            g.toy.to_host[1] = {pattern(512, 3)};
            g.run(kMs);
            const Addr took = with_alternate ? c : b;
            const Addr not_taken = with_alternate ? b : c;
            CHECK(!(g.get(took + 8) & kActive) && left(g.get(took + 8)) == 0 && g.get(not_taken + 8) & kActive);
            CHECK(g.read(with_alternate ? kData + 0x2000 : kData + 0x1000, 512) == pattern(512, 3) &&
                  !g.diag.stopped());
        }
        // A whole last packet is not short: no word without IOC.
        Rig g;
        g.attach();
        g.transfer(kTransfers, kActive | kIn | kThree | bytes(512), kData);
        g.pipe(0, 1, 512, 0, kTransfers);
        g.toy.to_host[1] = {pattern(512)};
        g.run(kMicroframe);
        CHECK(!(g.get(kTransfers + 8) & kActive) && g.status() == 0);
    }
    // Page crossings, at every kind of offset, pages in no order.
    for (const unsigned offset : {0u, 1u, 511u, 512u, 0x800u, 0xE00u, 0xE01u, 0xFFFu}) {
        for (const bool to_host : {true, false}) {
            Rig g;
            g.attach();
            const unsigned size = 0x5000 - offset;
            constexpr std::array<Addr, 5> page{kData + 0x6000, kData + 0x2000, kData + 0x9000, kData, kData + 0x4000};
            g.transfer(kTransfers, kActive | (to_host ? kIn : kOut) | kThree | bytes(size) | kIoc);
            g.set(kTransfers + 12, page[0] | offset);
            for (unsigned i = 1; i < 5; i++)
                g.set(kTransfers + 12 + 4 * i, page[i]);
            const Bytes data = pattern(size, offset);
            const auto memory = [&](bool write) {
                Bytes out;
                for (std::size_t done = 0, i = 0; done < size; i++) {
                    const Addr at = page[i] + (i ? 0 : offset);
                    const std::size_t part = std::min<std::size_t>(size - done, 0x1000 - (i ? 0 : offset));
                    if (write)
                        CHECK(g.bus.write_block(at, ByteSpan(data).subspan(done, part)));
                    const Bytes piece = g.read(at, part);
                    out.insert(out.end(), piece.begin(), piece.end());
                    done += part;
                }
                return out;
            };
            g.pipe(0, 1, 512, 0, kTransfers);
            if (to_host) {
                queue_packets(g.toy.to_host[1], data);
            } else {
                memory(true);
            }
            g.run(4 * kMicroframe);
            CHECK(!(g.get(kTransfers + 8) & kActive) && left(g.get(kTransfers + 8)) == 0 && !g.diag.stopped());
            if (to_host) {
                CHECK(memory(false) == data);
            } else {
                Bytes got;
                for (const Bytes& packet : g.toy.from_host) {
                    CHECK(packet.size() <= 512);
                    got.insert(got.end(), packet.begin(), packet.end());
                }
                CHECK(got == data && g.toy.from_host.size() == (size + 511) / 512);
            }
        }
    }
    {  // A descriptor can begin at a later page, and an empty one sends an empty packet.
        Rig g;
        g.attach();
        g.transfer(kTransfers, kActive | kOut | kThree | 2 << 12 | bytes(16), kData, kTransfers + 0x40);
        g.set(kTransfers + 12, 0x20);
        g.set(kTransfers + 20, kData + 0x3000);
        g.transfer(kTransfers + 0x40, kActive | kOut | kThree | kIoc);
        CHECK(g.bus.write_block(kData + 0x3020, pattern(16, 9)));
        g.pipe(0, 2, 512, 0, kTransfers);
        g.run(kMicroframe);
        CHECK(g.toy.from_host == (std::vector<Bytes>{pattern(16, 9), {}}) && g.status() == 1);
    }
    {  // Data toggle: the queue head's own, or the descriptor's.
        Rig g;
        g.attach();
        const Addr a = kTransfers;
        const Addr b = a + 0x40;
        const Addr c = a + 0x80;
        g.transfer(a, kActive | kOut | kThree | bytes(8), kData, b);
        g.transfer(b, kActive | kOut | kThree | bytes(8), kData, c);
        g.transfer(c, kActive | kOut | kThree | bytes(1024), kData);
        g.pipe(0, 2, 512, 0, a);
        g.run(kMicroframe);
        CHECK(g.get(a + 8) & kToggle && !(g.get(b + 8) & kToggle) &&
              !(g.get(c + 8) & kToggle));  // 1, 0, then 2 packets
        CHECK(g.get(kPipe + 24) >> 31 == 0);
        g.transfer(a, kActive | kOut | kThree | bytes(8) | kToggle, kData);
        g.pipe(0, 2, 512, kDtc, a);
        g.run(kMs);
        CHECK(!(g.get(a + 8) & kToggle));  // began at 1
        g.transfer(a, kActive | kOut | kThree | bytes(8), kData);
        g.pipe(0, 2, 512, kDtc, a);
        g.set(kPipe + 24, kToggle);
        g.run(kMs);
        CHECK(g.get(a + 8) & kToggle);  // began at 0
    }
    {  // A stall halts the queue head until software clears it.
        for (const std::uint32_t pid : {kOut, kIn}) {
            Rig g;
            g.attach();
            g.transfer(kTransfers, kActive | pid | kThree | bytes(8), kData, kTransfers + 0x40);
            g.transfer(kTransfers + 0x40, kActive | pid | kThree | bytes(8), kData);
            g.pipe(0, 2, 512, 0, kTransfers);
            g.toy.stall = true;
            g.run(10 * kMs);
            CHECK(g.get(kTransfers + 8) == (pid | kThree | bytes(8) | kHalted) &&
                  g.get(kPipe + 24) == g.get(kTransfers + 8));
            CHECK(g.status() == 2 && g.toy.log.size() == 1 && g.get(kTransfers + 0x48) & kActive);
            g.toy.stall = false;
            g.toy.to_host[2] = {pattern(8)};
            g.set(kPipe + 16, kTransfers + 0x40);
            g.set(kPipe + 24, 0);
            g.run(kMs);
            CHECK(!(g.get(kTransfers + 0x48) & (kActive | kHalted)) && g.toy.log.size() == 2);
        }
    }
    {  // Nak: the transfer stays, and the device's on_change brings the next look forward.
        Rig g;
        g.attach();
        g.transfer(kTransfers, kActive | kIn | kThree | bytes(512) | kIoc, kData);
        g.pipe(0, 1, 512, 0, kTransfers);
        g.run(kMicroframe);
        CHECK(g.toy.log.size() == 1 && g.get(kPipe + 24) == g.get(kTransfers + 8) && g.get(kTransfers + 8) & kActive);
        CHECK(g.get(kPipe + 12) == kTransfers && g.status() == 0 && g.scheduler.until_next_event() == kMs);
        g.run(kMs);
        CHECK(g.toy.log.size() == 2 && g.get(kTransfers + 8) == (kActive | kIn | kThree | bytes(512) | kIoc));
        g.run(3 * kMicroframe + 5);
        g.toy.to_host[1] = {pattern(8)};
        g.toy.changed();
        CHECK(g.scheduler.until_next_event() == kMicroframe - 5 && g.toy.log.size() == 2);
        g.run(kMicroframe - 5);
        CHECK(left(g.get(kTransfers + 8)) == 504 && g.status() == 1);
    }
    {  // A bulk OUT that was not taken asks first from then on (the ping state), until it is taken.
        Rig g;
        g.attach();
        g.transfer(kTransfers, kActive | kOut | kThree | bytes(8), kData, kTransfers + 0x40);
        g.transfer(kTransfers + 0x40, kActive | kOut | kThree | bytes(8), kData);
        g.pipe(0, 2, 512, 0, kTransfers);
        g.toy.hold = true;
        g.run(kMicroframe);
        CHECK(g.get(kPipe + 24) == (kActive | kOut | kThree | bytes(8) | kPing) && g.status() == 0);
        g.toy.hold = false;
        g.run(kMs);
        CHECK(!(g.get(kTransfers + 8) & (kActive | kPing)));
        g.set(kPipe + 24, g.get(kPipe + 24) | kPing);  // kept over the next descriptor
        g.toy.hold = true;
        g.transfer(kTransfers + 0x80, kActive | kOut | kThree | bytes(8), kData);
        g.set(kPipe + 16, kTransfers + 0x80);
        g.run(kMs);
        CHECK(g.get(kPipe + 24) & kPing);
    }
    {  // Nobody answers to another address: three tries, then halted. A count of 0 never runs out.
        for (const std::uint32_t count : {kThree, 0u}) {
            Rig g;
            g.attach();
            g.transfer(kTransfers, kActive | kIn | count | bytes(8) | kIoc, kData);
            g.pipe(5, 1, 512, 0, kTransfers);
            g.run(kMicroframe);
            CHECK(g.toy.log.empty() && g.get(kPipe + 24) & kXact);
            g.run(10 * kMs);
            if (count) {
                CHECK(g.get(kTransfers + 8) == (kIn | bytes(8) | kIoc | kHalted | kXact) && g.status() == 3);
            } else {
                CHECK(g.get(kPipe + 24) == (kActive | kIn | bytes(8) | kIoc | kXact) && g.status() == 0);
            }
        }
    }
    {  // The doorbell of the ring answers at once.
        Rig g;
        g.attach();
        g.w(0x18, 0x20);
        g.w(0x10, g.r(0x10) | 0x40);
        CHECK(g.status() == 0x20 && g.line == std::vector<bool>{true} && !(g.r(0x10) & 0x40) && !g.diag.stopped());
    }
    {  // Interrupt queue heads of the periodic list, in their frames only, behind the tree and the dummies.
        Rig g;
        g.attach();
        const Addr tree = 0x40004000;
        const Addr sitd = 0x40004040;
        const Addr itd = 0x40004080;
        const Addr pipe = 0x400040C0;
        g.queue(tree, 0, 0, 0, kHalted);
        g.set(tree, sitd | 4);
        for (Addr at = sitd; at < sitd + 0x80; at += 4)
            g.set(at, 0);
        g.set(sitd, itd);
        g.set(itd, kEnd);
        g.queue(pipe, 0, 3 << 8 | kHigh | 16 << 16, kTransfers);
        g.set(pipe, tree | kQueueHead);
        g.set(pipe + 8, kMult | 0x08);
        for (unsigned i = 0; i < 256; i++)
            g.set(kFrames + 4 * i, (i % 8 == 5 ? pipe : tree) | kQueueHead);
        g.transfer(kTransfers, kActive | kIn | kThree | bytes(16) | kIoc, kData);
        g.run(4 * kMs);
        CHECK(g.toy.log.empty());
        g.run(2 * kMs);
        CHECK(g.toy.log == std::vector<std::string>{"in3"});
        g.run(8 * kMs);
        CHECK(g.toy.log.size() == 2 && g.get(pipe + 24) & kActive && !g.diag.stopped());
        g.toy.to_host[3] = {pattern(4)};
        g.run(8 * kMs);
        CHECK(left(g.get(kTransfers + 8)) == 12 && g.status() == 1 && g.toy.log.size() == 3);
        g.w(0x10, g.r(0x10) & ~0x10u);  // the periodic schedule off
        g.transfer(kTransfers + 0x40, kActive | kIn | kThree | bytes(16), kData);
        g.set(pipe + 16, kTransfers + 0x40);
        g.run(20 * kMs);
        CHECK(g.toy.log.size() == 3);
    }
    {  // However often the busy ring is visited, the periodic list is read once a frame.
        Rig g;
        g.attach();
        const Addr pipe = 0x400040C0;
        g.queue(pipe, 0, 3 << 8 | kHigh | 16 << 16, kTransfers + 0x40);
        g.set(pipe, kEnd);
        g.set(pipe + 8, kMult | 0x08);
        for (unsigned i = 0; i < 1024; i++)
            g.set(kFrames + 4 * i, pipe | kQueueHead);
        g.transfer(kTransfers + 0x40, kActive | kIn | kThree | bytes(16), kData + 0x8000);
        g.transfer(kTransfers, kActive | kIn | kThree | bytes(0x5000), kData);
        g.pipe(0, 1, 64, 0, kTransfers);
        for (unsigned i = 0; i < 320; i++)
            g.toy.to_host[1].push_back(pattern(64));
        g.run(3 * kMs);
        CHECK(g.toy.to_host[1].size() < 100);  // some twenty visits
        const auto asked = std::count(g.toy.log.begin(), g.toy.log.end(), "in3");
        CHECK(asked >= 2 && asked <= 4);
    }
}

// A control transfer of the kind the driver makes: setup, data, status.
struct Control {
    Rig& g;
    static constexpr Addr kSetupAt = kData, kStages = kTransfers + 0x800;
    Bytes operator()(std::uint8_t type, std::uint8_t request, std::uint16_t value, std::uint16_t length) {
        const Bytes packet{type, request, static_cast<std::uint8_t>(value),  static_cast<std::uint8_t>(value >> 8),
                           0,    0,       static_cast<std::uint8_t>(length), static_cast<std::uint8_t>(length >> 8)};
        CHECK(g.bus.write_block(kSetupAt, packet));
        const Addr setup = kStages;
        const Addr data = kStages + 0x40;
        const Addr status = kStages + 0x80;
        const Addr to = kData + 0x100;
        const bool in = type & 0x80;
        g.transfer(setup, kActive | kSetup | kThree | bytes(8), kSetupAt, length ? data : status);
        if (length)
            g.transfer(data, kActive | (in ? kIn : kOut) | kThree | kToggle | bytes(length), to, status);
        g.transfer(status, kActive | (in ? kOut : kIn) | kThree | kToggle | kIoc);
        g.set(kPipe + 16, setup);
        g.run(2 * kMs);
        CHECK(!(g.get(setup + 8) & (kActive | kHalted)) && !(g.get(status + 8) & (kActive | kHalted)));
        CHECK(g.status() == 1 && !g.diag.stopped());
        g.w(0x14, 1);
        return length ? g.read(to, length - left(g.get(data + 8))) : Bytes{};
    }
};

TEST(ehci_enumerate) {
    Rig g;
    g.attach();
    g.pipe(0, 0, 64, kDtc);
    Control control{g};
    const Bytes first = control(0x80, 6, 0x100, 8);
    CHECK(first.size() == 8 && first[0] == 18 && first[7] == 64);
    control(0x00, 5, 3, 0);
    CHECK(g.toy.address == 3 && g.toy.setups.back() == (std::array<std::uint8_t, 8>{0, 5, 3, 0, 0, 0, 0, 0}));
    g.set(kPipe + 4, g.get(kPipe + 4) | 3);  // the driver puts the address into the queue head
    CHECK(control(0x80, 6, 0x100, 18).size() == 18);
    CHECK(control(0x80, 6, 0x200, 4) == (Bytes{9, 2, 100, 0}));
    const Bytes all = control(0x80, 6, 0x200, 255);  // two packets, the second short
    CHECK(all.size() == 100 && all[99] == 0x5A);
    control(0x00, 9, 1, 0);
    CHECK(g.toy.configured == 1);
    // At its new address the device no longer answers to 0, until the port is reset.
    g.set(kPipe + 4, g.get(kPipe + 4) & ~0x7Fu);
    g.transfer(kTransfers, kActive | kSetup | kThree | bytes(8), kData);
    g.set(kPipe + 16, kTransfers);
    const std::size_t heard = g.toy.setups.size();
    g.run(5 * kMs);
    CHECK(g.get(kTransfers + 8) & kHalted && g.toy.setups.size() == heard);
    g.w(0x14, 3);
    g.reset_port();
    g.set(kPipe + 24, 0);
    g.set(kPipe + 16, kEnd);
    CHECK(control(0x80, 6, 0x100, 8).size() == 8);
}

TEST(ehci_budget) {
    {  // 13 packets a microframe.
        Rig g;
        g.attach();
        for (unsigned i = 0; i < 2; i++) {
            g.transfer(kTransfers + 0x40 * i, kActive | kIn | kThree | bytes(0x4000), kData + 0x4000 * i,
                       i ? kEnd : kTransfers + 0x40);
        }
        g.pipe(0, 1, 512, 0, kTransfers);
        for (unsigned i = 0; i < 64; i++)
            g.toy.to_host[1].push_back(pattern(512, i));
        for (const std::size_t after : {13u, 26u, 39u, 52u, 64u}) {
            g.run(kMicroframe);
            CHECK(g.toy.to_host[1].size() == 64 - after);
        }
        CHECK(!(g.get(kTransfers + 0x48) & kActive) && g.read(kData + 0x4000 + 31 * 512, 512) == pattern(512, 63));
    }
    // With bytes counted it is 13 of 512 too, but 63 of 64: as the standard's table has it (USB 2.0, 5.8.4).
    for (const unsigned size : {512u, 64u}) {
        Rig g;
        g.p.count_bytes();
        g.attach();
        g.transfer(kTransfers, kActive | kIn | kThree | bytes(0x4000), kData);
        g.pipe(0, 1, size, 0, kTransfers);
        for (unsigned i = 0; i < 100; i++)
            g.toy.to_host[1].push_back(pattern(size, i));
        g.run(kMicroframe);
        CHECK(g.toy.to_host[1].size() == 100 - (size == 512 ? 13 : 63));
    }
    {  // Queue heads take turns; one that is not answered costs nothing.
        Rig g;
        g.attach();
        g.transfer(kTransfers, kActive | kIn | kThree | bytes(0x4000), kData);
        g.transfer(kTransfers + 0x40, kActive | kOut | kThree | bytes(0x4000), kData + 0x8000);
        g.transfer(kTransfers + 0x80, kActive | kIn | kThree | bytes(512), kData);
        const Addr third = 0x40002100;
        g.queue(third, kHead, 3 << 8 | kHigh | 512 << 16, kTransfers + 0x80);
        g.queue(kSecond, third, 2 << 8 | kHigh | 512 << 16, kTransfers + 0x40);
        g.pipe(0, 1, 512, 0, kTransfers);
        g.set(kPipe, kSecond | kQueueHead);
        for (unsigned i = 0; i < 20; i++)
            g.toy.to_host[1].push_back(pattern(512, i));
        g.run(kMicroframe);
        CHECK(g.toy.to_host[1].size() == 13 && g.toy.from_host.size() == 6);  // 7 and 6 of 13
        CHECK((std::vector<std::string>(g.toy.log.begin(), g.toy.log.begin() + 5) ==
               std::vector<std::string>{"in1", "out2", "in3", "in1", "out2"}));
    }
}

TEST(ehci_unknown) {
    const auto stops = [](const char* word, const std::function<void(Rig&)>& arrange) {
        Rig g;
        g.attach();
        g.transfer(kTransfers, kActive | kIn | kThree | bytes(512), kData);
        g.pipe(0, 1, 512, 0, kTransfers);
        arrange(g);
        g.run(2 * kMs);
        const bool ok = g.diag.stopped() && g.diag.report().detail.starts_with("usb host 2") &&
                        g.diag.report().detail.find(word) != std::string::npos;
        if (!ok) {
            throw TestFailure("no stop with '" + std::string(word) +
                              "': " + (g.diag.stopped() ? g.diag.report().detail : "none"));
        }
        g.run(10 * kMs);
        return g.idle();
    };
    const auto frame = [](Rig& g, std::uint32_t link) {
        for (unsigned i = 0; i < 256; i++)
            g.set(kFrames + 4 * i, link);
    };
    constexpr Addr kItd = 0x40004000;
    CHECK(stops("iTD", [&](Rig& g) {
        g.set(kItd, kEnd);
        g.set(kItd + 32, 0x80000000);
        frame(g, kItd);
    }));
    CHECK(stops("siTD", [&](Rig& g) {
        g.set(kItd, kEnd);
        g.set(kItd + 12, 0x80);
        frame(g, kItd | 4);
    }));
    CHECK(stops("FSTN", [&](Rig& g) { frame(g, kItd | 6); }));
    CHECK(stops("periodic", [&](Rig& g) { frame(g, kItd | 0x0A); }));
    CHECK(stops("does not end", [&](Rig& g) {
        g.set(kItd, kItd);
        frame(g, kItd);
    }));
    CHECK(stops("microframe", [&](Rig& g) {
        g.queue(kItd, 0, 1 << 8 | kHigh | 16 << 16, kTransfers);
        g.set(kItd, kEnd);
        frame(g, kItd | kQueueHead);
    }));
    CHECK(stops("split", [](Rig& g) { g.set(kPipe + 4, 1 << 8 | 64 << 16); }));
    CHECK(stops("split", [](Rig& g) { g.set(kPipe + 8, kMult | 0x1C00); }));
    CHECK(stops("PID", [](Rig& g) { g.set(kTransfers + 8, kActive | 0x300 | bytes(8)); }));
    CHECK(stops("SETUP", [](Rig& g) { g.set(kTransfers + 8, kActive | kSetup | bytes(8)); }));
    CHECK(stops("SETUP", [](Rig& g) {
        g.pipe(0, 0, 64, 0, kTransfers);
        g.set(kTransfers + 8, kActive | kSetup | bytes(7));
    }));
    CHECK(stops("ring", [](Rig& g) { g.set(kPipe, kHead); }));
    CHECK(stops("ring", [](Rig& g) { g.set(kPipe, kHead | kQueueHead | 8); }));
    CHECK(stops("ring", [](Rig& g) { g.set(kPipe, kEnd | kQueueHead); }));
    CHECK(stops("come round", [](Rig& g) { g.set(kPipe, kAnchor | kQueueHead); }));
    CHECK(stops("no head", [](Rig& g) { g.set(kHead + 4, 0); }));
    CHECK(stops("outside memory", [](Rig& g) {
        g.set(kTransfers + 12, 0x30000000);
        g.toy.to_host[1] = {pattern(8)};
    }));
    CHECK(stops("next pointer", [](Rig& g) { g.set(kPipe + 16, kTransfers | 2); }));
    CHECK(stops("next pointer", [](Rig& g) { g.set(kTransfers, kTransfers | 4); }));
    CHECK(stops("next pointer", [](Rig& g) { g.set(kTransfers + 4, kTransfers | 0x10); }));
    CHECK(stops("page", [](Rig& g) { g.set(kTransfers + 8, kActive | kIn | 5 << 12 | bytes(8)); }));
    CHECK(stops("length", [](Rig& g) { g.set(kTransfers + 8, kActive | kIn | bytes(0x5001)); }));
    CHECK(stops("length", [](Rig& g) {
        g.set(kTransfers + 8, kActive | kIn | bytes(0x5000));
        g.set(kTransfers + 12, kData + 1);
    }));
    CHECK(stops("past its last page", [](Rig& g) {
        g.set(kPipe + 24, kActive | kIn | 4 << 12 | bytes(512));  // an overlay only a broken list has
        g.set(kPipe + 28, kData + 0xF00);
        g.set(kPipe + 44, kData);
        g.toy.to_host[1] = {pattern(512)};
    }));
    CHECK(stops("packet size", [](Rig& g) { g.set(kPipe + 4, 1 << 8 | kHigh); }));
    CHECK(stops("packet size", [](Rig& g) { g.set(kPipe + 4, 1 << 8 | kHigh | 513 << 16); }));
    CHECK(stops("impossible bits", [](Rig& g) { g.set(kPipe + 4, g.get(kPipe + 4) | 0x80); }));
    CHECK(stops("impossible bits", [](Rig& g) { g.set(kPipe + 4, g.get(kPipe + 4) | 0x08000000); }));
    CHECK(stops("impossible bits", [](Rig& g) { g.set(kPipe + 8, 0); }));
    CHECK(stops("room", [](Rig& g) { g.toy.to_host[1] = {pattern(513)}; }));
    CHECK(stops("room", [](Rig& g) {
        g.set(kTransfers + 8, kActive | kIn | bytes(4));
        g.toy.to_host[1] = {pattern(8)};
    }));
    CHECK(stops("frame list", [](Rig& g) { g.w(0x10, g.r(0x10) | 0x0C); }));
    // What is allowed: idle isochronous descriptors, and the other sizes of the frame list.
    Rig g;
    g.attach();
    g.set(kItd, kEnd);
    for (Addr at = kItd + 4; at < kItd + 64; at += 4)
        g.set(at, 0);
    for (unsigned i = 0; i < 1024; i++)
        g.set(kFrames + 4 * i, kItd);
    g.run(3 * kMs);
    g.w(0x10, g.r(0x10) & ~0x0Cu);
    g.run(1100 * kMs);
    CHECK(!g.diag.stopped());
}

// A list that leads where no memory answers is not the end: the controller halts and says so, and begins anew.
TEST(ehci_host_error) {
    constexpr std::uint32_t kHostError = 0x10;
    constexpr std::uint32_t kHasHalted = 0x1000;
    constexpr std::uint32_t kRun = 1;
    const auto halts = [](const std::function<void(Rig&)>& break_it) {
        Rig g;
        g.attach();
        g.w(0x18, 0x17);
        g.transfer(kTransfers, kActive | kIn | kThree | kIoc | bytes(512), kData);
        g.pipe(0, 1, 512, 0, kTransfers);
        break_it(g);
        g.run(2 * kMs);
        CHECK(!g.diag.stopped() && g.status() == kHostError && g.r(0x14) & kHasHalted && !(g.r(0x10) & kRun));
        CHECK(g.line == std::vector<bool>{true} && g.idle());
        const std::uint32_t frame = g.r(0x1C);
        g.run(5 * kMs);
        CHECK(g.r(0x1C) == frame);
        g.w(0x14, kHostError);
        CHECK((g.line == std::vector<bool>{true, false}));
        // Reset and with good lists again it does its work.
        g.w(0x10, 2);
        g.toy.to_host[1] = {pattern(512)};
        g.attach();
        g.transfer(kTransfers, kActive | kIn | kThree | kIoc | bytes(512), kData);
        g.pipe(0, 1, 512, 0, kTransfers);
        g.run(2 * kMs);
        CHECK(g.read(kData, 512) == pattern(512) && !g.diag.stopped() && !(g.r(0x14) & kHasHalted));
    };
    halts([](Rig& g) { g.w(0x28, 0x30000000); });          // the ring
    halts([](Rig& g) { g.set(kPipe + 16, 0x30000000); });  // a transfer descriptor
    halts([](Rig& g) { g.w(0x24, 0x30000000); });          // the frame list
    halts([](Rig& g) {                                     // what the lists are in has been wiped
        for (Addr at = kMemory; at < kMemory + 0x8000; at += 4)
            g.set(at, 0);
    });
}

TEST(ehci_unplug) {
    Rig g;
    g.attach();
    g.transfer(kTransfers, kActive | kIn | kThree | bytes(512) | kIoc, kData);
    g.pipe(0, 1, 512, 0, kTransfers);
    g.run(kMicroframe);
    g.line.clear();
    const std::size_t asked = g.toy.log.size();
    g.p.plug(nullptr);
    CHECK(g.r(0x54) == 0x1002 && g.status() == 4 && g.line == std::vector<bool>{true} && !g.toy.on_change);
    g.run(10 * kMs);
    CHECK(g.get(kTransfers + 8) == (kIn | bytes(512) | kIoc | kHalted | kXact) && g.status() == 7);
    CHECK(g.toy.log.size() == asked && !g.idle());
    // What the driver submits before it has heard is not answered either.
    g.transfer(kTransfers + 0x40, kActive | kOut | kThree | bytes(8), kData);
    g.set(kPipe + 16, kTransfers + 0x40);
    g.set(kPipe + 24, 0);
    g.run(10 * kMs);
    CHECK(g.get(kTransfers + 0x48) & kHalted);
    g.run(100 * kMs);
    CHECK(g.idle() && !g.diag.stopped());
    // The same device again is at address 0 and answers once its port is reset.
    g.p.plug(&g.toy);
    CHECK(g.idle());
    g.transfer(kTransfers, kActive | kOut | kThree | bytes(8), kData);
    g.set(kPipe + 16, kTransfers);
    g.set(kPipe + 24, 0);
    g.run(5 * kMs);
    CHECK(g.get(kTransfers + 8) & kActive);
    g.reset_port();
    g.run(kMicroframe);
    CHECK(!(g.get(kTransfers + 8) & (kActive | kHalted)) && g.toy.from_host.size() == 1);
}

void idle() {
    Rig g;
    g.start();
    g.power();
    CHECK(g.idle() && g.alarms == 0);  // the lists run, nobody is there
    g.w(0x10, g.r(0x10) | 0x40);
    CHECK(g.idle());
    g.p.plug(&g.toy);
    CHECK(g.idle() && g.alarms == 0);  // there, but the port is not enabled
    g.reset_port();
    CHECK(g.scheduler.until_next_event() == kMicroframe && g.alarms == 1);
    g.run(kMicroframe);
    CHECK(g.scheduler.until_next_event() == kMs && g.alarms == 2);
    g.w(0x14, 0x3F);  // a register written does not bring it forward
    CHECK(g.scheduler.until_next_event() == kMs && g.alarms == 2);
    g.transfer(kTransfers, kActive | kIn | kThree | bytes(0x4000), kData);
    g.pipe(0, 1, 512, 0, kTransfers);
    g.toy.to_host[1] = {pattern(512)};
    g.run(kMs);
    CHECK(g.scheduler.until_next_event() == kMicroframe);  // something moved
    g.run(kMicroframe);
    CHECK(g.scheduler.until_next_event() == kMs);
    g.w(0x10, g.r(0x10) & ~0x30u);  // neither list
    CHECK(g.idle());
    g.w(0x10, g.r(0x10) | 0x20);
    CHECK(g.scheduler.until_next_event() == kMicroframe);
    g.w(0x10, g.r(0x10) & ~1u);  // stopped
    CHECK(g.idle());
    // The processor's time may be ahead of the scheduler's: the visit is never in its past.
    g.skew = 3 * kMs;
    g.w(0x10, g.r(0x10) | 1);
    CHECK(g.scheduler.until_next_event() == 3 * kMs + kMicroframe);
    g.toy.changed();
    g.run(3 * kMs + kMicroframe);
    CHECK(g.scheduler.until_next_event() == 3 * kMs + kMs);
    g.skew = 0;
    g.p.reset();
    CHECK(g.idle());
    // Frames are told to a device that listens, one number each.
    Rig h;
    h.attach();
    h.run(5 * kMs);
    CHECK(h.toy.numbers.empty());
    h.toy.frames = true;
    h.run(5 * kMs);
    CHECK(h.toy.numbers.size() >= 4 && h.toy.numbers.size() <= 6);
    for (std::size_t i = 1; i < h.toy.numbers.size(); i++)
        CHECK(h.toy.numbers[i] == h.toy.numbers[i - 1] + 1);
}

TEST(ehci_idle) { idle(); }

}  // namespace

}  // namespace vitaemu
