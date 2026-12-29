// USB/IP both ways, over loopback sockets: the server, against a made-up device and a client; and a device of the PC's,
// against a server. The made-up ends read and write the bytes that the kernel's Documentation/usb/usbip_protocol.rst
// says, by its offsets.
#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <deque>
#include <functional>
#include <initializer_list>
#include <memory>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "core/scheduler.h"
#include "host/net/net_socket.h"
#include "host/usb/usb_host.h"
#include "host/usb/usbip_device.h"
#include "host/usb/usbip_server.h"
#include "test_util.h"

namespace vitaemu {

namespace {

using namespace std::chrono_literals;
constexpr Picoseconds kMs = 1'000'000'000;
constexpr std::size_t kHeader = 48;
constexpr unsigned kBulkIn = 1, kBulkOut = 2, kEvents = 3;
constexpr std::uint32_t kShortNotOk = 1, kZeroPacket = 0x40;

Bytes pattern(std::size_t size) {
    Bytes out(size);
    for (std::size_t i = 0; i < size; i++)
        out[i] = static_cast<std::uint8_t>(i * 7 + i / 512);
    return out;
}

// A device with two interfaces, the pipes of kBulkIn, kBulkOut and kEvents, and 100 bytes that a control request
// writes.
struct Gadget : UsbLink {
    bool plugged = false;
    bool halted = false;  // the bulk pipes
    int resets = 0, calls = 0;
    std::vector<Bytes> setups, out_packets;
    std::deque<Bytes> in_packets, events;
    Bytes written;  // by control request 0x40/1

    Bytes reply;
    std::size_t reply_at = 0;
    bool reading = false;

    void changed() {
        if (on_change)
            on_change();
    }
    void plug(bool in) {
        plugged = in;
        changed();
    }
    void send(std::deque<Bytes>& to, std::initializer_list<Bytes> packets) {
        to.insert(to.end(), packets);
        changed();
    }

    static Bytes device() { return {18, 1, 0, 2, 0, 0, 0, 64, 0x4C, 0x05, 0xE4, 0x04, 0x34, 0x12, 1, 2, 3, 1}; }
    // Number 7, of two interfaces: still image and HID
    static Bytes configuration() {
        return {9, 2, 48, 0,    2, 7, 0, 0xC0, 1, 9, 4, 0, 0, 2, 6, 1, 1, 0, 7, 5,    0x81, 2,  0, 2,
                0, 7, 5,  0x02, 2, 0, 2, 0,    9, 4, 1, 0, 1, 3, 0, 0, 0, 7, 5, 0x83, 3,    64, 0, 4};
    }

    bool pulled_up() const override { return plugged; }
    void begin_bus_reset() override {
        resets++;
        reply.clear();
    }
    void end_bus_reset() override {}
    bool wants_frames() const override { return false; }
    void start_of_frame(unsigned /*number*/) override {}
    Answer setup(std::span<const std::uint8_t, 8> p) override {
        calls++;
        setups.emplace_back(p.begin(), p.end());
        reading = (p[0] & 0x80) != 0;
        reply_at = 0;
        reply.clear();
        if (p[0] == 0x80 && p[1] == 6)
            reply = p[3] == 1 ? device() : configuration();
        if (p[0] == 0x40 && p[1] == 1)
            written.clear();
        reply.resize(std::min<std::size_t>(reply.size(), p[6] | p[7] << 8));
        return Answer::Ack;
    }
    Answer in(unsigned endpoint, Bytes& packet) override {
        calls++;
        if (endpoint == 0) {
            if (setups.back()[1] == 0xFF)
                return Answer::Stall;
            const auto from = reply.begin() + static_cast<std::ptrdiff_t>(reply_at);
            const std::size_t size = std::min<std::size_t>(64, reply.size() - reply_at);
            packet.assign(from, from + static_cast<std::ptrdiff_t>(size));
            reply_at += size;
            return Answer::Ack;
        }
        std::deque<Bytes>& queue = endpoint == kEvents ? events : in_packets;
        if (endpoint == kBulkIn && halted)
            return Answer::Stall;
        if (queue.empty())
            return Answer::Nak;
        packet = std::move(queue.front());
        queue.pop_front();
        return Answer::Ack;
    }
    Answer out(unsigned endpoint, ByteSpan packet) override {
        calls++;
        if (endpoint == 0) {
            if (!reading)
                written.insert(written.end(), packet.begin(), packet.end());
            CHECK(packet.size() <= 64);
            return Answer::Ack;
        }
        CHECK(endpoint == kBulkOut && packet.size() <= 512);
        if (halted)
            return Answer::Stall;
        out_packets.emplace_back(packet.begin(), packet.end());
        return Answer::Ack;
    }
};

std::uint32_t be(const Bytes& from, std::size_t at, int bytes = 4) {
    std::uint32_t v = 0;
    for (int i = 0; i < bytes; i++)
        v = v << 8 | from.at(at + static_cast<std::size_t>(i));
    return v;
}

Bytes words(std::initializer_list<std::uint32_t> values) {
    Bytes out;
    for (const std::uint32_t v : values) {
        for (int shift = 24; shift >= 0; shift -= 8)
            out.push_back(static_cast<std::uint8_t>(v >> shift));
    }
    return out;
}

Bytes import_request(const std::string& bus_id) {
    Bytes out = words({0x01118003, 0});
    out.insert(out.end(), bus_id.begin(), bus_id.end());
    out.resize(8 + 32);
    return out;
}

struct Submit {
    std::uint32_t sequence;
    bool in;
    std::uint32_t endpoint;
    std::uint32_t length = 0;
    Bytes data;  // OUT
    Bytes setup = Bytes(8);
    std::uint32_t flags = 0;
    std::uint32_t packets = 0xFFFFFFFF;

    Bytes bytes() const {
        const std::uint32_t size = in ? length : static_cast<std::uint32_t>(data.size());
        Bytes out = words({1, sequence, 0x10002, in ? 1u : 0u, endpoint, flags, size, 0, packets, 0});
        out.insert(out.end(), setup.begin(), setup.end());
        out.insert(out.end(), data.begin(), data.end());
        return out;
    }
};

Bytes unlink(std::uint32_t sequence, std::uint32_t which) {
    Bytes out = words({2, sequence, 0x10002, 0, 0, which});
    out.resize(kHeader);
    return out;
}

struct Reply {
    std::uint32_t command = 0, sequence = 0;
    std::int32_t status = 0;
    std::uint32_t length = 0;
    Bytes data;
};

struct World {
    Scheduler scheduler;
    Gadget gadget;
    std::vector<std::string> log;
    std::shared_ptr<NetListener> listener = std::make_shared<NetListener>();
    std::unique_ptr<UsbipServer> server;
    std::unique_ptr<UsbHost> host;

    World() {
        CHECK(listener->listen_loopback(0));
        const UsbLog say = [this](const std::string& line) { log.push_back(line); };
        server = std::make_unique<UsbipServer>(scheduler, say, listener);
        host = std::make_unique<UsbHost>(gadget, scheduler, *server, say);
    }
    void run(Picoseconds time) { scheduler.advance(time); }
    void plug() {
        gadget.plug(true);
        run(200 * kMs);
    }
    // Lets the machine go on until `done`; fails after a few seconds of the host's time.
    void until(const std::function<bool()>& done) {
        const auto limit = std::chrono::steady_clock::now() + 8s;
        while (!done()) {
            CHECK(std::chrono::steady_clock::now() < limit);
            run(kMs);
            std::this_thread::sleep_for(100us);
        }
    }
    bool logged(const std::string& part) const {
        return std::ranges::any_of(log, [&](const std::string& l) { return l.find(part) != std::string::npos; });
    }
};

struct Client {
    World& world;
    NetStream stream;
    Bytes in;
    bool gone = false;

    explicit Client(World& w) : world(w), stream(NetStream::connect_loopback(w.listener->port())) {
        world.until([&] { return stream.state() == NetStream::State::Open; });
    }
    void send(const Bytes& data) { CHECK(stream.send(data) == data.size()); }
    void send(const Submit& request) { send(request.bytes()); }
    void look() {
        while (stream.receive(in, 65536) != 0) {
        }
        gone = stream.state() == NetStream::State::Closed;
    }
    Bytes take(std::size_t size) {
        world.until([&] {
            look();
            return in.size() >= size;
        });
        const auto end = in.begin() + static_cast<std::ptrdiff_t>(size);
        Bytes out(in.begin(), end);
        in.erase(in.begin(), end);
        return out;
    }
    void ends() {
        world.until([&] {
            look();
            return gone;
        });
        CHECK(in.empty());
    }
    void imports() {
        send(import_request("1-1"));
        CHECK(be(take(8 + 0x138), 4) == 0);
    }
    Reply reply(bool data_follows) {
        const Bytes header = take(kHeader);
        for (const std::size_t zero : {8, 12, 16, 28, 36, 40, 44})
            CHECK(be(header, zero) == 0);
        Reply out{be(header, 0), be(header, 4), static_cast<std::int32_t>(be(header, 20)), be(header, 24), {}};
        CHECK(be(header, 32) == (out.command == 3 ? 0xFFFFFFFF : 0));
        if (data_follows)
            out.data = take(out.length);
        return out;
    }
    Reply ask(const Submit& request) {
        send(request);
        Reply out = reply(request.in);
        CHECK(out.command == 3 && out.sequence == request.sequence);
        return out;
    }
    // Nothing comes, in much more time than an answer takes.
    void hears_nothing() {
        for (int i = 0; i < 20; i++) {
            world.run(kMs);
            std::this_thread::sleep_for(1ms);
        }
        look();
        CHECK(in.empty() && !gone);
    }
};

TEST(usbip_lists_the_device) {
    World w;
    {
        Client c(w);
        c.send(words({0x01118005, 0}));
        CHECK(c.take(12) == words({0x01110005, 0, 0}));  // no cable, no device
        c.ends();
    }
    w.plug();
    CHECK(w.logged("054C:04E4") && w.logged("1-1") && w.logged(std::to_string(w.listener->port())));
    Client c(w);
    const Bytes request = words({0x01118005, 0});
    c.send(Bytes(request.begin(), request.begin() + 3));  // it may come in pieces
    c.hears_nothing();
    c.send(Bytes(request.begin() + 3, request.end()));
    const Bytes reply = c.take(12 + 0x138 + 2 * 4);
    CHECK(be(reply, 0) == 0x01110005 && be(reply, 4) == 0 && be(reply, 8) == 1);
    const Bytes d(reply.begin() + 12, reply.end());
    CHECK(d[0] == '/' && d[255] == 0);
    CHECK(Bytes(d.begin() + 0x100, d.begin() + 0x104) == Bytes({'1', '-', '1', 0}));
    CHECK(be(d, 0x120) == 1 && be(d, 0x124) == 2 && be(d, 0x128) == 3);  // bus, device, high speed
    CHECK(be(d, 0x12C) == 0x054C04E4 && be(d, 0x130, 2) == 0x1234);
    CHECK(Bytes(d.begin() + 0x132, d.end()) == Bytes({0, 0, 0, 0, 1, 2, 6, 1, 1, 0, 3, 0, 0, 0}));
    c.ends();
}

TEST(usbip_gives_the_device_to_one) {
    World w;
    const auto refused = [&](const std::string& bus_id) {
        Client c(w);
        c.send(import_request(bus_id));
        CHECK(c.take(8) == words({0x01110003, 1}));
        c.ends();
    };
    refused("1-1");  // no cable
    w.plug();
    refused("1-2");
    refused("1-10");
    Client c(w);
    c.send(import_request("1-1"));
    const Bytes reply = c.take(8 + 0x138);
    CHECK(be(reply, 0) == 0x01110003 && be(reply, 4) == 0 && be(reply, 8 + 0x12C) == 0x054C04E4);
    refused("1-1");
    Client other(w);
    other.send(words({0x01118005, 0}));
    CHECK(be(other.take(12), 8) == 0);
    other.ends();
    c.hears_nothing();
    // The configuration is the client's to set: the device has none.
    CHECK(std::ranges::none_of(w.gadget.setups, [](const Bytes& s) { return s[0] == 0 && s[1] == 9; }));
}

TEST(usbip_control_requests) {
    World w;
    w.plug();
    Client c(w);
    c.imports();
    w.gadget.setups.clear();
    // Less than there is room for
    const Bytes get_device = {0x80, 6, 0, 1, 0, 0, 64, 0};
    Reply r = c.ask({.sequence = 1, .in = true, .endpoint = 0, .length = 64, .setup = get_device});
    CHECK(r.status == 0 && r.data == Gadget::device());
    CHECK(w.gadget.setups == std::vector<Bytes>{get_device});
    r = c.ask({.sequence = 2, .in = true, .endpoint = 0, .length = 64, .setup = get_device, .flags = kShortNotOk});
    CHECK(r.status == -121 && r.data == Gadget::device());
    // Data for the device, in two packets
    const Bytes data = pattern(100);
    r = c.ask({.sequence = 3, .in = false, .endpoint = 0, .data = data, .setup = {0x40, 1, 0, 0, 0, 0, 100, 0}});
    CHECK(r.status == 0 && r.length == 100 && w.gadget.written == data);
    // None, and none that the device takes
    r = c.ask({.sequence = 4, .in = false, .endpoint = 0, .setup = {0, 9, 7, 0, 0, 0, 0, 0}});
    CHECK(r.status == 0 && r.length == 0 && w.gadget.setups.back()[2] == 7);
    r = c.ask({.sequence = 5, .in = true, .endpoint = 0, .length = 8, .setup = {0xC0, 0xFF, 0, 0, 0, 0, 8, 0}});
    CHECK(r.status == -32 && r.length == 0);
    // An address, and the reset of a port, are not the client's to give.
    const std::size_t before = w.gadget.setups.size();
    r = c.ask({.sequence = 6, .in = false, .endpoint = 0, .setup = {0, 5, 9, 0, 0, 0, 0, 0}});
    CHECK(r.status == -32);
    r = c.ask({.sequence = 7, .in = false, .endpoint = 0, .setup = {0x23, 3, 4, 0, 1, 0, 0, 0}});
    CHECK(r.status == -32 && w.gadget.setups.size() == before);
}

TEST(usbip_transfers) {
    World w;
    w.plug();
    Client c(w);
    c.imports();
    const auto sizes = [&] {
        std::vector<std::size_t> out(w.gadget.out_packets.size());
        std::ranges::transform(w.gadget.out_packets, out.begin(), &Bytes::size);
        w.gadget.out_packets.clear();
        return out;
    };
    using Sizes = std::vector<std::size_t>;
    Reply r = c.ask({.sequence = 1, .in = false, .endpoint = kBulkOut, .data = pattern(1500)});
    CHECK(r.status == 0 && r.length == 1500);
    CHECK(sizes() == Sizes({512, 512, 476}));
    CHECK(c.ask({.sequence = 2, .in = false, .endpoint = kBulkOut, .data = pattern(1024)}).length == 1024);
    CHECK(sizes() == Sizes({512, 512}));
    r = c.ask({.sequence = 3, .in = false, .endpoint = kBulkOut, .data = pattern(1024), .flags = kZeroPacket});
    CHECK(r.length == 1024 && sizes() == Sizes({512, 512, 0}));
    CHECK(c.ask({.sequence = 4, .in = false, .endpoint = kBulkOut}).status == 0);
    CHECK(sizes() == Sizes({0}));

    // Requests wait their turn on an endpoint, and not for those of another.
    const Bytes all = pattern(1100);
    const Bytes first(all.begin(), all.begin() + 512);
    const Bytes second(all.begin() + 512, all.begin() + 1024);
    const Bytes third(all.begin() + 1024, all.end());
    c.send({.sequence = 10, .in = true, .endpoint = kBulkIn, .length = 4096});
    c.send({.sequence = 11, .in = true, .endpoint = kBulkIn, .length = 512});
    c.send({.sequence = 12, .in = true, .endpoint = kEvents, .length = 64});
    c.hears_nothing();
    const int calls = w.gadget.calls;
    w.run(1000 * kMs);
    CHECK(w.gadget.calls == calls);  // waiting costs nothing
    w.gadget.send(w.gadget.events, {{1, 2, 3}});
    r = c.reply(true);
    CHECK(r.sequence == 12 && r.status == 0 && r.data == Bytes({1, 2, 3}));
    w.gadget.send(w.gadget.in_packets, {first, second});
    c.hears_nothing();
    w.gadget.send(w.gadget.in_packets, {third, first});
    r = c.reply(true);
    CHECK(r.sequence == 10 && r.data == all);
    r = c.reply(true);
    CHECK(r.sequence == 11 && r.data == first);

    // More than was asked for
    c.send({.sequence = 13, .in = true, .endpoint = kEvents, .length = 2});
    w.gadget.send(w.gadget.events, {{1, 2, 3}});
    r = c.reply(true);
    CHECK(r.sequence == 13 && r.status == -75 && r.data == Bytes({1, 2}));

    w.gadget.halted = true;
    CHECK(c.ask({.sequence = 14, .in = true, .endpoint = kBulkIn, .length = 512}).status == -32);
    CHECK(c.ask({.sequence = 15, .in = false, .endpoint = kBulkOut, .data = {1}}).status == -32);
    CHECK(c.ask({.sequence = 16, .in = true, .endpoint = 9, .length = 512}).status == -32);  // there is none
}

TEST(usbip_unlink) {
    World w;
    w.plug();
    Client c(w);
    c.imports();
    c.send({.sequence = 1, .in = true, .endpoint = kEvents, .length = 64});
    c.send({.sequence = 2, .in = true, .endpoint = kEvents, .length = 64});
    c.send(unlink(3, 1));
    Reply r = c.reply(false);
    CHECK(r.command == 4 && r.sequence == 3 && r.status == -104);
    w.gadget.send(w.gadget.events, {{5}});
    r = c.reply(true);
    CHECK(r.command == 3 && r.sequence == 2 && r.data == Bytes({5}));
    c.send(unlink(4, 2));  // too late
    r = c.reply(false);
    CHECK(r.command == 4 && r.sequence == 4 && r.status == 0);
    c.hears_nothing();
}

TEST(usbip_comes_and_goes) {
    World w;
    w.plug();
    {
        Client c(w);
        c.imports();
        c.send({.sequence = 1, .in = true, .endpoint = kEvents, .length = 64});
        c.hears_nothing();
        w.gadget.plug(false);
        c.ends();
    }
    w.plug();
    CHECK(w.gadget.resets == 2);
    {
        Client c(w);
        c.imports();
        c.send({.sequence = 1, .in = true, .endpoint = kEvents, .length = 64});
        c.hears_nothing();
    }
    // The client let go: the device is reset, and offered again with nothing left over.
    w.until([&] { return w.gadget.resets == 3; });
    w.run(200 * kMs);
    w.gadget.send(w.gadget.events, {{6}});
    Client c(w);
    c.imports();
    c.hears_nothing();
    CHECK(w.gadget.events.size() == 1);
    CHECK(c.ask({.sequence = 1, .in = true, .endpoint = kEvents, .length = 64}).data == Bytes({6}));
}

TEST(usbip_sends_nonsense_away) {
    World w;
    w.plug();
    {
        Client c(w);
        c.send(words({0x47455420, 0x2F204854}));  // "GET / HT"
        c.ends();
        CHECK(w.gadget.resets == 1);
    }
    int resets = 1;
    const auto sent_away = [&](const Bytes& what, const std::string& why) {
        Client c(w);
        c.imports();
        w.log.clear();
        c.send(what);
        c.ends();
        CHECK(w.logged(why));
        w.run(200 * kMs);
        CHECK(w.gadget.resets == ++resets);
    };
    Bytes unknown = words({7});
    unknown.resize(kHeader);
    sent_away(unknown, "not a request");
    sent_away(Submit{.sequence = 1, .in = true, .endpoint = 4, .length = 192, .packets = 1}.bytes(), "isochronous");
    Bytes huge = Submit{.sequence = 1, .in = false, .endpoint = kBulkOut}.bytes();
    huge[24] = 0x7F;
    sent_away(huge, "too much");
}

// What a host controller does with a device, a transfer at a time. Nullopt: a stall.
struct Driver {
    UsbLink& device;
    std::function<void(const std::function<bool()>&)> until;
    int naks = 0;

    UsbLink::Answer patiently(const std::function<UsbLink::Answer()>& ask) {
        UsbLink::Answer answer = UsbLink::Answer::Nak;
        until([&] {
            answer = ask();
            naks += answer == UsbLink::Answer::Nak;
            return answer != UsbLink::Answer::Nak;
        });
        return answer;
    }
    std::optional<Bytes> read(unsigned endpoint, std::size_t length, std::size_t largest = 512) {
        Bytes all;
        for (;;) {
            Bytes packet;
            const UsbLink::Answer answer = patiently([&] {
                device.expect({.left = length - all.size(), .largest = largest});
                return device.in(endpoint, packet);
            });
            if (answer == UsbLink::Answer::Stall)
                return std::nullopt;
            CHECK(packet.size() <= largest);
            all.insert(all.end(), packet.begin(), packet.end());
            if (packet.size() < largest || all.size() >= length)
                return all;
        }
    }
    bool write(unsigned endpoint, ByteSpan data, std::size_t largest = 512) {
        do {
            const ByteSpan packet = data.first(std::min(data.size(), largest));
            const UsbLink::Answer answer = patiently([&] {
                device.expect({.left = data.size(), .largest = largest});
                return device.out(endpoint, packet);
            });
            if (answer == UsbLink::Answer::Stall)
                return false;
            data = data.subspan(packet.size());
        } while (!data.empty());
        return true;
    }
    std::optional<Bytes> control(const std::array<std::uint8_t, 8>& setup, const Bytes& data = {}) {
        CHECK(device.setup(setup) == UsbLink::Answer::Ack);
        const std::size_t length = setup[6] | setup[7] << 8;
        std::optional<Bytes> came = Bytes{};
        if (setup[0] & 0x80 && length) {
            came = read(0, length, 64);
            if (came)
                CHECK(write(0, {}, 64));
            return came;
        }
        if (!data.empty() && !write(0, data, 64))
            return std::nullopt;
        came = read(0, 0, 64);
        CHECK(!came || came->empty());
        return came;
    }
};

// The device as the protocol's import reply describes it.
Bytes import_reply(std::uint32_t speed) {
    Bytes out = words({0x01110003, 0});
    out.resize(8 + 256);
    out.insert(out.end(), {'2', '-', '3'});
    out.resize(8 + 256 + 32);
    const Bytes rest = words({2, 5, speed, 0x054C0268, 0x01000000, 0x00000101});
    out.insert(out.end(), rest.begin(), rest.end());
    return out;
}

Bytes submit_reply(std::uint32_t sequence, std::int32_t status, std::uint32_t length, const Bytes& data = {}) {
    Bytes out = words({3, sequence, 0, 0, 0, static_cast<std::uint32_t>(status), length, 0, 0xFFFFFFFF, 0, 0, 0});
    out.insert(out.end(), data.begin(), data.end());
    return out;
}

// A PC that gives devices away, by hand.
struct Pc {
    Scheduler scheduler;
    std::vector<std::string> log;
    NetListener listener;
    NetStream stream;
    Bytes in;
    int changes = 0;
    std::unique_ptr<UsbipDevice> device;

    Pc() {
        CHECK(listener.listen_loopback(0));
        device = std::make_unique<UsbipDevice>(
            scheduler, [this](const std::string& line) { log.push_back(line); },
            UsbipDevice::Source{.bus_id = "2-3", .port = listener.port(), .retry = 20ms});
        device->on_change = [this] { changes++; };
    }
    void until(const std::function<bool()>& done) {
        const auto limit = std::chrono::steady_clock::now() + 8s;
        while (!done()) {
            CHECK(std::chrono::steady_clock::now() < limit);
            scheduler.advance(kMs);
            std::this_thread::sleep_for(100us);
        }
    }
    void send(const Bytes& data) { CHECK(stream.send(data) == data.size()); }
    Bytes take(std::size_t size) {
        until([&] {
            stream.receive(in, 65536);
            return in.size() >= size;
        });
        const auto end = in.begin() + static_cast<std::ptrdiff_t>(size);
        Bytes out(in.begin(), end);
        in.erase(in.begin(), end);
        return out;
    }
    void is_asked() {
        until([&] {
            if (std::optional<NetStream> caller = listener.accept()) {
                stream = std::move(*caller);
                return true;
            }
            return false;
        });
        CHECK(take(8 + 32) == import_request("2-3"));
    }
    void gives(std::uint32_t speed) {
        is_asked();
        send(import_reply(speed));
        until([&] { return device->pulled_up(); });
    }
};

TEST(usbip_device_speaks_the_protocol) {
    Pc pc;
    UsbipDevice& d = *pc.device;
    CHECK(!d.pulled_up());
    // There is none of that name: it says so once, and asks again.
    for (int i = 0; i < 2; i++) {
        pc.is_asked();
        pc.send(words({0x01110003, 1}));
    }
    // One that is too fast for the console's ports
    pc.is_asked();
    pc.send(import_reply(5));
    pc.is_asked();
    CHECK(!d.pulled_up() && pc.changes == 0 && pc.log.size() == 2);
    CHECK(pc.log[0].find("2-3") != std::string::npos && pc.log[1].find("USB 3") != std::string::npos);
    const Bytes reply = import_reply(2);
    pc.send(Bytes(reply.begin(), reply.begin() + 100));  // it may come in pieces
    pc.scheduler.advance(10 * kMs);
    CHECK(!d.pulled_up());
    pc.send(Bytes(reply.begin() + 100, reply.end()));
    pc.until([&] { return d.pulled_up(); });
    CHECK(pc.changes == 1 && d.speed() == UsbLink::Speed::Full && pc.log.back().find("054C:0268") != std::string::npos);
    d.begin_bus_reset();
    d.end_bus_reset();

    const std::array<std::uint8_t, 8> get_device = {0x80, 6, 0, 1, 0, 0, 100, 0};
    CHECK(d.setup(get_device) == UsbLink::Answer::Ack);
    const Bytes asked = pc.take(kHeader);
    const std::uint32_t first = be(asked, 4);
    Bytes submit = words({1, first, 0x20005, 1, 0, 0x200, 100, 0, 0xFFFFFFFF, 1});
    submit.insert(submit.end(), get_device.begin(), get_device.end());
    CHECK(asked == submit);
    Bytes packet;
    d.expect({.left = 100, .largest = 64});
    CHECK(d.in(0, packet) == UsbLink::Answer::Nak);
    const Bytes answer = pattern(70);
    pc.send(submit_reply(first, 0, 70, answer));
    pc.until([&] { return pc.changes == 2; });
    Driver driver{d, [&](const auto& done) { pc.until(done); }};
    CHECK(driver.read(0, 100, 64) == answer && driver.naks == 0 && driver.write(0, {}, 64));

    // A request that a bus reset overtakes is taken back; its answer may be on the way already.
    d.expect({.left = 64, .largest = 64});
    CHECK(d.in(1, packet) == UsbLink::Answer::Nak && d.in(1, packet) == UsbLink::Answer::Nak);
    const Bytes in = pc.take(kHeader);
    CHECK(be(in, 4) == first + 1 && be(in, 12) == 1 && be(in, 16) == 1 && be(in, 24) == 64 && be(in, 40) == 0);
    d.begin_bus_reset();
    d.end_bus_reset();
    const Bytes back = pc.take(kHeader);
    CHECK(be(back, 0) == 2 && be(back, 4) == first + 2 && be(back, 20) == first + 1);
    pc.send(submit_reply(first + 1, 0, 3, {1, 2, 3}));
    Bytes too_late = words({4, first + 2});
    too_late.resize(kHeader);
    pc.send(too_late);
    d.expect({.left = 64, .largest = 64});
    CHECK(d.in(1, packet) == UsbLink::Answer::Nak);
    CHECK(be(pc.take(kHeader), 4) == first + 3);
    pc.send(submit_reply(first + 3, 0, 2, {8, 9}));
    CHECK(driver.read(1, 64, 64) == Bytes({8, 9}));

    // The console gave a request up and asks for less now: it gets no more than it has room for.
    d.expect({.left = 64, .largest = 64});
    CHECK(d.in(3, packet) == UsbLink::Answer::Nak);
    pc.send(submit_reply(be(pc.take(kHeader), 4), 0, 10, pattern(10)));
    Bytes parts;
    pc.until([&] {
        d.expect({.left = 6, .largest = 64});
        return d.in(3, parts) == UsbLink::Answer::Ack;
    });
    CHECK(d.in(3, packet) == UsbLink::Answer::Ack && parts.size() == 6 && packet.size() == 4);
    parts.insert(parts.end(), packet.begin(), packet.end());
    CHECK(parts == pattern(10));

    pc.changes = 0;
    pc.stream.close();
    pc.until([&] { return !d.pulled_up(); });
    CHECK(pc.changes == 1);
    pc.gives(3);  // it is there again
    CHECK(d.speed() == UsbLink::Speed::High);
    pc.send(words({9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9, 9}));
    pc.until([&] { return !d.pulled_up(); });
    CHECK(pc.log.back().find("not a reply") != std::string::npos);
    pc.gives(3);  // more than was asked for
    d.expect({.left = 64, .largest = 512});
    CHECK(d.in(1, packet) == UsbLink::Answer::Nak);
    pc.send(submit_reply(be(pc.take(kHeader), 4), 0, 65));
    pc.until([&] { return !d.pulled_up(); });
    CHECK(pc.log.back().find("more than") != std::string::npos);
}

// An isochronous request: 8 packets, each with its place and length.
Bytes iso_submit(std::uint32_t sequence, unsigned endpoint, bool in, std::uint32_t size, const Bytes& data = {}) {
    Bytes out = words({1, sequence, 0x20005, in ? 1u : 0u, endpoint, in ? 0x202u : 2u, 8 * size, 0, 8, 1, 0, 0});
    out.insert(out.end(), data.begin(), data.end());
    for (std::uint32_t i = 0; i < 8; i++) {
        const Bytes packet = words({i * size, size, 0, 0});
        out.insert(out.end(), packet.begin(), packet.end());
    }
    return out;
}

Bytes iso_reply(std::uint32_t sequence, std::uint32_t size, const std::vector<Bytes>& packets, bool in) {
    Bytes data;
    Bytes places;
    for (std::uint32_t i = 0; i < packets.size(); i++) {
        const Bytes place = words({i * size, size, static_cast<std::uint32_t>(packets[i].size()), 0});
        places.insert(places.end(), place.begin(), place.end());
        data.insert(data.end(), packets[i].begin(), packets[i].end());
    }
    Bytes out = words({3, sequence, 0, 0, 0, 0, static_cast<std::uint32_t>(data.size()), 0,
                       static_cast<std::uint32_t>(packets.size()), 0, 0, 0});
    if (in)
        out.insert(out.end(), data.begin(), data.end());
    out.insert(out.end(), places.begin(), places.end());
    return out;
}

TEST(usbip_device_isochronous) {
    constexpr std::size_t kPlaces = 8 * 16;
    Pc pc;
    pc.gives(2);
    UsbipDevice& d = *pc.device;
    const auto in = [&] {
        Bytes packet;
        d.expect({.left = 96, .largest = 96, .isochronous = true});
        CHECK(d.in(2, packet) == UsbLink::Answer::Ack);
        return packet;
    };
    // Four requests are on their way, so that there is a packet for every frame. Until then they are empty.
    CHECK(in().empty() && in().empty());
    const Bytes first = pc.take(kHeader + kPlaces);
    const std::uint32_t sequence = be(first, 4);
    CHECK(first == iso_submit(sequence, 2, true, 96));
    for (unsigned i = 1; i < 4; i++)
        CHECK(pc.take(kHeader + kPlaces) == iso_submit(sequence + i, 2, true, 96));
    std::vector<Bytes> sound(8, pattern(96));
    sound[3] = pattern(40);
    pc.send(iso_reply(sequence, 96, sound, true));
    pc.scheduler.advance(kMs);
    pc.until([&] { return in() == sound[0]; });
    for (unsigned i = 1; i < 7; i++)
        CHECK(in() == sound[i]);
    CHECK(in() == sound[7] && in().empty());
    CHECK(pc.take(kHeader + kPlaces) == iso_submit(sequence + 4, 2, true, 96));  // the next, once there is room

    // Out: three requests at once to begin with, then one after the other.
    Bytes played;
    const auto out = [&](unsigned packets) {
        for (unsigned i = 0; i < packets; i++) {
            const Bytes packet = pattern(100 + i);
            d.expect({.left = 200, .largest = 200, .isochronous = true});
            CHECK(d.out(1, packet) == UsbLink::Answer::Ack);
        }
    };
    out(23);
    pc.scheduler.advance(kMs);
    pc.stream.receive(pc.in, 65536);
    CHECK(pc.in.empty());
    out(1);
    for (unsigned i = 0; i < 3; i++) {
        const Bytes header = pc.take(kHeader);
        CHECK(be(header, 4) == sequence + 5 + i && be(header, 12) == 0 && be(header, 16) == 1 && be(header, 32) == 8);
        const Bytes rest = pc.take(be(header, 24) + kPlaces);
        const std::size_t places = be(header, 24);
        CHECK(be(rest, places) == 0 && be(rest, places + 4) == 100 + 8 * i);
        CHECK(be(rest, places + 16) == be(rest, places + 4));
    }
    out(8);
    CHECK(be(pc.take(kHeader), 4) == sequence + 8);
    pc.take(8 * 100 + 28 + kPlaces);

    // Another setting of the interface takes back what belongs to its endpoints, and to no others.
    const std::array<std::uint8_t, 8> get_configuration = {0x80, 6, 0, 2, 0, 0, 255, 0};
    CHECK(d.setup(get_configuration) == UsbLink::Answer::Ack);
    const std::uint32_t asked = be(pc.take(kHeader), 4);
    const Bytes configuration = {9, 2,   41, 0, 2, 1, 0, 0x80, 50, 9, 4, 1, 1, 1, 1, 2,    0, 0,  7, 5, 1,
                                 1, 200, 0,  1, 9, 4, 2, 1,    1,  1, 2, 0, 0, 7, 5, 0x82, 1, 96, 0, 1};
    pc.send(submit_reply(asked, 0, static_cast<std::uint32_t>(configuration.size()), configuration));
    Driver driver{d, [&](const auto& done) { pc.until(done); }};
    CHECK(driver.read(0, 255, 64) == configuration && driver.write(0, {}, 64));
    const std::array<std::uint8_t, 8> set_interface = {1, 11, 0, 0, 2, 0, 0, 0};
    CHECK(d.setup(set_interface) == UsbLink::Answer::Ack);
    for (unsigned i = 0; i < 4; i++) {
        const Bytes back = pc.take(kHeader);
        CHECK(be(back, 0) == 2 && be(back, 20) == sequence + 1 + i);
    }
    const Bytes control = pc.take(kHeader);
    CHECK(be(control, 0) == 1 && control[40] == 1 && control[41] == 11);

    // Fewer packets than were asked for
    pc.send(iso_reply(sequence + 5, 200, {pattern(3)}, false));
    pc.until([&] { return !d.pulled_up(); });
    CHECK(pc.log.back().find("packets") != std::string::npos);
}

// Behind a USB 1.1 hub there is no high speed.
TEST(usbip_device_behind_a_hub) {
    Pc pc;
    pc.device = std::make_unique<UsbipDevice>(
        pc.scheduler, [&](const std::string& line) { pc.log.push_back(line); },
        UsbipDevice::Source{.bus_id = "2-3", .port = pc.listener.port(), .behind_hub = true, .retry = 20ms});
    pc.is_asked();
    pc.send(import_reply(3));
    pc.is_asked();
    CHECK(!pc.device->pulled_up() && pc.log.back().find("hub") != std::string::npos);
    pc.send(import_reply(2));
    pc.until([&] { return pc.device->pulled_up(); });
}

// The console's side of a device that is at the PC: our own server, with the made-up device behind it.
struct Rerouted : World {
    UsbipDevice device{scheduler,
                       [this](const std::string& line) { log.push_back(line); },
                       {.bus_id = "1-1", .port = listener->port(), .retry = 20ms}};
    Driver driver{device, [this](const auto& done) { until(done); }};

    Rerouted() {
        plug();
        until([&] { return device.pulled_up(); });
        device.begin_bus_reset();
        device.end_bus_reset();
        gadget.setups.clear();
    }
};

TEST(usbip_device_transfers) {
    Rerouted w;
    CHECK(w.driver.control({0x80, 6, 0, 1, 0, 0, 18, 0}) == Gadget::device());
    CHECK(w.gadget.setups.size() == 1 && w.gadget.setups[0] == Bytes({0x80, 6, 0, 1, 0, 0, 18, 0}));
    // The address is between the console and this end: the PC gave the device another.
    CHECK(w.driver.control({0, 5, 3, 0, 0, 0, 0, 0}) == Bytes{} && w.gadget.setups.size() == 1);
    CHECK(w.driver.control({0, 9, 7, 0, 0, 0, 0, 0}) == Bytes{} && w.gadget.setups.back()[2] == 7);
    const Bytes data = pattern(150);
    CHECK(w.driver.control({0x40, 1, 0, 0, 0, 0, 150, 0}, data) == Bytes{} && w.gadget.written == data);
    CHECK(!w.driver.control({0xC0, 0xFF, 0, 0, 0, 0, 8, 0}));
    CHECK(!w.driver.control({0x40, 0xFF, 0, 0, 0, 0, 0, 0}));

    // Short, whole, and whole packets with an empty one behind
    CHECK(w.driver.write(kBulkOut, pattern(1500)) && w.gadget.out_packets.size() == 3);
    CHECK(w.driver.write(kBulkOut, pattern(1024)) && w.gadget.out_packets.size() == 5);
    CHECK(w.driver.write(kBulkOut, {}) && w.gadget.out_packets.size() == 6 && w.gadget.out_packets.back().empty());
    CHECK(w.gadget.out_packets[2].size() == 476 && w.gadget.out_packets[4].size() == 512);
    w.gadget.send(w.gadget.in_packets, {pattern(512), pattern(100), pattern(512), pattern(512), pattern(512), {}, {}});
    CHECK(w.driver.read(kBulkIn, 4096)->size() == 612);
    CHECK(w.driver.read(kBulkIn, 1024)->size() == 1024);
    CHECK(w.driver.read(kBulkIn, 1024) == pattern(512));  // ended by an empty packet
    CHECK(w.driver.read(kBulkIn, 1024) == Bytes{});
    w.gadget.send(w.gadget.events, {{1, 2, 3}});
    CHECK(w.driver.read(kEvents, 64, 64) == Bytes({1, 2, 3}));

    w.gadget.halted = true;
    CHECK(!w.driver.write(kBulkOut, pattern(1500)));
    CHECK(!w.driver.read(kBulkIn, 512));
    w.gadget.halted = false;
    CHECK(w.driver.control({2, 1, 0, 0, 2, 0, 0, 0}) == Bytes{});
    CHECK(w.driver.write(kBulkOut, pattern(3)) && w.gadget.out_packets.back() == pattern(3));

    // What came for an endpoint before it is set up anew is not given to the next request.
    Bytes packet;
    w.device.expect({.left = 512, .largest = 512});
    CHECK(w.device.in(kBulkIn, packet) == UsbLink::Answer::Nak);
    w.gadget.send(w.gadget.in_packets, {{7}});
    w.until([&] { return w.gadget.in_packets.empty(); });
    w.run(10 * kMs);
    CHECK(w.driver.control({2, 1, 0, 0, 0x81, 0, 0, 0}) == Bytes{});
    w.gadget.send(w.gadget.in_packets, {{8}});
    CHECK(w.driver.read(kBulkIn, 512) == Bytes({8}));

    w.gadget.plug(false);
    w.until([&] { return !w.device.pulled_up(); });
    w.gadget.plug(true);
    w.until([&] { return w.device.pulled_up(); });
}

}  // namespace

}  // namespace vitaemu
