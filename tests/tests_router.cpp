// The router, asked with frames. They are built and read here by hand, byte by byte, so that a fault in
// the router's own reading and writing does not hide itself.
#include <algorithm>
#include <memory>
#include <vector>

#include "host/net/packets.h"
#include "host/net/router.h"
#include "test_util.h"

using namespace vitaemu;

namespace {

constexpr Picoseconds kMs = 1'000'000'000, kSecond = 1000 * kMs;
constexpr std::uint32_t kGw = 0x0A560001, kMe = 0x0A560002, kHost = 0x0A560050, kAll = 0xFFFFFFFF, kFar = 0x5DB8D822;

const Bytes kMyMac = hex("02aabbccddee"), kGwMac = hex("02000a560001"), kHostMac = hex("02000a560050"),
            kEveryone = hex("ffffffffffff");

Bytes b16(unsigned v) { return {static_cast<std::uint8_t>(v >> 8), static_cast<std::uint8_t>(v)}; }
Bytes b32(std::uint32_t v) {
    return {static_cast<std::uint8_t>(v >> 24), static_cast<std::uint8_t>(v >> 16), static_cast<std::uint8_t>(v >> 8),
            static_cast<std::uint8_t>(v)};
}
Bytes join(std::initializer_list<Bytes> parts) {
    Bytes out;
    for (const Bytes& p : parts)
        out.insert(out.end(), p.begin(), p.end());
    return out;
}
std::uint32_t u16(const Bytes& b, std::size_t at) { return b.at(at) << 8 | b.at(at + 1); }
std::uint32_t u32(const Bytes& b, std::size_t at) { return u16(b, at) << 16 | u16(b, at + 2); }
Bytes cut(const Bytes& b, std::size_t at, std::size_t size) {
    CHECK(at + size <= b.size());
    return Bytes(b.begin() + at, b.begin() + at + size);
}
Bytes rest(const Bytes& b, std::size_t at) { return cut(b, at, b.size() - at); }

std::uint16_t sum16(const Bytes& data) {
    std::uint32_t sum = 0;
    for (std::size_t i = 0; i < data.size(); i++) {
        sum += (i & 1) ? data[i] : data[i] << 8;
        sum = (sum & 0xFFFF) + (sum >> 16);
    }
    return static_cast<std::uint16_t>(~sum);
}

Bytes eth(const Bytes& to, unsigned type, const Bytes& payload, const Bytes& from = kMyMac) {
    return join({to, from, b16(type), payload});
}

Bytes arp(std::uint32_t sender, std::uint32_t target, unsigned operation = 1) {
    return eth(kEveryone, 0x0806,
               join({b16(1), b16(0x800), Bytes{6, 4}, b16(operation), kMyMac, b32(sender), Bytes(6, 0), b32(target)}));
}

// `fragment`: the header's word, offset in eights with 0x2000 for "more follow".
Bytes ip(unsigned protocol, std::uint32_t from, std::uint32_t to, const Bytes& payload, unsigned id = 7,
         unsigned fragment = 0, const Bytes& options = {}) {
    Bytes h = join({Bytes{static_cast<std::uint8_t>(0x45 + options.size() / 4), 0},
                    b16(static_cast<unsigned>(20 + options.size() + payload.size())), b16(id), b16(fragment),
                    Bytes{64, static_cast<std::uint8_t>(protocol)}, b16(0), b32(from), b32(to), options});
    put(h, 10, b16(sum16(h)));
    return join({h, payload});
}

Bytes ip_frame(unsigned protocol, std::uint32_t from, std::uint32_t to, const Bytes& payload, unsigned id = 7,
               unsigned fragment = 0) {
    const Bytes& mac = to == kHost ? kHostMac : to == kAll ? kEveryone : kGwMac;
    return eth(mac, 0x0800, ip(protocol, from, to, payload, id, fragment));
}

Bytes udp(std::uint32_t from, std::uint32_t to, unsigned sport, unsigned dport, const Bytes& data) {
    const unsigned length = static_cast<unsigned>(8 + data.size());
    Bytes u = join({b16(sport), b16(dport), b16(length), b16(0), data});
    put(u, 6, b16(sum16(join({b32(from), b32(to), b16(17), b16(length), u}))));
    return u;
}

Bytes udp_frame(std::uint32_t from, std::uint32_t to, unsigned sport, unsigned dport, const Bytes& data) {
    return ip_frame(17, from, to, udp(from, to, sport, dport, data));
}

Bytes icmp(unsigned type, std::uint32_t word, const Bytes& data) {
    Bytes m = join({Bytes{static_cast<std::uint8_t>(type), 0}, b16(0), b32(word), data});
    put(m, 2, b16(sum16(m)));
    return m;
}

Bytes pattern(std::size_t size) {
    Bytes out(size);
    for (std::size_t i = 0; i < size; i++)
        out[i] = static_cast<std::uint8_t>(i * 31 + i / 253);
    return out;
}

struct Net {
    Scheduler scheduler;
    std::vector<std::string> log, trace;
    std::vector<Bytes> got;
    std::vector<Picoseconds> at;
    int alarms = 0;
    Picoseconds ahead = 0;  // how far the asking processor's clock is beyond the scheduler's
    std::unique_ptr<Router> router = std::make_unique<Router>([this](const std::string& s) { log.push_back(s); },
                                                              [this](const std::string& s) { trace.push_back(s); });
    Net() {
        router->on_frame = [this](ByteSpan f) {
            got.emplace_back(f.begin(), f.end());
            at.push_back(scheduler.now());
        };
        attach();
    }
    void attach() {
        router->attached(scheduler, {[this] { return scheduler.now() + ahead; }, [this] { alarms++; }});
    }
    void send(const Bytes& frame) { router->send(frame); }
    std::vector<Bytes> ask(const Bytes& frame) {
        got.clear();
        send(frame);
        CHECK(got.empty());
        scheduler.advance(kMs);
        return got;
    }
    Bytes one(const Bytes& frame) {
        const auto answers = ask(frame);
        CHECK(answers.size() == 1);
        return answers[0];
    }
    bool silent(const Bytes& frame) { return ask(frame).empty(); }
    std::uint64_t dropped(const std::string& kind) {
        const auto it = router->drops().find(kind);
        return it == router->drops().end() ? 0 : it->second;
    }
    std::size_t lines(const std::string& part) {
        return std::count_if(log.begin(), log.end(),
                             [&](const std::string& s) { return s.find(part) != std::string::npos; });
    }
};

// The IPv4 header of an answer is checked here once for all, and its payload given back.
Bytes ip_of(const Bytes& frame, unsigned protocol, std::uint32_t from, std::uint32_t to) {
    CHECK(u16(frame, 12) == 0x0800);
    CHECK(frame.at(14) == 0x45);
    CHECK(sum16(cut(frame, 14, 20)) == 0);
    CHECK(frame.at(23) == protocol);
    CHECK(u32(frame, 26) == from);
    CHECK(u32(frame, 30) == to);
    CHECK(frame.size() >= 60);
    CHECK(cut(frame, 6, 6) == (from == kHost ? kHostMac : kGwMac));
    return cut(frame, 34, u16(frame, 16) - 20);
}

Bytes udp_of(const Bytes& segment, std::uint32_t from, std::uint32_t to, unsigned sport, unsigned dport) {
    CHECK(u16(segment, 0) == sport);
    CHECK(u16(segment, 2) == dport);
    CHECK(u16(segment, 4) == segment.size());
    CHECK(u16(segment, 6) != 0);
    CHECK(sum16(join({b32(from), b32(to), b16(17), b16(static_cast<unsigned>(segment.size())), segment})) == 0);
    return rest(segment, 8);
}

void test_arp() {
    Net net;
    const Bytes reply = net.one(arp(kMe, kGw));
    Bytes expected = join(
        {kMyMac, kGwMac, b16(0x0806), b16(1), b16(0x800), Bytes{6, 4}, b16(2), kGwMac, b32(kGw), kMyMac, b32(kMe)});
    expected.resize(60);
    CHECK(reply == expected);
    const Bytes host = net.one(arp(kMe, kHost));
    CHECK(cut(host, 6, 6) == kHostMac);
    CHECK(cut(host, 22, 6) == kHostMac);
    CHECK(u32(host, 28) == kHost);
    CHECK(net.silent(arp(kGw, kGw)));  // gratuitous
    CHECK(net.silent(arp(0, kGw)));    // probe
    CHECK(net.silent(arp(0, kMe)));
    CHECK(net.silent(arp(kMe, kGw, 2)));
    CHECK(net.router->drops().empty());
    CHECK(net.silent(arp(kMe, 0x0A560003)));
    CHECK(net.dropped("ARP for an address nobody has") == 1);
    Bytes bad = arp(kMe, kGw);
    bad[18] = 8;  // a hardware address of 8 bytes
    CHECK(net.silent(bad));
    CHECK(net.silent(cut(arp(kMe, kGw), 0, 41)));
    CHECK(net.dropped("a broken ARP packet") == 2);
}

struct DhcpAsk {
    unsigned type = 1, flags = 0;
    std::uint32_t xid = 0x1234ABCD, client = 0, wanted = 0, server = 0;
};

Bytes dhcp_message(const DhcpAsk& a, const Bytes& options) {
    Bytes m(240);
    put(m, 0, Bytes{1, 1, 6, 0});
    put(m, 4, b32(a.xid));
    put(m, 10, b16(a.flags));
    put(m, 12, b32(a.client));
    put(m, 28, kMyMac);
    put(m, 236, b32(0x63825363));
    return join({m, options});
}

Bytes dhcp_frame(const DhcpAsk& a, const Bytes& message, std::uint32_t to = kAll) {
    return udp_frame(a.client, to, 68, 67, message);
}

Bytes dhcp_frame(const DhcpAsk& a) {
    Bytes options = {53, 1, static_cast<std::uint8_t>(a.type), 0, 55, 3, 1, 3, 6};
    if (a.wanted)
        options = join({options, Bytes{50, 4}, b32(a.wanted)});
    if (a.server)
        options = join({options, Bytes{54, 4}, b32(a.server)});
    options.push_back(255);
    return dhcp_frame(a, dhcp_message(a, options), a.client ? kGw : kAll);
}

struct Offer {
    unsigned type = 0;
    std::uint32_t xid = 0, client = 0, yours = 0, to = 0;
    Bytes to_mac;
    std::map<unsigned, Bytes> options;
};

Offer dhcp_of(const Bytes& frame) {
    Offer o;
    o.to_mac = cut(frame, 0, 6);
    o.to = u32(frame, 30);
    const Bytes m = udp_of(ip_of(frame, 17, kGw, o.to), kGw, o.to, 67, 68);
    CHECK(m.size() >= 300);
    CHECK(m[0] == 2 && m[1] == 1 && m[2] == 6);
    CHECK(cut(m, 28, 6) == kMyMac);
    CHECK(u32(m, 236) == 0x63825363);
    o.xid = u32(m, 4);
    o.client = u32(m, 12);
    o.yours = u32(m, 16);
    std::size_t at = 240;
    while (m.at(at) != 255) {
        CHECK(o.options.emplace(m[at], cut(m, at + 2, m.at(at + 1))).second);
        at += 2 + m[at + 1];
    }
    o.type = o.options.at(53).at(0);
    return o;
}

void check_network_options(const Offer& o) {
    CHECK(o.options.at(54) == b32(kGw));
    CHECK(o.options.at(1) == b32(0xFFFFFF00));
    CHECK(o.options.at(3) == b32(kGw));
    CHECK(o.options.at(6) == b32(kGw));
    CHECK(o.options.at(26) == b16(1500));
}

void check_lease(const Offer& o) {
    check_network_options(o);
    CHECK(o.yours == kMe);
    CHECK(o.options.at(51) == b32(86400));
    CHECK(o.options.at(58) == b32(43200));
    CHECK(o.options.at(59) == b32(75600));
}

void test_dhcp() {
    Net net;
    // Discover: unicast to the address offered, or to everybody if the flag asks for that.
    Offer o = dhcp_of(net.one(dhcp_frame({.type = 1})));
    CHECK(o.type == 2);
    CHECK(o.xid == 0x1234ABCD);
    CHECK(o.to == kMe && o.to_mac == kMyMac);
    check_lease(o);
    o = dhcp_of(net.one(dhcp_frame({.type = 1, .flags = 0x8000, .xid = 5})));
    CHECK(o.type == 2 && o.xid == 5 && o.to == kAll && o.to_mac == kEveryone);
    CHECK(net.lines("the console has") == 0);
    // The request that takes the offer.
    o = dhcp_of(net.one(dhcp_frame({.type = 3, .wanted = kMe, .server = kGw})));
    CHECK(o.type == 5 && o.to == kMe && o.client == 0);
    check_lease(o);
    CHECK(net.lines("the console has 10.86.0.2") == 1);
    // An address it had before, without a server's name.
    CHECK(dhcp_of(net.one(dhcp_frame({.type = 3, .wanted = kMe}))).type == 5);
    // Another address: refused, to everybody, with nothing to use.
    for (const DhcpAsk a :
         {DhcpAsk{.type = 3, .wanted = 0x0A560007}, DhcpAsk{.type = 3, .wanted = 0xC0A80105, .server = kGw},
          DhcpAsk{.type = 3, .client = 0x0A560009}}) {
        o = dhcp_of(net.one(dhcp_frame(a)));
        CHECK(o.type == 6 && o.to == kAll && o.to_mac == kEveryone && o.yours == 0 && o.client == 0);
        CHECK(o.options.size() == 2 && o.options.at(54) == b32(kGw));
    }
    // Renew: the console uses the address already.
    o = dhcp_of(net.one(dhcp_frame({.type = 3, .flags = 0x8000, .client = kMe})));
    CHECK(o.type == 5 && o.client == kMe && o.to == kMe && o.to_mac == kMyMac);
    check_lease(o);
    // Inform: an address set by hand, only the rest is wanted.
    o = dhcp_of(net.one(dhcp_frame({.type = 8, .client = 0x0A560009})));
    CHECK(o.type == 5 && o.yours == 0 && o.client == 0x0A560009 && o.to == 0x0A560009 && o.to_mac == kMyMac);
    check_network_options(o);
    CHECK(!o.options.count(51) && !o.options.count(58) && !o.options.count(59));
    CHECK(net.router->drops().empty());
    CHECK(net.silent(dhcp_frame({.type = 7, .client = kMe, .server = kGw})));
    CHECK(net.router->drops().empty());
    CHECK(net.silent(dhcp_frame({.type = 3, .wanted = kMe, .server = 0xC0A80101})));
    CHECK(net.dropped("a DHCP request for another server") == 1);
    CHECK(net.silent(dhcp_frame({.type = 4, .wanted = kMe, .server = kGw})));
    CHECK(net.dropped("a DHCP decline: the console says its address is taken") == 1);
    CHECK(net.silent(dhcp_frame({.type = 2})));
    CHECK(net.dropped("a DHCP message of an unknown type") == 1);
    // After the adapter comes back the console gets the same address.
    net.router->detached();
    net.attach();
    CHECK(dhcp_of(net.one(dhcp_frame({.type = 1}))).yours == kMe);
}

void test_dhcp_broken() {
    Net net;
    const DhcpAsk a;
    std::vector<Bytes> messages;
    for (const Bytes& options : {Bytes{53, 1, 1},                     // no end
                                 Bytes{53, 1, 1, 12, 200, 'x', 255},  // longer than the packet
                                 Bytes{53, 1, 1, 12},                 // no length
                                 Bytes{53, 1},                        // no value
                                 Bytes{255},                          // no type
                                 Bytes{53, 2, 1, 1, 255}, Bytes{53, 0, 255}, Bytes{53, 1, 3, 50, 3, 10, 86, 0, 255},
                                 Bytes{53, 1, 3, 54, 2, 10, 86, 255}, Bytes{53, 1, 3, 255}})  // a request for nothing
        messages.push_back(dhcp_message(a, options));
    const Bytes good = dhcp_message(a, {53, 1, 1, 255});
    messages.push_back(cut(good, 0, 239));
    for (const auto& [at, value] :
         {std::pair{0, 2}, {1, 6}, {2, 8}, {236, 0}, {27, 1}}) {  // a reply, another medium, a relay
        messages.push_back(good);
        messages.back()[at] = static_cast<std::uint8_t>(value);
    }
    for (const Bytes& m : messages)
        CHECK(net.silent(dhcp_frame(a, m)));
    CHECK(net.silent(udp_frame(0, kAll, 1000, 67, good)));  // not a DHCP client's port
    CHECK(net.dropped("a broken DHCP message") == messages.size() + 1);
    CHECK(dhcp_of(net.one(dhcp_frame(a, good))).type == 2);
    CHECK(dhcp_of(net.one(dhcp_frame(a, good, 0x0A5600FF))).type == 2 &&
          dhcp_of(net.one(dhcp_frame(a, good, kGw))).type == 2);
}

void test_icmp() {
    Net net;
    for (const std::uint32_t target : {kGw, kHost}) {
        const Bytes data = pattern(57);
        const Bytes reply = ip_of(net.one(ip_frame(1, kMe, target, icmp(8, 0x00420007, data))), 1, target, kMe);
        CHECK(sum16(reply) == 0);
        CHECK(reply[0] == 0 && reply[1] == 0);
        CHECK(u32(reply, 4) == 0x00420007);
        CHECK(rest(reply, 8) == data);
    }
    // A short one is padded on the wire, and the IP length still says where it ends.
    CHECK(ip_of(net.one(ip_frame(1, kMe, kGw, icmp(8, 1, {}))), 1, kGw, kMe).size() == 8);
    // Options in the header are stepped over.
    const Bytes options = eth(kGwMac, 0x0800, ip(1, kMe, kGw, icmp(8, 9, {1, 2, 3}), 7, 0, {1, 1, 1, 0}));
    CHECK(rest(ip_of(net.one(options), 1, kGw, kMe), 8) == (Bytes{1, 2, 3}));
    Bytes bad = icmp(8, 1, {1, 2});
    bad.back() ^= 1;
    CHECK(net.silent(ip_frame(1, kMe, kGw, bad)));
    CHECK(net.dropped("a broken ICMP message") == 1);
    CHECK(net.silent(ip_frame(1, kMe, kGw, icmp(13, 1, {}))));
    CHECK(net.silent(ip_frame(1, kMe, kAll, icmp(8, 1, {}))));
    CHECK(net.dropped("a broadcast that is not UDP") == 1);
    CHECK(net.silent(ip_frame(1, kMe, kFar, icmp(8, 1, {}))));
    Bytes header = ip_frame(1, kMe, kGw, icmp(8, 1, {}));
    header[22] ^= 1;  // the TTL, so the header's checksum is wrong
    CHECK(net.silent(header));
    CHECK(net.dropped("a broken IPv4 packet") == 1);
    // A closed port of the gateway: port unreachable, with the header and 8 bytes of what was sent.
    const Bytes frame = udp_frame(kMe, kGw, 4000, 4001, pattern(20));
    const Bytes error = ip_of(net.one(frame), 1, kGw, kMe);
    CHECK(sum16(error) == 0);
    CHECK(error[0] == 3 && error[1] == 3 && u32(error, 4) == 0);
    CHECK(rest(error, 8) == cut(frame, 14, 28));
    CHECK(net.silent(udp_frame(kMe, kHost, 4000, 4001, {1})));
    CHECK(net.dropped("UDP to a closed port of the test host") == 1);
}

void test_udp() {
    Net net;
    for (const std::size_t size : {0u, 1u, 33u, 1472u}) {
        const Bytes data = pattern(size);
        const Bytes reply = ip_of(net.one(udp_frame(kMe, kHost, 40000, 7, data)), 17, kHost, kMe);
        CHECK(udp_of(reply, kHost, kMe, 7, 40000) == data);
    }
    Bytes none = udp(kMe, kHost, 1, 7, {5, 6, 7});
    put(none, 6, b16(0));  // no checksum
    CHECK(net.ask(ip_frame(17, kMe, kHost, none)).size() == 1);
    CHECK(net.ask(ip_frame(17, kMe, kHost, join({udp(kMe, kHost, 1, 7, {5}), Bytes{9, 9}}))).size() == 1);
    // What is behind UDP's own length is not its payload.
    CHECK(udp_of(ip_of(net.got[0], 17, kHost, kMe), kHost, kMe, 7, 1) == Bytes{5});
    Bytes bad = udp(kMe, kHost, 1, 7, {5, 6, 7});
    bad.back() ^= 1;
    CHECK(net.silent(ip_frame(17, kMe, kHost, bad)));
    for (const unsigned length : {7u, 12u}) {
        Bytes wrong = udp(kMe, kHost, 1, 7, {5, 6, 7});
        put(wrong, 4, b16(length));
        put(wrong, 6, b16(0));
        CHECK(net.silent(ip_frame(17, kMe, kHost, wrong)));
    }
    CHECK(net.silent(ip_frame(17, kMe, kHost, {0, 1, 0, 7, 0, 8, 0})));
    CHECK(net.dropped("a broken UDP datagram") == 4);
    // A sum that comes to 0 is written as all ones: 0 would say there is none.
    const Bytes probe = udp(kHost, kMe, 7, 1, {0, 0});
    const Bytes zero = b16(u16(probe, 6));
    const Bytes reply = ip_of(net.one(udp_frame(kMe, kHost, 1, 7, zero)), 17, kHost, kMe);
    CHECK(u16(reply, 6) == 0xFFFF);
    CHECK(udp_of(reply, kHost, kMe, 7, 1) == zero);
}

// The fragments of one IPv4 payload, as frames, `piece` bytes each.
std::vector<Bytes> fragments(unsigned protocol, std::uint32_t to, const Bytes& payload, std::size_t piece,
                             unsigned id) {
    std::vector<Bytes> out;
    for (std::size_t at = 0; at < payload.size(); at += piece) {
        const std::size_t size = std::min(piece, payload.size() - at);
        out.push_back(ip_frame(protocol, kMe, to, cut(payload, at, size), id,
                               static_cast<unsigned>(at / 8) | (at + size < payload.size() ? 0x2000 : 0)));
    }
    return out;
}

// The payload of the answer, put together from its frames.
Bytes joined(const std::vector<Bytes>& frames, unsigned protocol, std::uint32_t from) {
    Bytes out;
    for (std::size_t i = 0; i < frames.size(); i++) {
        const Bytes& f = frames[i];
        CHECK(f.size() <= 1514);
        CHECK(u16(f, 18) == u16(frames[0], 18));
        CHECK((u16(f, 20) & 0x1FFF) * 8 == out.size());
        CHECK(((u16(f, 20) & 0x2000) != 0) == (i + 1 < frames.size()));
        const Bytes part = ip_of(f, protocol, from, kMe);
        out.insert(out.end(), part.begin(), part.end());
    }
    return out;
}

void test_fragments() {
    Net net;
    // Out of order and one of them twice, both ways in pieces.
    const Bytes data = pattern(4000);
    auto parts = fragments(17, kHost, udp(kMe, kHost, 9, 7, data), 1480, 100);
    CHECK(parts.size() == 3);
    CHECK(net.silent(parts[2]));
    CHECK(net.silent(parts[0]));
    CHECK(net.silent(parts[0]));
    auto answers = net.ask(parts[1]);
    CHECK(answers.size() == 3);
    CHECK(udp_of(joined(answers, 17, kHost), kHost, kMe, 7, 9) == data);
    const std::uint32_t first_id = u16(answers[0], 18);
    // The largest datagram there is.
    const Bytes big = icmp(8, 3, pattern(65515 - 8));
    parts = fragments(1, kGw, big, 1480, 101);
    for (std::size_t i = 0; i + 1 < parts.size(); i++)
        CHECK(net.silent(parts[i]));
    answers = net.ask(parts.back());
    CHECK(answers.size() == 45);
    CHECK(rest(joined(answers, 1, kGw), 8) == rest(big, 8));
    CHECK(u16(answers[0], 18) != first_id);
    CHECK(net.router->drops().empty());

    // Two datagrams with one number each but of different protocols do not mix.
    const Bytes ping = icmp(8, 4, pattern(40));
    const auto a = fragments(17, kHost, udp(kMe, kHost, 9, 7, pattern(40)), 24, 200),
               b = fragments(1, kHost, ping, 24, 200);
    CHECK(net.silent(a[0]) && net.silent(b[0]));
    CHECK(net.one(b[1]).at(23) == 1);
    CHECK(net.one(a[1]).at(23) == 17);

    const auto two = [](unsigned id) { return fragments(17, kHost, udp(kMe, kHost, 9, 7, pattern(40)), 24, id); };
    // Too old: the first half is forgotten after 30 s of the machine's clock, not before.
    CHECK(net.silent(two(300)[0]));
    net.scheduler.advance(29 * kSecond);
    CHECK(net.ask(two(300)[1]).size() == 1);
    CHECK(net.silent(two(301)[0]));
    net.scheduler.advance(30 * kSecond);
    CHECK(net.silent(two(301)[1]));
    CHECK(net.ask(two(301)[0]).size() == 1);
    // Four at a time: the fifth pushes the oldest out.
    for (unsigned id = 400; id < 405; id++)
        CHECK(net.silent(two(id)[0]));
    CHECK(net.ask(two(404)[1]).size() == 1);
    CHECK(net.ask(two(401)[1]).size() == 1);
    CHECK(net.silent(two(400)[1]));

    // Fragments that make no datagram.
    const auto refused = [&] { return net.dropped("a fragment that fits no datagram"); };
    CHECK(net.silent(ip_frame(17, kMe, kHost, pattern(20), 500, 0x2000)));  // not a whole number of eights
    CHECK(net.silent(ip_frame(17, kMe, kHost, pattern(16), 501, 0x1FFF)));  // beyond 65515
    CHECK(net.silent(ip_frame(17, kMe, kHost, {}, 502, 0x2000)));
    CHECK(refused() == 3);
    CHECK(net.silent(ip_frame(17, kMe, kHost, pattern(16), 503, 4)));  // the end is at 48
    CHECK(net.silent(ip_frame(17, kMe, kHost, pattern(16), 503, 0x2000 | 6)));
    CHECK(refused() == 4);
    CHECK(net.silent(ip_frame(17, kMe, kHost, pattern(16), 504, 0x2000 | 6)));
    CHECK(net.silent(ip_frame(17, kMe, kHost, pattern(16), 504, 4)));  // an end before what is there
    CHECK(refused() == 5);
    CHECK(net.silent(ip_frame(17, kMe, kHost, pattern(16), 505, 4)));
    CHECK(net.silent(ip_frame(17, kMe, kHost, pattern(16), 505, 8)));  // a second end
    CHECK(refused() == 6);
    CHECK(net.silent(ip_frame(6, kMe, kGw, pattern(16), 506, 0x2000)));
    CHECK(net.dropped("a fragment of a protocol that is not joined") == 1);
    // A hole stays a hole.
    const auto three = fragments(17, kHost, udp(kMe, kHost, 9, 7, pattern(64)), 24, 507);
    CHECK(net.silent(three[0]) && net.silent(three[2]));
    // Unplugging forgets the halves.
    CHECK(net.silent(two(600)[0]));
    net.router->detached();
    net.attach();
    CHECK(net.silent(two(600)[1]));
}

Bytes name(std::initializer_list<const char*> labels) {
    Bytes out;
    for (const std::string label : labels) {
        out.push_back(static_cast<std::uint8_t>(label.size()));
        out.insert(out.end(), label.begin(), label.end());
    }
    out.push_back(0);
    return out;
}

Bytes query(const Bytes& qname, unsigned type = 1, unsigned flags = 0x0100, unsigned questions = 1) {
    return join({b16(0xBEEF), b16(flags), b16(questions), b16(0), b16(0), b16(0), qname, b16(type), b16(1)});
}

Bytes dns_answer(Net& net, const Bytes& q) {
    const Bytes reply = ip_of(net.one(udp_frame(kMe, kGw, 5000, 53, q)), 17, kGw, kMe);
    const Bytes m = udp_of(reply, kGw, kMe, 53, 5000);
    CHECK(u16(m, 0) == 0xBEEF);
    CHECK(u16(m, 4) == 1 && u16(m, 8) == 0 && u16(m, 10) == 0);
    return m;
}

void test_dns() {
    Net net;
    const Bytes ours = name({"test", "vitaemu"});
    Bytes m = dns_answer(net, query(ours));
    CHECK(u16(m, 2) == 0x8180);
    CHECK(u16(m, 6) == 1);
    CHECK(rest(m, 12) == join({ours, b16(1), b16(1), b16(0xC00C), b16(1), b16(1), b32(60), b16(4), b32(kHost)}));
    m = dns_answer(net, query(name({"Test", "VitaEmu"}), 1, 0));
    CHECK(u16(m, 2) == 0x8080 && u16(m, 6) == 1);  // recursion not asked for, so not echoed
    m = dns_answer(net, query(ours, 28));
    CHECK((u16(m, 2) & 15) == 0 && u16(m, 6) == 0);  // the name is there, an IPv6 address is not
    for (const Bytes& other :
         {name({"example", "com"}), name({"test", "vitaemu", "com"}), name({"atest", "vitaemu"}), name({})}) {
        m = dns_answer(net, query(other));
        CHECK(u16(m, 2) == 0x8185 && u16(m, 6) == 0);
        CHECK(rest(m, 12) == join({other, b16(1), b16(1)}));
    }
    Bytes chaos = query(ours);
    chaos.back() = 3;
    CHECK((u16(dns_answer(net, chaos), 2) & 15) == 5);
    CHECK((u16(dns_answer(net, query(ours, 1, 0x1100)), 2) & 15) == 4);  // not a plain question

    const auto silent = [&](const Bytes& q) { return net.silent(udp_frame(kMe, kGw, 5000, 53, q)); };
    CHECK(silent(query(ours, 1, 0x8100)));     // a response
    CHECK(silent(query(ours, 1, 0x0100, 2)));  // two questions
    CHECK(silent(query(ours, 1, 0x0100, 0)));  // none
    CHECK(silent(query({0xC0, 12})));          // a pointer to itself
    CHECK(silent(query({0xC0, 20})));          // forward
    CHECK(silent(query({1, 'a', 0xC0, 12})));  // back to where it came from
    CHECK(silent(query({0xC0})));              // half a pointer
    CHECK(silent(query({0x40, 'a', 0})));      // a label type there is not
    CHECK(silent(query({12, 't', 'e', 's', 't', '.', 'v', 'i', 't', 'a', 'e', 'm', 'u', 0})));  // a dot in a label
    CHECK(silent(query({4, 't', 'e', 's', 0, 0})));
    CHECK(silent(cut(query(ours), 0, 11)));
    CHECK(silent(cut(query(ours), 0, query(ours).size() - 1)));
    CHECK(silent(join({cut(query(ours), 0, 12), {63}, Bytes(10, 'a')})));
    Bytes longest;
    for (int i = 0; i < 4; i++)
        longest = join({longest, Bytes{63}, Bytes(63, 'a')});
    longest.push_back(0);
    CHECK(silent(query(longest)));  // 257 bytes of name
    CHECK(net.dropped("a broken DNS question") == 14);

    // Answers with compressed names, as a server outside sends them, read and written again.
    const Bytes response =
        join({b16(1), b16(0x8180), b16(1),  b16(2), b16(0),   b16(0), name({"a", "example"}),  b16(1),
              b16(1), b16(0xC00C), b16(5),  b16(1), b32(30),  b16(4), Bytes{1, 'b', 0xC0, 14}, Bytes{1, 'b', 0xC0, 14},
              b16(1), b16(1),      b32(31), b16(4), b32(kFar)});
    net::Dns read;
    CHECK(net::read_dns(response, read));
    CHECK(read.name == "a.example" && read.answers.size() == 2);
    CHECK(read.answers[0].name == "a.example" && read.answers[0].type == 5 && read.answers[0].ttl == 30);
    CHECK(read.answers[1].name == "b.example" && read.answers[1].data == b32(kFar));
    net::Dns again;
    CHECK(net::read_dns(net::make_dns(read), again));
    CHECK(again.answers.size() == 2 && again.answers[1].name == "b.example" && again.answers[1].ttl == 31 &&
          again.flags == 0x8180);
    for (std::size_t size = 0; size < response.size(); size++)
        CHECK(!net::read_dns(cut(response, 0, size), read));
}

void test_timing() {
    Net net;
    net.send(arp(kMe, kGw));
    CHECK(net.got.empty() && net.alarms == 1);
    net.scheduler.advance(Router::kAnswerAfter - 1);
    CHECK(net.got.empty());
    net.scheduler.advance(1);
    CHECK(net.got.size() == 1 && net.at[0] == 200'000'000);
    // In the order asked, each after its own time.
    net.got.clear();
    net.at.clear();
    const Picoseconds start = net.scheduler.now();
    net.send(arp(kMe, kGw));
    net.scheduler.advance(10);
    net.send(arp(kMe, kHost));
    net.send(arp(kMe, kGw));
    net.scheduler.advance(kMs);
    CHECK(net.got.size() == 3 && u32(net.got[1], 28) == kHost && u32(net.got[2], 28) == kGw);
    CHECK(net.at[0] == start + Router::kAnswerAfter && net.at[1] == start + 10 + Router::kAnswerAfter);
    // A processor ahead of the clock; then one that is not, whose answer still comes second.
    net.got.clear();
    net.at.clear();
    const Picoseconds clock = net.scheduler.now();
    net.ahead = kMs;
    net.send(arp(kMe, kGw));
    net.ahead = 0;
    net.send(arp(kMe, kHost));
    net.scheduler.advance(2 * kMs);
    CHECK(net.got.size() == 2 && net.at[0] == clock + kMs + Router::kAnswerAfter && net.at[1] == net.at[0]);
    CHECK(u32(net.got[0], 28) == kGw);
    // Unplugged, nothing comes; on a new machine whose clock starts over, at once as usual.
    net.got.clear();
    net.send(arp(kMe, kGw));
    net.send(arp(kMe, kGw));
    net.router->detached();
    CHECK(net.scheduler.until_next_event() == UINT64_MAX);  // nor does the router look at its sockets
    net.send(arp(kMe, kGw));                                // nowhere to
    Scheduler fresh;
    std::vector<Picoseconds> seen;
    net.router->on_frame = [&](ByteSpan) { seen.push_back(fresh.now()); };
    net.router->attached(fresh, {});  // no processors to ask
    net.send(arp(kMe, kGw));
    fresh.advance(kSecond);
    CHECK(seen == std::vector<Picoseconds>{Router::kAnswerAfter});
    // Attached again without a word, the old events go.
    net.send(arp(kMe, kGw));
    net.attach();
    CHECK(fresh.until_next_event() == UINT64_MAX);
    // A question asked from inside the answer's delivery.
    int answers = 0;
    net.router->on_frame = [&](ByteSpan) {
        if (++answers < 3)
            net.router->send(arp(kMe, kGw));
    };
    net.send(arp(kMe, kGw));
    net.scheduler.advance(kSecond);
    CHECK(answers == 3);
    net.router->on_frame = nullptr;
    net.send(arp(kMe, kGw));
    net.scheduler.advance(kSecond);
    net.send(arp(kMe, kGw));
    net.router.reset();
    CHECK(net.scheduler.until_next_event() == UINT64_MAX);
}

void test_drops() {
    Net net;
    const Bytes body = pattern(30);
    const std::vector<std::pair<const char*, Bytes>> cases = {
        {"a frame too short to be one", Bytes(13, 0)},
        {"a frame from a group address", eth(kGwMac, 0x0800, body, hex("01005e000001"))},
        {"a frame for another station", eth(hex("02deadbeef00"), 0x0800, ip(1, kMe, kGw, icmp(8, 1, {})))},
        {"IPv6", eth(hex("333300000001"), 0x86DD, body)},
        {"a VLAN-tagged frame", eth(kGwMac, 0x8100, body)},
        {"a frame of an unknown type", eth(kGwMac, 0x88CC, body)},
        {"a packet from an address that cannot be the console's", ip_frame(1, kFar, kGw, icmp(8, 1, {}))},
        {"multicast", ip_frame(2, kMe, 0xE0000016, body)},
        {"a packet for an address nobody has", ip_frame(17, kMe, 0x0A560033, udp(kMe, 0x0A560033, 1, 2, body))},
        {"a broken TCP segment", ip_frame(6, kMe, kFar, body)},
        {"UDP to outside the network", ip_frame(17, kMe, kFar, udp(kMe, kFar, 1, 2, body))},
        {"ICMP to outside the network", ip_frame(1, kMe, kFar, icmp(8, 1, {}))},
        {"an unknown IP protocol to outside the network", ip_frame(99, kMe, kFar, body)},
        {"IGMP", ip_frame(2, kMe, kGw, body)},
        {"an unknown IP protocol", ip_frame(99, kMe, kHost, body)},
        {"a UDP broadcast nobody listens for", udp_frame(kMe, kAll, 137, 137, body)},
    };
    for (const auto& [kind, frame] : cases) {
        CHECK(net.silent(frame));
        CHECK(net.silent(frame));
        if (net.dropped(kind) != 2)
            throw TestFailure(kind);
        CHECK(net.dropped(kind) == 2);
        CHECK(net.lines(std::string("network: dropped ") + kind + " (") == 1);
    }
    CHECK(net.log.size() == cases.size());
    CHECK(net.router->drops().size() == cases.size());
    // With no way out, a connection to outside the network is reset, and counted all the same.
    Bytes syn = join({b16(40000), b16(80), b32(100), b32(0), Bytes{0x50, 2}, b16(65535), b16(0), b16(0)});
    put(syn, 16, b16(sum16(join({b32(kMe), b32(kFar), b16(6), b16(20), syn}))));
    const Bytes reset = ip_of(net.one(ip_frame(6, kMe, kFar, syn)), 6, kFar, kMe);
    CHECK(reset.at(13) == 0x14 && u32(reset, 8) == 101);
    CHECK(net.dropped("TCP to outside the network") == 1);
    CHECK(net.lines("network: dropped TCP to outside the network (") == 1);
    // Other sources in our network are a console set up by hand; the network's own addresses are not.
    CHECK(net.ask(ip_frame(1, 0x0A560009, kGw, icmp(8, 1, {}))).size() == 1);
    for (const std::uint32_t from : {kGw, kHost, 0x0A5600FFu})
        CHECK(net.silent(ip_frame(1, from, kGw, icmp(8, 1, {}))));
    CHECK(net.silent(udp_frame(0, kGw, 1, 53, query(name({"test", "vitaemu"})))));
    // The count goes on after unplugging, the line is not said again.
    net.router->detached();
    net.attach();
    CHECK(net.silent(cases[3].second));
    CHECK(net.dropped("IPv6") == 3 && net.lines("dropped IPv6") == 1);
    // Answers that cannot go as fast as they are asked for do not pile up without end.
    net.got.clear();
    for (int i = 0; i < 300; i++)
        net.send(arp(kMe, kGw));
    net.scheduler.advance(kMs);
    CHECK(net.got.size() == 256);
    CHECK(net.dropped("an answer, with too many on their way already") == 44);
    // The trace says what and between whom, never what is in it.
    net.trace.clear();
    CHECK(net.ask(udp_frame(kMe, kHost, 1, 7, {'s', 'e', 'c', 'r', 'e', 't'})).size() == 1);
    CHECK(net.trace.size() == 2);
    CHECK(net.trace[0] == "net: out UDP 10.86.0.2 > 10.86.0.80, 48 bytes");
    CHECK(net.trace[1] == "net: in  UDP 10.86.0.80 > 10.86.0.2, 60 bytes");
}

// Frames of every kind the router knows, then spoilt.
std::vector<Bytes> valid_frames() {
    std::vector<Bytes> out = {arp(kMe, kGw),
                              arp(kMe, kHost),
                              ip_frame(1, kMe, kGw, icmp(8, 1, pattern(30))),
                              eth(kGwMac, 0x0800, ip(1, kMe, kGw, icmp(8, 9, {1}), 7, 0, {1, 1, 1, 0})),
                              udp_frame(kMe, kHost, 9, 7, pattern(30)),
                              udp_frame(kMe, kGw, 9, 9, pattern(30)),
                              udp_frame(kMe, kGw, 5000, 53, query(name({"test", "vitaemu"}))),
                              udp_frame(kMe, kGw, 5000, 53, query({1, 'a', 0xC0, 12})),
                              dhcp_frame({.type = 1}),
                              dhcp_frame({.type = 3, .wanted = kMe, .server = kGw}),
                              dhcp_frame({.type = 8, .client = kMe})};
    for (const Bytes& f : fragments(17, kHost, udp(kMe, kHost, 9, 7, pattern(64)), 24, 9))
        out.push_back(f);
    return out;
}

void test_garbage() {
    Net net;
    std::uint64_t state = 0x9E3779B97F4A7C15;
    const auto random = [&state](std::size_t below) {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        return static_cast<std::size_t>(state % below);
    };
    const std::vector<Bytes> seeds = valid_frames();
    std::size_t answered = 0;
    net.router->on_frame = [&](ByteSpan f) {
        CHECK(f.size() >= 60 && f.size() <= 1514);
        answered++;
    };
    for (int round = 0; round < 200'000; round++) {
        Bytes f = seeds[random(seeds.size())];
        for (std::size_t changes = 1 + random(4); changes; changes--) {
            if (f.empty())
                f.push_back(0);
            // Small numbers and the ends of ranges find more than any byte does.
            const std::uint8_t values[] = {
                0, 1, 4, 5, 0x0F, 0x3F, 0x45, 0x4F, 0x7F, 0x80, 0xC0, 0xFF, static_cast<std::uint8_t>(random(256))};
            switch (random(6)) {
            case 0: f[random(f.size())] ^= static_cast<std::uint8_t>(1 << random(8)); break;
            case 1: f[random(f.size())] = values[random(13)]; break;
            case 2: f.resize(random(f.size() + 1)); break;
            case 3: f.resize(f.size() + random(40), static_cast<std::uint8_t>(random(256))); break;
            case 4: f.erase(f.begin() + random(f.size())); break;
            default:
                if (f.size() > 1) {
                    const std::size_t at = random(f.size() - 1);
                    f[at] = values[random(13)];
                    f[at + 1] = values[random(13)];
                }
            }
        }
        if (random(16) == 0) {
            f.resize(random(200));
            for (std::size_t i = random(2) ? 14 : 0; i < f.size(); i++)
                f[i] = static_cast<std::uint8_t>(random(256));
        }
        // Mostly with checksums that are right again, so that the change is looked at and not only refused.
        if (f.size() >= 34 && f[12] == 8 && f[13] == 0 && random(4)) {
            const std::size_t header = (f[14] & 0xF) * 4u;
            if (header >= 20 && 14 + header <= f.size()) {
                put(f, 24, b16(0));
                put(f, 24, b16(sum16(cut(f, 14, header))));
                if (f[23] == 17 && f.size() >= 14 + header + 8)
                    put(f, 14 + header + 6, b16(0));
                if (f[23] == 1 && f.size() >= 14 + header + 8 && u16(f, 16) >= header && 14u + u16(f, 16) <= f.size()) {
                    put(f, 14 + header + 2, b16(0));
                    put(f, 14 + header + 2, b16(sum16(cut(f, 14 + header, u16(f, 16) - header))));
                }
            }
        }
        // A buffer of just this size, so that a sanitizer sees a read past its end.
        const std::unique_ptr<std::uint8_t[]> exact(new std::uint8_t[f.size()]);
        std::copy(f.begin(), f.end(), exact.get());
        net.router->send(ByteSpan(exact.get(), f.size()));
        // The readers by themselves too, each at the start of its own buffer.
        if (!f.empty()) {
            const std::size_t from = std::min<std::size_t>(random(2) ? 42 : 14, f.size() - 1), size = f.size() - from;
            const std::unique_ptr<std::uint8_t[]> part(new std::uint8_t[size]);
            std::copy(f.begin() + from, f.end(), part.get());
            const ByteSpan span(part.get(), size);
            net::Ethernet e;
            net::Arp a;
            net::Ipv4 i;
            net::Icmp c;
            net::Udp u;
            net::Dhcp d;
            net::Dns n;
            net::read_ethernet(span, e);
            net::read_arp(span, a);
            net::read_ipv4(span, i);
            net::read_icmp(span, c);
            net::read_udp(span, kMe, kGw, u);
            net::read_dhcp(span, d);
            net::read_dns(span, n);
        }
        if (random(8) == 0)
            net.scheduler.advance(kMs);
        net.trace.clear();
    }
    net.scheduler.advance(kSecond);
    CHECK(answered > 1000);
    CHECK(net.dropped("a frame that could not be handled") == 0);
}

}  // namespace

void register_router_tests(std::map<std::string, std::function<void()>>& tests) {
    tests["router_arp"] = test_arp;
    tests["router_dhcp"] = test_dhcp;
    tests["router_dhcp_broken"] = test_dhcp_broken;
    tests["router_icmp"] = test_icmp;
    tests["router_udp"] = test_udp;
    tests["router_fragments"] = test_fragments;
    tests["router_dns"] = test_dns;
    tests["router_timing"] = test_timing;
    tests["router_drops"] = test_drops;
    tests["router_garbage"] = test_garbage;
}
